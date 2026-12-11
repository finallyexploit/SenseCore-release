#include "skeet/hud/esp_preview.hpp"
#include "skeet/config.hpp"
#include "skeet/esp/esp_layout.hpp"
#include "skeet/hud/esp_preview_model.hpp"
#include "skeet/menu_tree.hpp"
#include "skeet/menu_window.hpp"
#include "skeet/text_metrics.hpp"
#include "skeet/widgets.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace skeet::hud {
namespace {

std::int32_t add_i32(std::int32_t a, std::int32_t b) noexcept {
    return std::bit_cast<std::int32_t>(std::uint32_t(a) + std::uint32_t(b));
}

std::int32_t sub_i32(std::int32_t a, std::int32_t b) noexcept {
    return std::bit_cast<std::int32_t>(std::uint32_t(a) - std::uint32_t(b));
}

Point packed_cursor(std::uint32_t value) noexcept {
    return {std::bit_cast<std::int16_t>(std::uint16_t(value)),
            std::bit_cast<std::int16_t>(std::uint16_t(value >> 16))};
}

enum class EspItemKind : std::uint8_t {
    none = 0,
    health,
    name,
    ammo,
    flags,
    weapon,
    distance,
};

struct EspItemHitbox {
    EspItemKind kind = EspItemKind::none;
    Rectangle rect{};
};

struct EspPreviewState {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 236;
    std::int32_t height = 350;
    bool positioned = false;
    bool visible = false;
    bool dragging_window = false;
    bool rotating_model = false;
    EspItemKind dragging_item = EspItemKind::none;
    Point drag_offset{};
    Point current_cursor{};
    std::int32_t rotate_start_x = 0;
    float rotate_start_yaw = 0.0f;
    float yaw_offset = 0.0f;
    Point screen{1920, 1080};
    Rectangle box_rect{};
    std::vector<EspItemHitbox> item_hitboxes;
};

EspPreviewState& preview_state() noexcept {
    static EspPreviewState state;
    return state;
}

void clamp_preview(EspPreviewState& state) noexcept {
    if (state.screen.x <= 0 || state.screen.y <= 0)
        return;
    const std::int32_t max_x = std::max<std::int32_t>(0, sub_i32(state.screen.x, state.width));
    const std::int32_t max_y = std::max<std::int32_t>(0, sub_i32(state.screen.y, state.height));
    state.x = std::clamp(state.x, 0, max_x);
    state.y = std::clamp(state.y, 0, max_y);
}

void draw_skeet_frame(ui::RenderQueue& queue, std::int32_t x, std::int32_t y, std::int32_t width,
                      std::int32_t height, std::uint32_t accent) {
    queue.rectangle_outline({x, y, width, height, 0xff0c0c0cu}, 1);
    queue.rectangle_outline(
        {add_i32(x, 1), add_i32(y, 1), sub_i32(width, 2), sub_i32(height, 2), 0xff3c3c3cu}, 1);
    queue.rectangle(
        {add_i32(x, 2), add_i32(y, 2), sub_i32(width, 4), sub_i32(height, 4), 0xff171717u});
    const auto bar_x = add_i32(x, 2);
    const auto bar_y = add_i32(y, 2);
    const auto bar_w = sub_i32(width, 4);
    const auto half_w = bar_w / 2;
    if (bar_w > 0) {
        queue.horizontal_gradient({bar_x, bar_y, half_w, 2, 0xffdab137u, 0xffcd46ccu});
        queue.horizontal_gradient(
            {add_i32(bar_x, half_w), bar_y, sub_i32(bar_w, half_w), 2, 0xffcd46ccu, 0xff35e3ccu});
        queue.rectangle({bar_x, add_i32(bar_y, 2), bar_w, 1, accent & 0x55ffffffu});
    }
}

bool read_bool(ConfigLink* descriptors, std::uint32_t hash) noexcept {
    if (!descriptors || !descriptors->next)
        return false;
    auto* link = find_config(*descriptors, hash);
    if (!link)
        return false;
    const auto* cfg = static_cast<const BooleanConfig*>(link);
    return cfg->type == ConfigType::boolean && cfg->value != 0;
}

std::int32_t read_int(ConfigLink* descriptors, std::uint32_t hash,
                      std::int32_t fallback) noexcept {
    if (!descriptors || !descriptors->next)
        return fallback;
    auto* link = find_config(*descriptors, hash);
    if (!link)
        return fallback;
    const auto* cfg = static_cast<const IntegerConfig*>(link);
    return cfg->type == ConfigType::integer ? cfg->value : fallback;
}

std::uint32_t read_color(ConfigLink* descriptors, std::uint32_t hash,
                         std::uint32_t fallback) noexcept {
    if (!descriptors || !descriptors->next)
        return fallback;
    auto* link = find_config(*descriptors, hash);
    if (!link)
        return fallback;
    const auto* cfg = static_cast<const ColorConfig*>(link);
    return cfg->type == ConfigType::color ? cfg->value : fallback;
}

std::uint32_t scale_color(std::uint32_t color, float factor) noexcept {
    const auto a = (color >> 24) & 0xffu;
    const auto r = static_cast<std::uint32_t>(
        std::clamp(static_cast<float>((color >> 16) & 0xffu) * factor, 0.0f, 255.0f));
    const auto g = static_cast<std::uint32_t>(
        std::clamp(static_cast<float>((color >> 8) & 0xffu) * factor, 0.0f, 255.0f));
    const auto b = static_cast<std::uint32_t>(
        std::clamp(static_cast<float>(color & 0xffu) * factor, 0.0f, 255.0f));
    return (a << 24) | (r << 16) | (g << 8) | b;
}

bool is_visuals_tab_active(const ui::MenuWindow* windows) noexcept {
    if (!windows || !(windows->input.mouse_flags & 1u))
        return false;
    const auto tab_idx = windows->navigation.active_tab;
    if (tab_idx >= windows->tabs.size())
        return false;
    const auto* tab = windows->tabs[tab_idx];
    return tab && tab->name == u"VISUALS";
}

struct ChamsVisual {
    bool active = false;
    bool player_on = false;
    bool xqz_on = false;
    std::int32_t material = 0;
    std::uint32_t primary = 0xff2b3848u;
    std::uint32_t secondary = 0xff6da8ffu;
    std::uint32_t xqz_color = 0xff2c4060u;
};

ChamsVisual resolve_player_chams(ConfigLink* descriptors) noexcept {
    ChamsVisual vis;
    vis.player_on = read_bool(descriptors, 0xC51E0D3Du);
    vis.xqz_on = read_bool(descriptors, 0xF6B67DE5u);
    vis.material = read_int(descriptors, 0x044F7095u, 0);
    vis.primary = read_color(descriptors, 0xFE06341Du, 0xff5a96ffu);
    vis.secondary = read_color(descriptors, 0x9FF240E4u, 0xffffffffu);
    vis.xqz_color = read_color(descriptors, 0xD4699245u, 0xff4070d8u);
    vis.active = vis.player_on || vis.xqz_on;
    return vis;
}

void draw_ct_operator_model(ui::RenderQueue& queue, std::int32_t cx, std::int32_t top_y,
                            std::int32_t box_h, const ChamsVisual& chams, bool glow,
                            std::uint32_t glow_color) {
    const float s = static_cast<float>(box_h) / 176.0f;
    auto sc = [&](std::int32_t v) noexcept -> std::int32_t {
        return static_cast<std::int32_t>(static_cast<float>(v) * s);
    };

    const std::uint32_t body_top =
        chams.active ? (chams.primary | 0xe8000000u) : 0xff36465au;
    const std::uint32_t body_bot =
        chams.active ? scale_color(chams.primary | 0xe8000000u,
                                   chams.material == 1 ? 1.0f : 0.62f)
                     : 0xff1e2733u;
    const std::uint32_t vest_col =
        chams.active ? scale_color(body_top, 0.82f) : 0xff26313fu;
    const std::uint32_t gear_col =
        chams.active ? scale_color(chams.secondary | 0xd0000000u, 0.85f) : 0xff161b22u;
    const std::uint32_t rim_col =
        glow ? (glow_color | 0xd0000000u)
             : (chams.active && chams.material >= 3 ? (chams.secondary | 0xc8000000u) : 0xff567294u);

    auto draw_shaded = [&](std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h,
                           std::uint32_t c1, std::uint32_t c2) {
        if (glow) {
            queue.rectangle({sub_i32(x, 1), sub_i32(y, 1), add_i32(w, 2), add_i32(h, 2),
                             (glow_color & 0x00ffffffu) | 0x38000000u});
        }
        queue.vertical_gradient({x, y, w, h, c1, c2});
        queue.rectangle_outline({x, y, w, h, rim_col}, 1);
    };

    // Tactical Helmet + Visor
    const std::int32_t helm_w = std::max<std::int32_t>(16, sc(24));
    const std::int32_t helm_h = std::max<std::int32_t>(16, sc(23));
    const std::int32_t helm_x = sub_i32(cx, helm_w / 2);
    const std::int32_t helm_y = add_i32(top_y, 2);
    draw_shaded(helm_x, helm_y, helm_w, helm_h, body_top, vest_col);
    // Goggles / Visor strip
    queue.rectangle({add_i32(helm_x, 3), add_i32(helm_y, sc(7)), sub_i32(helm_w, 6),
                     std::max<std::int32_t>(3, sc(5)), 0xff0d1218u});
    // NVG mount
    queue.rectangle({sub_i32(cx, 3), add_i32(helm_y, 2), 6, std::max<std::int32_t>(3, sc(4)),
                     gear_col});

    // Neck + Shoulders + Plate Carrier Vest
    const std::int32_t torso_w = std::max<std::int32_t>(26, sc(44));
    const std::int32_t torso_h = std::max<std::int32_t>(36, sc(58));
    const std::int32_t torso_x = sub_i32(cx, torso_w / 2);
    const std::int32_t torso_y = add_i32(helm_y, helm_h + 1);
    draw_shaded(torso_x, torso_y, torso_w, torso_h, body_top, body_bot);

    // Tactical chest rig + pouches
    const std::int32_t rig_w = sub_i32(torso_w, 8);
    const std::int32_t rig_h = std::max<std::int32_t>(18, sc(32));
    queue.outlined_rectangle(
        {add_i32(torso_x, 4), add_i32(torso_y, sc(8)), rig_w, rig_h, vest_col}, gear_col, 1);

    // Arms (angled tactical stance)
    const std::int32_t arm_w = std::max<std::int32_t>(7, sc(12));
    const std::int32_t arm_h = std::max<std::int32_t>(30, sc(52));
    draw_shaded(sub_i32(torso_x, arm_w), add_i32(torso_y, 2), arm_w, arm_h, body_top, body_bot);
    draw_shaded(add_i32(torso_x, torso_w), add_i32(torso_y, 2), arm_w, arm_h, body_top, body_bot);

    // Rifle held across torso (M4A4 silhouette)
    const std::int32_t gun_y = add_i32(torso_y, sc(26));
    queue.rectangle({sub_i32(torso_x, sc(10)), gun_y, add_i32(torso_w, sc(22)),
                     std::max<std::int32_t>(4, sc(6)), 0xff12151au});
    queue.rectangle({add_i32(cx, sc(4)), add_i32(gun_y, sc(5)), std::max<std::int32_t>(3, sc(5)),
                     std::max<std::int32_t>(6, sc(9)), 0xff181c22u});

    // Belt + Holster + Thighs + Kneepads + Boots
    const std::int32_t leg_w = std::max<std::int32_t>(10, sc(17));
    const std::int32_t leg_y = add_i32(torso_y, torso_h + 1);
    const std::int32_t total_leg_h =
        std::max<std::int32_t>(30, sub_i32(add_i32(top_y, box_h), leg_y));
    const std::int32_t left_lx = sub_i32(cx, leg_w + 2);
    const std::int32_t right_lx = add_i32(cx, 2);
    draw_shaded(left_lx, leg_y, leg_w, total_leg_h, body_top, body_bot);
    draw_shaded(right_lx, leg_y, leg_w, total_leg_h, body_top, body_bot);

    // Kneepads & tactical boots
    const std::int32_t knee_y = add_i32(leg_y, total_leg_h / 2 - sc(4));
    queue.rectangle({add_i32(left_lx, 2), knee_y, sub_i32(leg_w, 4), sc(9), gear_col});
    queue.rectangle({add_i32(right_lx, 2), knee_y, sub_i32(leg_w, 4), sc(9), gear_col});
    const std::int32_t boot_h = std::max<std::int32_t>(6, sc(12));
    queue.rectangle({left_lx, sub_i32(add_i32(leg_y, total_leg_h), boot_h), leg_w, boot_h,
                     0xff12151au});
    queue.rectangle({right_lx, sub_i32(add_i32(leg_y, total_leg_h), boot_h), leg_w, boot_h,
                     0xff12151au});
}

void draw_skeleton_overlay(ui::RenderQueue& queue, std::int32_t cx, std::int32_t top_y,
                           std::int32_t box_h, std::uint32_t color) {
    const float s = static_cast<float>(box_h) / 176.0f;
    auto sc = [&](std::int32_t v) noexcept -> std::int32_t {
        return static_cast<std::int32_t>(static_cast<float>(v) * s);
    };
    const std::int32_t head_y = add_i32(top_y, sc(14));
    const std::int32_t neck_y = add_i32(top_y, sc(28));
    const std::int32_t pelvis_y = add_i32(top_y, sc(84));
    const std::int32_t shoulder_x = sc(24);
    const std::int32_t hand_x = sc(28);
    const std::int32_t hand_y = add_i32(top_y, sc(76));
    const std::int32_t knee_x = sc(11);
    const std::int32_t knee_y = add_i32(top_y, sc(128));
    const std::int32_t foot_x = sc(12);
    const std::int32_t foot_y = add_i32(top_y, box_h - 4);

    queue.line({cx, head_y, cx, pelvis_y, color});
    queue.line({sub_i32(cx, shoulder_x), neck_y, add_i32(cx, shoulder_x), neck_y, color});
    queue.line({sub_i32(cx, shoulder_x), neck_y, sub_i32(cx, hand_x), hand_y, color});
    queue.line({add_i32(cx, shoulder_x), neck_y, add_i32(cx, hand_x), hand_y, color});
    queue.line({cx, pelvis_y, sub_i32(cx, knee_x), knee_y, color});
    queue.line({sub_i32(cx, knee_x), knee_y, sub_i32(cx, foot_x), foot_y, color});
    queue.line({cx, pelvis_y, add_i32(cx, knee_x), knee_y, color});
    queue.line({add_i32(cx, knee_x), knee_y, add_i32(cx, foot_x), foot_y, color});
}

esp::EspSide side_from_cursor(const Rectangle& box, Point cursor) noexcept {
    const std::int32_t cx = add_i32(box.x, box.width / 2);
    const std::int32_t cy = add_i32(box.y, box.height / 2);
    const std::int32_t dx = cursor.x - cx;
    const std::int32_t dy = cursor.y - cy;
    const float nx = static_cast<float>(dx) / std::max(1.0f, static_cast<float>(box.width));
    const float ny = static_cast<float>(dy) / std::max(1.0f, static_cast<float>(box.height));
    if (std::abs(nx) > std::abs(ny))
        return dx < 0 ? esp::EspSide::left : esp::EspSide::right;
    return dy < 0 ? esp::EspSide::top : esp::EspSide::bottom;
}

} // namespace

