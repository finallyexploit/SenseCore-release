#include "skeet/hud/overlay_widgets.hpp"
#include "skeet/hud/sc_logo_bytes.hpp"
#include <mutex>
#include "skeet/client/session_guard.hpp"
#include "skeet/engine/interface_call.hpp"
#include "skeet/hotkey_widget.hpp"
#include "skeet/input/runtime.hpp"
#include "skeet/menu_tree.hpp"
#include "skeet/menu_window.hpp"
#include "skeet/text_metrics.hpp"
#include "skeet/widgets.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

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

enum class DragTarget {
    none = 0,
    watermark,
    keybinds_hud,
    spectators_hud,
    keybinds_window,
};

struct PanelBounds {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    bool positioned = false;
    bool visible = false;
};

struct KeybindCardRect {
    ui::HotkeyWidget* hotkey = nullptr;
    Rectangle mode_rect{};
    Rectangle clear_rect{};
};

struct OverlayState {
    PanelBounds watermark;
    PanelBounds keybinds_hud;
    PanelBounds spectators_hud;
    PanelBounds keybinds_window;
    DragTarget dragging = DragTarget::none;
    Point drag_offset{};
    Point screen{1920, 1080};
    int keybinds_tab = 0; // 0 = All, 1 = Custom, 2 = Built-in
    std::int32_t keybinds_scroll = 0;
    Rectangle tab_all{};
    Rectangle tab_custom{};
    Rectangle tab_builtin{};
    std::vector<KeybindCardRect> card_rects;
};

OverlayState& overlay_state() noexcept {
    static OverlayState state;
    return state;
}

void clamp_panel(PanelBounds& panel, Point screen) noexcept {
    if (screen.x <= 0 || screen.y <= 0)
        return;
    const std::int32_t max_x = std::max<std::int32_t>(0, sub_i32(screen.x, panel.width));
    const std::int32_t max_y = std::max<std::int32_t>(0, sub_i32(screen.y, panel.height));
    panel.x = std::clamp(panel.x, 0, max_x);
    panel.y = std::clamp(panel.y, 0, max_y);
}

void draw_panel_box(ui::RenderQueue& queue, std::int32_t x, std::int32_t y, std::int32_t width,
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

std::u16string ascii_to_u16(const char* text) {
    std::u16string out;
    for (const char* p = text; *p != '\0'; ++p)
        out.push_back(static_cast<char16_t>(static_cast<unsigned char>(*p)));
    return out;
}

std::u16string transliterate_name(std::u16string_view name) {
    // The watermark font slot is a Latin GDI face; Cyrillic comes out as
    // garbage glyphs. Steam names are UTF-16, so fold Cyrillic to Latin.
    static constexpr std::u16string_view upper[] = {
        u"A",  u"B", u"V", u"G", u"D",  u"E",  u"Zh", u"Z",  u"I",   u"Y",  u"K",
        u"L",  u"M", u"N", u"O", u"P",  u"R",  u"S",  u"T",  u"U",   u"F",  u"Kh",
        u"Ts", u"Ch", u"Sh", u"Shch", u"", u"Y", u"", u"E",  u"Yu",  u"Ya"};
    static constexpr std::u16string_view lower[] = {
        u"a",  u"b", u"v", u"g", u"d",  u"e",  u"zh", u"z",  u"i",   u"y",  u"k",
        u"l",  u"m", u"n", u"o", u"p",  u"r",  u"s",  u"t",  u"u",   u"f",  u"kh",
        u"ts", u"ch", u"sh", u"shch", u"", u"y", u"", u"e",  u"yu",  u"ya"};
    std::u16string out;
    out.reserve(name.size());
    for (const char16_t ch : name) {
        if (ch < 0x80) {
            out.push_back(ch);
            continue;
        }
        const auto append = [&](std::u16string_view text) { out.append(text.data(), text.size()); };
        if (ch >= 0x410 && ch <= 0x42F) {
            append(upper[ch - 0x410]);
            continue;
        }
        if (ch >= 0x430 && ch <= 0x44F) {
            append(lower[ch - 0x430]);
            continue;
        }
        switch (ch) {
        case 0x401: append(u"Yo"); break;
        case 0x451: append(u"yo"); break;
        case 0x404: append(u"Ye"); break;
        case 0x454: append(u"ye"); break;
        case 0x406: append(u"I"); break;
        case 0x456: append(u"i"); break;
        case 0x407: append(u"Yi"); break;
        case 0x457: append(u"yi"); break;
        case 0x490: append(u"G"); break;
        case 0x491: append(u"g"); break;
        case 0x2018:
        case 0x2019: append(u"'"); break;
        default: out.push_back(u'?'); break;
        }
    }
    return out;
}

std::u16string read_steam_persona_name() {
    static ULONGLONG last_query_tick = 0;
    static std::u16string cached = u"sensecore";
    const ULONGLONG now = GetTickCount64();
    if (last_query_tick != 0 && now - last_query_tick < 5000)
        return cached;
    last_query_tick = now;

    std::array<wchar_t, 128> buffer{};
    DWORD size_bytes = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    const LONG status =
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"LastGameNameUsed",
                     RRF_RT_REG_SZ, nullptr, buffer.data(), &size_bytes);
    if (status == ERROR_SUCCESS && buffer[0] != L'\0') {
        std::u16string result;
        for (const wchar_t ch : buffer) {
            if (ch == L'\0')
                break;
            result.push_back(static_cast<char16_t>(ch));
        }
        if (!result.empty())
            cached = transliterate_name(result);
    }
    return cached;
}

static std::atomic<float*> g_frame_time_source{ nullptr };


