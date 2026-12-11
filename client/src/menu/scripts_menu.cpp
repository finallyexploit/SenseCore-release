#include "skeet/menu/scripts_menu.hpp"
#include "skeet/menu/config_menu.hpp"
#include "skeet/menu/rage_clipboard.hpp"
#include "skeet/config_storage/presets.hpp"
#include "skeet/popup_menu.hpp"
#include "skeet/script/cloud_scripts.hpp"
#include "skeet/script/manager.hpp"
#include "skeet/hud/lua_editor.hpp"
#include "skeet/hud/overlay_widgets.hpp"
#include <shlobj.h>
#include <shellapi.h>
#include <algorithm>
#include <bit>
#include <utility>

namespace skeet::ui {
namespace {
ScriptsMenu* g_active_scripts_menu = nullptr;
struct ShellApartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~ShellApartment() {
        if (SUCCEEDED(result))
            CoUninitialize();
    }
};
struct ReleaseShellInterface {
    void operator()(IUnknown* object) const noexcept { object->Release(); }
};
bool show_script_file(const wchar_t* path) {
    ShellApartment apartment;
    if (FAILED(apartment.result))
        return false;
    PIDLIST_ABSOLUTE item = nullptr;
    if (FAILED(SHParseDisplayName(path, nullptr, &item, 0, nullptr)))
        return false;
    const auto result = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
    CoTaskMemFree(item);
    return SUCCEEDED(result);
}
bool recycle_script_file(const wchar_t* path) {
    const auto attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
        return false;
    ShellApartment apartment;
    if (FAILED(apartment.result))
        return false;
    IFileOperation* operation_pointer = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(FileOperation), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&operation_pointer))))
        return false;
    const std::unique_ptr<IFileOperation, ReleaseShellInterface> operation(operation_pointer);
    IShellItem* item_pointer = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(&item_pointer))))
        return false;
    const std::unique_ptr<IShellItem, ReleaseShellInterface> item(item_pointer);
    constexpr DWORD flags = FOF_ALLOWUNDO | FOF_SILENT | FOF_NOERRORUI |
                            FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE;
    BOOL aborted = FALSE;
    return SUCCEEDED(operation->SetOperationFlags(flags)) &&
           SUCCEEDED(operation->DeleteItem(item.get(), nullptr)) &&
           SUCCEEDED(operation->PerformOperations()) &&
           SUCCEEDED(operation->GetAnyOperationsAborted(&aborted)) && !aborted &&
           GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES &&
           GetLastError() == ERROR_FILE_NOT_FOUND;
}
} // namespace