void draw_esp_preview(ui::RenderQueue& queue, const ui::MenuWindow* windows,
                      ConfigLink* descriptors, std::uint32_t accent, float scale) {
    auto& state = preview_state();
    state.item_hitboxes.clear();
    if (!is_visuals_tab_active(windows)) {
        state.visible = false;
        EspPreviewModelConfig inactive_cfg{};
        inactive_cfg.active = false;
        update_esp_preview_model_config(inactive_cfg);
        return;
    }

    state.screen = queue.screen();
    state.width = static_cast<std::int32_t>(254.0f * scale);
    state.height = static_cast<std::int32_t>(372.0f * scale);
    if (!state.positioned) {
        state.x = std::min<std::int32_t>(
            add_i32(windows->position.x, add_i32(windows->geometry.size.x, 12)),
            sub_i32(state.screen.x, add_i32(state.width, 10)));
        state.y = windows->position.y;
        state.positioned = true;
    }
    clamp_preview(state);
    state.visible = true;

    draw_skeet_frame(queue, state.x, state.y, state.width, state.height, accent);
    queue.text(add_i32(state.x, 12), add_i32(state.y, 10), 0xc8ffffffu, 0, 0, u"ESP Preview");

    const std::int32_t inner_x = add_i32(state.x, 12);
    const std::int32_t inner_y = add_i32(state.y, 32);
    const std::int32_t inner_w = sub_i32(state.width, 24);
    const std::int32_t inner_h = sub_i32(state.height, 44);
    queue.outlined_rectangle({inner_x, inner_y, inner_w, inner_h, 0xff101010u}, 0xff282828u, 1);

    const std::int32_t box_w = static_cast<std::int32_t>(128.0f * scale);
    const std::int32_t box_h = static_cast<std::int32_t>(236.0f * scale);
    const std::int32_t box_x = add_i32(inner_x, (inner_w - box_w) / 2);
    const std::int32_t box_y = add_i32(inner_y, (inner_h - box_h) / 2);
    const std::int32_t cx = add_i32(box_x, box_w / 2);
    state.box_rect = {box_x, box_y, box_w, box_h};

    const bool glow = read_bool(descriptors, 0xB1D008B7u);
    const std::uint32_t glow_color = read_color(descriptors, 0xECE872CBu, 0xff5a96ffu);
    const auto chams = resolve_player_chams(descriptors);

    EspPreviewModelConfig model_cfg{};
    model_cfg.active = true;
    model_cfg.chams_active = chams.player_on;
    model_cfg.chams_material = chams.material;
    model_cfg.chams_primary = chams.primary;
    model_cfg.chams_secondary = chams.secondary;
    model_cfg.xqz_active = chams.xqz_on;
    model_cfg.xqz_material = chams.material;
    model_cfg.xqz_color = chams.xqz_color;
    model_cfg.glow_active = glow;
    model_cfg.glow_color = glow_color;
    model_cfg.yaw_offset = state.yaw_offset;
    update_esp_preview_model_config(model_cfg);

    const std::int32_t wall_y = add_i32(box_y, box_h / 2);
    const auto tex_idx = esp_preview_texture_index();
    if (tex_idx >= 0) {
        const float tex_scale =
            static_cast<float>(box_h) / static_cast<float>(kEspPreviewModelTexHeight);
        const std::int32_t model_w =
            static_cast<std::int32_t>(static_cast<float>(kEspPreviewModelTexWidth) * tex_scale);
        const std::int32_t model_x = sub_i32(cx, model_w / 2);
        queue.texture({model_x, box_y, static_cast<std::uint32_t>(tex_idx), 0xffffffffu, 0, 0,
                       kEspPreviewModelTexWidth, kEspPreviewModelTexHeight, 0, tex_scale});
    } else {
        draw_ct_operator_model(queue, cx, box_y, box_h, chams, glow, glow_color);
    }
    queue.rectangle({add_i32(inner_x, 1), wall_y, sub_i32(inner_w, 2),
                     sub_i32(add_i32(inner_y, inner_h), add_i32(wall_y, 1)), 0x20000000u});
    queue.line({add_i32(inner_x, 1), wall_y, sub_i32(add_i32(inner_x, inner_w), 1), wall_y,
                0x50ffffffu});

    if (read_bool(descriptors, 0x523E4B35u)) {
        draw_skeleton_overlay(queue, cx, box_y, box_h,
                              read_color(descriptors, 0x0E995F95u, 0xc8ffffffu));
    }

    if (read_bool(descriptors, 0x1DE914E6u)) {
        const auto los_col = read_color(descriptors, 0x745EFA1Eu, 0xffff3030u);
        const std::int32_t head_y = add_i32(box_y, static_cast<std::int32_t>(14.0f * scale));
        queue.line({cx, head_y, add_i32(cx, 38), add_i32(head_y, 6), los_col});
    }

    if (read_bool(descriptors, 0xCFF9EBADu)) {
        const auto box_col = read_color(descriptors, 0x4D243E0Du, 0xffffffffu);
        queue.rectangle_outline({sub_i32(box_x, 1), sub_i32(box_y, 1), add_i32(box_w, 2),
                                 add_i32(box_h, 2), 0xff000000u},
                                1);
        queue.rectangle_outline({box_x, box_y, box_w, box_h, box_col}, 1);
        queue.rectangle_outline({add_i32(box_x, 1), add_i32(box_y, 1), sub_i32(box_w, 2),
                                 sub_i32(box_h, 2), 0xff000000u},
                                1);
    }

    const auto& layout = esp::esp_preview_layout();
    std::int32_t left_offset = 6;
    std::int32_t right_offset = 6;
    std::int32_t top_offset = 4;
    std::int32_t bottom_offset = 4;
    std::int32_t left_label_y = box_y;
    std::int32_t right_label_y = box_y;

    auto place_bar = [&](EspItemKind kind, esp::EspSide side, std::int32_t pct,
                         std::uint32_t color, std::u16string_view text_overlay) {
        if (side == esp::EspSide::left || side == esp::EspSide::right) {
            const std::int32_t bx = side == esp::EspSide::left
                                        ? sub_i32(box_x, left_offset)
                                        : add_i32(box_x, add_i32(box_w, right_offset - 4));
            if (side == esp::EspSide::left)
                left_offset += 7;
            else
                right_offset += 7;
            const std::int32_t fill_h = (box_h * pct) / 100;
            const std::int32_t fill_y = add_i32(box_y, sub_i32(box_h, fill_h));
            queue.outlined_rectangle({bx, box_y, 4, box_h, 0xc8000000u}, 0xff000000u, 1);
            queue.rectangle({add_i32(bx, 1), fill_y, 2, fill_h, color});
            if (!text_overlay.empty()) {
                const auto tsz = ui::measure_text(queue, text_overlay, 0);
                const std::int32_t tx = side == esp::EspSide::left
                                            ? sub_i32(bx, tsz.x + 2)
                                            : add_i32(bx, 6);
                queue.text(tx, sub_i32(fill_y, tsz.y / 2), 0xc8ffffffu, 0, 0, text_overlay);
            }
            state.item_hitboxes.push_back({kind, {sub_i32(bx, 4), box_y, 12, box_h}});
        } else {
            const std::int32_t by = side == esp::EspSide::top
                                        ? sub_i32(box_y, top_offset + 4)
                                        : add_i32(box_y, add_i32(box_h, bottom_offset));
            if (side == esp::EspSide::top)
                top_offset += 7;
            else
                bottom_offset += 7;
            const std::int32_t fill_w = (box_w * pct) / 100;
            queue.outlined_rectangle({box_x, by, box_w, 4, 0xc8000000u}, 0xff000000u, 1);
            queue.rectangle({add_i32(box_x, 1), add_i32(by, 1), fill_w, 2, color});
            if (!text_overlay.empty()) {
                const auto tsz = ui::measure_text(queue, text_overlay, 0);
                queue.text(add_i32(box_x, fill_w) - tsz.x / 2, sub_i32(by, 3), 0xc8ffffffu, 0, 0,
                           text_overlay);
            }
            state.item_hitboxes.push_back({kind, {box_x, sub_i32(by, 3), box_w, 10}});
        }
    };

    auto place_label = [&](EspItemKind kind, esp::EspSide side, std::u16string_view label,
                           std::uint32_t color) {
        const auto sz = ui::measure_text(queue, label, 0);
        std::int32_t tx = 0;
        std::int32_t ty = 0;
        if (side == esp::EspSide::top) {
            tx = sub_i32(cx, sz.x / 2);
            ty = sub_i32(box_y, add_i32(top_offset, sz.y));
            top_offset += sz.y + 2;
        } else if (side == esp::EspSide::bottom) {
            tx = sub_i32(cx, sz.x / 2);
            ty = add_i32(box_y, add_i32(box_h, bottom_offset));
            bottom_offset += sz.y + 2;
        } else if (side == esp::EspSide::left) {
            tx = sub_i32(box_x, add_i32(left_offset, sz.x));
            ty = left_label_y;
            left_label_y += sz.y + 2;
        } else {
            tx = add_i32(box_x, add_i32(box_w, right_offset));
            ty = right_label_y;
            right_label_y += sz.y + 2;
        }
        queue.text(tx, ty, color, 0, 0, label);
        state.item_hitboxes.push_back({kind, {sub_i32(tx, 2), sub_i32(ty, 2), sz.x + 4, sz.y + 4}});
    };

    if (read_bool(descriptors, 0x49733D3Cu)) {
        place_bar(EspItemKind::health, layout.health, 78,
                  read_color(descriptors, 0xD2E84B64u, 0xff50e650u), u"78");
    }
    if (read_bool(descriptors, 0xA1C152A1u)) {
        place_label(EspItemKind::name, layout.name, u"Player",
                    read_color(descriptors, 0x25FEB6C1u, 0xffffffffu));
    }
    if (read_bool(descriptors, 0x43F02F68u)) {
        place_bar(EspItemKind::ammo, layout.ammo, 75,
                  read_color(descriptors, 0x8BEC37F4u, 0xff50a0ffu), u"");
    }
    if (read_bool(descriptors, 0xBB3FDF6Au) || read_bool(descriptors, 0x6A874B2Cu)) {
        const auto wep_col = read_color(descriptors, 0x00F64778u, 0xffffffffu);
        const std::u16string_view wep =
            read_bool(descriptors, 0xBB3FDF6Au) ? u"AK-47" : u"[RIFLE]";
        place_label(EspItemKind::weapon, layout.weapon, wep, wep_col);
    }
    if (read_bool(descriptors, 0x0F6D81D5u)) {
        place_label(EspItemKind::distance, layout.distance, u"45FT", 0xc8ffffffu);
    }

    // Flags & Money block (adapts vertically on left/right, horizontally on top/bottom)
    if (read_bool(descriptors, 0x084A8B33u) || read_bool(descriptors, 0x53970838u)) {
        const bool money = read_bool(descriptors, 0x53970838u);
        const bool flags = read_bool(descriptors, 0x084A8B33u);
        struct FlagEntry {
            std::u16string_view text;
            std::uint32_t color;
        };
        std::array<FlagEntry, 3> entries{};
        std::size_t count = 0;
        if (money)
            entries[count++] = {u"$16000", 0xff70d840u};
        if (flags) {
            entries[count++] = {u"HK", 0xffffffffu};
            entries[count++] = {u"ZOOM", 0xffffffffu};
        }

        if (layout.flags == esp::EspSide::left || layout.flags == esp::EspSide::right) {
            const std::int32_t start_y =
                layout.flags == esp::EspSide::left ? left_label_y : right_label_y;
            std::int32_t fy = start_y;
            std::int32_t min_x = 0x7fffffff;
            std::int32_t max_x = -0x7fffffff;
            for (std::size_t i = 0; i < count; ++i) {
                const auto sz = ui::measure_text(queue, entries[i].text, 0);
                const std::int32_t fx = layout.flags == esp::EspSide::left
                                            ? sub_i32(box_x, add_i32(left_offset, sz.x))
                                            : add_i32(box_x, add_i32(box_w, right_offset));
                queue.text(fx, fy, entries[i].color, 0, 0, entries[i].text);
                min_x = std::min(min_x, fx);
                max_x = std::max(max_x, add_i32(fx, sz.x));
                fy = add_i32(fy, 11);
            }
            if (layout.flags == esp::EspSide::left)
                left_label_y = fy;
            else
                right_label_y = fy;
            state.item_hitboxes.push_back(
                {EspItemKind::flags,
                 {min_x - 2, start_y - 2, std::max<std::int32_t>(16, max_x - min_x + 4),
                  std::max<std::int32_t>(12, fy - start_y + 2)}});
        } else {
            std::int32_t total_w = 0;
            std::int32_t max_h = 10;
            for (std::size_t i = 0; i < count; ++i) {
                const auto sz = ui::measure_text(queue, entries[i].text, 0);
                total_w += sz.x + (i + 1 < count ? 6 : 0);
                max_h = std::max(max_h, sz.y);
            }
            std::int32_t fx = sub_i32(cx, total_w / 2);
            const std::int32_t start_x = fx;
            std::int32_t fy = 0;
            if (layout.flags == esp::EspSide::top) {
                fy = sub_i32(box_y, add_i32(top_offset, max_h));
                top_offset += max_h + 2;
            } else {
                fy = add_i32(box_y, add_i32(box_h, bottom_offset));
                bottom_offset += max_h + 2;
            }
            for (std::size_t i = 0; i < count; ++i) {
                const auto sz = ui::measure_text(queue, entries[i].text, 0);
                queue.text(fx, fy, entries[i].color, 0, 0, entries[i].text);
                fx = add_i32(fx, sz.x + 6);
            }
            state.item_hitboxes.push_back(
                {EspItemKind::flags, {start_x - 2, fy - 2, total_w + 4, max_h + 4}});
        }
    }

    if (read_bool(descriptors, 0x95A660ABu)) {
        const auto arrow_col = read_color(descriptors, 0x7D18A71Fu, 0xff50a0ffu);
        const std::int32_t ax = add_i32(inner_x, 14);
        const std::int32_t ay = add_i32(inner_y, inner_h / 2);
        queue.triangle({sub_i32(ax, 6), ay, add_i32(ax, 4), sub_i32(ay, 6), add_i32(ax, 4),
                        add_i32(ay, 6), arrow_col});
    }

    // Highlight active drop zone while dragging an ESP element
    if (state.dragging_item != EspItemKind::none) {
        const auto target_side = side_from_cursor(state.box_rect, state.current_cursor);
        Rectangle drop{};
        if (target_side == esp::EspSide::left)
            drop = {sub_i32(box_x, 20), box_y, 16, box_h};
        else if (target_side == esp::EspSide::right)
            drop = {add_i32(box_x, box_w + 4), box_y, 16, box_h};
        else if (target_side == esp::EspSide::top)
            drop = {box_x, sub_i32(box_y, 20), box_w, 16};
        else
            drop = {box_x, add_i32(box_y, box_h + 4), box_w, 16};
        queue.outlined_rectangle({drop.x, drop.y, drop.width, drop.height, accent & 0x44ffffffu},
                                 accent, 1);
    }
}

