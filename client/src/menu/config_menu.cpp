#include "skeet/menu/config_menu.hpp"
#include "skeet/config_storage/presets.hpp"
#include "skeet/hud/overlay_widgets.hpp"
#include "skeet/menu/rage_clipboard.hpp"
#include "skeet/popup_menu.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <bit>
#include <immintrin.h>
#include <stdexcept>
#include <string>

namespace skeet::ui {
namespace {
ConfigPresetsMenu* g_active_presets_menu = nullptr;
} // namespace

class ConfigPresetsMenu::PresetList final : public Listbox {
public:
    PresetList(Widget* owner, std::u16string_view label, Point size, ConfigPresetsMenu& menu,
               WidgetIdentities& identities)
        : Listbox(owner, label, size, nullptr, false, identities), menu_(menu),
          popup_(this, {u"Copy cloud code"}, identities) {
        popup_.selected = [](Widget& owner, PopupMenu&, std::uint32_t action) {
            static_cast<PresetList&>(owner).select_action(action);
        };
    }
    int input_priority() const override { return popup_.open ? 1 : 0; }
    bool mouse(const InputMessage& message, Point cursor) override {
        if (popup_.open) {
            if (popup_.mouse(message, cursor))
                return true;
            if (message.message == WM_LBUTTONDOWN || message.message == WM_RBUTTONUP)
                popup_.reset_input();
            else if (popup_.hit_test(cursor))
                return true;
        }
        if (message.message != WM_RBUTTONUP || !hit_test(cursor))
            return Listbox::mouse(message, cursor);
        const auto& bounds = geometry.bounds;
        const auto x = cursor.x - bounds.x;
        const auto y = cursor.y - bounds.y - (search_visible ? row_height : 0);
        if (scroll.enabled && x >= scroll.viewport.x - round_layout_coordinate(scale * 11.0f))
            return false;
        const auto row = option_at({x, y});
        if (row < 0 || static_cast<std::size_t>(row) >= options.size())
            return false;
        context_row_ = static_cast<std::size_t>(row);
        popup_.geometry.bounds.x = x;
        popup_.geometry.bounds.y = cursor.y - bounds.y;
        popup_.open = true;
        return true;
    }
    bool keyboard(const InputMessage& message) override {
        if (popup_.open && message.message == WM_KEYDOWN && message.parameter == VK_ESCAPE) {
            popup_.reset_input();
            return true;
        }
        return Listbox::keyboard(message);
    }
    void reset_input() override {
        Listbox::reset_input();
        popup_.reset_input();
    }
    void dpi_changed(float factor, const SliderMetrics& metrics) override {
        Listbox::dpi_changed(factor, metrics);
        popup_.reset_input();
        popup_.dpi_changed(factor, metrics);
    }
    void draw(RenderQueue& queue, Point origin, std::uint32_t accent) const override {
        Listbox::draw(queue, origin, accent);
        const auto& bounds = geometry.bounds;
        popup_.draw(queue, {origin.x + bounds.x, origin.y + bounds.y}, accent);
    }

private:
    void select_action(std::uint32_t action) {
        popup_.reset_input();
        if (action != 0 || context_row_ >= options.size())
            return;
        const auto index = static_cast<std::uint32_t>(options[context_row_].value) & 0x7fffffffu;
        const auto entries = menu_.manager_.entries();
        if (index >= entries.size())
            return;
        auto code = menu_.manager_.cloud_code_for(entries[index].name);
        if (code.empty())
            code = config_name_to_utf8(entries[index].name);
        write_text_clipboard(code);
    }
    ConfigPresetsMenu& menu_;
    PopupMenu popup_;
    std::size_t context_row_ = 0;
};

ConfigPresetsMenu::ConfigPresetsMenu(Tab& tab, WidgetIdentities& identities,
                                     ConfigPresetsManager& manager)
    : tab_(tab), category_(&tab, u"Presets", {0, 12, 0, 24}, 8, true, identities),
      manager_(manager) {
    if (manager_.menu_)
        throw std::logic_error("Preset manager already has a native configuration menu");
    storage_.reserve(9);
    bindings_.reserve(9);
    list_ = &add<PresetList>(category_, 0, u"Presets", Point{158, 126}, *this, identities);
    list_->callbacks.push_back({this, selection_changed});
    list_->enabled = true;
    hotkey_ = &add<HotkeyWidget>(category_, 0, nullptr, false, identities);
    hotkey_->set_visible(false);
    name_ = &add<Textbox>(category_, 0, identities);
    add<Button>(category_, 0, u"Load", Point{158, 28}, WidgetCallback{this, load}, identities);
    add<Button>(category_, 0, u"Save to cloud", Point{158, 28}, WidgetCallback{this, save},
                identities);
    add<Button>(category_, 0, u"Reset", Point{158, 28}, WidgetCallback{this, reset}, identities);
    add<Button>(category_, 0, u"Export to clipboard", Point{158, 28},
                WidgetCallback{this, export_to_clipboard}, identities);
    add<Button>(category_, 0, u"Load cloud code", Point{158, 28},
                WidgetCallback{this, load_cloud_code}, identities);
    tab.categories.push_back(&category_);
    manager_.menu_ = this;
    g_active_presets_menu = this;
}

ConfigPresetsMenu::~ConfigPresetsMenu() {
    if (g_active_presets_menu == this)
        g_active_presets_menu = nullptr;
    if (manager_.menu_ == this)
        manager_.menu_ = nullptr;
    std::erase(tab_.categories, &category_);
}

void ConfigPresetsMenu::read_name() {
    std::array<char16_t, 65> text{};
    const auto length = name_->copy_text(text);
    manager_.name.assign(text.data(), length);
}

void ConfigPresetsMenu::synchronize_from_manager() {
    const auto& entries = manager_.entries();
    std::vector<ListboxOption> options;
    options.reserve(entries.size());
    for (const auto& entry : entries)
        options.push_back({std::bit_cast<std::int32_t>(entry.marker), entry.name});
    list_->set_options(&options);
    synchronize_selection();
}

void ConfigPresetsMenu::update_markers() noexcept {
    for (std::size_t i = 0; i < list_->options.size(); ++i) {
        auto& option = list_->options[i];
        const auto marker =
            static_cast<std::uint32_t>(i) |
            (config_preset_hash(option.name) == manager_.active_hash ? 0x80000000u : 0u);
        option.value = std::bit_cast<std::int32_t>(marker);
    }
}

void ConfigPresetsMenu::synchronize_selection() {
    RegisteredHotkey* selected_key = nullptr;
    manager_.selected_index = std::bit_cast<std::uint32_t>(list_->selected_item);
    if (!list_->filtered_indices.empty()) {
        const auto& selected_name = list_->options[manager_.selected_index].name;
        // 0x4333C5F3 leaves the textbox untouched above 63 UTF-16 units.
        if (selected_name.size() <= 63) {
            while (name_->text_lock.exchange(1))
                _mm_pause();
            std::copy(selected_name.begin(), selected_name.end(), name_->text.begin());
            name_->text[selected_name.size()] = 0;
            name_->text_length.exchange(static_cast<std::uint32_t>(selected_name.size()));
            name_->text_lock.exchange(0);
        }
        const auto entries = manager_.entries();
        if (manager_.selected_index < entries.size())
            selected_key = entries[manager_.selected_index].hotkey;
    }
    read_name();
    hotkey_->value = selected_key;
    hotkey_->config_loaded();
    hotkey_->set_visible(hotkey_->value != nullptr);
    hotkey_->enabled = hotkey_->value != nullptr;
    if (selection_refreshed.function)
        selection_refreshed.function(selection_refreshed.context, *list_);
}

void ConfigPresetsMenu::refresh() {
    read_name();
    manager_.refresh();
}

void ConfigPresetsMenu::refresh_active() noexcept {
    if (!g_active_presets_menu)
        return;
    try {
        g_active_presets_menu->refresh();
    } catch (...) {
    }
}

void ConfigPresetsMenu::load_hotkey(RegisteredHotkey& hotkey) {
    const auto entries = manager_.entries();
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].hotkey != &hotkey)
            continue;
        list_->set_selection(static_cast<std::uint32_t>(i));
        selection_changed(this, *list_);
        load(this, *list_);
        return;
    }
}

