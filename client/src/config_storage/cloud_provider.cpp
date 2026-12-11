#include "skeet/config_storage/config_provider.hpp"
#include "skeet/config_storage/named_storage.hpp"
#include "skeet/client/session_guard.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <chrono>
#include <array>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace skeet {
namespace {

constexpr std::array<std::uint8_t, 64> k_server_pubkey = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

struct WinHttpApi {
    HMODULE module = nullptr;
    decltype(&WinHttpOpen) open = nullptr;
    decltype(&WinHttpSetTimeouts) set_timeouts = nullptr;
    decltype(&WinHttpConnect) connect = nullptr;
    decltype(&WinHttpOpenRequest) open_request = nullptr;
    decltype(&WinHttpSendRequest) send_request = nullptr;
    decltype(&WinHttpReceiveResponse) receive_response = nullptr;
    decltype(&WinHttpQueryHeaders) query_headers = nullptr;
    decltype(&WinHttpQueryDataAvailable) query_data = nullptr;
    decltype(&WinHttpReadData) read_data = nullptr;
    decltype(&WinHttpCloseHandle) close_handle = nullptr;

    bool load() {
        if (module)
            return open != nullptr;
        module = LoadLibraryW(L"winhttp.dll");
        if (!module)
            return false;
        open = reinterpret_cast<decltype(&WinHttpOpen)>(GetProcAddress(module, "WinHttpOpen"));
        set_timeouts = reinterpret_cast<decltype(&WinHttpSetTimeouts)>(
            GetProcAddress(module, "WinHttpSetTimeouts"));
        connect = reinterpret_cast<decltype(&WinHttpConnect)>(
            GetProcAddress(module, "WinHttpConnect"));
        open_request = reinterpret_cast<decltype(&WinHttpOpenRequest)>(
            GetProcAddress(module, "WinHttpOpenRequest"));
        send_request = reinterpret_cast<decltype(&WinHttpSendRequest)>(
            GetProcAddress(module, "WinHttpSendRequest"));
        receive_response = reinterpret_cast<decltype(&WinHttpReceiveResponse)>(
            GetProcAddress(module, "WinHttpReceiveResponse"));
        query_headers = reinterpret_cast<decltype(&WinHttpQueryHeaders)>(
            GetProcAddress(module, "WinHttpQueryHeaders"));
        query_data = reinterpret_cast<decltype(&WinHttpQueryDataAvailable)>(
            GetProcAddress(module, "WinHttpQueryDataAvailable"));
        read_data = reinterpret_cast<decltype(&WinHttpReadData)>(
            GetProcAddress(module, "WinHttpReadData"));
        close_handle = reinterpret_cast<decltype(&WinHttpCloseHandle)>(
            GetProcAddress(module, "WinHttpCloseHandle"));
        return open && set_timeouts && connect && open_request && send_request &&
               receive_response && query_headers && query_data && read_data && close_handle;
    }
};

WinHttpApi& winhttp() {
    static WinHttpApi api;
    return api;
}

void append_utf8(std::string& out, unsigned int code) {
    if (code <= 0x7f)
        out.push_back(static_cast<char>(code));
    else if (code <= 0x7ff) {
        out.push_back(static_cast<char>(0xc0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    } else if (code <= 0xffff) {
        out.push_back(static_cast<char>(0xe0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xf0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    }
}

bool hex4(const std::string& text, std::size_t at, unsigned int& value) {
    if (at + 4 > text.size())
        return false;
    value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const char c = text[at + i];
        value <<= 4;
        if (c >= '0' && c <= '9')
            value |= static_cast<unsigned int>(c - '0');
        else if (c >= 'a' && c <= 'f')
            value |= static_cast<unsigned int>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            value |= static_cast<unsigned int>(c - 'A' + 10);
        else
            return false;
    }
    return true;
}

bool decode_string(const std::string& text, std::size_t quote, std::string& out) {
    out.clear();
    if (quote >= text.size() || text[quote] != '"')
        return false;
    for (std::size_t i = quote + 1; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '"')
            return true;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (++i >= text.size())
            return false;
        switch (text[i]) {
        case '"':
        case '\\':
        case '/':
            out.push_back(text[i]);
            break;
        case 'b':
            out.push_back('\b');
            break;
        case 'f':
            out.push_back('\f');
            break;
        case 'n':
            out.push_back('\n');
            break;
        case 'r':
            out.push_back('\r');
            break;
        case 't':
            out.push_back('\t');
            break;
        case 'u': {
            unsigned int first = 0;
            if (!hex4(text, i + 1, first))
                return false;
            i += 4;
            if (first >= 0xd800 && first <= 0xdbff && i + 6 < text.size() &&
                text[i + 1] == '\\' && text[i + 2] == 'u') {
                unsigned int second = 0;
                if (hex4(text, i + 3, second) && second >= 0xdc00 && second <= 0xdfff) {
                    first = 0x10000 + ((first - 0xd800) << 10) + (second - 0xdc00);
                    i += 6;
                }
            }
            append_utf8(out, first);
            break;
        }
        default:
            return false;
        }
    }
    return false;
}

std::string json_string(const std::string& object, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = object.find(needle);
    if (pos == std::string::npos)
        return {};
    pos += needle.size();
    while (pos < object.size() && (object[pos] == ' ' || object[pos] == '\t' ||
                                   object[pos] == '\r' || object[pos] == '\n'))
        ++pos;
    if (pos >= object.size() || object[pos] != ':')
        return {};
    ++pos;
    while (pos < object.size() && (object[pos] == ' ' || object[pos] == '\t' ||
                                   object[pos] == '\r' || object[pos] == '\n'))
        ++pos;
    std::string value;
    if (pos < object.size() && object[pos] == '"') {
        if (!decode_string(object, pos, value))
            return {};
        return value;
    }
    return {};
}

int json_int(const std::string& object, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = object.find(needle);
    if (pos == std::string::npos)
        return 0;
    pos += needle.size();
    while (pos < object.size() && (object[pos] == ' ' || object[pos] == '\t' ||
                                   object[pos] == '\r' || object[pos] == '\n'))
        ++pos;
    if (pos >= object.size() || object[pos] != ':')
        return 0;
    ++pos;
    while (pos < object.size() && (object[pos] == ' ' || object[pos] == '\t' ||
                                   object[pos] == '\r' || object[pos] == '\n'))
        ++pos;
    bool negative = false;
    if (pos < object.size() && object[pos] == '-') {
        negative = true;
        ++pos;
    }
    int value = 0;
    while (pos < object.size() && object[pos] >= '0' && object[pos] <= '9') {
        value = value * 10 + (object[pos] - '0');
        ++pos;
    }
    return negative ? -value : value;
}

std::size_t matching_brace(const std::string& text, std::size_t open) {
    if (open >= text.size() || text[open] != '{')
        return std::string::npos;
    int depth = 0;
    for (std::size_t i = open; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '"') {
            for (++i; i < text.size(); ++i) {
                if (text[i] == '\\')
                    ++i;
                else if (text[i] == '"')
                    break;
            }
            continue;
        }
        if (c == '{')
            ++depth;
        else if (c == '}' && --depth == 0)
            return i;
    }
    return std::string::npos;
}

bool verify_cloud_signature(const std::string& body, const std::string& signature_b64);

bool http_post(const std::string& host, unsigned short port, bool https, const char* path,
               const std::string& body, std::string& response, std::string& signature) {
    auto& api = winhttp();
    if (!api.load() || host.empty())
        return false;
    const std::wstring wide_host(host.begin(), host.end());
    const std::wstring wide_path(path, path + std::strlen(path));
    HINTERNET session = api.open(L"SenseCore-Cloud/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        return false;
    api.set_timeouts(session, 2000, 2000, 4000, 4000);
    const unsigned short effective_port = port ? port : (https ? 443 : 80);
    HINTERNET connect = api.connect(session, wide_host.c_str(), effective_port, 0);
    if (!connect) {
        api.close_handle(session);
        return false;
    }
    const DWORD flags = https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = api.open_request(connect, L"POST", wide_path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request) {
        api.close_handle(connect);
        api.close_handle(session);
        return false;
    }
    const wchar_t* headers = L"Content-Type: application/json\r\n";
    const DWORD body_size = static_cast<DWORD>(body.size());
    bool ok = api.send_request(request, headers, static_cast<DWORD>(-1L),
                               const_cast<char*>(body.data()), body_size, body_size, 0) &&
              api.receive_response(request, nullptr);
    DWORD status = 0;
    DWORD status_size = sizeof(status);
    if (ok)
        ok = api.query_headers(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                               nullptr, &status, &status_size, nullptr) &&
             status == 200;
    if (ok) {
        wchar_t signature_w[256]{};
        DWORD signature_size = sizeof(signature_w);
        if (api.query_headers(request, WINHTTP_QUERY_CUSTOM,
                              const_cast<wchar_t*>(L"X-SenseCore-Sig"), signature_w,
                              &signature_size, nullptr)) {
            const int utf8 = WideCharToMultiByte(CP_UTF8, 0, signature_w, -1, nullptr, 0, nullptr,
                                                 nullptr);
            if (utf8 > 1) {
                signature.resize(static_cast<std::size_t>(utf8 - 1));
                WideCharToMultiByte(CP_UTF8, 0, signature_w, -1, signature.data(), utf8, nullptr,
                                    nullptr);
            }
        }
    }
    if (ok) {
        response.clear();
        for (;;) {
            DWORD available = 0;
            if (!api.query_data(request, &available) || available == 0)
                break;
            const std::size_t offset = response.size();
            response.resize(offset + available);
            DWORD read = 0;
            if (!api.read_data(request, response.data() + offset, available, &read) || read == 0) {
                response.resize(offset);
                break;
            }
            response.resize(offset + read);
            if (response.size() > 8 * 1024 * 1024)
                break;
        }
    }
    api.close_handle(request);
    api.close_handle(connect);
    api.close_handle(session);
    return ok;
}

std::string base64_encode(std::span<const std::byte> data) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < data.size(); i += 3) {
        const unsigned a = std::to_integer<unsigned>(data[i]);
        const unsigned b = i + 1 < data.size() ? std::to_integer<unsigned>(data[i + 1]) : 0u;
        const unsigned c = i + 2 < data.size() ? std::to_integer<unsigned>(data[i + 2]) : 0u;
        out.push_back(alphabet[a >> 2]);
        out.push_back(alphabet[((a & 3u) << 4) | (b >> 4)]);
        out.push_back(i + 1 < data.size() ? alphabet[((b & 15u) << 2) | (c >> 6)] : '=');
        out.push_back(i + 2 < data.size() ? alphabet[c & 63u] : '=');
    }
    return out;
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char ch : text) {
        if (ch == '"' || ch == '\\') {
            out.push_back('\\');
            out.push_back(ch);
        } else if (ch == '\n') {
            out += "\\n";
        } else if (ch == '\r') {
            out += "\\r";
        } else if (ch == '\t') {
            out += "\\t";
        } else if (static_cast<unsigned char>(ch) >= 0x20) {
            out.push_back(ch);
        }
    }
    return out;
}

