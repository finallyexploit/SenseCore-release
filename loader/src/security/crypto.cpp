#include "security/crypto.hpp"
#include "security/vmp.hpp"

#include <bcrypt.h>
#include <wincrypt.h>

#include <cstring>

namespace crypto
{
    namespace
    {
        struct alg_handle
        {
            BCRYPT_ALG_HANDLE h = nullptr;
            ~alg_handle() { if (h) BCryptCloseAlgorithmProvider(h, 0); }
        };

        struct hash_handle
        {
            BCRYPT_HASH_HANDLE h = nullptr;
            ~hash_handle() { if (h) BCryptDestroyHash(h); }
        };

        struct key_handle
        {
            BCRYPT_KEY_HANDLE h = nullptr;
            ~key_handle() { if (h) BCryptDestroyKey(h); }
        };
    }

    std::array<uint8_t, 32> sha256(const uint8_t* data, size_t len)
    {
        std::array<uint8_t, 32> digest{};
        alg_handle alg;
        if (BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
            return digest;

        hash_handle hash;
        if (BCryptCreateHash(alg.h, &hash.h, nullptr, 0, nullptr, 0, 0) < 0)
            return digest;

        if (len > 0 && BCryptHashData(hash.h, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0) < 0)
            return digest;

        BCryptFinishHash(hash.h, digest.data(), static_cast<ULONG>(digest.size()), 0);
        return digest;
    }

    bool random_bytes(uint8_t* out, size_t len)
    {
        return BCryptGenRandom(nullptr, out, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
    }

    std::string to_hex(const uint8_t* data, size_t len)
    {
        static constexpr char hex[] = "0123456789abcdef";
        std::string out;
        out.reserve(len * 2);
        for (size_t i = 0; i < len; ++i)
        {
            out.push_back(hex[(data[i] >> 4) & 0x0F]);
            out.push_back(hex[data[i] & 0x0F]);
        }
        return out;
    }

    std::vector<uint8_t> base64_decode(const std::string& input)
    {
        if (input.empty())
            return {};

        DWORD out_len = 0;
        if (!CryptStringToBinaryA(input.c_str(), static_cast<DWORD>(input.size()),
                                   CRYPT_STRING_BASE64, nullptr, &out_len, nullptr, nullptr))
            return {};

        std::vector<uint8_t> out(out_len);
        if (!CryptStringToBinaryA(input.c_str(), static_cast<DWORD>(input.size()),
                                   CRYPT_STRING_BASE64, out.data(), &out_len, nullptr, nullptr))
            return {};

        out.resize(out_len);
        return out;
    }

    bool verify_ecdsa_p256(
        const std::array<uint8_t, 64>& pubkey_xy,
        const uint8_t* message,
        size_t message_len,
        const std::vector<uint8_t>& signature_rs)
    {
        VMP_ULTRA("crypto::verify_ecdsa_p256");

        if (signature_rs.size() != 64)
        {
            VMP_END();
            return false;
        }

        const auto digest = sha256(message, message_len);

        alg_handle alg;
        if (BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) < 0)
        {
            VMP_END();
            return false;
        }

        struct ecc_pub_blob
        {
            BCRYPT_ECCKEY_BLOB header;
            uint8_t xy[64];
        } blob{};

        blob.header.dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
        blob.header.cbKey = 32;
        std::memcpy(blob.xy, pubkey_xy.data(), 64);

        key_handle key;
        if (BCryptImportKeyPair(alg.h, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key.h,
                                reinterpret_cast<PUCHAR>(&blob), sizeof(blob), 0) < 0)
        {
            VMP_END();
            return false;
        }

        const NTSTATUS st = BCryptVerifySignature(
            key.h, nullptr,
            const_cast<PUCHAR>(digest.data()), static_cast<ULONG>(digest.size()),
            const_cast<PUCHAR>(signature_rs.data()), static_cast<ULONG>(signature_rs.size()),
            0);

        VMP_END();
        return st >= 0;
    }

    bool aes_256_gcm_decrypt(
        const uint8_t* key_32,
        const uint8_t* iv_12,
        const uint8_t* tag_16,
        const uint8_t* aad,
        size_t aad_len,
        const uint8_t* ciphertext,
        size_t ciphertext_len,
        secure_buffer& out_plain)
    {
        VMP_ULTRA("crypto::aes_256_gcm_decrypt");

        alg_handle alg;
        if (BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0)
        {
            VMP_END();
            return false;
        }

        if (BCryptSetProperty(alg.h, BCRYPT_CHAINING_MODE,
                              reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                              sizeof(BCRYPT_CHAIN_MODE_GCM), 0) < 0)
        {
            VMP_END();
            return false;
        }

        key_handle key;
        if (BCryptGenerateSymmetricKey(alg.h, &key.h, nullptr, 0,
                                       const_cast<PUCHAR>(key_32), 32, 0) < 0)
        {
            VMP_END();
            return false;
        }

        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth_info;
        BCRYPT_INIT_AUTH_MODE_INFO(auth_info);
        auth_info.pbNonce = const_cast<PUCHAR>(iv_12);
        auth_info.cbNonce = 12;
        auth_info.pbTag = const_cast<PUCHAR>(tag_16);
        auth_info.cbTag = 16;
        auth_info.pbAuthData = aad_len ? const_cast<PUCHAR>(aad) : nullptr;
        auth_info.cbAuthData = static_cast<ULONG>(aad_len);

        out_plain.resize(ciphertext_len);
        ULONG written = 0;
        const NTSTATUS st = BCryptDecrypt(
            key.h,
            const_cast<PUCHAR>(ciphertext), static_cast<ULONG>(ciphertext_len),
            &auth_info, nullptr, 0,
            out_plain.data(), static_cast<ULONG>(out_plain.size()),
            &written, 0);

        if (st < 0)
        {
            out_plain.clear();
            VMP_END();
            return false;
        }

        out_plain.resize(written);
        VMP_END();
        return true;
    }
}
