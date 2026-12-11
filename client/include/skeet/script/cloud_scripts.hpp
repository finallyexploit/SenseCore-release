#pragma once
#include "skeet/config_storage/storage.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace skeet::script {
struct CloudScriptRecord {
    std::u16string name;
    std::string code;
};

// Cloud Lua scripts are listed with the same loader session used by presets.
bool cloud_scripts_available();
std::vector<CloudScriptRecord> list_cloud_scripts();
std::string cloud_script_code(std::string_view name);
ConfigBytes load_cloud_script(std::string_view name);
ConfigBytes load_cloud_script_code(std::string_view code);
bool save_cloud_script(std::string_view name, std::string_view source, std::string& out_code);
} // namespace skeet::script