int compute_smoothed_fps() noexcept {
    if (auto* frame = g_frame_time_source.load(std::memory_order_relaxed))
    {
        const float seconds = *frame;
        if (seconds > 0.0001f && seconds < 1.0f)
            return std::max(1, static_cast<int>(1.0f / seconds + 0.5f));
    }
    static ULONGLONG prev_tick = 0;
    static float smoothed_fps = 60.0f;
    const ULONGLONG now = GetTickCount64();
    if (prev_tick != 0 && now > prev_tick) {
        const float dt = static_cast<float>(now - prev_tick) * 0.001f;
        const float instant = 1.0f / std::max(dt, 0.0001f);
        smoothed_fps = smoothed_fps * 0.9f + instant * 0.1f;
    }
    prev_tick = now;
    return std::max(1, static_cast<int>(smoothed_fps + 0.5f));
}

int read_ping_ms(void* engine, bool in_game) {
    if (!engine || !in_game)
        return 0;
    if (auto* channel = engine::invoke<void*>(engine, 78)) {
        const float latency = engine::invoke<float>(channel, 10, 0);
        return std::max(0, static_cast<int>(latency * 1000.0f + 0.5f));
    }
    return 0;
}

std::u16string_view mode_label(HotkeyMode mode) noexcept {
    switch (mode) {
    case HotkeyMode::always:
        return u"[always]";
    case HotkeyMode::hold:
        return u"[holding]";
    case HotkeyMode::toggle:
        return u"[toggled]";
    case HotkeyMode::inverse_hold:
        return u"[off]";
    }
    return u"[active]";
}

std::u16string_view full_mode_label(HotkeyMode mode) noexcept {
    switch (mode) {
    case HotkeyMode::always:
        return u"Always on";
    case HotkeyMode::hold:
        return u"On hotkey";
    case HotkeyMode::toggle:
        return u"Toggle";
    case HotkeyMode::inverse_hold:
        return u"Off hotkey";
    }
    return u"Always on";
}

struct CollectedHotkeyEntry {
    ui::HotkeyWidget* hotkey = nullptr;
    std::u16string name;
    std::u16string path;
    std::u16string_view mode_short;
    std::u16string_view mode_full;
    bool active = false;
    bool bound = false;
    bool custom = false;
};

std::u16string find_hotkey_label(const ui::Category& category, std::size_t index,
                                 bool require_checked) {
    for (std::size_t i = index; i-- > 0;) {
        const auto* sibling = category.elements[i];
        if (!sibling || sibling->name.empty())
            continue;
        if (require_checked) {
            if (const auto* checkbox = dynamic_cast<const ui::Checkbox*>(sibling)) {
                if (checkbox->value && !*checkbox->value)
                    return {};
            }
        }
        return sibling->name;
    }
    return {};
}

std::vector<CollectedHotkeyEntry> collect_hotkeys(const ui::MenuWindow* windows,
                                                  const input::Runtime* input) {
    std::vector<CollectedHotkeyEntry> result;
    if (!windows)
        return result;
    for (const auto* window = windows; window; window = window->next) {
        for (const auto* tab : window->tabs) {
            if (!tab)
                continue;
            const bool is_lua_tab = tab->name == u"Lua";
            for (const auto* category : tab->categories) {
                if (!category)
                    continue;
                for (std::size_t i = 0; i < category->elements.size(); ++i) {
                    auto* hotkey = dynamic_cast<ui::HotkeyWidget*>(category->elements[i]);
                    if (!hotkey || !hotkey->visible || !hotkey->value || !hotkey->popup)
                        continue;
                    const bool has_key = (hotkey->value->binding.packed >> 2) != 0;
                    const bool is_bound = has_key || hotkey->value->binding.mode != HotkeyMode::always;
                    const bool is_active =
                        input && is_bound && hotkey_active(hotkey->value->binding, input->bitmap());
                    auto label = find_hotkey_label(*category, i, is_active);
                    if (label.empty())
                        label = find_hotkey_label(*category, i, false);
                    if (label.empty())
                        continue;
                    std::u16string path = tab->name;
                    if (!category->name.empty()) {
                        path += u" ";
                        path += category->name;
                    }
                    result.push_back({hotkey, std::move(label), std::move(path),
                                      mode_label(hotkey->value->binding.mode),
                                      full_mode_label(hotkey->value->binding.mode), is_active,
                                      is_bound, is_lua_tab});
                }
            }
        }
    }
    return result;
}

void draw_watermark(ui::RenderQueue& queue, void* engine, std::int32_t mask, std::uint32_t accent,
                    bool in_game) {
    std::u16string text;
    auto append_part = [&](std::u16string_view part) {
        if (!text.empty())
            text += u"  |  ";
        text += part;
    };

    if (mask & 1)
        append_part(read_steam_persona_name());
    if (mask & 2) {
        std::array<char, 32> buf{};
        std::snprintf(buf.data(), buf.size(), "%d fps", compute_smoothed_fps());
        append_part(ascii_to_u16(buf.data()));
    }
    if (mask & 4) {
        std::array<char, 32> buf{};
        std::snprintf(buf.data(), buf.size(), "%d ms", read_ping_ms(engine, in_game));
        append_part(ascii_to_u16(buf.data()));
    }
    if (mask & 8) {
        const std::time_t now = std::time(nullptr);
        std::array<char, 32> buf{};
        if (const std::tm* local_tm = std::localtime(&now))
            std::snprintf(buf.data(), buf.size(), "%02d:%02d:%02d", local_tm->tm_hour,
                          local_tm->tm_min, local_tm->tm_sec);
        else
            std::snprintf(buf.data(), buf.size(), "00:00:00");
        append_part(ascii_to_u16(buf.data()));
    }
    if (text.empty())
        text = u"sensecore";

    const auto text_size = ui::measure_text(queue, text, 0);
    const auto screen = queue.screen();
    auto& panel = overlay_state().watermark;
    const std::int32_t pad_x = 8;
    const std::int32_t pad_y = 6;
    panel.width = add_i32(text_size.x, pad_x * 2);
    panel.height = add_i32(text_size.y, pad_y * 2);
    if (!panel.positioned) {
        panel.x = sub_i32(screen.x, add_i32(panel.width, 10));
        panel.y = 10;
        panel.positioned = true;
    }
    clamp_panel(panel, screen);
    panel.visible = true;

    draw_panel_box(queue, panel.x, panel.y, panel.width, panel.height, accent);
    queue.text(add_i32(panel.x, pad_x), add_i32(panel.y, pad_y + 1), 0xc8ffffffu, 0, 0, text);
}

