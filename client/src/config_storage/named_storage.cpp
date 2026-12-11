#include "skeet/config_storage/presets.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include "skeet/config_storage/named_storage.hpp"
#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <stdexcept>

namespace skeet {
namespace {
std::uint32_t read32(std::span<const std::byte> bytes, std::size_t offset) {
    std::uint32_t result = 0;
    for (unsigned i = 0; i < 4; ++i)
        result |= std::to_integer<std::uint32_t>(bytes[offset + i]) << (i * 8);
    return result;
}
void append32(ConfigBytes& bytes, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes.push_back(std::byte((value >> (i * 8)) & 255));
}
bool read_block(std::span<const std::byte> bytes, std::size_t& cursor,
                std::span<const std::byte>& block) {
    if (cursor >= bytes.size() || bytes[cursor++] != std::byte{1})
        return false;
    if (bytes.size() - cursor < 4)
        return false;
    const auto size = read32(bytes, cursor);
    cursor += 4;
    if (size > bytes.size() - cursor)
        return false;
    block = bytes.subspan(cursor, size);
    cursor += size;
    return true;
}
bool read_record(std::span<const std::byte> bytes, std::size_t& cursor, NamedConfigRecord& record) {
    std::span<const std::byte> name, data;
    if (!read_block(bytes, cursor, name) || !read_block(bytes, cursor, data))
        return false;
    if (bytes.size() - cursor < 2 || bytes[cursor] != std::byte{3})
        return false;
    record.name.assign(reinterpret_cast<const char*>(name.data()), name.size());
    record.data.assign(data.begin(), data.end());
    record.key = std::to_integer<std::uint8_t>(bytes[cursor + 1]);
    cursor += 2;
    return true;
}
void append_block(ConfigBytes& bytes, std::span<const std::byte> data) {
    if (data.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error("Native named configuration block exceeds uint32");
    bytes.push_back(std::byte{1});
    append32(bytes, static_cast<std::uint32_t>(data.size()));
    bytes.insert(bytes.end(), data.begin(), data.end());
}
}

NamedConfigListing parse_named_config_container(std::span<const std::byte> bytes) {
    NamedConfigListing result;
    if (bytes.empty() || bytes.front() != std::byte{0xAF}) {
        result.malformed = true;
        return result;
    }
    std::size_t cursor = 1;
    while (cursor < bytes.size()) {
        NamedConfigRecord record;
        if (!read_record(bytes, cursor, record)) {
            result.malformed = true;
            break;
        }
        result.records.push_back(std::move(record));
    }
    return result;
}

// 433E00BE iterates the native map in bytewise ascending name order. Empty
// names and empty values remain valid map nodes but are omitted from the file.
ConfigBytes serialize_named_config_container(std::span<const NamedConfigRecord> records) {
    std::map<std::string, const NamedConfigRecord*, std::less<>> ordered;
    for (const auto& record : records)
        ordered.try_emplace(record.name, &record);
    ConfigBytes output{std::byte{0xAF}};
    for (const auto& [name, record] : ordered) {
        if (name.empty() || record->data.empty())
            continue;
        append_block(output, std::as_bytes(std::span(name.data(), name.size())));
        append_block(output, record->data);
        output.push_back(std::byte{3});
        output.push_back(std::byte(record->key));
    }
    return output;
}

std::vector<NamedConfigRecord> NamedConfigStore::list() {
    if (provider_)
        return provider_->list_configs();
    const auto bytes = backend_->read_container();
    if (!bytes)
        return {};
    auto listing = parse_named_config_container(*bytes);
    if (listing.malformed)
        backend_->remove_container();
    return std::move(listing.records);
}

ConfigBytes NamedConfigStore::load(std::string_view name) {
    if (provider_)
        return provider_->load_config(name);
    const auto bytes = backend_->read_container();
    if (!bytes)
        return {};
    if (bytes->empty() || bytes->front() != std::byte{0xAF}) {
        backend_->remove_container();
        return {};
    }
    std::size_t cursor = 1;
    while (cursor < bytes->size()) {
        NamedConfigRecord record;
        if (!read_record(*bytes, cursor, record)) {
            backend_->remove_container();
            return {};
        }
        if (record.name == name)
            return std::move(record.data);
    }
    return {};
}

void NamedConfigStore::save(std::string_view name, std::span<const std::byte> data,
                            std::uint8_t key) {
    name = name.substr(0, name.find('\0'));
    if (provider_) {
        (void)provider_->save_config(name, data, key);
        return;
    }
    std::map<std::string, NamedConfigRecord, std::less<>> entries;
    for (auto& record : list())
        entries.try_emplace(record.name, std::move(record));
    if (data.empty()) {
        entries.erase(std::string(name));
    } else {
        if (key != 0x1B) {
            for (const auto& [existing_name, record] : entries) {
                const std::string_view existing(existing_name);
                if (record.key == key && existing.substr(0, existing.find('\0')) != name) {
                    key = 0x1B;
                    break;
                }
            }
        }
        entries.insert_or_assign(
            std::string(name),
            NamedConfigRecord{std::string(name), ConfigBytes(data.begin(), data.end()), key});
    }
    if (entries.empty()) {
        backend_->remove_container();
        return;
    }
    std::vector<NamedConfigRecord> ordered;
    ordered.reserve(entries.size());
    for (auto& [_, record] : entries)
        ordered.push_back(std::move(record));
    backend_->write_container(serialize_named_config_container(ordered));
}

} // namespace skeet

#include <algorithm>
#include <array>
#include <cstring>

namespace skeet {
namespace {

constexpr std::array<std::byte, 4> cfg_magic{
    std::byte{'S'}, std::byte{'L'}, std::byte{'C'}, std::byte{'F'}};
constexpr std::uint8_t cfg_version = 1;
constexpr std::size_t cfg_header_size = 10; // 4 magic + 1 ver + 1 key + 4 payload_size

void write_u32_le(std::byte* dst, std::uint32_t v) noexcept {
    dst[0] = static_cast<std::byte>(v & 0xffu);
    dst[1] = static_cast<std::byte>((v >> 8) & 0xffu);
    dst[2] = static_cast<std::byte>((v >> 16) & 0xffu);
    dst[3] = static_cast<std::byte>((v >> 24) & 0xffu);
}

std::uint32_t read_u32_le(const std::byte* src) noexcept {
    return std::to_integer<std::uint32_t>(src[0]) |
           (std::to_integer<std::uint32_t>(src[1]) << 8) |
           (std::to_integer<std::uint32_t>(src[2]) << 16) |
           (std::to_integer<std::uint32_t>(src[3]) << 24);
}

bool is_safe_preset_name(std::string_view name) noexcept {
    if (name.empty() || name.size() > 64)
        return false;
    if (name == "." || name == "..")
        return false;
    for (const unsigned char ch : name) {
        if (ch < 32)
            return false;
        switch (ch) {
        case '<':
        case '>':
        case ':':
        case '"':
        case '/':
        case '\\':
        case '|':
        case '?':
        case '*':
            return false;
        default:
            break;
        }
    }
    return true;
}

bool ensure_directory_exists(const std::u16string& dir) noexcept {
    if (dir.empty())
        return false;
    const auto* wdir = reinterpret_cast<const wchar_t*>(dir.c_str());
    const DWORD attrs = GetFileAttributesW(wdir);
    if (attrs != INVALID_FILE_ATTRIBUTES)
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return CreateDirectoryW(wdir, nullptr) != FALSE || GetLastError() == ERROR_ALREADY_EXISTS;
}

bool read_cfg_file(const std::u16string& path, ConfigBytes& out_data, std::uint8_t& out_key) {
    HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(path.c_str()), GENERIC_READ,
                           FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;

    LARGE_INTEGER file_size{};
    if (!GetFileSizeEx(h, &file_size) || file_size.QuadPart < static_cast<LONGLONG>(cfg_header_size) ||
        file_size.QuadPart > 8 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }

    ConfigBytes raw(static_cast<std::size_t>(file_size.QuadPart));
    DWORD bytes_read = 0;
    const BOOL ok = ReadFile(h, raw.data(), static_cast<DWORD>(raw.size()), &bytes_read, nullptr);
    CloseHandle(h);
    if (!ok || bytes_read != raw.size())
        return false;

    if (!std::equal(cfg_magic.begin(), cfg_magic.end(), raw.begin()))
        return false;
    if (std::to_integer<std::uint8_t>(raw[4]) != cfg_version)
        return false;

    out_key = std::to_integer<std::uint8_t>(raw[5]);
    const std::uint32_t payload_size = read_u32_le(raw.data() + 6);
    if (payload_size == 0 || cfg_header_size + payload_size != raw.size())
        return false;

    out_data.assign(raw.begin() + cfg_header_size, raw.end());
    return true;
}

bool write_cfg_file(const std::u16string& path, std::span<const std::byte> data, std::uint8_t key) {
    if (data.empty() || data.size() > 8 * 1024 * 1024)
        return false;

    ConfigBytes raw(cfg_header_size + data.size());
    std::copy(cfg_magic.begin(), cfg_magic.end(), raw.begin());
    raw[4] = static_cast<std::byte>(cfg_version);
    raw[5] = static_cast<std::byte>(key);
    write_u32_le(raw.data() + 6, static_cast<std::uint32_t>(data.size()));
    std::memcpy(raw.data() + cfg_header_size, data.data(), data.size());

    const std::u16string tmp_path = path + u".tmp";
    HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(tmp_path.c_str()), GENERIC_WRITE, 0,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;

    DWORD written = 0;
    const BOOL write_ok =
        WriteFile(h, raw.data(), static_cast<DWORD>(raw.size()), &written, nullptr);
    CloseHandle(h);
    if (!write_ok || written != raw.size()) {
        DeleteFileW(reinterpret_cast<const wchar_t*>(tmp_path.c_str()));
        return false;
    }

    if (!MoveFileExW(reinterpret_cast<const wchar_t*>(tmp_path.c_str()),
                     reinterpret_cast<const wchar_t*>(path.c_str()),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(reinterpret_cast<const wchar_t*>(tmp_path.c_str()));
        return false;
    }
    return true;
}

std::u16string make_cfg_path(const std::u16string& dir, std::string_view name) {
    return dir + u"\\" + config_name_from_utf8(name) + u".cfg";
}

} // namespace

std::u16string LocalCfgConfigProvider::resolved_directory() const {
    if (!directory_override_.empty())
        return directory_override_;

    std::u16string base;
    wchar_t docs_path[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL | CSIDL_FLAG_CREATE, nullptr,
                                   SHGFP_TYPE_CURRENT, docs_path))) {
        base.assign(reinterpret_cast<const char16_t*>(docs_path));
    }
    if (base.empty())
        return {};
    while (!base.empty() && (base.back() == u'\\' || base.back() == u'/'))
        base.pop_back();
    base += u"\\SkeetLess";
    return base;
}

std::vector<NamedConfigRecord> LocalCfgConfigProvider::list_configs() {
    std::vector<NamedConfigRecord> records;
    const auto dir = resolved_directory();
    if (!ensure_directory_exists(dir))
        return records;

    const std::u16string pattern = dir + u"\\*.cfg";
    WIN32_FIND_DATAW find_data{};
    HANDLE find = FindFirstFileW(reinterpret_cast<const wchar_t*>(pattern.c_str()), &find_data);
    if (find == INVALID_HANDLE_VALUE)
        return records;

    do {
        if (find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        std::u16string_view filename(reinterpret_cast<const char16_t*>(find_data.cFileName));
        if (filename.size() <= 4)
            continue;
        const std::u16string_view stem = filename.substr(0, filename.size() - 4);
        const std::string utf8_name = config_name_to_utf8(stem);
        if (!is_safe_preset_name(utf8_name))
            continue;

        ConfigBytes data;
        std::uint8_t key = 0x1B;
        const std::u16string full_path = dir + u"\\" + std::u16string(filename);
        if (read_cfg_file(full_path, data, key))
            records.push_back({utf8_name, std::move(data), key});
    } while (FindNextFileW(find, &find_data));

    FindClose(find);
    std::sort(records.begin(), records.end(), [](const auto& a, const auto& b) {
        return a.name < b.name;
    });
    return records;
}

ConfigBytes LocalCfgConfigProvider::load_config(std::string_view name) {
    if (!is_safe_preset_name(name))
        return {};
    const auto dir = resolved_directory();
    if (dir.empty())
        return {};
    ConfigBytes data;
    std::uint8_t key = 0x1B;
    if (!read_cfg_file(make_cfg_path(dir, name), data, key))
        return {};
    return data;
}

bool LocalCfgConfigProvider::save_config(std::string_view name, std::span<const std::byte> data,
                                         std::uint8_t key) {
    if (!is_safe_preset_name(name))
        return false;
    if (data.empty())
        return delete_config(name);

    const auto dir = resolved_directory();
    if (!ensure_directory_exists(dir))
        return false;

    if (key != 0x1B) {
        const auto existing = list_configs();
        for (const auto& rec : existing) {
            if (rec.name != name && rec.key == key && !rec.data.empty()) {
                write_cfg_file(make_cfg_path(dir, rec.name), rec.data, 0x1B);
            }
        }
    }

    return write_cfg_file(make_cfg_path(dir, name), data, key);
}

bool LocalCfgConfigProvider::delete_config(std::string_view name) {
    if (!is_safe_preset_name(name))
        return false;
    const auto dir = resolved_directory();
    if (dir.empty())
        return false;
    const auto path = make_cfg_path(dir, name);
    return DeleteFileW(reinterpret_cast<const wchar_t*>(path.c_str())) != FALSE;
}

} // namespace skeet