std::vector<std::byte> base64_decode(std::string_view text) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::array<int, 256> table{};
    table.fill(-1);
    for (int i = 0; i < 64; ++i)
        table[static_cast<unsigned char>(alphabet[i])] = i;
    std::vector<std::byte> output;
    output.reserve(text.size() * 3 / 4);
    std::uint32_t value = 0;
    int bits = -8;
    for (const char c : text) {
        if (c == '=')
            break;
        const int decoded = table[static_cast<unsigned char>(c)];
        if (decoded < 0)
            continue;
        value = ((value << 6) | static_cast<std::uint32_t>(decoded)) & 0x00ffffffu;
        bits += 6;
        if (bits >= 0) {
            output.push_back(static_cast<std::byte>((value >> bits) & 0xffu));
            bits -= 8;
        }
    }
    return output;
}

struct BcryptApi {
    HMODULE module = nullptr;
    decltype(&BCryptOpenAlgorithmProvider) open = nullptr;
    decltype(&BCryptCloseAlgorithmProvider) close = nullptr;
    decltype(&BCryptCreateHash) create_hash = nullptr;
    decltype(&BCryptHashData) hash_data = nullptr;
    decltype(&BCryptFinishHash) finish_hash = nullptr;
    decltype(&BCryptDestroyHash) destroy_hash = nullptr;
    decltype(&BCryptImportKeyPair) import_key = nullptr;
    decltype(&BCryptVerifySignature) verify = nullptr;
    decltype(&BCryptDestroyKey) destroy_key = nullptr;

