#pragma once

#include <array>
#include <cstdint>

namespace config
{
    // Target forum/API domain (configure for your VDS + domain)
    inline constexpr wchar_t api_host[] = L"your.api.host";
    inline constexpr uint16_t api_port  = 443;

#if defined(SC_PRODUCTION)
    inline constexpr bool use_https = true;
#else
    inline constexpr bool use_https = false;
#endif

    // Set to false in production builds to enforce TLS SPKI pinning.
#if defined(SC_PRODUCTION)
    inline constexpr bool allow_unpinned_dev = false;
#else
    inline constexpr bool allow_unpinned_dev = true;
#endif

    // ECDSA response signing is independent of TLS and is always enforced in
    // this build. The private key lives only on the server.
    inline constexpr bool server_signing_enabled = true;

    // Loader semantic version sent during handshake
    inline constexpr char loader_version[] = "1.0.0";

    // Maximum allowed clock skew (seconds) for anti-replay timestamp check
    inline constexpr int64_t max_clock_skew_sec = 90;

    // SHA-256 of the server's DER SubjectPublicKeyInfo (SPKI) for TLS pinning.
    // Replace with your production certificate SPKI SHA-256 before release.
    inline constexpr std::array<uint8_t, 32> tls_spki_pin_sha256 = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

    // Uncompressed ECDSA P-256 public key (X || Y, 64 bytes) used to verify
    // signed API responses from the SenseCore backend.
    // Replace with the public key generated alongside your VDS server private key.
    inline constexpr std::array<uint8_t, 64> server_ecdsa_p256_pubkey = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
}
