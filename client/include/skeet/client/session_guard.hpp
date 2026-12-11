#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace skeet::client
{
    // Reserved watermark slot patched per-session by the SenseCore server.
    // Keep volatile/extern so the linker does not strip it.
    inline const volatile char g_watermark_slot[] = "__SC_WM_SLOT__";

    struct session_snapshot
    {
        bool valid = false;
        char username[64]{};
        int64_t days_remaining = 0;
        uint64_t started_ms = 0;
        char token[128]{};
        char host[128]{};
        uint16_t port = 0;
        bool https = false;
        char hwid[128]{};
        char avatar_url[256]{};
    };

    session_snapshot current_session();

    struct session_credentials
    {
        bool valid = false;
        char token[128]{};
        char host[128]{};
        uint16_t port = 0;
        bool https = false;
        char hwid[128]{};
    };
    session_credentials current_credentials();

    struct session_payload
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

    class session_guard
    {
    public:
        using revoke_callback = std::function<void()>;

        bool start(const session_payload* payload, revoke_callback on_revoked);
        void stop();

        bool is_active() const noexcept { return active_.load(std::memory_order_acquire); }

    private:
        std::atomic<bool> active_{ false };
        std::atomic<bool> stop_requested_{ false };
    };
}