    bool load() {
        if (module)
            return open != nullptr;
        module = LoadLibraryW(L"bcrypt.dll");
        if (!module)
            return false;
        open = reinterpret_cast<decltype(&BCryptOpenAlgorithmProvider)>(
            GetProcAddress(module, "BCryptOpenAlgorithmProvider"));
        close = reinterpret_cast<decltype(&BCryptCloseAlgorithmProvider)>(
            GetProcAddress(module, "BCryptCloseAlgorithmProvider"));
        create_hash = reinterpret_cast<decltype(&BCryptCreateHash)>(
            GetProcAddress(module, "BCryptCreateHash"));
        hash_data = reinterpret_cast<decltype(&BCryptHashData)>(
            GetProcAddress(module, "BCryptHashData"));
        finish_hash = reinterpret_cast<decltype(&BCryptFinishHash)>(
            GetProcAddress(module, "BCryptFinishHash"));
        destroy_hash = reinterpret_cast<decltype(&BCryptDestroyHash)>(
            GetProcAddress(module, "BCryptDestroyHash"));
        import_key = reinterpret_cast<decltype(&BCryptImportKeyPair)>(
            GetProcAddress(module, "BCryptImportKeyPair"));
        verify = reinterpret_cast<decltype(&BCryptVerifySignature)>(
            GetProcAddress(module, "BCryptVerifySignature"));
        destroy_key = reinterpret_cast<decltype(&BCryptDestroyKey)>(
            GetProcAddress(module, "BCryptDestroyKey"));
        return open && close && create_hash && hash_data && finish_hash && destroy_hash &&
               import_key && verify && destroy_key;
    }
};

