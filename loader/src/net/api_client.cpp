#include "net/api_client.hpp"
#include "net/json_min.hpp"
#include "config.hpp"
#include "security/anti_debug.hpp"
#include "security/crypto.hpp"
#include "security/vmp.hpp"
#include "security/xorstr.hpp"

#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>

#include <chrono>
#include <cstring>
#include <vector>

namespace net
{
    namespace
    {
        struct winhttp_handle
        {
            HINTERNET h = nullptr;
            ~winhttp_handle() { if (h) WinHttpCloseHandle(h); }
        };

        int64_t unix_now()
        {
            return std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
        }

        std::string make_nonce()
        {
            uint8_t rnd[16]{};
            crypto::random_bytes(rnd, sizeof(rnd));
            return crypto::to_hex(rnd, sizeof(rnd));
        }

        bool verify_server_cert_pin(HINTERNET request)
        {
            VMP_ULTRA("net::verify_server_cert_pin");

            if constexpr (!config::use_https || config::allow_unpinned_dev)
            {
                VMP_END();
                return true;
            }

            PCCERT_CONTEXT cert = nullptr;
            DWORD cert_len = sizeof(cert);
            if (!WinHttpQueryOption(request, WINHTTP_OPTION_SERVER_CERT_CONTEXT, &cert, &cert_len) || !cert)
            {
                VMP_END();
                return false;
            }

            DWORD spki_len = 0;
            CryptEncodeObjectEx(
                X509_ASN_ENCODING,
                X509_PUBLIC_KEY_INFO,
                &cert->pCertInfo->SubjectPublicKeyInfo,
                0, nullptr, nullptr, &spki_len);

            bool matched = false;
            if (spki_len > 0)
            {
                std::vector<uint8_t> spki(spki_len);
                if (CryptEncodeObjectEx(
                        X509_ASN_ENCODING,
                        X509_PUBLIC_KEY_INFO,
                        &cert->pCertInfo->SubjectPublicKeyInfo,
                        0, nullptr, spki.data(), &spki_len))
                {
                    const auto digest = crypto::sha256(spki.data(), spki.size());
                    matched = (std::memcmp(digest.data(), config::tls_spki_pin_sha256.data(), 32) == 0);
                }
            }

            CertFreeCertificateContext(cert);
            VMP_END();
            return matched;
        }

        bool http_request(
            const wchar_t* method,
            const wchar_t* path,
            const std::string& body,
            std::string& out_response,
            std::string& out_sig_b64,
            std::string& out_error)
        {
            VMP_MUTATE("net::http_request");

            const auto ua = XORWSTR(L"SenseCore-Loader/1.0");
            winhttp_handle session{ WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0) };
            if (!session.h)
            {
                out_error = XORSTR("Network session init failed").str();
                VMP_END();
                return false;
            }

            WinHttpSetTimeouts(session.h, 5000, 5000, 10000, 15000);

            winhttp_handle connect{ WinHttpConnect(session.h, config::api_host, config::api_port, 0) };
            if (!connect.h)
            {
                out_error = XORSTR("Cannot reach server").str();
                VMP_END();
                return false;
            }

            const DWORD flags = config::use_https ? WINHTTP_FLAG_SECURE : 0;
            winhttp_handle request{ WinHttpOpenRequest(connect.h, method, path, nullptr,
                                                       WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags) };
            if (!request.h)
            {
                out_error = XORSTR("Request creation failed").str();
                VMP_END();
                return false;
            }

            const auto headers = XORWSTR(L"Content-Type: application/json\r\nAccept: application/json\r\n");
            const BOOL sent = WinHttpSendRequest(
                request.h,
                headers.c_str(), static_cast<DWORD>(-1L),
                body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                static_cast<DWORD>(body.size()),
                static_cast<DWORD>(body.size()),
                0);

            if (!sent)
            {
                out_error = XORSTR("Connection failed (check TLS/network)").str();
                VMP_END();
                return false;
            }

            if (!verify_server_cert_pin(request.h))
            {
                out_error = XORSTR("TLS certificate pin mismatch").str();
                VMP_END();
                return false;
            }

