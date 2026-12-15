#pragma once

#include <cstddef>
#include <cstdint>

namespace bc::Str {

consteval uint32_t Seed(const char* file, int line) {
    uint32_t hash = 2166136261u;
    for (const char* p = file; *p != '\0'; ++p) {
        hash = (hash ^ static_cast<uint8_t>(*p)) * 16777619u;
    }
    hash ^= static_cast<uint32_t>(line) * 2654435761u;
    return hash != 0u ? hash : 0x9E3779B9u;
}

constexpr uint32_t NextKey(uint32_t key) {
    return key * 1664525u + 1013904223u;
}

constexpr uint8_t KeyByte(uint32_t key, size_t index) {
    return static_cast<uint8_t>(key >> ((index & 3u) * 8u));
}

template <size_t N, uint32_t K>
struct Cipher {
    char data[N];

    consteval Cipher(const char (&input)[N]) : data{} {
        uint32_t key = K;
        for (size_t i = 0; i < N; ++i) {
            data[i] = static_cast<char>(static_cast<uint8_t>(input[i]) ^ KeyByte(key, i));
            key = NextKey(key);
        }
    }
};

template <size_t N, uint32_t K>
class Decrypted {
public:
    explicit Decrypted(const Cipher<N, K>& cipher) {
        uint32_t key = K;
        for (size_t i = 0; i < N; ++i) {
            buffer_[i] = static_cast<char>(static_cast<uint8_t>(cipher.data[i]) ^ KeyByte(key, i));
            key = NextKey(key);
        }
    }

    Decrypted(const Decrypted&) = delete;
    Decrypted& operator=(const Decrypted&) = delete;

    ~Decrypted() {
        for (size_t i = 0; i < N; ++i) {
            volatile char* slot = buffer_ + i;
            *slot = '\0';
        }
    }

    const char* c_str() const { return buffer_; }
    operator const char*() const { return buffer_; }

private:
    char buffer_[N];
};

}

#define BC_XOR(literal)                                                              \
    ::bc::Str::Decrypted<sizeof(literal), ::bc::Str::Seed(__FILE__, __LINE__)>(      \
        [] {                                                                         \
            constexpr ::bc::Str::Cipher<sizeof(literal), ::bc::Str::Seed(__FILE__, __LINE__)> cipher(literal); \
            return cipher;                                                           \
        }())
