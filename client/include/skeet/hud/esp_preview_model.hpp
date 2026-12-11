#pragma once
#include <cstdint>

struct IDirect3DDevice9;
struct IDirect3DTexture9;

namespace skeet::hud {

struct EspPreviewModelInterfaces {
    void* studio_renderer = nullptr; // VStudioRender026 (0x43468A4C)
    void* model_info = nullptr;      // VModelInfoClient004 (0x4346A614)
    void* material_system = nullptr; // VMaterialSystem080 (0x4346A4E0)
    void* model_cache = nullptr;     // MDLCache004 (0x43469330)
};

struct EspPreviewModelConfig {
    bool active = false;
    bool chams_active = false;
    std::int32_t chams_material = 0;
    std::uint32_t chams_primary = 0xff5a96ffu;
    std::uint32_t chams_secondary = 0xffffffffu;
    bool xqz_active = false;
    std::int32_t xqz_material = 0;
    std::uint32_t xqz_color = 0xff2c4060u;
    bool glow_active = false;
    std::uint32_t glow_color = 0xffb446ffu;
    float yaw_offset = 0.0f;
};

constexpr std::uint32_t kEspPreviewModelTextureKey = 0x45535033u; // "ESP3"
constexpr std::int32_t kEspPreviewModelTexWidth = 256;
constexpr std::int32_t kEspPreviewModelTexHeight = 384;

void bind_esp_preview_model_interfaces(const EspPreviewModelInterfaces& interfaces) noexcept;
void update_esp_preview_model_config(const EspPreviewModelConfig& cfg) noexcept;
std::int32_t esp_preview_texture_index() noexcept;
void set_esp_preview_texture_index(std::int32_t index) noexcept;
IDirect3DTexture9* render_esp_preview_model(IDirect3DDevice9* device) noexcept;
void release_esp_preview_model_resources() noexcept;

} // namespace skeet::hud