BcryptApi& bcrypt_api() {
    static BcryptApi api;
    return api;
}

bool verify_cloud_signature(const std::string& body, const std::string& signature_b64) {
    auto& api = bcrypt_api();
    if (!api.load())
        return false;
    const auto signature = base64_decode(signature_b64);
    if (signature.size() != 64)
        return false;

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_ALG_HANDLE ecc_algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    unsigned char digest[32]{};
    bool ok = false;
    NTSTATUS st_open = -1, st_ecc = -1, st_hash = -1, st_data = -1, st_finish = -1,
             st_import = -1, st_verify = -1;
    st_open = api.open(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (st_open >= 0)
        st_hash = api.create_hash(algorithm, &hash, nullptr, 0, nullptr, 0, 0);
    if (st_hash >= 0)
        st_data = api.hash_data(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(body.data())),
                                static_cast<ULONG>(body.size()), 0);
    if (st_data >= 0)
        st_finish = api.finish_hash(hash, digest, sizeof(digest), 0);
    if (st_finish >= 0)
        st_ecc = api.open(&ecc_algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
    if (st_ecc >= 0) {
        struct PublicBlob {
            BCRYPT_ECCKEY_BLOB header;
            unsigned char xy[64];
        } blob{};
        blob.header.dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
        blob.header.cbKey = 32;
        std::memcpy(blob.xy, k_server_pubkey.data(), k_server_pubkey.size());
        st_import = api.import_key(ecc_algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key,
                                   reinterpret_cast<PUCHAR>(&blob), sizeof(blob), 0);
        if (st_import >= 0)
            st_verify = api.verify(key, nullptr, digest, sizeof(digest),
                                   reinterpret_cast<PUCHAR>(const_cast<std::byte*>(signature.data())),
                                   static_cast<ULONG>(signature.size()), 0);
        ok = st_verify >= 0;
    }
    if (key)
        api.destroy_key(key);
    if (hash)
        api.destroy_hash(hash);
    if (ecc_algorithm)
        api.close(ecc_algorithm, 0);
    if (algorithm)
        api.close(algorithm, 0);
    return ok;
}

std::string item_label(const std::string& title, const std::string& code) {
    std::string short_title = title;
    if (short_title.size() > 44)
        short_title.resize(44);
    if (code.empty())
        return short_title;
    if (short_title.empty())
        return code;
    return short_title + "  [" + code + "]";
}

} // namespace