void draw_keybind_list(ui::RenderQueue& queue, const ui::MenuWindow* windows,
                       const input::Runtime* input, std::uint32_t accent, float scale) {
    if (!windows || !input)
        return;
    const auto all_hotkeys = collect_hotkeys(windows, input);
    std::vector<CollectedHotkeyEntry> entries;
    for (const auto& item : all_hotkeys) {
        if (item.active)
            entries.push_back(item);
    }
    const bool menu_open = (windows->input.mouse_flags & 1u) != 0;
    auto& panel = overlay_state().keybinds_hud;
    if (entries.empty() && !menu_open) {
        panel.visible = false;
        return;
    }

    const std::u16string_view title = u"keybinds";
    const auto title_size = ui::measure_text(queue, title, 0);
    const std::int32_t row_height = std::max<std::int32_t>(title_size.y + 6, 18);
    std::int32_t max_row_width = title_size.x + 28;
    for (const auto& entry : entries) {
        const auto name_w = ui::measure_text(queue, entry.name, 0).x;
        const auto mode_w = ui::measure_text(queue, entry.mode_short, 0).x;
        max_row_width = std::max(max_row_width, name_w + mode_w + 32);
    }

    const auto screen = queue.screen();
    const std::int32_t min_width = static_cast<std::int32_t>(165.0f * scale);
    panel.width = std::max(min_width, add_i32(max_row_width, 16));
    const std::int32_t header_height = add_i32(row_height, 10);
    const std::int32_t body_height =
        entries.empty() ? 0 : add_i32(static_cast<std::int32_t>(entries.size()) * row_height, 8);
    panel.height = add_i32(header_height, body_height);
    if (!panel.positioned) {
        panel.x = 10;
        panel.y = std::max<std::int32_t>(60, screen.y / 3);
        panel.positioned = true;
    }
    clamp_panel(panel, screen);
    panel.visible = true;

    draw_panel_box(queue, panel.x, panel.y, panel.width, panel.height, accent);
    const std::int32_t title_x = add_i32(panel.x, (panel.width - title_size.x) / 2);
    queue.text(title_x, add_i32(panel.y, 7), 0xc8ffffffu, 0, 0, title);

    if (!entries.empty()) {
        queue.rectangle({add_i32(panel.x, 6), add_i32(panel.y, header_height - 2),
                         sub_i32(panel.width, 12), 1, 0xff282828u});
        std::int32_t row_y = add_i32(panel.y, header_height + 3);
        for (const auto& entry : entries) {
            const auto mode_size = ui::measure_text(queue, entry.mode_short, 0);
            queue.text(add_i32(panel.x, 8), row_y, 0xc8ffffffu, 0, 0, entry.name);
            queue.text(sub_i32(add_i32(panel.x, panel.width), add_i32(mode_size.x, 8)), row_y,
                       0x96ffffffu, 0, 0, entry.mode_short);
            row_y = add_i32(row_y, row_height);
        }
    }
}

void draw_spectator_panel_header(ui::RenderQueue& queue, std::uint32_t accent, float scale,
                                 bool menu_open, bool in_game) {
    auto& panel = overlay_state().spectators_hud;
    if (!menu_open && !in_game) {
        panel.visible = false;
        return;
    }
    const std::u16string_view title = u"spectators";
    const auto title_size = ui::measure_text(queue, title, 0);
    const auto screen = queue.screen();
    panel.width =
        std::max<std::int32_t>(static_cast<std::int32_t>(165.0f * scale), add_i32(title_size.x, 24));
    panel.height = add_i32(title_size.y, 14);
    if (!panel.positioned) {
        panel.x = 10;
        panel.y = std::max<std::int32_t>(12, sub_i32(screen.y / 3, add_i32(panel.height, 8)));
        panel.positioned = true;
    }
    clamp_panel(panel, screen);
    panel.visible = true;

    draw_panel_box(queue, panel.x, panel.y, panel.width, panel.height, accent);
    const std::int32_t title_x = add_i32(panel.x, (panel.width - title_size.x) / 2);
    queue.text(title_x, add_i32(panel.y, 7), 0xc8ffffffu, 0, 0, title);
}

