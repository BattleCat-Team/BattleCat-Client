#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace bc::Crc {

uint32_t Crc32(std::span<const uint8_t> data);

struct Record {
    uint32_t rva = 0;
    uint32_t size = 0;
    uint32_t crc = 0;
};

class Table {
public:
    static Table Decrypt(std::span<const uint8_t> cipher, uint32_t seed);
    static Table FromRecords(std::span<const Record> records);
    std::vector<uint8_t> Encrypt(uint32_t seed) const;

    size_t Words() const { return words_.size(); }
    size_t Count() const { return words_.size() / 3; }
    uint32_t Word(size_t index) const { return words_[index]; }

    Record At(size_t index) const;
    void SetCrc(size_t index, uint32_t crc);

    size_t FirstDifferentWord(const Table& other) const;
    bool operator==(const Table& other) const { return words_ == other.words_; }

private:
    std::vector<uint32_t> words_;
};

}
