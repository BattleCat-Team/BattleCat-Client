#include "crc/structural_finder.h"

#include <bit>
#include <cstring>

#include "crc/table.h"

namespace bc::Crc {

namespace {

constexpr uint32_t kSolveRow[32] = {
    0x6eddbb77, 0x4c993266, 0x08102044, 0x7efdfbff, 0x6cd9b376, 0x48912264, 0x00000040, 0x6eddbbf7,
    0x4c993366, 0x08102244, 0x7efdffff, 0x6cd9bb76, 0x48913264, 0x00002040, 0x6eddfbf7, 0x4c99b366,
    0x08112244, 0x7effffff, 0x6cddbb76, 0x48993264, 0x00102040, 0x6efdfbf7, 0x4cd9b366, 0x08912244,
    0x7fffffff, 0x6eddbb76, 0x4c993264, 0x08102040, 0x7efdfbf7, 0x6cd9b366, 0x48912244, 0x00000000,
};
constexpr uint32_t kRangeMask = 0xFFFFFFFFu;

uint32_t Rol7(uint32_t value) {
    return (value << 7) | (value >> 25);
}

bool Parity(uint32_t value) {
    return (std::popcount(value) & 1) != 0;
}

uint32_t Read32(std::span<const uint8_t> image, size_t offset) {
    uint32_t value = 0;
    std::memcpy(&value, image.data() + offset, 4);
    return value;
}

bool SolveSeeds(uint32_t cipher0, uint32_t cipher1, uint32_t firstSize, uint32_t& first, uint32_t& second) {
    const uint32_t constraint = firstSize ^ cipher0 ^ cipher1;
    if (Parity(kRangeMask & constraint)) {
        return false;
    }
    uint32_t seed = 0;
    for (int bit = 0; bit < 32; ++bit) {
        if (Parity(kSolveRow[bit] & constraint)) {
            seed |= (1u << bit);
        }
    }
    first = seed;
    second = seed ^ 0xFFFFFFFFu;
    return true;
}

bool RecordValid(uint32_t rva, uint32_t size, const StructuralParams& params) {
    if (rva < 0x1000 || rva >= params.imageSize || size == 0) {
        return false;
    }
    return static_cast<uint64_t>(rva) + size <= params.imageSize;
}

uint32_t CountRecords(std::span<const uint8_t> image, size_t at, uint32_t seed, const StructuralParams& params, uint32_t limit) {
    uint32_t key = seed;
    uint32_t records = 0;
    while (records < limit && at + static_cast<size_t>(records + 1) * 12 <= image.size()) {
        const size_t base = at + static_cast<size_t>(records) * 12;
        const uint32_t rva = Read32(image, base) ^ key;
        key = Rol7(key) ^ rva;
        const uint32_t size = Read32(image, base + 4) ^ key;
        key = Rol7(key) ^ size;
        const uint32_t crc = Read32(image, base + 8) ^ key;
        key = Rol7(key) ^ crc;
        if (records == 0 && size != params.firstRecordSize) {
            break;
        }
        if (!RecordValid(rva, size, params)) {
            break;
        }
        ++records;
    }
    return records;
}

}

std::optional<Profile> FindStructural(std::span<const uint8_t> image, MemoryAccess& memory, const StructuralParams& params) {
    if (params.imageSize == 0 || params.textLimit == 0 || params.minRecords == 0 || image.size() < 12) {
        return std::nullopt;
    }

    for (size_t p = 0; p + 12 <= image.size(); p += 4) {
        uint32_t seeds[2];
        if (!SolveSeeds(Read32(image, p), Read32(image, p + 4), params.firstRecordSize, seeds[0], seeds[1])) {
            continue;
        }
        for (const uint32_t seed : seeds) {
            if (CountRecords(image, p, seed, params, params.minRecords) < params.minRecords) {
                continue;
            }
            const uint32_t records = CountRecords(image, p, seed, params, 0xFFFFFFFFu);
            const uint32_t tableSize = records * 12;
            const uint32_t root = Crc32(std::span<const uint8_t>(image.data() + p, tableSize));
            for (size_t q = 0; q + 4 <= image.size(); q += 1) {
                if (Read32(image, q) != root) {
                    continue;
                }
                const Profile profile{static_cast<uint32_t>(p), tableSize, static_cast<uint32_t>(q), seed, params.textLimit};
                if (!profile.Valid()) {
                    continue;
                }
                Repatch repatch(memory, profile);
                if (repatch.Load()) {
                    return profile;
                }
            }
        }
    }
    return std::nullopt;
}

}