void draw_keybinds_manager_window(ui::RenderQueue& queue, const ui::MenuWindow* windows,
                                  const input::Runtime* input, std::uint32_t accent, float scale) {
    auto& state = overlay_state();
    auto& panel = state.keybinds_window;
    state.card_rects.clear();
    const bool menu_open = windows && ((windows->input.mouse_flags & 1u) != 0);
    if (!menu_open) {
        panel.visible = false;
        return;
    }

    const auto all_hotkeys = collect_hotkeys(windows, input);
    std::vector<CollectedHotkeyEntry> filtered;
    std::size_t bound_count = 0;
    for (const auto& entry : all_hotkeys) {
        if (!entry.bound)
            continue;
        ++bound_count;
        if (state.keybinds_tab == 1 && !entry.custom)
            continue;
        if (state.keybinds_tab == 2 && entry.custom)
            continue;
        filtered.push_back(entry);
    }

    const auto screen = queue.screen();
    panel.width = static_cast<std::int32_t>(260.0f * scale);
    panel.height = static_cast<std::int32_t>(420.0f * scale);
    if (!panel.positioned) {
        panel.x = std::min<std::int32_t>(add_i32(windows->position.x, add_i32(windows->geometry.size.x, 12)),
                                         sub_i32(screen.x, add_i32(panel.width, 10)));
        panel.y = windows->position.y;
        panel.positioned = true;
    }
    clamp_panel(panel, screen);
    panel.visible = true;

    draw_panel_box(queue, panel.x, panel.y, panel.width, panel.height, accent);

    // Header: "Keybinds" + badge "N bound"
    queue.text(add_i32(panel.x, 12), add_i32(panel.y, 10), 0xc8ffffffu, 0, 0, u"Keybinds");
    std::array<char, 32> badge_buf{};
    std::snprintf(badge_buf.data(), badge_buf.size(), "%u bound", static_cast<unsigned>(bound_count));
    const auto badge_text = ascii_to_u16(badge_buf.data());
    const auto badge_size = ui::measure_text(queue, badge_text, 0);
    const std::int32_t badge_x = add_i32(panel.x, 70);
    const std::int32_t badge_y = add_i32(panel.y, 8);
    queue.outlined_rectangle(
        {badge_x, badge_y, add_i32(badge_size.x, 10), add_i32(badge_size.y, 4), 0xff222222u},
        0xff3c3c3cu, 1);
    queue.text(add_i32(badge_x, 5), add_i32(badge_y, 2), accent, 0, 0, badge_text);

    // Filter tabs: All | Custom | Built-in
    const std::int32_t tab_y = add_i32(panel.y, 32);
    const std::int32_t tab_h = 22;
    const std::int32_t inner_w = sub_i32(panel.width, 20);
    const std::int32_t tab_w = inner_w / 3;
    state.tab_all = {add_i32(panel.x, 10), tab_y, tab_w, tab_h};
    state.tab_custom = {add_i32(panel.x, add_i32(10, tab_w)), tab_y, tab_w, tab_h};
    state.tab_builtin = {add_i32(panel.x, add_i32(10, tab_w * 2)), tab_y,
                         sub_i32(inner_w, tab_w * 2), tab_h};

    auto draw_filter_tab = [&](const Rectangle& r, std::u16string_view label, bool selected) {
        queue.outlined_rectangle({r.x, r.y, r.width, r.height, selected ? 0xff242424u : 0xff1a1a1au},
                                 0xff2c2c2cu, 1);
        if (selected)
            queue.rectangle({add_i32(r.x, 1), add_i32(r.y, sub_i32(r.height, 2)),
                             sub_i32(r.width, 2), 2, accent});
        const auto sz = ui::measure_text(queue, label, 0);
        queue.text(add_i32(r.x, (r.width - sz.x) / 2), add_i32(r.y, (r.height - sz.y) / 2),
                   selected ? 0xc8ffffffu : 0x80ffffffu, 0, 0, label);
    };
    draw_filter_tab(state.tab_all, u"All", state.keybinds_tab == 0);
    draw_filter_tab(state.tab_custom, u"Custom", state.keybinds_tab == 1);
    draw_filter_tab(state.tab_builtin, u"Built-in", state.keybinds_tab == 2);

    // Scrollable card area
    const std::int32_t list_x = add_i32(panel.x, 10);
    const std::int32_t list_y = add_i32(tab_y, add_i32(tab_h, 8));
    const std::int32_t list_h = sub_i32(panel.height, add_i32(sub_i32(list_y, panel.y), 12));
    const std::int32_t card_h = 46;
    const std::int32_t card_gap = 6;
    const std::int32_t step = add_i32(card_h, card_gap);
    const std::int32_t content_h = static_cast<std::int32_t>(filtered.size()) * step;
    const std::int32_t max_scroll = std::max<std::int32_t>(0, sub_i32(content_h, list_h));
    state.keybinds_scroll = std::clamp(state.keybinds_scroll, 0, max_scroll);

    const auto prev_bounds = queue.get_bounds();
    queue.set_bounds({list_x, list_y, add_i32(list_x, inner_w), add_i32(list_y, list_h)});

    std::int32_t card_y = sub_i32(list_y, state.keybinds_scroll);
    for (const auto& entry : filtered) {
        if (add_i32(card_y, card_h) >= list_y && card_y <= add_i32(list_y, list_h)) {
            queue.outlined_rectangle({list_x, card_y, inner_w, card_h, 0xff1c1c1cu}, 0xff2c2c2cu,
                                     1);
            // Status dot
            queue.rectangle({add_i32(list_x, 8), add_i32(card_y, 10), 4, 4,
                             entry.active ? accent : 0xff505050u});
            // Name
            queue.text(add_i32(list_x, 18), add_i32(card_y, 6), 0xc8ffffffu, 0, 0, entry.name);
            // Clear 'X' button
            const Rectangle clear_rect{sub_i32(add_i32(list_x, inner_w), 20), add_i32(card_y, 6),
                                       14, 14};
            queue.outlined_rectangle(
                {clear_rect.x, clear_rect.y, clear_rect.width, clear_rect.height, 0xff252525u},
                0xff3c3c3cu, 1);
            queue.text(add_i32(clear_rect.x, 4), add_i32(clear_rect.y, 1), 0xff4080ffu, 0, 0, u"x");

            // Key badge
            const std::u16string key_str(reinterpret_cast<const char16_t*>(entry.hotkey->key_text.data()));
            const std::u16string key_badge = key_str.empty() ? u"[-]" : key_str;
            const Rectangle key_rect{add_i32(list_x, 18), add_i32(card_y, 24), 40, 16};
            queue.outlined_rectangle(
                {key_rect.x, key_rect.y, key_rect.width, key_rect.height, 0xff141414u},
                0xff2e2e2eu, 1);
            const auto key_sz = ui::measure_text(queue, key_badge, 0);
            queue.text(add_i32(key_rect.x, (key_rect.width - key_sz.x) / 2),
                       add_i32(key_rect.y, 2), 0xc8ffffffu, 0, 0, key_badge);

            // Mode button
            const Rectangle mode_rect{add_i32(key_rect.x, 46), add_i32(card_y, 24), 72, 16};
            queue.outlined_rectangle(
                {mode_rect.x, mode_rect.y, mode_rect.width, mode_rect.height, 0xff222222u},
                0xff343434u, 1);
            const auto mode_sz = ui::measure_text(queue, entry.mode_full, 0);
            queue.text(add_i32(mode_rect.x, (mode_rect.width - mode_sz.x) / 2),
                       add_i32(mode_rect.y, 2), 0xc8ffffffu, 0, 0, entry.mode_full);

            // Path label on right
            const auto path_sz = ui::measure_text(queue, entry.path, 0);
            queue.text(sub_i32(add_i32(list_x, inner_w), add_i32(path_sz.x, 8)),
                       add_i32(card_y, 26), 0x64ffffffu, 0, 0, entry.path);

            state.card_rects.push_back({entry.hotkey, mode_rect, clear_rect});
        }
        card_y = add_i32(card_y, step);
    }

    queue.set_bounds(prev_bounds);
}

