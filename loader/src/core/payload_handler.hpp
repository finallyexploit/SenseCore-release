#pragma once

#include "config.hpp"
#include "core/injector.hpp"
#include "core/manual_map.hpp"
#include "security/anti_debug.hpp"
#include "security/crypto.hpp"
#include "security/vmp.hpp"
#include "security/xorstr.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace core
{
    struct launch_context
    {
        std::string launch_token;
        std::string watermark_id;
        std::string username;
        std::string avatar_url;
        std::string hwid;
        int64_t days_remaining = 0;
        crypto::secure_buffer verified_module;
    };

    struct handoff_result
    {
        bool ok = false;
        std::string status_message;
    };

    // Mirrors skeet::client::session_payload in the client DLL exactly.
    struct session_payload_wire
    {
        char launch_token[128]{};
        char hwid[128]{};
        char username[64]{};
        char avatar_url[256]{};
        int64_t days_remaining = 0;
        char api_host[128]{};
        uint16_t api_port = 443;
        bool use_https = true;
    };

    inline void copy_field(char* dst, size_t cap, const std::string& src)
    {
        const size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
        std::memcpy(dst, src.data(), n);
        dst[n] = '\0';
    }

    inline std::string narrow(const wchar_t* s)
    {
        const int len = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
        if (len <= 1)
            return {};
        std::string out(len - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), len, nullptr, nullptr);
        return out;
    }

    // A payload file that never survives the load: created with
    // FILE_FLAG_DELETE_ON_CLOSE, overwritten with zeros and closed as soon as
    // the target has mapped it. After that the path no longer exists.
    class staged_module
    {
    public:
        ~staged_module() { close(); }

        bool create(const std::string& bytes, std::string& err)
        {
            wchar_t exe[MAX_PATH]{};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            std::filesystem::path exe_dir = std::filesystem::path(exe).parent_path();

            std::vector<std::filesystem::path> dirs;
            dirs.push_back(exe_dir);
            wchar_t base[MAX_PATH]{};
            if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH))
                dirs.push_back(std::filesystem::path(base) / L"SenseCore");

            const std::wstring leaf = L"sc_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                                      std::to_wstring(GetTickCount64() & 0xFFFF) + L".dll";

            DWORD last = 0;
            for (const auto& dir : dirs)
            {
                std::error_code ec;
                std::filesystem::create_directories(dir, ec);

                const auto candidate = dir / leaf;
                HANDLE h = CreateFileW(candidate.c_str(), GENERIC_WRITE | GENERIC_READ | DELETE,
                                       FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                       CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_TEMPORARY,
                                       nullptr);
                if (h == INVALID_HANDLE_VALUE)
                {
                    last = GetLastError();
                    continue;
                }

                DWORD written = 0;
                if (!WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ||
                    written == 0)
                {
                    last = GetLastError();
                    CloseHandle(h);
                    std::filesystem::remove(candidate, ec);
                    continue;
                }
                FlushFileBuffers(h);
                CloseHandle(h);
                path_ = candidate;
                return true;
            }

            err = "create failed (" + std::to_string(last) + ")";
            return false;
        }

        std::wstring path() const { return path_.wstring(); }

        // Zero the on-disk bytes, then drop the handle (the file disappears).
        // The image section keeps the file object alive while the game runs, so
        // a plain delete is not enough: ask for POSIX semantics, which unlinks
        // the name immediately even while the image is mapped.
        void close()
        {
            if (handle_ == INVALID_HANDLE_VALUE && !path_.empty())
            {
                handle_ = CreateFileW(path_.c_str(), GENERIC_WRITE | DELETE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, 0, nullptr);
                if (handle_ == INVALID_HANDLE_VALUE)
                {
                    // The mapped image may hold the file without write sharing.
                    // At minimum mark it delete-pending so the name disappears
                    // as soon as the game releases the section.
                    handle_ = CreateFileW(path_.c_str(), DELETE,
                                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, 0, nullptr);
                }
            }
            if (handle_ != INVALID_HANDLE_VALUE)
            {
                LARGE_INTEGER zero{};
                SetFilePointerEx(handle_, zero, nullptr, FILE_BEGIN);
                std::vector<char> zeros(64 * 1024, 0);
                DWORD total = GetFileSize(handle_, nullptr);
                while (total > 0)
                {
                    DWORD chunk = total > zeros.size() ? static_cast<DWORD>(zeros.size()) : total;
                    DWORD wrote = 0;
                    if (!WriteFile(handle_, zeros.data(), chunk, &wrote, nullptr) || wrote == 0)
                        break;
                    total -= wrote;
                }
                FlushFileBuffers(handle_);
                // FILE_DISPOSITION_INFORMATION_EX (POSIX semantics, Win10 1709+)
                // removes the name even though the mapping still references it.
                // MinGW's headers stop at FileDispositionInfo, so the class and
                // structure are declared locally.
                struct disposition_ex
                {
                    ULONG Flags;
                };
                constexpr auto file_disposition_info_ex =
                    static_cast<FILE_INFO_BY_HANDLE_CLASS>(21);
                constexpr ULONG disposition_delete = 0x00000001;
                constexpr ULONG disposition_posix = 0x00000002;
                disposition_ex disposition{ disposition_delete | disposition_posix };
                if (!SetFileInformationByHandle(handle_, file_disposition_info_ex, &disposition,
                                                sizeof(disposition)))
                {
                    FILE_DISPOSITION_INFO legacy{};
                    legacy.DeleteFile = TRUE;
                    SetFileInformationByHandle(handle_, FileDispositionInfo, &legacy,
                                               sizeof(legacy));
                }
                CloseHandle(handle_);
                handle_ = INVALID_HANDLE_VALUE;
            }
            std::error_code ec;
            std::filesystem::remove(path_, ec);
            if (!path_.empty() && std::filesystem::exists(path_, ec))
                MoveFileExW(path_.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        }

    private:
        HANDLE handle_ = INVALID_HANDLE_VALUE;
        std::filesystem::path path_;
    };

    inline handoff_result handle_verified_payload(launch_context& ctx,
                                                   const std::function<void(const std::string&)>& progress = {})
    {
        VMP_ULTRA("core::handle_verified_payload");
        handoff_result res;

        if (security::check_environment() != security::integrity_status::ok)
        {
            ctx.verified_module.clear();
            res.status_message = XORSTR("Security integrity check failed").str();
            VMP_END();
            return res;
        }

        if (ctx.verified_module.empty() || ctx.launch_token.empty())
        {
            res.status_message = XORSTR("Empty verified payload").str();
            VMP_END();
            return res;
        }

        // Wait for CS:GO and its modules BEFORE writing the staging file to disk,
        // so the decrypted DLL only exists on disk for the brief LoadLibraryW call.
        DWORD pid = inject::find_game_pid();
        const bool cold_launch = (pid == 0);
        if (!pid)
        {
            if (progress)
                progress(XORSTR("Starting CS:GO...").str());
            std::string launch_err;
            if (!inject::launch_game(launch_err))
            {
                ctx.verified_module.clear();
                res.status_message = XORSTR("Launch failed: ").str() + launch_err;
                VMP_END();
                return res;
            }
            if (progress)
                progress(XORSTR("Waiting for the game to load...").str());
            if (!inject::wait_for_game(pid, 240000))
            {
                ctx.verified_module.clear();
                res.status_message = XORSTR("CS:GO did not start").str();
                VMP_END();
                return res;
            }
        }

        if (!inject::modules_ready(pid))
        {
            if (progress)
                progress(XORSTR("Waiting for game modules...").str());
            if (!inject::wait_for_modules(pid, 900000, progress))
            {
                ctx.verified_module.clear();
                res.status_message = XORSTR("Match modules never loaded").str();
                VMP_END();
                return res;
            }
        }
        if (cold_launch)
            Sleep(3000);
        if (inject::module_base(pid, L"client_sc.dll") != 0)
        {
            ctx.verified_module.clear();
            res.status_message = XORSTR("SenseCore is already injected in CS:GO").str();
            VMP_END();
            return res;
        }
        if (progress)
            progress(XORSTR("Game ready, injecting...").str());

        if (security::check_environment() != security::integrity_status::ok)
        {
            ctx.verified_module.clear();
            res.status_message = XORSTR("Security integrity check failed").str();
            VMP_END();
            return res;
        }

        std::string image_bytes(reinterpret_cast<const char*>(ctx.verified_module.data()),
                                ctx.verified_module.size());
        ctx.verified_module.clear();

        const auto exp_attach = XORSTR("SkeetLoaderAttach").str();
        const auto exp_set = XORSTR("SkeetSetSessionPayload").str();
        uintptr_t rva = mm::export_rva_from_memory(image_bytes, exp_attach.c_str());
        if (!rva)
            rva = mm::export_rva_from_memory(image_bytes, exp_set.c_str());
        if (!rva)
        {
            SecureZeroMemory(image_bytes.data(), image_bytes.size());
            res.status_message = XORSTR("Entry export missing").str();
            VMP_END();
            return res;
        }

        HANDLE process = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
        if (!process)
        {
            SecureZeroMemory(image_bytes.data(), image_bytes.size());
            res.status_message = XORSTR("Cannot open target process").str();
            VMP_END();
            return res;
        }

        const auto mod_name = XORWSTR(L"client_sc.dll").str();
        mm::mapped mapped = mm::map_module(process, pid, image_bytes, mod_name,
                                           0, true, false, false, true);
        SecureZeroMemory(image_bytes.data(), image_bytes.size());
        image_bytes.clear();

        if (!mapped.ok || !mapped.base)
        {
            CloseHandle(process);
            res.status_message = XORSTR("Manual map failed: ").str() + mapped.error;
            VMP_END();
            return res;
        }

        DWORD proc_exit = 0;
        if (GetExitCodeProcess(process, &proc_exit) && proc_exit != STILL_ACTIVE)
        {
            CloseHandle(process);
            res.status_message = XORSTR("Target crashed during DllMain (exit ").str() +
                                 std::to_string(proc_exit) + ")";
            VMP_END();
            return res;
        }
        CloseHandle(process);

        uintptr_t base = mapped.base;
        std::string err;

        session_payload_wire payload{};
        copy_field(payload.launch_token, sizeof(payload.launch_token), ctx.launch_token);
        copy_field(payload.hwid, sizeof(payload.hwid), ctx.hwid);
        copy_field(payload.username, sizeof(payload.username), ctx.username);
        copy_field(payload.avatar_url, sizeof(payload.avatar_url), ctx.avatar_url);
        copy_field(payload.api_host, sizeof(payload.api_host), narrow(config::api_host));
        payload.days_remaining = ctx.days_remaining;
        payload.api_port = config::api_port;
        payload.use_https = config::use_https;

        if (!inject::call_one_arg_export(pid, base + rva, &payload, sizeof(payload), err))
        {
            SecureZeroMemory(&payload, sizeof(payload));
            res.status_message = XORSTR("Session handoff failed: ").str() + err;
            VMP_END();
            return res;
        }

        SecureZeroMemory(&payload, sizeof(payload));
        if (!ctx.launch_token.empty())
            SecureZeroMemory(ctx.launch_token.data(), ctx.launch_token.size());
        res.ok = true;
        res.status_message = XORSTR("Injected and authorized (watermark ").str() + ctx.watermark_id + ")";
        VMP_END();
        return res;
    }
}
