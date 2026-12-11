#pragma once

#include <d3d11.h>
#include <cstdint>
#include <string>

namespace skeet::ui
{
    struct welcome_toast_config
    {
        std::string username;
        std::string avatar_url;
        int64_t days_remaining = 0;
        float duration_sec = 5.0f;
    };

    // Steam-achievement-style top-left notification banner in SenseCore style.
    // Displays user's forum avatar, username, "Hello, <user> — Successfully loaded",
    // and remaining subscription days for 5 seconds with an achievement chime.
    class welcome_toast
    {
    public:
        void trigger(ID3D11Device* device, const welcome_toast_config& cfg);
        void render(float delta_sec);
        bool is_active() const noexcept { return active_; }

    private:
        bool active_ = false;
        float elapsed_ = 0.0f;
        float duration_ = 5.0f;
        std::string line1_;
        std::string line2_;
        std::string line3_;
        ID3D11ShaderResourceView* avatar_srv_ = nullptr;
    };
}
