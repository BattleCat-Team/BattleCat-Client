#include "battlecat/native/version_stamp.h"

#include <algorithm>
#include <cstring>

namespace battlecat::native {

namespace {

struct Slot {
    size_t offset;
    size_t size;
    std::string VersionStamp::*field;
};

constexpr Slot kSlots[] = {
    {27, 16, &VersionStamp::buildId},
    {43, 16, &VersionStamp::changelist},
    {59, 32, &VersionStamp::built},
    {91, 32, &VersionStamp::branch},
    // 123: 16 bytes of binary data.
    {139, 32, &VersionStamp::executable},
};

std::optional<std::string> SlotText(std::span<const uint8_t> slot) {
    const auto end = std::find(slot.begin(), slot.end(), uint8_t{0});
    if (end == slot.end()) {
        return std::nullopt;
    }
    std::string text(slot.begin(), end);
    if (std::any_of(text.begin(), text.end(), [](char c) { return c < 0x20 || c > 0x7e; })) {
        return std::nullopt;
    }
    text.erase(text.find_last_not_of(' ') + 1);
    return text;
}

}

std::optional<VersionStamp> ParseVersionStamp(std::span<const uint8_t> stamp) {
    if (stamp.size() < kVersionStampSize ||
        std::memcmp(stamp.data(), kVersionStampMarker.data(), kVersionStampMarker.size()) != 0) {
        return std::nullopt;
    }
    VersionStamp result;
    for (const Slot& slot : kSlots) {
        auto text = SlotText(stamp.subspan(slot.offset, slot.size));
        if (!text) {
            return std::nullopt;
        }
        result.*slot.field = std::move(*text);
    }
    if (result.buildId.empty()) {
        return std::nullopt;
    }
    return result;
}

std::optional<VersionStamp> FindVersionStamp(std::span<const uint8_t> data) {
    const auto* marker = reinterpret_cast<const uint8_t*>(kVersionStampMarker.data());
    const auto found = std::search(data.begin(), data.end(), marker, marker + kVersionStampMarker.size());
    if (found == data.end()) {
        return std::nullopt;
    }
    return ParseVersionStamp(data.subspan(static_cast<size_t>(found - data.begin())));
}

}
