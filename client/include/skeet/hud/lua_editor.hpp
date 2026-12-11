#pragma once
#include "skeet/render_queue.hpp"
#include <cstdint>
#include <string_view>

namespace skeet::script {
class ScriptManager;
}
namespace skeet::ui {
struct InputMessage;
class MenuWindow;
}

namespace skeet::hud {

void open_lua_editor(std::u16string_view name, std::u16string_view file_path,
                     script::ScriptManager* manager, std::uint32_t script_index);
bool get_lua_editor_content(std::string& out_name, std::string& out_source);

void draw_lua_editor(ui::RenderQueue& queue, const ui::MenuWindow* windows,
                     std::uint32_t accent, float scale);

bool is_lua_editor_dragging() noexcept;
bool is_lua_editor_focused() noexcept;
bool handle_lua_editor_mouse(const ui::MenuWindow* windows, const ui::InputMessage& input);
bool handle_lua_editor_key(const ui::MenuWindow* windows, const ui::InputMessage& input);

} // namespace skeet::hud