bool point_in_panel(const PanelBounds& p, Point cursor) noexcept {
    return p.visible && contains({p.x, p.y, p.width, p.height}, cursor);
}

} // namespace

namespace {
// Steam-style achievement toast shown once per successful injection.
constexpr CLSID k_wic_factory = {
    0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
constexpr GUID k_wic_bgra = {
    0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f}};

struct ComScope {
    HRESULT result;
    ComScope() : result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ComScope() {
        if (SUCCEEDED(result))
            CoUninitialize();
    }
};

std::vector<std::uint8_t> download_avatar(const std::string& url) {
    std::vector<std::uint8_t> data;
    if (url.empty())
        return data;
    HMODULE module = LoadLibraryW(L"winhttp.dll");
    if (!module)
        return data;
    const auto crack = reinterpret_cast<decltype(&WinHttpCrackUrl)>(
        GetProcAddress(module, "WinHttpCrackUrl"));
    const auto open = reinterpret_cast<decltype(&WinHttpOpen)>(
        GetProcAddress(module, "WinHttpOpen"));
    const auto connect = reinterpret_cast<decltype(&WinHttpConnect)>(
        GetProcAddress(module, "WinHttpConnect"));
    const auto open_request = reinterpret_cast<decltype(&WinHttpOpenRequest)>(
        GetProcAddress(module, "WinHttpOpenRequest"));
    const auto send = reinterpret_cast<decltype(&WinHttpSendRequest)>(
        GetProcAddress(module, "WinHttpSendRequest"));
    const auto receive = reinterpret_cast<decltype(&WinHttpReceiveResponse)>(
        GetProcAddress(module, "WinHttpReceiveResponse"));
    const auto available = reinterpret_cast<decltype(&WinHttpQueryDataAvailable)>(
        GetProcAddress(module, "WinHttpQueryDataAvailable"));
    const auto read = reinterpret_cast<decltype(&WinHttpReadData)>(
        GetProcAddress(module, "WinHttpReadData"));
    const auto close = reinterpret_cast<decltype(&WinHttpCloseHandle)>(
        GetProcAddress(module, "WinHttpCloseHandle"));
    if (!crack || !open || !connect || !open_request || !send || !receive || !available || !read ||
        !close)
        return data;

    const std::wstring wide(url.begin(), url.end());
    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    wchar_t host[256]{};
    wchar_t path[1024]{};
    components.lpszHostName = host;
    components.dwHostNameLength = 256;
    components.lpszUrlPath = path;
    components.dwUrlPathLength = 1024;
    if (!crack(wide.c_str(), 0, 0, &components))
        return data;

    HINTERNET session = open(L"SenseCore-Toast/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        return data;
    HINTERNET connection = connect(session, host, components.nPort, 0);
    if (!connection) {
        close(session);
        return data;
    }
    const DWORD flags = components.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request =
        open_request(connection, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                     WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (request && send(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        receive(request, nullptr)) {
        DWORD count = 0;
        while (available(request, &count) && count > 0) {
            const std::size_t offset = data.size();
            data.resize(offset + count);
            DWORD got = 0;
            if (!read(request, data.data() + offset, count, &got) || got == 0) {
                data.resize(offset);
                break;
            }
            data.resize(offset + got);
            if (data.size() > 2 * 1024 * 1024)
                break;
        }
    }
    if (request)
        close(request);
    close(connection);
    close(session);
    return data;
}

bool decode_avatar(const std::vector<std::uint8_t>& raw, int size, std::vector<std::byte>& output) {
    output.clear();
    if (raw.empty() || size < 8)
        return false;
    ComScope com;
    if (FAILED(com.result) && com.result != RPC_E_CHANGED_MODE)
        return false;
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    Microsoft::WRL::ComPtr<IWICStream> stream;
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(k_wic_factory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(raw.data()),
                                            static_cast<DWORD>(raw.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), k_wic_bgra, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)))
        return false;

    UINT width = 0, height = 0;
    if (FAILED(converter->GetSize(&width, &height)) || !width || !height)
        return false;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()),
                                     pixels.data())))
        return false;

    output.assign(static_cast<std::size_t>(size) * size * 4, std::byte{});
    const int crop = std::min<int>(width, height);
    const int left = (static_cast<int>(width) - crop) / 2;
    const int top = (static_cast<int>(height) - crop) / 2;
    const float radius = size * 0.5f;
    const float scale = static_cast<float>(crop) / static_cast<float>(size);
    for (int y = 0; y < size; ++y) {
        const float sy0 = top + y * scale;
        const float sy1 = top + (y + 1) * scale;
        const int iy0 = std::clamp(static_cast<int>(std::floor(sy0)), 0, static_cast<int>(height) - 1);
        const int iy1 = std::clamp(static_cast<int>(std::ceil(sy1)) - 1, iy0, static_cast<int>(height) - 1);
        for (int x = 0; x < size; ++x) {
            const float sx0 = left + x * scale;
            const float sx1 = left + (x + 1) * scale;
            const int ix0 = std::clamp(static_cast<int>(std::floor(sx0)), 0, static_cast<int>(width) - 1);
            const int ix1 = std::clamp(static_cast<int>(std::ceil(sx1)) - 1, ix0, static_cast<int>(width) - 1);

            float sum_b = 0.0f, sum_g = 0.0f, sum_r = 0.0f, sum_a = 0.0f, wsum = 0.0f;
            for (int sy = iy0; sy <= iy1; ++sy) {
                const float wy = std::min(sy1, static_cast<float>(sy + 1)) - std::max(sy0, static_cast<float>(sy));
                if (wy <= 0.0f) continue;
                for (int sx = ix0; sx <= ix1; ++sx) {
                    const float wx = std::min(sx1, static_cast<float>(sx + 1)) - std::max(sx0, static_cast<float>(sx));
                    if (wx <= 0.0f) continue;
                    const float w = wx * wy;
                    const auto* src = pixels.data() + (static_cast<std::size_t>(sy) * width + sx) * 4;
                    sum_b += src[0] * w;
                    sum_g += src[1] * w;
                    sum_r += src[2] * w;
                    sum_a += src[3] * w;
                    wsum += w;
                }
            }
            const float inv = wsum > 0.0f ? (1.0f / wsum) : 1.0f;
            const float dx = x + 0.5f - radius;
            const float dy = y + 0.5f - radius;
            const float distance = std::sqrt(dx * dx + dy * dy);
            const float coverage = std::clamp(radius - distance + 0.5f, 0.0f, 1.0f);
            auto* target = reinterpret_cast<std::uint8_t*>(
                output.data() + (static_cast<std::size_t>(y) * size + x) * 4);
            target[0] = static_cast<std::uint8_t>(std::clamp(sum_b * inv + 0.5f, 0.0f, 255.0f));
            target[1] = static_cast<std::uint8_t>(std::clamp(sum_g * inv + 0.5f, 0.0f, 255.0f));
            target[2] = static_cast<std::uint8_t>(std::clamp(sum_r * inv + 0.5f, 0.0f, 255.0f));
            target[3] = static_cast<std::uint8_t>(std::clamp((sum_a * inv) * coverage + 0.5f, 0.0f, 255.0f));
        }
    }
    return true;
}

