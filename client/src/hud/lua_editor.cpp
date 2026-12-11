#include "skeet/hud/lua_editor.hpp"
#include "skeet/menu_window.hpp"
#include "skeet/script/manager.hpp"
#include "skeet/text_metrics.hpp"
#include "skeet/widgets.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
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

std::string u16_to_utf8(std::u16string_view text) {
    if (text.empty())
        return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, reinterpret_cast<const wchar_t*>(text.data()), static_cast<int>(text.size()),
        nullptr, 0, nullptr, nullptr);
    if (needed <= 0)
        return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(text.data()),
                        static_cast<int>(text.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::u16string utf8_to_u16(std::string_view text) {
    if (text.empty())
        return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                           nullptr, 0);
    if (needed <= 0) {
        std::u16string fallback;
        fallback.reserve(text.size());
        for (const char ch : text)
            fallback.push_back(static_cast<char16_t>(static_cast<unsigned char>(ch)));
        return fallback;
    }
    std::u16string out(static_cast<std::size_t>(needed), u'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        reinterpret_cast<wchar_t*>(out.data()), needed);
    return out;
}

std::vector<std::string> split_lines(std::string_view content) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= content.size()) {
        const auto pos = content.find('\n', start);
        if (pos == std::string_view::npos) {
            lines.emplace_back(content.substr(start));
            break;
        }
        auto line = content.substr(start, pos - start);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        lines.emplace_back(line);
        start = pos + 1;
    }
    if (lines.empty())
        lines.emplace_back();
    return lines;
}

std::string join_lines(const std::vector<std::string>& lines) {
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i > 0)
            out.push_back('\n');
        out += lines[i];
    }
    return out;
}

bool read_file_lines(const std::u16string& path, std::vector<std::string>& out_lines) {
    if (path.empty())
        return false;
    HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(path.c_str()), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER sz{};
    std::string content;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < 4 * 1024 * 1024) {
        content.resize(static_cast<std::size_t>(sz.QuadPart));
        DWORD read_bytes = 0;
        if (ReadFile(h, content.data(), static_cast<DWORD>(content.size()), &read_bytes, nullptr))
            content.resize(read_bytes);
        else
            content.clear();
    }
    CloseHandle(h);
    out_lines = split_lines(content);
    return true;
}

bool write_file_lines(const std::u16string& path, const std::vector<std::string>& lines) {
    if (path.empty())
        return false;
    HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(path.c_str()), GENERIC_WRITE, 0,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    const auto data = join_lines(lines);
    DWORD written = 0;
    const BOOL ok = data.empty() || WriteFile(h, data.data(), static_cast<DWORD>(data.size()),
                                              &written, nullptr);
    CloseHandle(h);
    return ok != FALSE;
}

void copy_to_clipboard(std::string_view utf8) {
    if (utf8.empty() || !OpenClipboard(nullptr))
        return;
    EmptyClipboard();
    const auto u16 = utf8_to_u16(utf8);
    const std::size_t bytes = (u16.size() + 1) * sizeof(char16_t);
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* dst = GlobalLock(mem)) {
            std::memcpy(dst, u16.data(), u16.size() * sizeof(char16_t));
            static_cast<char16_t*>(dst)[u16.size()] = u'\0';
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
}

struct TextPos {
    std::size_t line = 0;
    std::size_t col = 0;
    bool operator==(const TextPos&) const noexcept = default;
    bool operator<(const TextPos& o) const noexcept {
        return line < o.line || (line == o.line && col < o.col);
    }
};

struct EditorSnapshot {
    std::vector<std::string> lines;
    std::size_t cursor_line = 0;
    std::size_t cursor_col = 0;
};

struct EditorDocument {
    std::u16string name;
    std::u16string file_path;
    script::ScriptManager* manager = nullptr;
    std::uint32_t script_index = UINT32_MAX;
    std::vector<std::string> lines{""};
    std::size_t cursor_line = 0;
    std::size_t cursor_col = 0;
    bool has_selection = false;
    TextPos sel_anchor{};
    std::int32_t scroll_line = 0;
    bool dirty = false;
    std::vector<EditorSnapshot> undo_stack;
};

struct TabButtonRect {
    Rectangle tab{};
    Rectangle close{};
};

