#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace battlecat::native {

inline constexpr std::string_view kVersionStampMarker = "[#[#-msv-version-stamp-#]#]";
inline constexpr size_t kVersionStampSize = 171;

struct VersionStamp {
    std::string buildId;
    std::string changelist;
    std::string built;
    std::string branch;
    std::string executable;
};

std::optional<VersionStamp> ParseVersionStamp(std::span<const uint8_t> stamp);

std::optional<VersionStamp> FindVersionStamp(std::span<const uint8_t> data);

}