CloudConfigProvider::CloudConfigProvider(std::string kind) : kind_(std::move(kind)) {}
CloudConfigProvider::~CloudConfigProvider() = default;

bool CloudConfigProvider::available() const noexcept {
    const auto credentials = client::current_credentials();
    return credentials.valid && credentials.host[0] != '\0';
}

std::vector<NamedConfigRecord> CloudConfigProvider::list_configs() {
    items_.clear();
    std::vector<NamedConfigRecord> records;
    const auto credentials = client::current_credentials();
    if (!credentials.valid)
        return records;

    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    const std::string body = std::string("{\"session_token\":\"") + credentials.token +
                             "\",\"hwid\":\"" + credentials.hwid + "\",\"nonce\":\"cloud_list_" +
                             std::to_string(GetTickCount64()) + "\",\"timestamp\":" +
                             std::to_string(now) + "}";
    std::string response;
    std::string signature;
    if (!http_post(credentials.host, credentials.port, credentials.https, "/api/loader/cloud_list",
                   body, response, signature) ||
        !verify_cloud_signature(response, signature))
        return records;

    const std::size_t items_at = response.find("\"items\"");
    if (items_at == std::string::npos)
        return records;
    std::size_t pos = response.find('[', items_at);
    if (pos == std::string::npos)
        return records;
    for (++pos; pos < response.size();) {
        while (pos < response.size() &&
               (response[pos] == ' ' || response[pos] == ',' || response[pos] == '\r' ||
                response[pos] == '\n' || response[pos] == '\t'))
            ++pos;
        if (pos >= response.size() || response[pos] == ']')
            break;
        if (response[pos] != '{') {
            ++pos;
            continue;
        }
        const auto end = matching_brace(response, pos);
        if (end == std::string::npos)
            break;
        const std::string object = response.substr(pos, end - pos + 1);
        Item item;
        item.id = json_int(object, "id");
        item.kind = json_string(object, "kind");
        item.title = json_string(object, "title");
        item.code = json_string(object, "code");
        item.sha256 = json_string(object, "sha256");
        if ((kind_.empty() || item.kind == kind_) && !item.code.empty()) {
            NamedConfigRecord record;
            record.name = item_label(item.title, item.code);
            record.key = 0x1B;
            records.push_back(std::move(record));
            items_.push_back(std::move(item));
        }
        pos = end + 1;
    }
    return records;
}

std::string CloudConfigProvider::code_for_name(std::string_view name) const {
    const auto starts_with = [&](std::string_view prefix) {
        return name.size() >= prefix.size() && name.compare(0, prefix.size(), prefix) == 0;
    };
    if (starts_with("CFG-") || starts_with("LUA-"))
        return std::string(name.substr(0, 10));
    const auto open = name.rfind('[');
    const auto close = name.rfind(']');
    if (open != std::string_view::npos && close != std::string_view::npos && close > open + 1) {
        const auto code = name.substr(open + 1, close - open - 1);
        if ((code.size() == 10 && (code.compare(0, 4, "CFG-") == 0 ||
                                   code.compare(0, 4, "LUA-") == 0)))
            return std::string(code);
    }
    for (const auto& item : items_)
        if (!item.code.empty() && (item.code == name || item_label(item.title, item.code) == name))
            return item.code;
    return {};
}