struct LuaEditorState {
    bool open = false;
    bool focused = false;
    bool dragging = false;
    bool positioned = false;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 560;
    std::int32_t height = 430;
    Point drag_offset{};
    Point screen{1920, 1080};
    std::vector<EditorDocument> docs;
    std::size_t active_doc = 0;
    Rectangle code_rect{};
    std::int32_t gutter_width = 36;
    std::int32_t line_height = 15;
    std::vector<TabButtonRect> tab_rects;
    Rectangle btn_save{};
    Rectangle btn_load{};
    Rectangle btn_reset{};
    Rectangle btn_new{};
    Rectangle btn_close{};
};

LuaEditorState& editor_state() noexcept {
    static LuaEditorState state;
    return state;
}

void clamp_editor(LuaEditorState& state) noexcept {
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

bool is_ident_start(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool is_ident_char(char c) noexcept {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

bool is_lua_keyword(std::string_view tok) noexcept {
    constexpr std::array<std::string_view, 22> keywords{
        "and",    "break",  "do",   "else",  "elseif", "end",    "false", "for",
        "function", "goto", "if",   "in",    "local",  "nil",    "not",   "or",
        "repeat", "return", "then", "true",  "until",  "while"};
    return std::find(keywords.begin(), keywords.end(), tok) != keywords.end();
}

bool is_skeet_api(std::string_view tok) noexcept {
    constexpr std::array<std::string_view, 12> apis{
        "ui",     "client",   "entity",   "globals", "renderer", "cvar",
        "config", "database", "panorama", "plist",   "math",     "table"};
    return std::find(apis.begin(), apis.end(), tok) != apis.end();
}

void draw_highlighted_line(ui::RenderQueue& queue, std::int32_t x, std::int32_t y,
                           std::string_view line) {
    std::int32_t cur_x = x;
    std::size_t i = 0;
    while (i < line.size()) {
        if (i + 1 < line.size() && line[i] == '-' && line[i + 1] == '-') {
            const auto seg = utf8_to_u16(line.substr(i));
            queue.text(cur_x, y, 0xff6a9955u, 0, 0, seg);
            break;
        }
        if (line[i] == '"' || line[i] == '\'') {
            const char quote = line[i];
            std::size_t j = i + 1;
            while (j < line.size()) {
                if (line[j] == '\\' && j + 1 < line.size()) {
                    j += 2;
                    continue;
                }
                if (line[j] == quote) {
                    ++j;
                    break;
                }
                ++j;
            }
            const auto seg = utf8_to_u16(line.substr(i, j - i));
            queue.text(cur_x, y, 0xffce9178u, 0, 0, seg);
            cur_x = add_i32(cur_x, ui::measure_text(queue, seg, 0).x);
            i = j;
            continue;
        }
        if (line[i] >= '0' && line[i] <= '9') {
            std::size_t j = i + 1;
            while (j < line.size() &&
                   (is_ident_char(line[j]) || line[j] == '.' || line[j] == 'x' || line[j] == 'X'))
                ++j;
            const auto seg = utf8_to_u16(line.substr(i, j - i));
            queue.text(cur_x, y, 0xffb5cea8u, 0, 0, seg);
            cur_x = add_i32(cur_x, ui::measure_text(queue, seg, 0).x);
            i = j;
            continue;
        }
        if (is_ident_start(line[i])) {
            std::size_t j = i + 1;
            while (j < line.size() && is_ident_char(line[j]))
                ++j;
            const std::string_view tok = line.substr(i, j - i);
            std::uint32_t color = 0xffd4d4d4u;
            if (is_lua_keyword(tok))
                color = 0xff569cd6u;
            else if (is_skeet_api(tok))
                color = 0xff4ec9b0u;
            const auto seg = utf8_to_u16(tok);
            queue.text(cur_x, y, color, 0, 0, seg);
            cur_x = add_i32(cur_x, ui::measure_text(queue, seg, 0).x);
            i = j;
            continue;
        }
        std::size_t j = i + 1;
        while (j < line.size() && !is_ident_start(line[j]) &&
               !(line[j] >= '0' && line[j] <= '9') && line[j] != '"' && line[j] != '\'' &&
               !(j + 1 < line.size() && line[j] == '-' && line[j + 1] == '-'))
            ++j;
        const auto seg = utf8_to_u16(line.substr(i, j - i));
        queue.text(cur_x, y, 0xffb4b4b4u, 0, 0, seg);
        cur_x = add_i32(cur_x, ui::measure_text(queue, seg, 0).x);
        i = j;
    }
}

void push_undo(EditorDocument& doc) {
    if (doc.undo_stack.size() >= 64)
        doc.undo_stack.erase(doc.undo_stack.begin());
    doc.undo_stack.push_back({doc.lines, doc.cursor_line, doc.cursor_col});
}

void normalized_selection(const EditorDocument& doc, TextPos& start, TextPos& end) noexcept {
    const TextPos cur{doc.cursor_line, doc.cursor_col};
    if (doc.sel_anchor < cur) {
        start = doc.sel_anchor;
        end = cur;
    } else {
        start = cur;
        end = doc.sel_anchor;
    }
}

std::string get_selected_text(const EditorDocument& doc) {
    if (!doc.has_selection)
        return doc.lines[doc.cursor_line];
    TextPos a, b;
    normalized_selection(doc, a, b);
    if (a == b)
        return {};
    if (a.line == b.line)
        return doc.lines[a.line].substr(a.col, b.col - a.col);
    std::string out = doc.lines[a.line].substr(a.col);
    for (std::size_t l = a.line + 1; l < b.line; ++l) {
        out.push_back('\n');
        out += doc.lines[l];
    }
    out.push_back('\n');
    out += doc.lines[b.line].substr(0, b.col);
    return out;
}

void delete_selection(EditorDocument& doc) {
    if (!doc.has_selection)
        return;
    TextPos a, b;
    normalized_selection(doc, a, b);
    doc.has_selection = false;
    if (a == b)
        return;
    if (a.line == b.line) {
        doc.lines[a.line].erase(a.col, b.col - a.col);
    } else {
        const std::string tail = doc.lines[b.line].substr(b.col);
        doc.lines[a.line].erase(a.col);
        doc.lines[a.line] += tail;
        doc.lines.erase(doc.lines.begin() + static_cast<std::ptrdiff_t>(a.line + 1),
                        doc.lines.begin() + static_cast<std::ptrdiff_t>(b.line + 1));
    }
    doc.cursor_line = a.line;
    doc.cursor_col = a.col;
    doc.dirty = true;
}

void ensure_cursor_visible(EditorDocument& doc, std::int32_t visible_lines) noexcept {
    if (visible_lines <= 0)
        return;
    const auto cur = static_cast<std::int32_t>(doc.cursor_line);
    if (cur < doc.scroll_line)
        doc.scroll_line = cur;
    else if (cur >= doc.scroll_line + visible_lines)
        doc.scroll_line = cur - visible_lines + 1;
    doc.scroll_line = std::max<std::int32_t>(0, doc.scroll_line);
}

void save_active_document(EditorDocument& doc) {
    if (doc.file_path.empty()) {
        if (const auto dir = script::system_script_files().current_directory())
            doc.file_path = *dir + u"\\" + doc.name;
        if (doc.file_path.empty())
            doc.file_path = doc.name;
    }
    if (write_file_lines(doc.file_path, doc.lines))
        doc.dirty = false;
}

void reload_active_document(EditorDocument& doc) {
    save_active_document(doc);
    if (!doc.manager)
        return;
    if (!doc.manager->ready())
        doc.manager->initialize();
    if (doc.script_index == UINT32_MAX) {
        const auto records = doc.manager->records();
        for (std::size_t i = 0; i < records.size(); ++i) {
            if (records[i].name == doc.name || records[i].file_path == doc.file_path) {
                doc.script_index = static_cast<std::uint32_t>(i);
                break;
            }
        }
    }
    if (doc.script_index == UINT32_MAX)
        return;
    const auto records = doc.manager->records();
    if (doc.script_index >= records.size())
        return;
    if (doc.manager->ready() && doc.manager->loaded(records[doc.script_index].name))
        doc.manager->unload(doc.script_index);
    doc.manager->load(doc.script_index);
}

} // namespace

void open_lua_editor(std::u16string_view name, std::u16string_view file_path,
                     script::ScriptManager* manager, std::uint32_t script_index) {
    auto& state = editor_state();
    state.open = true;
    state.focused = true;

    for (std::size_t i = 0; i < state.docs.size(); ++i) {
        if ((!file_path.empty() && state.docs[i].file_path == file_path) ||
            (file_path.empty() && state.docs[i].name == name)) {
            state.active_doc = i;
            if (manager)
                state.docs[i].manager = manager;
            if (script_index != UINT32_MAX)
                state.docs[i].script_index = script_index;
            return;
        }
    }

    EditorDocument doc;
    doc.name = name.empty() ? u"untitled.lua" : std::u16string(name);
    doc.file_path = std::u16string(file_path);
    doc.manager = manager;
    doc.script_index = script_index;
    if (!read_file_lines(doc.file_path, doc.lines))
        doc.lines = {"-- " + u16_to_utf8(doc.name), ""};
    state.docs.push_back(std::move(doc));
    state.active_doc = state.docs.size() - 1;
}

bool get_lua_editor_content(std::string& out_name, std::string& out_source) {
    out_name.clear();
    out_source.clear();
    auto& state = editor_state();
    if (!state.open || state.active_doc >= state.docs.size())
        return false;
    const auto& doc = state.docs[state.active_doc];
    out_name = u16_to_utf8(doc.name);
    for (std::size_t i = 0; i < doc.lines.size(); ++i) {
        out_source += doc.lines[i];
        if (i + 1 < doc.lines.size())
            out_source.push_back('\n');
    }
    return !out_source.empty();
}

void draw_lua_editor(ui::RenderQueue& queue, const ui::MenuWindow* windows,
                     std::uint32_t accent, float scale) {
    auto& state = editor_state();
    if (!state.open || !windows || !(windows->input.mouse_flags & 1u))
        return;
    if (state.docs.empty())
        open_lua_editor(u"untitled.lua", u"", nullptr, UINT32_MAX);

    state.active_doc = std::min(state.active_doc, state.docs.size() - 1);
    auto& doc = state.docs[state.active_doc];

    state.screen = queue.screen();
    state.width = static_cast<std::int32_t>(560.0f * scale);
    state.height = static_cast<std::int32_t>(430.0f * scale);
    if (!state.positioned) {
        // Center the floating editor so it is never opened off-screen or
        // underneath the menu. The user can drag it afterwards.
        if (state.screen.x > state.width && state.screen.y > state.height) {
            state.x = (state.screen.x - state.width) / 2;
            state.y = (state.screen.y - state.height) / 2;
            state.positioned = true;
        }
    }
    clamp_editor(state);

    draw_skeet_frame(queue, state.x, state.y, state.width, state.height, accent);

    std::u16string title = u"Lua Editor - " + doc.name;
    if (doc.dirty)
        title += u" *";
    queue.text(add_i32(state.x, 12), add_i32(state.y, 10), 0xc8ffffffu, 0, 0, title);

    state.tab_rects.clear();
    std::int32_t tab_x = add_i32(state.x, 12);
    const std::int32_t tab_y = add_i32(state.y, 30);
    const std::int32_t tab_h = 20;
    for (std::size_t i = 0; i < state.docs.size(); ++i) {
        const auto lbl = state.docs[i].name + (state.docs[i].dirty ? u"*" : u"");
        const auto sz = ui::measure_text(queue, lbl, 0);
        const std::int32_t tab_w = add_i32(sz.x, 28);
        if (add_i32(tab_x, tab_w) > sub_i32(add_i32(state.x, state.width), 12))
            break;
        const bool active = i == state.active_doc;
        const Rectangle t_rect{tab_x, tab_y, tab_w, tab_h};
        const Rectangle c_rect{sub_i32(add_i32(tab_x, tab_w), 14), add_i32(tab_y, 3), 12, 14};
        queue.outlined_rectangle(
            {t_rect.x, t_rect.y, t_rect.width, t_rect.height, active ? 0xff222222u : 0xff161616u},
            0xff2c2c2cu, 1);
        if (active)
            queue.rectangle({t_rect.x, t_rect.y, t_rect.width, 1, accent});
        queue.text(add_i32(t_rect.x, 6), add_i32(t_rect.y, 3),
                   active ? 0xc8ffffffu : 0x80ffffffu, 0, 0, lbl);
        queue.text(add_i32(c_rect.x, 2), add_i32(c_rect.y, 0), 0x80ffffffu, 0, 0, u"x");
        state.tab_rects.push_back({t_rect, c_rect});
        tab_x = add_i32(tab_x, add_i32(tab_w, 4));
    }

    const std::int32_t code_x = add_i32(state.x, 12);
    const std::int32_t code_y = add_i32(tab_y, add_i32(tab_h, 4));
    const std::int32_t code_w = sub_i32(state.width, 24);
    const std::int32_t code_h = sub_i32(state.height, add_i32(sub_i32(code_y, state.y), 46));
    state.code_rect = {code_x, code_y, code_w, code_h};
    state.line_height = 15;
    state.gutter_width = 36;

    queue.outlined_rectangle({code_x, code_y, code_w, code_h, 0xff111111u},
                             state.focused ? accent : 0xff282828u, 1);
    queue.rectangle({add_i32(code_x, 1), add_i32(code_y, 1), state.gutter_width,
                     sub_i32(code_h, 2), 0xff151515u});
    queue.line({add_i32(code_x, state.gutter_width), add_i32(code_y, 1),
                add_i32(code_x, state.gutter_width), sub_i32(add_i32(code_y, code_h), 1),
                0xff262626u});

    const std::int32_t visible_lines = std::max<std::int32_t>(1, (code_h - 8) / state.line_height);
    const std::int32_t max_scroll =
        std::max<std::int32_t>(0, static_cast<std::int32_t>(doc.lines.size()) - visible_lines);
    doc.scroll_line = std::clamp(doc.scroll_line, 0, max_scroll);

    const auto prev_bounds = queue.get_bounds();
    queue.set_bounds({add_i32(code_x, 1), add_i32(code_y, 1), sub_i32(add_i32(code_x, code_w), 1),
                      sub_i32(add_i32(code_y, code_h), 1)});
    // The caller draws the editor with the menu scissor disabled so the frame
    // is not cut down to the last menu panel. Clip only the code viewport.
    queue.reset_bounds(true);

    TextPos sel_a, sel_b;
    if (doc.has_selection)
        normalized_selection(doc, sel_a, sel_b);

    std::int32_t draw_y = add_i32(code_y, 4);
    const std::int32_t text_x = add_i32(code_x, state.gutter_width + 6);
    for (std::int32_t row = 0; row < visible_lines; ++row) {
        const std::size_t line_idx = static_cast<std::size_t>(doc.scroll_line + row);
        if (line_idx >= doc.lines.size())
            break;
        const bool is_cur = line_idx == doc.cursor_line;
        if (is_cur) {
            queue.rectangle({add_i32(code_x, state.gutter_width + 1), draw_y,
                             sub_i32(code_w, state.gutter_width + 2), state.line_height,
                             0xff1b1b1bu});
        }
        if (doc.has_selection && line_idx >= sel_a.line && line_idx <= sel_b.line) {
            const std::size_t c0 = line_idx == sel_a.line ? sel_a.col : 0;
            const std::size_t c1 =
                line_idx == sel_b.line ? sel_b.col : doc.lines[line_idx].size();
            const std::int32_t x0 = add_i32(
                text_x,
                ui::measure_text(queue, utf8_to_u16(std::string_view(doc.lines[line_idx]).substr(0, c0)), 0).x);
            const std::int32_t x1 = add_i32(
                text_x,
                ui::measure_text(queue, utf8_to_u16(std::string_view(doc.lines[line_idx]).substr(0, c1)), 0).x);
            const std::int32_t sel_w = std::max<std::int32_t>(4, sub_i32(x1, x0));
            queue.rectangle({x0, draw_y, sel_w, state.line_height, (accent & 0x00ffffffu) | 0x44000000u});
        }

        std::array<char, 16> num_buf{};
        std::snprintf(num_buf.data(), num_buf.size(), "%u", static_cast<unsigned>(line_idx + 1));
        const auto num_u16 = utf8_to_u16(num_buf.data());
        const auto num_sz = ui::measure_text(queue, num_u16, 0);
        queue.text(sub_i32(add_i32(code_x, state.gutter_width), add_i32(num_sz.x, 6)),
                   add_i32(draw_y, 1), is_cur ? 0xc8ffffffu : 0x55ffffffu, 0, 0, num_u16);

        draw_highlighted_line(queue, text_x, add_i32(draw_y, 1), doc.lines[line_idx]);

        if (is_cur && state.focused && ((GetTickCount64() / 500) % 2 == 0)) {
            const auto col = std::min(doc.cursor_col, doc.lines[line_idx].size());
            const auto prefix = utf8_to_u16(std::string_view(doc.lines[line_idx]).substr(0, col));
            const std::int32_t caret_x = add_i32(text_x, ui::measure_text(queue, prefix, 0).x);
            queue.rectangle(
                {caret_x, add_i32(draw_y, 1), 1, sub_i32(state.line_height, 2), 0xffffffffu});
        }
        draw_y = add_i32(draw_y, state.line_height);
    }
    queue.set_bounds(prev_bounds);
    queue.reset_bounds(false);

    const std::int32_t bar_y = add_i32(code_y, add_i32(code_h, 8));
    const std::int32_t btn_h = 24;
    state.btn_save = {code_x, bar_y, 68, btn_h};
    state.btn_load = {add_i32(code_x, 74), bar_y, 68, btn_h};
    state.btn_reset = {add_i32(code_x, 148), bar_y, 68, btn_h};
    state.btn_new = {add_i32(code_x, 222), bar_y, 28, btn_h};
    state.btn_close = {sub_i32(add_i32(code_x, code_w), 68), bar_y, 68, btn_h};

    auto draw_toolbar_btn = [&](const Rectangle& r, std::u16string_view label) {
        queue.outlined_rectangle({r.x, r.y, r.width, r.height, 0xff222222u}, 0xff3c3c3cu, 1);
        const auto sz = ui::measure_text(queue, label, 0);
        queue.text(add_i32(r.x, (r.width - sz.x) / 2), add_i32(r.y, (r.height - sz.y) / 2),
                   0xc8ffffffu, 0, 0, label);
    };
    draw_toolbar_btn(state.btn_save, u"Save");
    draw_toolbar_btn(state.btn_load, u"Load");
    draw_toolbar_btn(state.btn_reset, u"Reset");
    draw_toolbar_btn(state.btn_new, u"+");
    draw_toolbar_btn(state.btn_close, u"Close");
}

bool is_lua_editor_dragging() noexcept {
    return editor_state().dragging;
}

bool is_lua_editor_focused() noexcept {
    const auto& state = editor_state();
    return state.open && state.focused;
}

bool handle_lua_editor_mouse(const ui::MenuWindow* windows, const ui::InputMessage& input) {
    auto& state = editor_state();
    if (!state.open || !windows || !(windows->input.mouse_flags & 1u)) {
        state.dragging = false;
        state.focused = false;
        return false;
    }
    const Point cursor = packed_cursor(input.key_data);

    if (input.message == 0x20Au && contains(state.code_rect, cursor) && !state.docs.empty()) {
        auto& doc = state.docs[state.active_doc];
        const auto delta = std::bit_cast<std::int16_t>(std::uint16_t(input.parameter >> 16));
        doc.scroll_line = std::max<std::int32_t>(0, sub_i32(doc.scroll_line, delta > 0 ? 3 : -3));
        return true;
    }
    if (input.message == 0x202u) {
        if (state.dragging) {
            state.dragging = false;
            return true;
        }
        return false;
    }
    if (input.message == 0x200u && state.dragging) {
        state.x = sub_i32(cursor.x, state.drag_offset.x);
        state.y = sub_i32(cursor.y, state.drag_offset.y);
        clamp_editor(state);
        return true;
    }
    if (input.message == 0x201u) {
        if (!contains({state.x, state.y, state.width, state.height}, cursor)) {
            state.focused = false;
            return false;
        }
        state.focused = true;

        for (std::size_t i = 0; i < state.tab_rects.size(); ++i) {
            if (contains(state.tab_rects[i].close, cursor)) {
                state.docs.erase(state.docs.begin() + static_cast<std::ptrdiff_t>(i));
                if (state.docs.empty()) {
                    state.open = false;
                    state.focused = false;
                } else if (state.active_doc >= state.docs.size()) {
                    state.active_doc = state.docs.size() - 1;
                }
                return true;
            }
            if (contains(state.tab_rects[i].tab, cursor)) {
                state.active_doc = i;
                return true;
            }
        }

        if (!state.docs.empty()) {
            auto& doc = state.docs[state.active_doc];
            if (contains(state.btn_save, cursor)) {
                save_active_document(doc);
                return true;
            }
            if (contains(state.btn_load, cursor)) {
                reload_active_document(doc);
                return true;
            }
            if (contains(state.btn_reset, cursor)) {
                push_undo(doc);
                if (!read_file_lines(doc.file_path, doc.lines))
                    doc.lines = {"-- " + u16_to_utf8(doc.name), ""};
                doc.cursor_line = 0;
                doc.cursor_col = 0;
                doc.scroll_line = 0;
                doc.has_selection = false;
                doc.dirty = false;
                return true;
            }
            if (contains(state.btn_new, cursor)) {
                open_lua_editor(u"untitled.lua", u"", doc.manager, UINT32_MAX);
                return true;
            }
            if (contains(state.btn_close, cursor)) {
                state.open = false;
                state.focused = false;
                return true;
            }
            if (contains(state.code_rect, cursor)) {
                const std::int32_t rel_y = sub_i32(cursor.y, add_i32(state.code_rect.y, 4));
                const std::size_t clicked_line = static_cast<std::size_t>(
                    std::max<std::int32_t>(0, doc.scroll_line + rel_y / state.line_height));
                doc.cursor_line = std::min(clicked_line, doc.lines.size() - 1);
                const std::int32_t text_x = add_i32(state.code_rect.x, state.gutter_width + 6);
                const std::size_t approx = static_cast<std::size_t>(
                    std::max<std::int32_t>(0, (cursor.x - text_x + 3) / 7));
                doc.cursor_col = std::min(approx, doc.lines[doc.cursor_line].size());
                doc.has_selection = false;
                return true;
            }
        }

        state.dragging = true;
        state.drag_offset = {sub_i32(cursor.x, state.x), sub_i32(cursor.y, state.y)};
        return true;
    }
    return false;
}

bool handle_lua_editor_key(const ui::MenuWindow* windows, const ui::InputMessage& input) {
    auto& state = editor_state();
    if (!state.open || !state.focused || !windows || !(windows->input.mouse_flags & 1u) ||
        state.docs.empty())
        return false;

    auto& doc = state.docs[state.active_doc];
    const std::int32_t visible_lines =
        std::max<std::int32_t>(1, (state.code_rect.height - 8) / state.line_height);
    const bool ctrl = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) ||
                      ((GetKeyState(VK_CONTROL) & 0x8000) != 0);
    const bool shift = ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) ||
                       ((GetKeyState(VK_SHIFT) & 0x8000) != 0);

    if (input.message == 0x102u) { // WM_CHAR
        const std::uint32_t ch = input.parameter;
        if (ch >= 32 && ch < 127 && !ctrl) {
            push_undo(doc);
            if (doc.has_selection)
                delete_selection(doc);
            auto& line = doc.lines[doc.cursor_line];
            doc.cursor_col = std::min(doc.cursor_col, line.size());
            line.insert(line.begin() + static_cast<std::ptrdiff_t>(doc.cursor_col),
                        static_cast<char>(ch));
            ++doc.cursor_col;
            doc.dirty = true;
            ensure_cursor_visible(doc, visible_lines);
        }
        return true;
    }

    if (input.message == 0x101u)
        return true;

    if (input.message != 0x100u)
        return false;

    if (ctrl) {
        switch (input.parameter) {
        case 'A':
            doc.sel_anchor = {0, 0};
            doc.cursor_line = doc.lines.size() - 1;
            doc.cursor_col = doc.lines.back().size();
            doc.has_selection = true;
            return true;
        case 'C':
            copy_to_clipboard(get_selected_text(doc));
            return true;
        case 'X':
            push_undo(doc);
            copy_to_clipboard(get_selected_text(doc));
            if (doc.has_selection) {
                delete_selection(doc);
            } else if (doc.lines.size() > 1) {
                doc.lines.erase(doc.lines.begin() + static_cast<std::ptrdiff_t>(doc.cursor_line));
                doc.cursor_line = std::min(doc.cursor_line, doc.lines.size() - 1);
                doc.cursor_col = 0;
                doc.dirty = true;
            } else {
                doc.lines[0].clear();
                doc.cursor_col = 0;
                doc.dirty = true;
            }
            ensure_cursor_visible(doc, visible_lines);
            return true;
        case 'S':
            save_active_document(doc);
            return true;
        case 'Z':
            if (!doc.undo_stack.empty()) {
                const auto snap = std::move(doc.undo_stack.back());
                doc.undo_stack.pop_back();
                doc.lines = snap.lines;
                doc.cursor_line = std::min(snap.cursor_line, doc.lines.size() - 1);
                doc.cursor_col = std::min(snap.cursor_col, doc.lines[doc.cursor_line].size());
                doc.has_selection = false;
                doc.dirty = true;
                ensure_cursor_visible(doc, visible_lines);
            }
            return true;
        case 'V':
            if (OpenClipboard(nullptr)) {
                if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
                    if (const auto* wtext = static_cast<const wchar_t*>(GlobalLock(data))) {
                        const auto utf8 = u16_to_utf8(reinterpret_cast<const char16_t*>(wtext));
                        GlobalUnlock(data);
                        const auto pasted = split_lines(utf8);
                        if (!pasted.empty()) {
                            push_undo(doc);
                            if (doc.has_selection)
                                delete_selection(doc);
                            auto& line = doc.lines[doc.cursor_line];
                            const std::string tail = line.substr(doc.cursor_col);
                            line.erase(doc.cursor_col);
                            line += pasted[0];
                            if (pasted.size() == 1) {
                                doc.cursor_col += pasted[0].size();
                                line += tail;
                            } else {
                                for (std::size_t i = 1; i + 1 < pasted.size(); ++i)
                                    doc.lines.insert(
                                        doc.lines.begin() +
                                            static_cast<std::ptrdiff_t>(doc.cursor_line + i),
                                        pasted[i]);
                                doc.lines.insert(
                                    doc.lines.begin() +
                                        static_cast<std::ptrdiff_t>(doc.cursor_line + pasted.size() - 1),
                                    pasted.back() + tail);
                                doc.cursor_line += pasted.size() - 1;
                                doc.cursor_col = pasted.back().size();
                            }
                            doc.dirty = true;
                        }
                    }
                }
                CloseClipboard();
            }
            ensure_cursor_visible(doc, visible_lines);
            return true;
        default:
            return true;
        }
    }

    auto begin_shift_sel = [&]() {
        if (shift) {
            if (!doc.has_selection) {
                doc.sel_anchor = {doc.cursor_line, doc.cursor_col};
                doc.has_selection = true;
            }
        } else {
            doc.has_selection = false;
        }
    };

    switch (input.parameter) {
    case VK_RETURN: {
        push_undo(doc);
        if (doc.has_selection)
            delete_selection(doc);
        auto& line = doc.lines[doc.cursor_line];
        doc.cursor_col = std::min(doc.cursor_col, line.size());
        std::size_t indent = 0;
        while (indent < line.size() && line[indent] == ' ')
            ++indent;
        std::string next_line(indent, ' ');
        next_line += line.substr(doc.cursor_col);
        line.erase(doc.cursor_col);
        ++doc.cursor_line;
        doc.lines.insert(doc.lines.begin() + static_cast<std::ptrdiff_t>(doc.cursor_line),
                         std::move(next_line));
        doc.cursor_col = indent;
        doc.dirty = true;
        break;
    }
    case VK_BACK: {
        push_undo(doc);
        if (doc.has_selection) {
            delete_selection(doc);
        } else if (doc.cursor_col > 0) {
            auto& line = doc.lines[doc.cursor_line];
            line.erase(doc.cursor_col - 1, 1);
            --doc.cursor_col;
            doc.dirty = true;
        } else if (doc.cursor_line > 0) {
            const std::size_t prev_len = doc.lines[doc.cursor_line - 1].size();
            doc.lines[doc.cursor_line - 1] += doc.lines[doc.cursor_line];
            doc.lines.erase(doc.lines.begin() + static_cast<std::ptrdiff_t>(doc.cursor_line));
            --doc.cursor_line;
            doc.cursor_col = prev_len;
            doc.dirty = true;
        }
        break;
    }
    case VK_DELETE: {
        push_undo(doc);
        if (doc.has_selection) {
            delete_selection(doc);
        } else {
            auto& line = doc.lines[doc.cursor_line];
            if (doc.cursor_col < line.size()) {
                line.erase(doc.cursor_col, 1);
                doc.dirty = true;
            } else if (doc.cursor_line + 1 < doc.lines.size()) {
                line += doc.lines[doc.cursor_line + 1];
                doc.lines.erase(doc.lines.begin() +
                                static_cast<std::ptrdiff_t>(doc.cursor_line + 1));
                doc.dirty = true;
            }
        }
        break;
    }
    case VK_TAB: {
        push_undo(doc);
        if (doc.has_selection)
            delete_selection(doc);
        auto& line = doc.lines[doc.cursor_line];
        line.insert(doc.cursor_col, "    ");
        doc.cursor_col += 4;
        doc.dirty = true;
        break;
    }
    case VK_LEFT:
        begin_shift_sel();
        if (doc.cursor_col > 0)
            --doc.cursor_col;
        else if (doc.cursor_line > 0) {
            --doc.cursor_line;
            doc.cursor_col = doc.lines[doc.cursor_line].size();
        }
        break;
    case VK_RIGHT:
        begin_shift_sel();
        if (doc.cursor_col < doc.lines[doc.cursor_line].size())
            ++doc.cursor_col;
        else if (doc.cursor_line + 1 < doc.lines.size()) {
            ++doc.cursor_line;
            doc.cursor_col = 0;
        }
        break;
    case VK_UP:
        begin_shift_sel();
        if (doc.cursor_line > 0) {
            --doc.cursor_line;
            doc.cursor_col = std::min(doc.cursor_col, doc.lines[doc.cursor_line].size());
        }
        break;
    case VK_DOWN:
        begin_shift_sel();
        if (doc.cursor_line + 1 < doc.lines.size()) {
            ++doc.cursor_line;
            doc.cursor_col = std::min(doc.cursor_col, doc.lines[doc.cursor_line].size());
        }
        break;
    case VK_HOME:
        begin_shift_sel();
        doc.cursor_col = 0;
        break;
    case VK_END:
        begin_shift_sel();
        doc.cursor_col = doc.lines[doc.cursor_line].size();
        break;
    case VK_ESCAPE:
        state.focused = false;
        break;
    default:
        break;
    }
    ensure_cursor_visible(doc, visible_lines);
    return true;
}

} // namespace skeet::hud
