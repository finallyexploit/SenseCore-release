#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace security
{
    namespace detail
    {
        consteval uint32_t fnv1a_seed(const char* str, uint32_t seed)
        {
            uint32_t hash = 2166136261u ^ seed;
            while (*str)
            {
                hash ^= static_cast<uint8_t>(*str++);
                hash *= 16777619u;
            }
            return hash;
        }

        constexpr uint8_t key_byte(uint32_t seed, size_t idx)
        {
            uint32_t x = seed ^ static_cast<uint32_t>(idx * 0x9E3779B9u);
            x ^= x >> 16;
            x *= 0x85EBCA6Bu;
            x ^= x >> 13;
            return static_cast<uint8_t>((x & 0xFFu) | 0x01u);
        }
    }

    template <typename CharT, size_t N, uint32_t Seed>
    class xor_string
    {
    public:
        consteval explicit xor_string(const CharT (&plain)[N])
        {
            for (size_t i = 0; i < N; ++i)
                encrypted_[i] = static_cast<CharT>(plain[i] ^ static_cast<CharT>(detail::key_byte(Seed, i)));
        }

        class decrypted_guard
        {
        public:
            explicit decrypted_guard(const std::array<CharT, N>& enc)
            {
                for (size_t i = 0; i < N; ++i)
                    buf_[i] = static_cast<CharT>(enc[i] ^ static_cast<CharT>(detail::key_byte(Seed, i)));
            }

            ~decrypted_guard()
            {
                SecureZeroMemory(buf_.data(), sizeof(buf_));
            }

            decrypted_guard(const decrypted_guard&) = delete;
            decrypted_guard& operator=(const decrypted_guard&) = delete;

            const CharT* c_str() const noexcept { return buf_.data(); }
            std::basic_string<CharT> str() const { return std::basic_string<CharT>(buf_.data()); }

        private:
            std::array<CharT, N> buf_{};
        };

        decrypted_guard decrypt() const noexcept
        {
            return decrypted_guard(encrypted_);
        }

    private:
        std::array<CharT, N> encrypted_{};
    };
}

#define XORSTR_MAKE_SEED() \
    (security::detail::fnv1a_seed(__FILE__, static_cast<uint32_t>(__LINE__ * 2654435761u + __COUNTER__)))

#define XORSTR(s) \
    ([]() -> auto { \
        constexpr auto xs = security::xor_string<char, sizeof(s), XORSTR_MAKE_SEED()>(s); \
        return xs.decrypt(); \
    }())

#define XORWSTR(s) \
    ([]() -> auto { \
        constexpr auto xs = security::xor_string<wchar_t, sizeof(s) / sizeof(wchar_t), XORSTR_MAKE_SEED()>(s); \
        return xs.decrypt(); \
    }())