class ScriptsMenu::ScriptList final : public Listbox {
public:
    ScriptList(Widget* owner, std::u16string_view label, Point size, std::int32_t* setting,
               bool show_search, WidgetIdentities& identities, ScriptsMenu& menu)
        : Listbox(owner, label, size, setting, show_search, identities), menu_(menu),
          popup_(this, {u"Copy cloud code", u"Open directory", u"Delete"}, identities) {
        popup_.selected = [](Widget& owner, PopupMenu&, std::uint32_t action) {
            static_cast<ScriptList&>(owner).select_action(action);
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
        const auto index = static_cast<std::uint32_t>(options[row].value) & 0x7fffffffu;
        const auto records = menu_.manager_.records();
        if (index >= records.size())
            return false;
        context_path_ = records[index].file_path;
        context_name_ = records[index].name;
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
    void close_popup() { popup_.reset_input(); }

private:
    void select_action(std::uint32_t action) {
        const auto file = context_path_;
        popup_.reset_input();
        if (action == 0) {
            const auto name = config_name_to_utf8(context_name_);
            auto code = script::cloud_script_code(name);
            if (code.empty())
                code = name;
            write_text_clipboard(code);
            return;
        }
        if (file.empty()) {
            MessageBoxW(nullptr, L"This Lua script lives in the cloud and has no local file.",
                        L"Lua", MB_OK);
            return;
        }
        const auto* path = reinterpret_cast<const wchar_t*>(file.c_str());
        if (action == 1) {
            if (!show_script_file(path))
                MessageBoxW(nullptr, L"Could not open the script in File Explorer.", L"Lua", MB_OK);
        } else if (action == 2) {
            if (!recycle_script_file(path)) {
                MessageBoxW(nullptr, L"Could not move the script to the Recycle Bin.", L"Lua", MB_OK);
                return;
            }
            const auto records = menu_.manager_.records();
            const auto found = std::find_if(records.begin(), records.end(), [&](const auto& record) {
                return record.file_path == file;
            });
            if (found != records.end() && menu_.manager_.loaded(found->name))
                menu_.manager_.unload(static_cast<std::size_t>(found - records.begin()));
            menu_.refresh();
            menu_.update_selection();
        }
    }
    ScriptsMenu& menu_;
    PopupMenu popup_;
    std::u16string context_path_;
    std::u16string context_name_;
};

ScriptsMenu::ScriptsMenu(Tab& tab, WidgetIdentities& identities, ScriptsMenuValues values,
                         script::ScriptManager& manager)
    : tab_(tab), category_(tab, identities), values_(values), manager_(manager) {
    storage_.reserve(12);
    bindings_.reserve(12);
    auto& enabled = add<Checkbox>(category_, 0, u"Enabled", &values_.enabled, identities);
    enabled.callbacks.push_back({this, enabled_changed});
    auto& unsafe =
        add<Checkbox>(category_, 0, u"Allow unsafe scripts", &values_.allow_unsafe, identities);
    unsafe.callbacks.push_back({this, unsafe_changed});
    add<Button>(category_, 0, u"Reload active scripts", Point{158, 28},
                WidgetCallback{this, reload_active}, identities);
    list_ = &add<ScriptList>(category_, 0, u"Scripts", Point{158, 126}, nullptr, true, identities,
                             *this);
    list_->callbacks.push_back({this, selection_changed});
    list_->selection_callbacks.push_back({this, script_selected});
    list_->enabled = true;
    category_.scripts = list_;
    updated_ = &add<Label>(category_, 0, u" ", identities);
    startup_ = &add<Checkbox>(category_, 0, u"Load on startup", nullptr, identities);
    startup_->callbacks.push_back({this, startup_changed});
    load_ = &add<Button>(category_, 0, u"Load script", Point{158, 28}, WidgetCallback{this, load},
                         identities);
    load_->set_visible(false);
    unload_ = &add<Button>(category_, 0, u"Unload script", Point{158, 28},
                           WidgetCallback{this, unload}, identities);
    unload_->set_visible(false);
    add<Button>(category_, 0, u"Open Lua Folder", Point{158, 28},
                WidgetCallback{this, open_folder}, identities);
    add<Button>(category_, 0, u"Open in Lua Editor", Point{158, 28},
                WidgetCallback{this, open_editor}, identities);
    add<Button>(category_, 0, u"Save to cloud", Point{158, 28},
                WidgetCallback{this, save_to_cloud}, identities);
    add<Button>(category_, 0, u"Load cloud code", Point{158, 28},
                WidgetCallback{this, load_cloud_code}, identities);
    tab_.categories.push_back(&category_);
    g_active_scripts_menu = this;
}

ScriptsMenu::~ScriptsMenu() {
    if (g_active_scripts_menu == this)
        g_active_scripts_menu = nullptr;
    if (presets_) {
        std::erase_if(presets_->list().selection_callbacks, [this](const auto& callback) {
            return callback.context == this;
        });
        presets_->selection_refreshed = {};
    }
    std::erase(tab_.categories, &category_);
}

void ScriptsMenu::bind_presets(ConfigPresetsMenu& presets) {
    presets_ = &presets;
    presets.list().selection_callbacks.push_back({this, preset_selected});
    presets.selection_refreshed = {this, preset_refreshed};
    update_startup_selection();
}

void ScriptsMenu::refresh() { // 0x4336D863
    static_cast<ScriptList&>(*list_).close_popup();
    manager_.refresh();
    startup_->value = nullptr;
    startup_->config_loaded();
    std::vector<ListboxOption> options;
    const auto records = manager_.records();
    options.reserve(records.size());
    for (std::size_t i = 0; i < records.size(); ++i) {
        auto marker = static_cast<std::uint32_t>(i);
        if (manager_.ready() && manager_.loaded(records[i].name))
            marker |= 0x80000000u;
        options.push_back({std::bit_cast<std::int32_t>(marker), records[i].name});
    }
    list_->set_options(&options);
    update_startup_selection();
}

void ScriptsMenu::refresh_active() noexcept {
    if (!g_active_scripts_menu)
        return;
    try {
        g_active_scripts_menu->refresh();
    } catch (...) {
    }
}

void ScriptsMenu::activate() {
    if (!values_.enabled) {
        update_startup_selection();
        return;
    }
    refresh();
    update_selection();
}

void ScriptsMenu::update_selection() { // 0x433F1A21
    if (!values_.enabled)
        return;
    bool can_load = false, can_unload = false;
    const auto records = manager_.records();
    const auto index = std::bit_cast<std::uint32_t>(list_->selected_item);
    if (!list_->filtered_indices.empty() && index < records.size()) {
        auto& record = records[index];
        can_unload = manager_.ready() && manager_.loaded(record.name);
        can_load = !can_unload;
        updated_->name = script_update_age(record.modified_time, read_time(clock_context));
    }
    load_->set_visible(can_load);
    unload_->set_visible(can_unload);
    update_startup_selection();
}

void ScriptsMenu::update_startup_selection() {
    startup_value_ = 0;
    bool available = false;
    if (preset_target_ && presets_) {
        auto& presets = presets_->manager();
        available = !presets_->list().filtered_indices.empty() &&
                    presets.selected_index < presets.entries().size();
        startup_value_ = available && presets.selected_for_startup();
        startup_->name = u"Load config on startup";
    } else {
        const auto records = manager_.records();
        const auto index = std::bit_cast<std::uint32_t>(list_->selected_item);
        available = values_.enabled && !list_->filtered_indices.empty() && index < records.size();
        if (available)
            startup_value_ = records[index].startup;
        startup_->name = u"Load on startup";
    }
    // The checkbox owns its displayed byte; discovery may replace script records.
    startup_->value = available ? &startup_value_ : nullptr;
    startup_->enabled = available;
    startup_->config_loaded();
}

void ScriptsMenu::preset_selected(void* context, Widget&) {
    auto& self = *static_cast<ScriptsMenu*>(context);
    self.preset_target_ = true;
    self.update_startup_selection();
}

void ScriptsMenu::preset_refreshed(void* context, Widget&) {
    static_cast<ScriptsMenu*>(context)->update_startup_selection();
}

void ScriptsMenu::enabled_changed(void* context, Widget& source) { // 0x43382337
    auto& self = *static_cast<ScriptsMenu*>(context);
    if (self.values_.enabled == self.values_.effective_enabled)
        return;
    self.values_.effective_enabled = self.values_.enabled;
    for (auto* control : self.category_.elements)
        if (control != &source)
            control->enabled = self.values_.enabled != 0;
    if (self.values_.enabled) {
        self.manager_.initialize();
        self.refresh();
        self.update_selection();
    } else if (self.manager_.ready()) {
        self.manager_.shutdown();
    }
    self.update_startup_selection();
}

void ScriptsMenu::unsafe_changed(void* context, Widget&) { // 0x43386459
    auto& self = *static_cast<ScriptsMenu*>(context);
    if (self.values_.allow_unsafe != self.values_.effective_unsafe) {
        self.values_.effective_unsafe = self.values_.allow_unsafe;
        self.manager_.persist_settings();
    }
}

void ScriptsMenu::reload_active(void* context, Widget&) { // 0x43359BC3
    static_cast<ScriptsMenu*>(context)->values_.reload_requested = 1;
}

void ScriptsMenu::selection_changed(void* context, Widget&) { // 0x433E1D52
    static_cast<ScriptsMenu*>(context)->update_selection();
}
void ScriptsMenu::script_selected(void* context, Widget&) {
    auto& self = *static_cast<ScriptsMenu*>(context);
    self.preset_target_ = false;
    self.update_selection();
}

void ScriptsMenu::startup_changed(void* context, Widget& source) { // 0x433A125F
    auto& self = *static_cast<ScriptsMenu*>(context);
    if (!static_cast<Checkbox&>(source).value)
        return;
    if (self.preset_target_ && self.presets_) {
        self.presets_->manager().set_selected_startup(self.startup_value_ != 0);
    } else {
        const auto records = self.manager_.records();
        const auto index = std::bit_cast<std::uint32_t>(self.list_->selected_item);
        if (self.values_.enabled && !self.list_->filtered_indices.empty() && index < records.size()) {
            records[index].startup = self.startup_value_;
            self.manager_.startup_changed();
        }
    }
    self.update_startup_selection();
}

void ScriptsMenu::load(void* context, Widget&) { // 0x43349FD6
    auto& self = *static_cast<ScriptsMenu*>(context);
    const auto sel = std::bit_cast<std::uint32_t>(self.list_->selected_item);
    if (self.list_->filtered_indices.empty() || sel >= self.list_->options.size())
        return;
    auto& option = self.list_->options[sel];
    const auto index = std::bit_cast<std::uint32_t>(option.value) & 0x7FFFFFFFu;
    const auto records = self.manager_.records();
    if (index >= records.size())
        return;
    if (self.manager_.load(index) && self.manager_.ready() &&
        self.manager_.loaded(records[index].name)) {
        option.value =
            std::bit_cast<std::int32_t>(std::bit_cast<std::uint32_t>(option.value) | 0x80000000u);
        hud::show_action_toast("Lua loaded", config_name_to_utf8(records[index].name));
    }
    self.update_selection();
}

void ScriptsMenu::unload(void* context, Widget&) { // 0x433D5B5F
    auto& self = *static_cast<ScriptsMenu*>(context);
    const auto sel = std::bit_cast<std::uint32_t>(self.list_->selected_item);
    if (self.list_->filtered_indices.empty() || sel >= self.list_->options.size())
        return;
    auto& option = self.list_->options[sel];
    const auto index = std::bit_cast<std::uint32_t>(option.value) & 0x7FFFFFFFu;
    if (index >= self.manager_.records().size())
        return;
    self.manager_.unload(index);
    option.value = std::int32_t(std::bit_cast<std::uint32_t>(option.value) & 0x7FFFFFFFu);
    self.update_selection();
}

void ScriptsMenu::open_folder(void* context, Widget&) {
    auto& self = *static_cast<ScriptsMenu*>(context);
    if (const auto dir = self.manager_.files_.current_directory()) {
        ShellExecuteW(nullptr, L"open", reinterpret_cast<const wchar_t*>(dir->c_str()),
                      nullptr, nullptr, SW_SHOWNORMAL);
    } else {
        wchar_t cwd[MAX_PATH]{};
        if (GetCurrentDirectoryW(MAX_PATH, cwd) > 0)
            ShellExecuteW(nullptr, L"open", cwd, nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void ScriptsMenu::open_editor(void* context, Widget&) {
    auto& self = *static_cast<ScriptsMenu*>(context);
    const auto records = self.manager_.records();
    const auto sel = std::bit_cast<std::uint32_t>(self.list_->selected_item);
    if (!self.list_->filtered_indices.empty() && sel < self.list_->options.size()) {
        const auto index =
            std::bit_cast<std::uint32_t>(self.list_->options[sel].value) & 0x7FFFFFFFu;
        if (index < records.size()) {
            hud::open_lua_editor(records[index].name, records[index].file_path, &self.manager_,
                                 index);
            return;
        }
    }
    hud::open_lua_editor(u"untitled.lua", u"", &self.manager_, UINT32_MAX);
}

void ScriptsMenu::load_cloud_code(void* context, Widget&) {
    auto& self = *static_cast<ScriptsMenu*>(context);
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
    if (code.empty())
        return;
    if (!self.manager_.load_cloud_code(code))
        return;
    hud::show_action_toast("Lua loaded", code);
    self.refresh();
    const auto name = config_name_from_utf8(code);
    const auto records = self.manager_.records();
    for (std::size_t i = 0; i < records.size(); ++i) {
        if (records[i].name == name) {
            self.list_->set_selection(static_cast<std::uint32_t>(i));
            break;
        }
    }
    self.update_selection();
}

void ScriptsMenu::save_to_cloud(void* context, Widget&) {
    auto& self = *static_cast<ScriptsMenu*>(context);
    std::string title;
    std::string source;
    if (!hud::get_lua_editor_content(title, source)) {
        const auto records = self.manager_.records();
        const auto sel = std::bit_cast<std::uint32_t>(self.list_->selected_item);
        if (!self.list_->filtered_indices.empty() && sel < self.list_->options.size()) {
            const auto index =
                std::bit_cast<std::uint32_t>(self.list_->options[sel].value) & 0x7FFFFFFFu;
            if (index < records.size()) {
                title = config_name_to_utf8(records[index].name);
                if (!records[index].file_path.empty()) {
                    const auto* wpath = reinterpret_cast<const wchar_t*>(records[index].file_path.c_str());
                    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (h != INVALID_HANDLE_VALUE) {
                        const DWORD sz = GetFileSize(h, nullptr);
                        if (sz > 0 && sz <= 256 * 1024) {
                            source.resize(sz);
                            DWORD got = 0;
                            if (!ReadFile(h, source.data(), sz, &got, nullptr))
                                source.clear();
                            else
                                source.resize(got);
                        }
                        CloseHandle(h);
                    }
                } else {
                    const auto bytes = script::load_cloud_script(title);
                    source.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                }
            }
        }
    }
    if (source.empty()) {
        std::string clip = read_text_clipboard();
        if (!clip.empty() && clip.rfind("LUA-", 0) != 0) {
            source = std::move(clip);
            title = "Cloud Script";
        }
    }
    if (source.empty())
        return;
    std::string out_code;
    if (script::save_cloud_script(title, source, out_code)) {
        self.refresh();
        self.update_selection();
        hud::show_action_toast("Lua saved to cloud", title, out_code);
    }
}

} // namespace skeet::ui
