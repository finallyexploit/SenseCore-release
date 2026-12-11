#pragma once
#include "skeet/config_storage/storage.hpp"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace skeet {

struct NamedConfigRecord;

// Abstract storage provider for named presets.
// Local implementations store individual .cfg files; future cloud backends
// implement this same interface without changing ConfigPresetsManager or UI.
class ConfigPresetProvider {
public:
    virtual ~ConfigPresetProvider() = default;
    virtual std::string_view provider_id() const noexcept = 0;
    virtual bool is_cloud_backed() const noexcept {
        return false;
    }
    // Cloud code bound to a listed label, empty for local providers.
    virtual std::string code_for_name(std::string_view) const {
        return {};
    }
    virtual std::vector<NamedConfigRecord> list_configs() = 0;
    virtual ConfigBytes load_config(std::string_view name) = 0;
    virtual bool save_config(std::string_view name, std::span<const std::byte> data,
                             std::uint8_t key) = 0;
    virtual bool delete_config(std::string_view name) = 0;
};

// Local .cfg file provider storing presets in <Documents>\SkeetLess\*.cfg.
class LocalCfgConfigProvider final : public ConfigPresetProvider {
public:
    LocalCfgConfigProvider() = default;
    explicit LocalCfgConfigProvider(std::u16string directory_override) noexcept
        : directory_override_(std::move(directory_override)) {}

    std::string_view provider_id() const noexcept override {
        return "local_cfg";
    }
    std::vector<NamedConfigRecord> list_configs() override;
    ConfigBytes load_config(std::string_view name) override;
    bool save_config(std::string_view name, std::span<const std::byte> data,
                     std::uint8_t key) override;
    bool delete_config(std::string_view name) override;

    std::u16string resolved_directory() const;

private:
    std::u16string directory_override_;
};

// Sketch / extension point for future cloud preset synchronization.
struct CloudConfigEndpoint {
    std::string base_url;
    std::string auth_token;
    std::string user_id;
};

class CloudConfigProviderStub : public ConfigPresetProvider {
public:
    explicit CloudConfigProviderStub(CloudConfigEndpoint endpoint) noexcept
        : endpoint_(std::move(endpoint)) {}

    std::string_view provider_id() const noexcept override {
        return "cloud";
    }
    bool is_cloud_backed() const noexcept override {
        return true;
    }
    const CloudConfigEndpoint& endpoint() const noexcept {
        return endpoint_;
    }

protected:
    CloudConfigEndpoint endpoint_;
};

// Live SenseCore cloud backend. Items are fetched from the loader API with the
// in-game session token and HWID; nothing is cached on disk.
class CloudConfigProvider final : public ConfigPresetProvider {
public:
    explicit CloudConfigProvider(std::string kind = "cfg");
    ~CloudConfigProvider() override;

    std::string_view provider_id() const noexcept override {
        return "cloud";
    }
    bool is_cloud_backed() const noexcept override {
        return true;
    }
    std::vector<NamedConfigRecord> list_configs() override;
    ConfigBytes load_config(std::string_view name) override;
    bool save_config(std::string_view name, std::span<const std::byte> data,
                     std::uint8_t key) override;
    bool save_config_with_code(std::string_view name, std::span<const std::byte> data,
                               std::string& out_code);
    bool delete_config(std::string_view) override {
        return false;
    }
    // "CFG-XXXXXX" / "LUA-XXXXXX" for a listed label, empty if unknown.
    std::string code_for_name(std::string_view name) const override;
    bool available() const noexcept;

private:
    struct Item {
        int id = 0;
        std::string kind;
        std::string title;
        std::string code;
        std::string sha256;
    };
    std::vector<Item> items_;
    std::string kind_;
};

} // namespace skeet