std::uint32_t avatar_key(const std::string& url) {
    std::uint32_t hash = 2166136261u;
    for (const char character : url) {
        hash ^= static_cast<unsigned char>(character);
        hash *= 16777619u;
    }
    return hash | 1u;
}

struct AvatarState {
    std::string url;
    std::uint32_t texture = UINT32_MAX;
    bool attempted = false;
};

void draw_session_toast(ui::RenderQueue& queue, std::uint32_t accent) {
    const auto snap = skeet::client::current_session();
    if (!snap.valid) {
        return;
    }

    // Start the animation on the first painted frame, not at session creation,
    // otherwise the toast is already half-way through when it becomes visible.
    static std::uint64_t started = 0;
    static char started_user[64]{};
    const auto now = GetTickCount64();
    if (started == 0 || std::strcmp(started_user, snap.username) != 0) {
        started = now;
        std::snprintf(started_user, sizeof(started_user), "%s", snap.username);
    }

    const auto elapsed = now - started;
    constexpr std::uint64_t life = 5200, anim = 420;
    if (elapsed > life)
        return;

    const std::int32_t width = 300, height = 82;
    const auto smooth = [](float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        return v * v * (3.0f - 2.0f * v);
    };
    const float in = smooth(static_cast<float>(elapsed) / anim);
    const auto out_start = static_cast<float>(life - anim);
    const float out = elapsed > out_start
                          ? smooth(static_cast<float>(elapsed - out_start) / anim)
                          : 0.0f;
    const float t = std::clamp(in - out, 0.0f, 1.0f);

    const std::int32_t x = 14;
    const float y_f = -static_cast<float>(height) + (static_cast<float>(height) + 14.0f) * t;
    const std::int32_t y = static_cast<std::int32_t>(y_f);

    draw_panel_box(queue, x, y, width, height, accent);

    static AvatarState avatar;
    const std::string avatar_url(snap.avatar_url);
    if (avatar.url != avatar_url) {
        avatar.url = avatar_url;
        avatar.texture = UINT32_MAX;
        avatar.attempted = false;
    }
    if (!avatar.attempted && !avatar.url.empty()) {
        avatar.attempted = true;
        std::vector<std::byte> pixels;
        if (decode_avatar(download_avatar(avatar.url), 46, pixels)) {
            avatar.texture = queue.create_texture(avatar_key(avatar.url), 46, 46, pixels);
        }
    }

    const std::int32_t avatar_x = x + 12;
    const std::int32_t avatar_y = y + 17;
    if (avatar.texture != UINT32_MAX) {
        queue.texture({avatar_x, avatar_y, avatar.texture, 0xffffffffu, 0, 0, 46, 46, 1, 1.0f});
    } else {
        queue.circle({avatar_x + 23, avatar_y + 23, 0xff303030u, 23.0f, 0.0f, 1.0f});
        const std::u16string initial = ascii_to_u16(snap.username).substr(0, 1);
        const auto measured = ui::measure_text(queue, initial, 0);
        queue.text(avatar_x + 23 - measured.x / 2, avatar_y + 14, 0xffb4e61eu, 0, 0, initial);
    }
    queue.circle_outline(
        {avatar_x + 23, avatar_y + 23, 0xff3f3f3fu, 23.0f, 0.0f, 1.0f, 1.0f});

    const std::u16string name = ascii_to_u16(snap.username);
    queue.text(x + 68, y + 9, 0xffffffffu, 0, 0, name);
    queue.text(x + 68, y + 28, 0xffb4e61eu, 0, 0, u"Successfully injected");
    queue.text(x + 68, y + 47, 0x96ffffffu, 0, 0,
               std::u16string(u"Days left: ") + ascii_to_u16(std::to_string(snap.days_remaining).c_str()));
    queue.text(x + 68, y + 63, 0x62ffffffu, 0, 0, u"SenseCore cloud");
}

