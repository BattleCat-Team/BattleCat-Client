#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "crc/profile.h"
#include "crc/repatch.h"

namespace bc::Crc {

struct StructuralParams {
    uint32_t firstRecordSize = 32;
    uint32_t textLimit = 0;
    uint32_t imageSize = 0;
    uint32_t minRecords = 64;
};

std::optional<Profile> FindStructural(std::span<const uint8_t> image, MemoryAccess& memory, const StructuralParams& params);

}
