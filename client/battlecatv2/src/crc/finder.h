#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "crc/profile.h"
#include "crc/repatch.h"

namespace bc::Crc {

enum class OperandKind { RawU32, RipRelative };

struct AnchorPattern {
    std::string_view pattern;
    uint32_t operandOffset = 0;
    OperandKind kind = OperandKind::RawU32;
};

struct BuildPatterns {
    std::string_view name;
    AnchorPattern tableRva;
    AnchorPattern rootRva;
    AnchorPattern seed;
    uint32_t tableSize = 0;
    uint32_t textLimit = 0;
    Signature signature;
};

std::optional<uint32_t> ResolveAnchor(std::span<const uint8_t> image, const AnchorPattern& anchor);

std::optional<Profile> FindProfile(std::span<const uint8_t> image, MemoryAccess& memory, const BuildPatterns& patterns);

}