struct ActionToastState {
    std::mutex mutex;
    std::uint64_t started = 0;
    std::string title;
    std::string detail;
    std::string footer;
};

ActionToastState& action_toast_state() {
    static ActionToastState state;
    return state;
}

bool session_toast_visible() noexcept {
    const auto snap = skeet::client::current_session();
    return snap.valid;
}

void draw_action_toast(ui::RenderQueue& queue, std::uint32_t accent, bool session_active) {
    std::string title;
    std::string detail;
    std::string footer;
    std::uint64_t started = 0;
    {
        auto& state = action_toast_state();
        std::lock_guard<std::mutex> lock(state.mutex);
        if (!state.started)
            return;
        started = state.started;
        title = state.title;
        detail = state.detail;
        footer = state.footer;
    }

    const auto now = GetTickCount64();
    const auto elapsed = now >= started ? (now - started) : 0ULL;
    constexpr std::uint64_t life = 4200, anim = 360;
    if (elapsed > life) {
        auto& state = action_toast_state();
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.started == started)
            state.started = 0;
        return;
    }

    const std::int32_t width = 300, height = 82;
    const auto smooth = [](float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        return v * v * (3.0f - 2.0f * v);
    };
    const float in = smooth(static_cast<float>(elapsed) / anim);
    const auto out_start = static_cast<float>(life - anim);
    const float out = elapsed > out_start
                          ? smooth(static_cast<float>(elapsed - out_start) / anim)
                          : 0.0f;
    const float t = std::clamp(in - out, 0.0f, 1.0f);

    const std::int32_t x = 14;
    const std::int32_t base_y = session_active ? 106 : 14;
    const float y_f = -static_cast<float>(height) + (static_cast<float>(height) + base_y) * t;
    const std::int32_t y = static_cast<std::int32_t>(y_f);

    draw_panel_box(queue, x, y, width, height, accent);

    static std::uint32_t logo_texture = UINT32_MAX;
    static bool logo_attempted = false;
    if (!logo_attempted) {
        logo_attempted = true;
        std::vector<std::uint8_t> raw(k_sc_logo_jpg.begin(), k_sc_logo_jpg.end());
        std::vector<std::byte> pixels;
        if (decode_avatar(raw, 46, pixels))
            logo_texture = queue.create_texture(0x53434C4Fu, 46, 46, pixels);
    }

    const std::int32_t avatar_x = x + 12;
    const std::int32_t avatar_y = y + 17;
    if (logo_texture != UINT32_MAX) {
        queue.texture({avatar_x, avatar_y, logo_texture, 0xffffffffu, 0, 0, 46, 46, 1, 1.0f});
    } else {
        queue.circle({avatar_x + 23, avatar_y + 23, 0xff303030u, 23.0f, 0.0f, 1.0f});
        const auto measured = ui::measure_text(queue, u"SC", 0);
        queue.text(avatar_x + 23 - measured.x / 2, avatar_y + 14, 0xffb4e61eu, 0, 0, u"SC");
    }
    queue.circle_outline(
        {avatar_x + 23, avatar_y + 23, 0xff3f3f3fu, 23.0f, 0.0f, 1.0f, 1.0f});

    auto clamp_text = [](std::string text, std::size_t max_chars) {
        if (text.size() > max_chars) {
            text.resize(max_chars - 3);
            text += "...";
        }
        return ascii_to_u16(text.c_str());
    };

    queue.text(x + 68, y + 12, 0xffffffffu, 0, 0, clamp_text(title, 32));
    queue.text(x + 68, y + 32, 0xffb4e61eu, 0, 0, clamp_text(detail, 32));
    queue.text(x + 68, y + 54, 0x78ffffffu, 0, 0, clamp_text(footer, 32));
}
} // namespace

void set_frame_time_source(float* value) noexcept { g_frame_time_source.store(value, std::memory_order_relaxed); }

