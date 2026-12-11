#pragma once

#include "security/crypto.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace net
{
    enum class build_channel
    {
        release = 0,
        beta    = 1
    };

    struct dynamic_product
    {
        std::string slug;
        std::string name;
        std::string version;
        std::string status_label;
        std::string accent_hex;
        std::string updated_at;
    };

    struct auth_result
    {
        bool ok = false;
        std::string error;
        std::string session_token;
        std::string username;
        std::string group_name;
        std::string avatar_url;
        std::string motd;
        int64_t build_epoch = 1;
        int64_t days_remaining = 0;
        int64_t session_ttl_sec = 0;
        bool beta_allowed = false;
        std::vector<dynamic_product> products;
    };

    struct payload_result
    {
        bool ok = false;
        std::string error;
        std::string launch_token;
        std::string watermark_id;
        crypto::secure_buffer module_bytes;
    };

    class api_client
    {
    public:
        auth_result authenticate(
            const std::string& username,
            const std::string& password,
            const std::string& hwid);

        payload_result fetch_payload(
            const std::string& session_token,
            const std::string& hwid,
            const std::string& product_slug,
            build_channel channel);

        void report_alert(
            const std::string& username,
            const std::string& hwid,
            const std::string& alert_type,
            const std::string& details);
    };
}