bool is_esp_preview_dragging() noexcept {
    const auto& state = preview_state();
    return state.dragging_window || state.rotating_model || state.dragging_item != EspItemKind::none;
}

bool handle_esp_preview_mouse(const ui::MenuWindow* windows, const ui::InputMessage& input) {
    auto& state = preview_state();
    if (!is_visuals_tab_active(windows) || !state.visible) {
        state.dragging_window = false;
        state.rotating_model = false;
        state.dragging_item = EspItemKind::none;
        return false;
    }
    const Point cursor = packed_cursor(input.key_data);
    state.current_cursor = cursor;

    if (input.message == 0x202u) {
        if (state.dragging_item != EspItemKind::none) {
            const auto target = side_from_cursor(state.box_rect, cursor);
            auto& layout = esp::esp_preview_layout();
            switch (state.dragging_item) {
            case EspItemKind::health:
                layout.health = target;
                break;
            case EspItemKind::name:
                layout.name = target;
                break;
            case EspItemKind::ammo:
                layout.ammo = target;
                break;
            case EspItemKind::flags:
                layout.flags = target;
                break;
            case EspItemKind::weapon:
                layout.weapon = target;
                break;
            case EspItemKind::distance:
                layout.distance = target;
                break;
            case EspItemKind::none:
                break;
            }
            state.dragging_item = EspItemKind::none;
            return true;
        }
        if (state.rotating_model) {
            state.rotating_model = false;
            return true;
        }
        if (state.dragging_window) {
            state.dragging_window = false;
            return true;
        }
        return false;
    }
    if (input.message == 0x200u) {
        if (state.dragging_item != EspItemKind::none)
            return true;
        if (state.rotating_model) {
            state.yaw_offset =
                state.rotate_start_yaw + static_cast<float>(cursor.x - state.rotate_start_x) * 0.02f;
            return true;
        }
        if (state.dragging_window) {
            state.x = sub_i32(cursor.x, state.drag_offset.x);
            state.y = sub_i32(cursor.y, state.drag_offset.y);
            clamp_preview(state);
            return true;
        }
        return false;
    }
    if (input.message == 0x201u) {
        for (const auto& hb : state.item_hitboxes) {
            if (contains(hb.rect, cursor)) {
                state.dragging_item = hb.kind;
                return true;
            }
        }
        if (contains(state.box_rect, cursor)) {
            state.rotating_model = true;
            state.rotate_start_x = cursor.x;
            state.rotate_start_yaw = state.yaw_offset;
            return true;
        }
        if (contains({state.x, state.y, state.width, state.height}, cursor)) {
            state.dragging_window = true;
            state.drag_offset = {sub_i32(cursor.x, state.x), sub_i32(cursor.y, state.y)};
            return true;
        }
    }
    return false;
}

} // namespace skeet::hud
