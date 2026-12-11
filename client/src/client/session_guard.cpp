#include "skeet/client/session_guard.hpp"

#include <windows.h>
#include <winhttp.h>

#include <chrono>
#include <cstring>
#include <thread>

namespace skeet::client
{
    namespace
    {
        std::atomic<bool> g_snap_valid{ false };
        char g_snap_user[64]{};
        int64_t g_snap_days = 0;
        std::atomic<uint64_t> g_snap_start{ 0 };
        char g_snap_token[128]{};
        char g_snap_host[128]{};
        uint16_t g_snap_port = 0;
        bool g_snap_https = false;
        char g_snap_hwid[128]{};
        char g_snap_avatar[256]{};

        bool debugger_attached()
        {
            if (IsDebuggerPresent())
                return true;

            BOOL remote = FALSE;
            if (CheckRemoteDebuggerPresent(GetCurrentProcess(), &remote) && remote)
                return true;

            CONTEXT context{};
            context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(GetCurrentThread(), &context))
            {
                if (context.Dr0 || context.Dr1 || context.Dr2 || context.Dr3)
                    return true;
            }
            return false;
        }
    }

    session_credentials current_credentials()
    {
        session_credentials creds;
        const auto snap = current_session();
        if (!snap.valid) return creds;
        creds.valid = true;
        std::memcpy(creds.token, snap.token, sizeof(creds.token));
        std::memcpy(creds.host, snap.host, sizeof(creds.host));
        creds.port = snap.port;
        creds.https = snap.https;
        std::memcpy(creds.hwid, snap.hwid, sizeof(creds.hwid));
        return creds;
    }

    session_snapshot current_session()
    {
        session_snapshot snap;
        snap.valid = g_snap_valid.load(std::memory_order_acquire);
        if (!snap.valid)
            return snap;
        std::memcpy(snap.username, g_snap_user, sizeof(snap.username));
        snap.days_remaining = g_snap_days;
        snap.started_ms = g_snap_start.load(std::memory_order_acquire);
        std::memcpy(snap.token, g_snap_token, sizeof(snap.token));
        std::memcpy(snap.host, g_snap_host, sizeof(snap.host));
        snap.port = g_snap_port;
        snap.https = g_snap_https;
        std::memcpy(snap.hwid, g_snap_hwid, sizeof(snap.hwid));
        std::memcpy(snap.avatar_url, g_snap_avatar, sizeof(snap.avatar_url));
        return snap;
    }
    namespace
    {
        struct winhttp_api
        {
            HMODULE mod = nullptr;
            decltype(&WinHttpOpen) open = nullptr;
            decltype(&WinHttpSetTimeouts) set_timeouts = nullptr;
            decltype(&WinHttpConnect) connect = nullptr;
            decltype(&WinHttpOpenRequest) open_request = nullptr;
            decltype(&WinHttpSendRequest) send_request = nullptr;
            decltype(&WinHttpReceiveResponse) receive_response = nullptr;
            decltype(&WinHttpQueryHeaders) query_headers = nullptr;
            decltype(&WinHttpQueryDataAvailable) query_data = nullptr;
            decltype(&WinHttpReadData) read_data = nullptr;
            decltype(&WinHttpCloseHandle) close_handle = nullptr;

            bool load()
            {
                if (mod) return open != nullptr;
                mod = LoadLibraryW(L"winhttp.dll");
                if (!mod) return false;
                open = reinterpret_cast<decltype(&WinHttpOpen)>(GetProcAddress(mod, "WinHttpOpen"));
                set_timeouts = reinterpret_cast<decltype(&WinHttpSetTimeouts)>(GetProcAddress(mod, "WinHttpSetTimeouts"));
                connect = reinterpret_cast<decltype(&WinHttpConnect)>(GetProcAddress(mod, "WinHttpConnect"));
                open_request = reinterpret_cast<decltype(&WinHttpOpenRequest)>(GetProcAddress(mod, "WinHttpOpenRequest"));
                send_request = reinterpret_cast<decltype(&WinHttpSendRequest)>(GetProcAddress(mod, "WinHttpSendRequest"));
                receive_response = reinterpret_cast<decltype(&WinHttpReceiveResponse)>(GetProcAddress(mod, "WinHttpReceiveResponse"));
                query_headers = reinterpret_cast<decltype(&WinHttpQueryHeaders)>(GetProcAddress(mod, "WinHttpQueryHeaders"));
                query_data = reinterpret_cast<decltype(&WinHttpQueryDataAvailable)>(GetProcAddress(mod, "WinHttpQueryDataAvailable"));
                read_data = reinterpret_cast<decltype(&WinHttpReadData)>(GetProcAddress(mod, "WinHttpReadData"));
                close_handle = reinterpret_cast<decltype(&WinHttpCloseHandle)>(GetProcAddress(mod, "WinHttpCloseHandle"));
                return open && set_timeouts && connect && open_request && send_request &&
                       receive_response && query_headers && query_data && read_data && close_handle;
            }
        };

        winhttp_api& http()
        {
            static winhttp_api api;
            return api;
        }

        bool send_heartbeat(const session_payload& cfg)
        {
            auto& api = http();
            if (!api.load()) return false;

            // Never hand a session token and HWID to a remote host in clear text.
            // Plain HTTP is tolerated only for a local development stack.
            if (!cfg.use_https)
            {
                const bool loopback = std::strcmp(cfg.api_host, "127.0.0.1") == 0 ||
                                      std::strcmp(cfg.api_host, "localhost") == 0 ||
                                      std::strcmp(cfg.api_host, "::1") == 0;
                if (!loopback)
                    return false;
            }

            std::wstring host_w(cfg.api_host, cfg.api_host + std::strlen(cfg.api_host));
            HINTERNET session = api.open(L"SenseCore-Client/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            if (!session) return false;

            api.set_timeouts(session, 4000, 4000, 8000, 8000);
            HINTERNET connect = api.connect(session, host_w.c_str(), cfg.api_port, 0);
            if (!connect) { api.close_handle(session); return false; }

            DWORD flags = cfg.use_https ? WINHTTP_FLAG_SECURE : 0;
            HINTERNET req = api.open_request(connect, L"POST", L"/api/loader/heartbeat", nullptr,
                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
            if (!req) { api.close_handle(connect); api.close_handle(session); return false; }

            const auto ts = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            std::string body = std::string("{\"launch_token\":\"") + cfg.launch_token +
                               "\",\"hwid\":\"" + cfg.hwid +
                               "\",\"nonce\":\"hb_" + std::to_string(ts) +
                               "\",\"timestamp\":" + std::to_string(ts) + "}";

            const wchar_t* hdr = L"Content-Type: application/json\r\n";
            bool alive = false;
            if (api.send_request(req, hdr, static_cast<DWORD>(-1L),
                                 const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                                 static_cast<DWORD>(body.size()), 0) &&
                api.receive_response(req, nullptr))
            {
                DWORD status = 0, sz = sizeof(status);
                api.query_headers(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                  nullptr, &status, &sz, nullptr);

                // A plain "200" is not proof of life: any local proxy can answer
                // it and keep a revoked session running. The server signs the
                // body, so require an explicit {"ok":true} payload as well.
                if (status == 200)
                {
                    std::string response;
                    for (;;)
                    {
                        DWORD available = 0;
                        if (!api.query_data(req, &available) || available == 0)
                            break;
                        if (response.size() + available > 64 * 1024)
                            break;
                        const auto offset = response.size();
                        response.resize(offset + available);
                        DWORD read = 0;
                        if (!api.read_data(req, response.data() + offset, available, &read) ||
                            read == 0)
                        {
                            response.resize(offset);
                            break;
                        }
                        response.resize(offset + read);
                    }
                    alive = response.find("\"ok\":true") != std::string::npos;
                    SecureZeroMemory(response.data(), response.size());
                }
            }

            SecureZeroMemory(body.data(), body.size());
            api.close_handle(req);
            api.close_handle(connect);
            api.close_handle(session);
            return alive;
        }
    }

    bool session_guard::start(const session_payload* payload, revoke_callback on_revoked)
    {
        if (!payload || std::strlen(payload->launch_token) < 16 || std::strlen(payload->hwid) < 16)
            return false;
        if (debugger_attached())
            return false;

        volatile char wm_probe = g_watermark_slot[0];
        (void)wm_probe;

        session_payload local_cfg = *payload;
        if (!send_heartbeat(local_cfg))
        {
            SecureZeroMemory(&local_cfg, sizeof(local_cfg));
            return false;
        }

        std::memcpy(g_snap_user, payload->username, sizeof(g_snap_user));
        g_snap_days = payload->days_remaining;
        std::memcpy(g_snap_token, payload->launch_token, sizeof(g_snap_token));
        std::memcpy(g_snap_host, payload->api_host, sizeof(g_snap_host));
        g_snap_port = payload->api_port;
        g_snap_https = payload->use_https;
        std::memcpy(g_snap_hwid, payload->hwid, sizeof(g_snap_hwid));
        std::memcpy(g_snap_avatar, payload->avatar_url, sizeof(g_snap_avatar));
        g_snap_start.store(GetTickCount64(), std::memory_order_release);
        g_snap_valid.store(true, std::memory_order_release);
        active_.store(true, std::memory_order_release);
        stop_requested_.store(false, std::memory_order_release);

        std::thread([this, local_cfg, on_revoked = std::move(on_revoked)]() mutable {
            int missed = 0;
            while (!stop_requested_.load(std::memory_order_acquire))
            {
                for (int i = 0; i < 60 && !stop_requested_.load(std::memory_order_acquire); ++i)
                    std::this_thread::sleep_for(std::chrono::seconds(1));

                if (stop_requested_.load(std::memory_order_acquire))
                    break;

                if (send_heartbeat(local_cfg))
                {
                    missed = 0;
                }
                else if (++missed >= 2)
                {
                    active_.store(false, std::memory_order_release);
                    if (on_revoked)
                        on_revoked();
                    break;
                }
            }
            SecureZeroMemory(&local_cfg, sizeof(local_cfg));
        }).detach();

        return true;
    }

    void session_guard::stop()
    {
        stop_requested_.store(true, std::memory_order_release);
        active_.store(false, std::memory_order_release);
    }
}
