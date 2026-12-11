#include "skeet/hud/composite_runtime.hpp"
#include "skeet/hud/esp_preview.hpp"
#include "skeet/hud/lua_editor.hpp"
#include "skeet/engine/interface_call.hpp"
#include "skeet/menu_window.hpp"
#include "skeet/render/backend_container.hpp"
#include "skeet/script/paint.hpp"
#include <immintrin.h>

namespace skeet::hud {
HudFrameCallback* register_hud_frame(engine::OwnerRegistryBinding registry,
                                     HudFrameCallback* callback) {
    registry.append(callback);
    return callback;
}
void dispatch_hud_frame(const engine::OwnerRegistry& callbacks, ui::RenderQueue& queue,
                        void* player, std::int32_t& cursor) {
    const auto entries = callbacks.entries();
    for (auto* object : entries) {
        auto* callback = static_cast<HudFrameCallback*>(object);
        callback->vtable[0](callback, &queue, player, &cursor);
    }
}
bool draw_composite_frame(const CompositeFrameContext& context) {
    if (context.blocked)
        return false;
    auto* renderer = context.renderer;
    if (!renderer)
        return false;
    auto* queue = renderer->begin();
    if (!queue)
        return false;
    for (auto* window = context.windows; window; window = window->next)
        window->refresh_viewport();
    //433CC0D6 is CVTSS2SI, including the caller's current MXCSR rounding mode.
    const auto scaled = _mm_mul_ss(_mm_set_ss(context.scale), _mm_set_ss(350.0f));
    auto cursor = _mm_cvtss_si32(scaled);
    queue->set_alpha(1.0f);
    const bool in_game = engine::invoke<bool>(context.engine, 26);
    if (in_game) {
        const auto index = engine::invoke<std::int32_t>(context.engine, 12);
        auto* player = engine::invoke<void*>(context.entity_list, 3, index);
        if (player)
            dispatch_hud_frame(context.callbacks, *queue, player, cursor);
    }
    queue->set_alpha(1.0f);
    script::dispatch_paint_ui(context.scripts, *queue, cursor);
    for (auto* window = context.windows; window; window = window->next)
        if (!window->startup_placement_pending &&
            ((window->input.mouse_flags & 1u) || window->transition_state))
            window->draw(*queue, context.accent);
    queue->set_alpha(1.0f);
    const float prev_depth = queue->get_depth();
    // Overlay widgets and ESP preview must sit in front of the menu and must
    // not inherit the menu's last scissor rect (reset_bounds(false) disables
    // D3D scissor clipping).
    const bool scissor_was_enabled = queue->is_bounds_reset();
    queue->reset_bounds(false);
    queue->set_depth(0.0f);
    draw_esp_preview(*queue, context.windows, context.descriptors, context.accent, context.scale);
    queue->set_depth(0.99f);
    draw_overlay_widgets(*queue, context.windows, context.input, context.engine,
                         context.overlays, context.accent, context.scale, in_game);
    // The Lua editor is an independent floating window. Draw it as the very
    // last layer (above the menu, ESP preview and overlay widgets). reset_bounds
    // takes the D3D scissor-enable value, so false means "no clipping here" —
    // otherwise the menu's last panel rect cuts the editor down to a strip.
    queue->reset_bounds(false);
    queue->set_depth(0.0f);
    draw_lua_editor(*queue, context.windows, context.accent, context.scale);
    queue->reset_bounds(scissor_was_enabled);
    queue->set_depth(prev_depth);
    renderer->publish();
    return true;
}
} // namespace skeet::hud