            if (!WinHttpReceiveResponse(request.h, nullptr))
            {
                out_error = XORSTR("No response from server").str();
                VMP_END();
                return false;
            }

            DWORD status_code = 0;
            DWORD status_size = sizeof(status_code);
            WinHttpQueryHeaders(request.h,
                                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                nullptr,
                                &status_code, &status_size, nullptr);

            wchar_t sig_buf[256]{};
            DWORD sig_len = sizeof(sig_buf);
            const auto sig_hdr = XORWSTR(L"X-SenseCore-Sig");
            if (WinHttpQueryHeaders(request.h, WINHTTP_QUERY_CUSTOM, sig_hdr.c_str(), sig_buf, &sig_len, nullptr))
            {
                int utf8_len = WideCharToMultiByte(CP_UTF8, 0, sig_buf, -1, nullptr, 0, nullptr, nullptr);
                if (utf8_len > 1)
                {
                    out_sig_b64.resize(static_cast<size_t>(utf8_len - 1));
                    WideCharToMultiByte(CP_UTF8, 0, sig_buf, -1, out_sig_b64.data(), utf8_len, nullptr, nullptr);
                }
            }

            out_response.clear();
            DWORD available = 0;
            while (WinHttpQueryDataAvailable(request.h, &available) && available > 0)
            {
                std::string chunk(available, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request.h, chunk.data(), available, &read) || read == 0)
                    break;
                out_response.append(chunk.data(), read);
                if (out_response.size() > 32 * 1024 * 1024)
                    break;
            }

            if (status_code >= 500)
            {
                out_error = XORSTR("Server error").str();
                VMP_END();
                return false;
            }

