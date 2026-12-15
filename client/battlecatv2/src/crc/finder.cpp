#include "crc/finder.h"

#include <cstring>

#include <battlecat/native/pattern.h>

namespace bc::Crc {

std::optional<uint32_t> ResolveAnchor(std::span<const uint8_t> image, const AnchorPattern& anchor) {
    const auto pattern = battlecat::native::Pattern::Parse(anchor.pattern);
    if (!pattern) {
        return std::nullopt;
    }
    const std::vector<size_t> matches = pattern->FindAll(image);
    if (matches.size() != 1) {
        return std::nullopt;
    }
    const size_t operandAt = matches[0] + anchor.operandOffset;
    if (operandAt + 4 > image.size()) {
        return std::nullopt;
    }
    int32_t operand = 0;
    std::memcpy(&operand, image.data() + operandAt, 4);
    if (anchor.kind == OperandKind::RawU32) {
        return static_cast<uint32_t>(operand);
    }
    const int64_t target = static_cast<int64_t>(operandAt) + 4 + operand;
    if (target < 0 || static_cast<uint64_t>(target) > 0xFFFFFFFFull) {
        return std::nullopt;
    }
    return static_cast<uint32_t>(target);
}

std::optional<Profile> FindProfile(std::span<const uint8_t> image, MemoryAccess& memory, const BuildPatterns& patterns) {
    const std::optional<uint32_t> tableRva = ResolveAnchor(image, patterns.tableRva);
    const std::optional<uint32_t> rootRva = ResolveAnchor(image, patterns.rootRva);
    const std::optional<uint32_t> seed = ResolveAnchor(image, patterns.seed);
    if (!tableRva || !rootRva || !seed) {
        return std::nullopt;
    }

    const Profile profile{*tableRva, patterns.tableSize, *rootRva, *seed, patterns.textLimit};
    if (!profile.Valid()) {
        return std::nullopt;
    }

    Repatch repatch(memory, profile);
    if (!repatch.Load() || !repatch.SignatureMatches(patterns.signature)) {
        return std::nullopt;
    }
    return profile;
}

}