ConfigBytes CloudConfigProvider::load_config(std::string_view name) {
    const auto credentials = client::current_credentials();
    if (!credentials.valid)
        return {};
    std::string code = code_for_name(name);
    if (code.empty())
        code = std::string(name);
    if (code.empty())
        return {};
    // Configs and Lua are separate namespaces; a CFG- code must never load
    // through the Lua tab and a LUA- code must never load as a config.
    const bool lua = kind_ == "lua";
    if (lua && code.rfind("LUA-", 0) != 0)
        return {};
    if (!lua && code.rfind("CFG-", 0) != 0)
        return {};
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    const std::string body = std::string("{\"session_token\":\"") + credentials.token +
                             "\",\"hwid\":\"" + credentials.hwid + "\",\"nonce\":\"cloud_get_" +
                             std::to_string(GetTickCount64()) + "\",\"code\":\"" + code +
                             "\",\"timestamp\":" + std::to_string(now) + "}";
    std::string response;
    std::string signature;
    if (!http_post(credentials.host, credentials.port, credentials.https, "/api/loader/cloud_get",
                   body, response, signature) ||
        !verify_cloud_signature(response, signature))
        return {};
    const auto encoded = json_string(response, "data_b64");
    if (encoded.empty())
        return {};
    auto bytes = base64_decode(encoded);
    if (!lua && bytes.size() >= 8) {
        std::string text;
        text.reserve(bytes.size());
        bool is_base64 = true;
        for (const auto b : bytes) {
            const auto ch = static_cast<unsigned char>(b);
            if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                (ch >= '0' && ch <= '9') || ch == '+' || ch == '/' || ch == '=') {
                text.push_back(static_cast<char>(ch));
            } else if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
                continue;
            } else {
                is_base64 = false;
                break;
            }
        }
        if (is_base64 && text.size() >= 8) {
            auto decoded = base64_decode(text);
            if (!decoded.empty())
                return decoded;
        }
    }
    return bytes;
}

bool CloudConfigProvider::save_config(std::string_view name, std::span<const std::byte> data,
                                      std::uint8_t) {
    std::string ignored_code;
    return save_config_with_code(name, data, ignored_code);
}

bool CloudConfigProvider::save_config_with_code(std::string_view name,
                                                std::span<const std::byte> data,
                                                std::string& out_code) {
    out_code.clear();
    const auto credentials = client::current_credentials();
    if (!credentials.valid || data.empty())
        return false;

    std::string code = code_for_name(name);
    std::string title(name);
    if (const auto bracket = title.rfind("  ["); bracket != std::string::npos)
        title.resize(bracket);
    while (!title.empty() && title.back() == ' ')
        title.pop_back();
    if (title.empty())
        title = kind_ == "lua" ? "Cloud Script" : "Cloud Config";

    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    const std::string encoded = base64_encode(data);
    const std::string body =
        std::string("{\"session_token\":\"") + credentials.token +
        "\",\"hwid\":\"" + credentials.hwid +
        "\",\"nonce\":\"cloud_save_" + std::to_string(GetTickCount64()) +
        "\",\"kind\":\"" + (kind_ == "lua" ? "lua" : "cfg") +
        "\",\"title\":\"" + json_escape(title) +
        "\",\"code\":\"" + json_escape(code) +
        "\",\"data_b64\":\"" + encoded +
        "\",\"timestamp\":" + std::to_string(now) + "}";

    std::string response;
    std::string signature;
    if (!http_post(credentials.host, credentials.port, credentials.https, "/api/loader/cloud_save",
                   body, response, signature) ||
        !verify_cloud_signature(response, signature))
        return false;
    out_code = json_string(response, "code");
    return !out_code.empty();
}

} // namespace skeet