void ConfigPresetsMenu::selection_changed(void* context, Widget&) {
    auto& self = *static_cast<ConfigPresetsMenu*>(context);
    self.synchronize_selection();
}

void ConfigPresetsMenu::load(void* context, Widget&) {
    auto& self = *static_cast<ConfigPresetsMenu*>(context);
    self.read_name();
    if (self.manager_.load())
        hud::show_action_toast("Config loaded", config_name_to_utf8(self.manager_.name));
}
void ConfigPresetsMenu::save(void* context, Widget&) {
    auto& self = *static_cast<ConfigPresetsMenu*>(context);
    self.read_name();
    if (self.manager_.save())
        hud::show_action_toast("Config saved to cloud", config_name_to_utf8(self.manager_.name));
}
void ConfigPresetsMenu::erase(void* context, Widget&) {
    auto& self = *static_cast<ConfigPresetsMenu*>(context);
    self.read_name();
    self.manager_.erase();
}
void ConfigPresetsMenu::reset(void* context, Widget&) {
    auto& self = *static_cast<ConfigPresetsMenu*>(context);
    self.read_name();
    self.manager_.reset();
}
void ConfigPresetsMenu::import_from_clipboard(void* context, Widget&) {
    auto& self = *static_cast<ConfigPresetsMenu*>(context);
    self.read_name();
    self.manager_.import_from_clipboard();
}
void ConfigPresetsMenu::export_to_clipboard(void* context, Widget&) {
    auto& self = *static_cast<ConfigPresetsMenu*>(context);
    self.read_name();
    self.manager_.export_to_clipboard();
}
void ConfigPresetsMenu::load_cloud_code(void* context, Widget&) {
    auto& self = *static_cast<ConfigPresetsMenu*>(context);
    std::string code = read_text_clipboard();
    while (!code.empty() && (code.front() == ' ' || code.front() == '\r' ||
                             code.front() == '\n' || code.front() == '\t'))
        code.erase(code.begin());
    while (!code.empty() && (code.back() == ' ' || code.back() == '\r' || code.back() == '\n' ||
                             code.back() == '\t'))
        code.pop_back();
    for (auto& character : code)
        if (character >= 'a' && character <= 'z')
            character = static_cast<char>(character - 'a' + 'A');
    if (!code.empty() && self.manager_.load_cloud_code(code))
        hud::show_action_toast("Config loaded", code);
}

} // namespace skeet::ui