void show_action_toast(std::string_view title, std::string_view detail,
                       std::string_view footer) noexcept {
    try {
        auto& state = action_toast_state();
        std::lock_guard<std::mutex> lock(state.mutex);
        state.title.assign(title);
        state.detail.assign(detail);
        state.footer.assign(footer);
        state.started = GetTickCount64();
    } catch (...) {
    }
}

void draw_overlay_widgets(ui::RenderQueue& queue, const ui::MenuWindow* windows,
                          const input::Runtime* input, void* engine,
                          const OverlayWidgetSettings& settings, std::uint32_t accent, float scale,
                          bool in_game) {
    auto& state = overlay_state();
    state.screen = queue.screen();
    const bool menu_open = windows && ((windows->input.mouse_flags & 1u) != 0);

    if (settings.watermark)
        draw_watermark(queue, engine, settings.watermark_elements, accent, in_game);
    else
        state.watermark.visible = false;

    if (settings.keybind_list)
        draw_keybind_list(queue, windows, input, accent, scale);
    else
        state.keybinds_hud.visible = false;

    if (settings.spectator_list)
        draw_spectator_panel_header(queue, accent, scale, menu_open, in_game);
    else
        state.spectators_hud.visible = false;

    if (settings.keybinds_window)
        draw_keybinds_manager_window(queue, windows, input, accent, scale);
    else
        state.keybinds_window.visible = false;

    draw_session_toast(queue, accent);
    bool session_active = false;
    if (session_toast_visible()) {
        static std::uint64_t first_seen = 0;
        if (!first_seen)
            first_seen = GetTickCount64();
        session_active = (GetTickCount64() - first_seen) <= 5200ULL;
    }
    draw_action_toast(queue, accent, session_active);
}

bool is_overlay_dragging() noexcept {
    return overlay_state().dragging != DragTarget::none;
}

bool handle_overlay_mouse(ui::MenuWindow* windows, const ui::InputMessage& input) {
    if (!windows || !(windows->input.mouse_flags & 1u)) {
        overlay_state().dragging = DragTarget::none;
        return false;
    }
    auto& state = overlay_state();
    const Point cursor = packed_cursor(input.key_data);

    if (input.message == 0x20Au && point_in_panel(state.keybinds_window, cursor)) {
        const auto delta = std::bit_cast<std::int16_t>(std::uint16_t(input.parameter >> 16));
        state.keybinds_scroll =
            std::max<std::int32_t>(0, sub_i32(state.keybinds_scroll, delta > 0 ? 24 : -24));
        return true;
    }

    if (input.message == 0x202u) {
        if (state.dragging != DragTarget::none) {
            state.dragging = DragTarget::none;
            return true;
        }
        return false;
    }

    if (input.message == 0x200u && state.dragging != DragTarget::none) {
        PanelBounds* target = nullptr;
        switch (state.dragging) {
        case DragTarget::watermark:
            target = &state.watermark;
            break;
        case DragTarget::keybinds_hud:
            target = &state.keybinds_hud;
            break;
        case DragTarget::spectators_hud:
            target = &state.spectators_hud;
            break;
        case DragTarget::keybinds_window:
            target = &state.keybinds_window;
            break;
        case DragTarget::none:
            break;
        }
        if (target) {
            target->x = sub_i32(cursor.x, state.drag_offset.x);
            target->y = sub_i32(cursor.y, state.drag_offset.y);
            clamp_panel(*target, state.screen);
            return true;
        }
    }

    if (input.message == 0x201u) {
        if (point_in_panel(state.keybinds_window, cursor)) {
            if (contains(state.tab_all, cursor)) {
                state.keybinds_tab = 0;
                state.keybinds_scroll = 0;
                return true;
            }
            if (contains(state.tab_custom, cursor)) {
                state.keybinds_tab = 1;
                state.keybinds_scroll = 0;
                return true;
            }
            if (contains(state.tab_builtin, cursor)) {
                state.keybinds_tab = 2;
                state.keybinds_scroll = 0;
                return true;
            }
            for (const auto& card : state.card_rects) {
                if (contains(card.clear_rect, cursor)) {
                    card.hotkey->set_key(0);
                    return true;
                }
                if (contains(card.mode_rect, cursor) && card.hotkey->value) {
                    const auto next_mode =
                        static_cast<HotkeyMode>((static_cast<std::uint32_t>(card.hotkey->value->binding.mode) + 1u) % 4u);
                    card.hotkey->set_mode(next_mode);
                    return true;
                }
            }
            state.dragging = DragTarget::keybinds_window;
            state.drag_offset = {sub_i32(cursor.x, state.keybinds_window.x),
                                 sub_i32(cursor.y, state.keybinds_window.y)};
            return true;
        }
        if (point_in_panel(state.watermark, cursor)) {
            state.dragging = DragTarget::watermark;
            state.drag_offset = {sub_i32(cursor.x, state.watermark.x),
                                 sub_i32(cursor.y, state.watermark.y)};
            return true;
        }
        if (point_in_panel(state.keybinds_hud, cursor)) {
            state.dragging = DragTarget::keybinds_hud;
            state.drag_offset = {sub_i32(cursor.x, state.keybinds_hud.x),
                                 sub_i32(cursor.y, state.keybinds_hud.y)};
            return true;
        }
        if (point_in_panel(state.spectators_hud, cursor)) {
            state.dragging = DragTarget::spectators_hud;
            state.drag_offset = {sub_i32(cursor.x, state.spectators_hud.x),
                                 sub_i32(cursor.y, state.spectators_hud.y)};
            return true;
        }
    }

    return false;
}

} // namespace skeet::hud
