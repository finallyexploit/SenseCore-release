#pragma once

#include <windows.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace crypto
{
    // RAII buffer that securely wipes memory on destruction or move.
    class secure_buffer
    {
    public:
        secure_buffer() = default;
        explicit secure_buffer(size_t size) : data_(size) {}
        ~secure_buffer() { clear(); }

        secure_buffer(const secure_buffer&) = delete;
        secure_buffer& operator=(const secure_buffer&) = delete;

        secure_buffer(secure_buffer&& other) noexcept : data_(std::move(other.data_))
        {
            other.data_.clear();
        }

        secure_buffer& operator=(secure_buffer&& other) noexcept
        {
            if (this != &other)
            {
                clear();
                data_ = std::move(other.data_);
                other.data_.clear();
            }
            return *this;
        }

        void resize(size_t n) { data_.resize(n); }
        uint8_t* data() noexcept { return data_.data(); }
        const uint8_t* data() const noexcept { return data_.data(); }
        size_t size() const noexcept { return data_.size(); }
        bool empty() const noexcept { return data_.empty(); }

        void clear() noexcept
        {
            if (!data_.empty())
            {
                SecureZeroMemory(data_.data(), data_.size());
                data_.clear();
                data_.shrink_to_fit();
            }
        }

    private:
        std::vector<uint8_t> data_;
    };

    std::array<uint8_t, 32> sha256(const uint8_t* data, size_t len);
    bool random_bytes(uint8_t* out, size_t len);

    std::string to_hex(const uint8_t* data, size_t len);
    std::vector<uint8_t> base64_decode(const std::string& input);

    // Verifies a raw 64-byte (r || s) ECDSA P-256 signature over `message`
    // using an uncompressed 64-byte (X || Y) public key.
    bool verify_ecdsa_p256(
        const std::array<uint8_t, 64>& pubkey_xy,
        const uint8_t* message,
        size_t message_len,
        const std::vector<uint8_t>& signature_rs);

    // Decrypts AES-256-GCM ciphertext in-memory into `out_plain`.
    bool aes_256_gcm_decrypt(
        const uint8_t* key_32,
        const uint8_t* iv_12,
        const uint8_t* tag_16,
        const uint8_t* aad,
        size_t aad_len,
        const uint8_t* ciphertext,
        size_t ciphertext_len,
        secure_buffer& out_plain);
}
