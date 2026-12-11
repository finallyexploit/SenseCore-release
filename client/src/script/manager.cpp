#include "skeet/script/manager.hpp"
#include "skeet/script/ui.hpp"
#include "skeet/script/cloud_scripts.hpp"
#include "skeet/config_storage/presets.hpp"
#include <algorithm>
#include <stdexcept>

namespace skeet::script {
ScriptManager::ScriptManager(Bridge& bridge, ShutdownState& shutdown, UiBindings& ui,
                             ScriptRuntime& runtime, std::span<BuiltinModule> builtins,
                             ScriptFileSystem& files, SettingsStateBinding settings,
                             SettingsPersistence* persistence) noexcept
    : bridge_(bridge), shutdown_(shutdown), ui_(ui), runtime_(runtime), builtins_(builtins),
      files_(files), settings_(settings), persistence_(persistence) {
    runtime_.builtins = builtins_;
    runtime_.ui_bindings = &ui_;
    shutdown_.ui = &ui_;
}
bool ScriptManager::ready() const noexcept {
    return bridge_.state != nullptr;
}
bool ScriptManager::loaded(std::u16string_view name) const {
    return script_is_loaded(name, builtins_, loaded_files_);
}
void ScriptManager::refresh() {
    auto discovered = discover_scripts(builtins_, files_, settings_.get());
    if (cloud_scripts_available()) {
        // With a live loader session the Lua tab is cloud-only; builtins stay.
        std::erase_if(discovered,
                      [](const ScriptRecord& record) { return !record.file_path.empty(); });
        for (auto& cloud : list_cloud_scripts()) {
            ScriptRecord record;
            record.name = std::move(cloud.name);
            discovered.push_back(std::move(record));
        }
        for (const auto& loaded : cloud_sources_) {
            if (loaded.first.rfind("LUA-", 0) != 0)
                continue;
            const auto name = config_name_from_utf8(loaded.first);
            const auto found = std::find_if(discovered.begin(), discovered.end(),
                                            [&](const ScriptRecord& record) {
                                                return record.name == name;
                                            });
            if (found == discovered.end()) {
                ScriptRecord record;
                record.name = name;
                discovered.push_back(std::move(record));
            }
        }
    }
    records_ = std::move(discovered);
}
bool ScriptManager::load_cloud_code(std::string_view code) {
    if (code.size() != 10 || code.rfind("LUA-", 0) != 0)
        return false;
    auto bytes = load_cloud_script_code(code);
    if (bytes.empty())
        return false;
    const std::string key(code);
    cloud_sources_[key] = std::move(bytes);
    return load_name(config_name_from_utf8(key));
}
void ScriptManager::startup_changed() {
    auto* settings = settings_.get();
    if (!settings)
        return;
    settings->script_hashes = startup_script_hashes(records_);
    (void)persist_settings();
}
bool ScriptManager::persist_settings() {
    if (!persistence_)
        throw std::logic_error("Script settings persistence is not bound");
    return persistence_->persist(0, 0);
}
ConfigBytes ScriptManager::save_ui_values() const {
    return save_script_ui_values(ui_);
}
void ScriptManager::restore_ui_values(std::span<const std::byte> bytes) {
    restore_script_ui_values(ui_, bytes, preserve_hotkey_toggle);
}
void ScriptManager::shutdown() {
    notify_shutdown(bridge_);
    destroy_runtime(shutdown_);
}
void ScriptManager::initialize() { //4335BBBF
    notify_shutdown(bridge_);
    const auto saved = save_ui_values();
    destroy_runtime(shutdown_);
    initialize_modules(loaded_files_);
    if (ready())
        restore_ui_values(saved);
}
bool ScriptManager::load(std::size_t index) {
    return index < records_.size() && load_name(records_[index].name);
}
bool ScriptManager::unload(std::size_t index) {
    return index < records_.size() && unload_name(records_[index].name);
}
} // namespace skeet::script
