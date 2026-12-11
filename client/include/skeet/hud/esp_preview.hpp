#pragma once
#include "skeet/render_queue.hpp"
#include <cstdint>

namespace skeet {
struct ConfigLink;
}
namespace skeet::ui {
struct InputMessage;
class MenuWindow;
}

namespace skeet::hud {

void draw_esp_preview(ui::RenderQueue& queue, const ui::MenuWindow* windows,
                      ConfigLink* descriptors, std::uint32_t accent, float scale);

bool is_esp_preview_dragging() noexcept;
bool handle_esp_preview_mouse(const ui::MenuWindow* windows, const ui::InputMessage& input);

} // namespace skeet::hud