            VMP_END();
            return true;
        }

        bool verify_signed_response(
            const std::string& response_body,
            const std::string& sig_b64,
            const std::string& expected_nonce,
            std::string& out_error)
        {
            VMP_ULTRA("net::verify_signed_response");

            std::string resp_nonce;
            int64_t resp_ts = 0;
            if (!json_min::get_string(response_body, XORSTR("nonce").str(), resp_nonce) || resp_nonce != expected_nonce)
            {
                out_error = XORSTR("Invalid response nonce").str();
                VMP_END();
                return false;
            }

            if (!json_min::get_int64(response_body, XORSTR("timestamp").str(), resp_ts))
            {
                out_error = XORSTR("Missing response timestamp").str();
                VMP_END();
                return false;
            }

            // Compare without std::abs: subtracting two arbitrary int64 values
            // can overflow and makes the skew check undefined.
            const int64_t now_ts = unix_now();
            const int64_t earliest = now_ts - config::max_clock_skew_sec;
            const int64_t latest = now_ts + config::max_clock_skew_sec;
            if (resp_ts < earliest || resp_ts > latest)
            {
                out_error = XORSTR("Clock skew / replay rejected").str();
                VMP_END();
                return false;
            }

            if (config::server_signing_enabled)
            {
                const auto sig_bytes = crypto::base64_decode(sig_b64);
                if (!crypto::verify_ecdsa_p256(
                        config::server_ecdsa_p256_pubkey,
                        reinterpret_cast<const uint8_t*>(response_body.data()),
                        response_body.size(),
                        sig_bytes))
                {
                    out_error = XORSTR("Server signature verification failed").str();
                    VMP_END();
                    return false;
                }
            }

            VMP_END();
            return true;
        }
    }

    void api_client::report_alert(
        const std::string& username,
        const std::string& hwid,
        const std::string& alert_type,
        const std::string& details)
    {
        std::string body = "{";
        body += "\"username\":\"" + json_min::escape(username) + "\",";
        body += "\"hwid\":\"" + json_min::escape(hwid) + "\",";
        body += "\"alert_type\":\"" + json_min::escape(alert_type) + "\",";
        body += "\"details\":\"" + json_min::escape(details) + "\"";
        body += "}";

        std::string resp, sig, err;
        const auto alert_path = XORWSTR(L"/api/loader/alert");
        http_request(XORWSTR(L"POST").c_str(), alert_path.c_str(), body, resp, sig, err);
    }

    auth_result api_client::authenticate(
        const std::string& username,
        const std::string& password,
        const std::string& hwid)
    {
        VMP_ULTRA("api_client::authenticate");
        auth_result res;

        const auto env = security::check_environment();
        if (env != security::integrity_status::ok)
        {
            report_alert(username, hwid, XORSTR("INTEGRITY_FAIL").str(),
                         "code=" + std::to_string(static_cast<int>(env)));
            res.error = XORSTR("Security integrity check failed").str();
            VMP_END();
            return res;
        }

        std::string ch_resp, ch_sig, ch_err;
        const auto ch_path = XORWSTR(L"/api/loader/challenge");
        if (!http_request(XORWSTR(L"GET").c_str(), ch_path.c_str(), "", ch_resp, ch_sig, ch_err))
        {
            res.error = ch_err;
            VMP_END();
            return res;
        }

        std::string challenge;
        json_min::get_string(ch_resp, XORSTR("challenge").str(), challenge);

        const std::string nonce = make_nonce();
        const int64_t ts = unix_now();

        std::string body = "{";
        body += "\"username\":\"" + json_min::escape(username) + "\",";
        body += "\"password\":\"" + json_min::escape(password) + "\",";
        body += "\"hwid\":\"" + json_min::escape(hwid) + "\",";
        body += "\"challenge\":\"" + json_min::escape(challenge) + "\",";
        body += "\"nonce\":\"" + nonce + "\",";
        body += "\"timestamp\":" + std::to_string(ts) + ",";
        body += "\"loader_version\":\"" + std::string(config::loader_version) + "\"";
        body += "}";

        std::string resp, sig, err;
        const auto auth_path = XORWSTR(L"/api/loader/auth");
        const bool ok_http = http_request(XORWSTR(L"POST").c_str(), auth_path.c_str(), body, resp, sig, err);
        SecureZeroMemory(body.data(), body.size());

        if (!ok_http)
        {
            res.error = err;
            VMP_END();
            return res;
        }

        bool authorized = false;
        if (!json_min::get_bool(resp, XORSTR("authorized").str(), authorized))
        {
            std::string server_err;
            if (json_min::get_string(resp, XORSTR("error").str(), server_err))
                res.error = server_err;
            else
                res.error = XORSTR("Malformed server response").str();
            VMP_END();
            return res;
        }

        if (!authorized)
        {
            json_min::get_string(resp, XORSTR("error").str(), res.error);
            if (res.error.empty())
                res.error = XORSTR("Authentication rejected").str();
            VMP_END();
            return res;
        }

        if (!verify_signed_response(resp, sig, nonce, res.error))
        {
            VMP_END();
            return res;
        }

        json_min::get_string(resp, XORSTR("session_token").str(), res.session_token);
        json_min::get_string(resp, XORSTR("username").str(), res.username);
        json_min::get_string(resp, XORSTR("group").str(), res.group_name);
        json_min::get_string(resp, XORSTR("avatar_url").str(), res.avatar_url);
        json_min::get_string(resp, XORSTR("motd").str(), res.motd);
        json_min::get_int64(resp, XORSTR("build_epoch").str(), res.build_epoch);
        json_min::get_int64(resp, XORSTR("days_remaining").str(), res.days_remaining);
        json_min::get_int64(resp, XORSTR("session_ttl_sec").str(), res.session_ttl_sec);
        json_min::get_bool(resp, XORSTR("beta_allowed").str(), res.beta_allowed);

        for (const auto& obj : json_min::get_object_array(resp, XORSTR("products").str()))
        {
            dynamic_product prod;
            json_min::get_string(obj, "slug", prod.slug);
            json_min::get_string(obj, "name", prod.name);
            json_min::get_string(obj, "version", prod.version);
            json_min::get_string(obj, "status_label", prod.status_label);
            json_min::get_string(obj, "accent_hex", prod.accent_hex);
            json_min::get_string(obj, "updated_at", prod.updated_at);
            if (!prod.slug.empty())
                res.products.push_back(std::move(prod));
        }

        res.ok = !res.session_token.empty();
        if (!res.ok && res.error.empty())
            res.error = XORSTR("Missing session token").str();

        VMP_END();
        return res;
    }

    payload_result api_client::fetch_payload(
        const std::string& session_token,
        const std::string& hwid,
        const std::string& product_slug,
        build_channel channel)
    {
        VMP_ULTRA("api_client::fetch_payload");
        payload_result res;

        const auto env = security::check_environment();
        if (env != security::integrity_status::ok)
        {
            report_alert("", hwid, XORSTR("INTEGRITY_FAIL_PAYLOAD").str(),
                         "code=" + std::to_string(static_cast<int>(env)));
            res.error = XORSTR("Security integrity check failed").str();
            VMP_END();
            return res;
        }

        const std::string nonce = make_nonce();
        const int64_t ts = unix_now();
        const std::string ch_str = (channel == build_channel::beta) ? XORSTR("beta").str() : XORSTR("release").str();

        std::string body = "{";
        body += "\"session_token\":\"" + json_min::escape(session_token) + "\",";
        body += "\"hwid\":\"" + json_min::escape(hwid) + "\",";
        body += "\"product_slug\":\"" + json_min::escape(product_slug) + "\",";
        body += "\"channel\":\"" + ch_str + "\",";
        body += "\"nonce\":\"" + nonce + "\",";
        body += "\"timestamp\":" + std::to_string(ts);
        body += "}";

        std::string resp, sig, err;
        const auto payload_path = XORWSTR(L"/api/loader/payload");
        if (!http_request(XORWSTR(L"POST").c_str(), payload_path.c_str(), body, resp, sig, err))
        {
            res.error = err;
            VMP_END();
            return res;
        }

        if (!verify_signed_response(resp, sig, nonce, res.error))
        {
            VMP_END();
            return res;
        }

        std::string key_b64, iv_b64, tag_b64, ct_b64, expected_sha256;
        json_min::get_string(resp, XORSTR("key_b64").str(), key_b64);
        json_min::get_string(resp, XORSTR("iv_b64").str(), iv_b64);
        json_min::get_string(resp, XORSTR("tag_b64").str(), tag_b64);
        json_min::get_string(resp, XORSTR("payload_b64").str(), ct_b64);
        json_min::get_string(resp, XORSTR("sha256").str(), expected_sha256);
        json_min::get_string(resp, XORSTR("launch_token").str(), res.launch_token);
        json_min::get_string(resp, XORSTR("watermark_id").str(), res.watermark_id);

        auto key = crypto::base64_decode(key_b64);
        auto iv  = crypto::base64_decode(iv_b64);
        auto tag = crypto::base64_decode(tag_b64);
        auto ct  = crypto::base64_decode(ct_b64);

        if (key.size() != 32 || iv.size() != 12 || tag.size() != 16 || ct.empty())
        {
            res.error = XORSTR("Invalid encrypted payload envelope").str();
            VMP_END();
            return res;
        }

        const bool dec_ok = crypto::aes_256_gcm_decrypt(
            key.data(), iv.data(), tag.data(),
            reinterpret_cast<const uint8_t*>(res.launch_token.data()), res.launch_token.size(),
            ct.data(), ct.size(),
            res.module_bytes);

        SecureZeroMemory(key.data(), key.size());
        SecureZeroMemory(ct.data(), ct.size());

        if (!dec_ok)
        {
            res.error = XORSTR("Payload decryption/authentication failed").str();
            VMP_END();
            return res;
        }

        // Fail closed: a response without a digest cannot be trusted, so an
        // empty sha256 field must abort the load instead of skipping the check.
        if (expected_sha256.size() != 64)
        {
            res.module_bytes.clear();
            res.error = XORSTR("Missing payload digest").str();
            VMP_END();
            return res;
        }

        const auto actual_sha = crypto::sha256(res.module_bytes.data(), res.module_bytes.size());
        if (crypto::to_hex(actual_sha.data(), actual_sha.size()) != expected_sha256)
        {
            res.module_bytes.clear();
            res.error = XORSTR("Payload SHA-256 verification failed").str();
            VMP_END();
            return res;
        }

        res.ok = true;
        VMP_END();
        return res;
    }
}
