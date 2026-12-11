#pragma once
#include "skeet/render_queue.hpp"
#include <cstdint>
#include <string_view>

namespace skeet::input {
class Runtime;
}
namespace skeet::ui {
struct InputMessage;
class MenuWindow;
}

namespace skeet::hud {

struct OverlayWidgetSettings {
    bool watermark = false;
    std::int32_t watermark_elements = 15;
    bool keybind_list = false;
    bool spectator_list = false;
    bool keybinds_window = false;
};

void draw_overlay_widgets(ui::RenderQueue& queue, const ui::MenuWindow* windows,
                          const input::Runtime* input, void* engine,
                          const OverlayWidgetSettings& settings, std::uint32_t accent, float scale,
                          bool in_game);

void set_frame_time_source(float* value) noexcept;
void show_action_toast(std::string_view title, std::string_view detail,
                       std::string_view footer = "SenseCore cloud") noexcept;

bool is_overlay_dragging() noexcept;
bool handle_overlay_mouse(ui::MenuWindow* windows, const ui::InputMessage& input);

} // namespace skeet::hud
