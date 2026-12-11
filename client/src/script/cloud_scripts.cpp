#include "skeet/script/cloud_scripts.hpp"
#include "skeet/config_storage/config_provider.hpp"
#include "skeet/config_storage/presets.hpp"
#include <utility>

namespace skeet::script {
namespace {
CloudConfigProvider& lua_provider() {
    static CloudConfigProvider provider("lua");
    return provider;
}
} // namespace

bool cloud_scripts_available() {
    return lua_provider().available();
}

std::vector<CloudScriptRecord> list_cloud_scripts() {
    std::vector<CloudScriptRecord> result;
    for (const auto& record : lua_provider().list_configs()) {
        CloudScriptRecord entry;
        entry.name = config_name_from_utf8(record.name);
        entry.code = lua_provider().code_for_name(record.name);
        result.push_back(std::move(entry));
    }
    return result;
}

std::string cloud_script_code(std::string_view name) {
    return lua_provider().code_for_name(name);
}

ConfigBytes load_cloud_script(std::string_view name) {
    return lua_provider().load_config(name);
}

ConfigBytes load_cloud_script_code(std::string_view code) {
    return lua_provider().load_config(code);
}

bool save_cloud_script(std::string_view name, std::string_view source, std::string& out_code) {
    const auto bytes = std::as_bytes(std::span<const char>(source.data(), source.size()));
    return lua_provider().save_config_with_code(name, bytes, out_code);
}
} // namespace skeet::script
