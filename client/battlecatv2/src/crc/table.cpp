#include "crc/table.h"

#include <array>
#include <cstring>

namespace bc::Crc {

namespace {

constexpr uint32_t Rol7(uint32_t value) {
    return (value << 7) | (value >> 25);
}

const std::array<uint32_t, 256>& Lut() {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> out{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t value = i;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value >> 1) ^ ((value & 1u) ? 0xEDB88320u : 0u);
            }
            out[i] = value;
        }
        return out;
    }();
    return table;
}

}

uint32_t Crc32(std::span<const uint8_t> data) {
    const std::array<uint32_t, 256>& lut = Lut();
    uint32_t state = 0;
    for (uint8_t byte : data) {
        state = (state >> 8) ^ lut[(state ^ byte) & 0xFFu];
    }
    return ~state;
}

Table Table::Decrypt(std::span<const uint8_t> cipher, uint32_t seed) {
    Table table;
    const size_t words = cipher.size() / 4;
    table.words_.resize(words);
    uint32_t key = seed;
    for (size_t i = 0; i < words; ++i) {
        uint32_t encrypted = 0;
        std::memcpy(&encrypted, cipher.data() + i * 4, 4);
        const uint32_t plain = encrypted ^ key;
        table.words_[i] = plain;
        key = Rol7(key) ^ plain;
    }
    return table;
}

Table Table::FromRecords(std::span<const Record> records) {
    Table table;
    table.words_.resize(records.size() * 3);
    for (size_t i = 0; i < records.size(); ++i) {
        table.words_[i * 3] = records[i].rva;
        table.words_[i * 3 + 1] = records[i].size;
        table.words_[i * 3 + 2] = records[i].crc;
    }
    return table;
}

std::vector<uint8_t> Table::Encrypt(uint32_t seed) const {
    std::vector<uint8_t> cipher(words_.size() * 4);
    uint32_t key = seed;
    for (size_t i = 0; i < words_.size(); ++i) {
        const uint32_t encrypted = words_[i] ^ key;
        std::memcpy(cipher.data() + i * 4, &encrypted, 4);
        key = Rol7(key) ^ words_[i];
    }
    return cipher;
}

Record Table::At(size_t index) const {
    const size_t base = index * 3;
    return {words_[base], words_[base + 1], words_[base + 2]};
}

void Table::SetCrc(size_t index, uint32_t crc) {
    words_[index * 3 + 2] = crc;
}

size_t Table::FirstDifferentWord(const Table& other) const {
    const size_t count = words_.size() < other.words_.size() ? words_.size() : other.words_.size();
    for (size_t i = 0; i < count; ++i) {
        if (words_[i] != other.words_[i]) {
            return i;
        }
    }
    return words_.size();
}

}
