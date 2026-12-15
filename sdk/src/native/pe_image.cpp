#include "battlecat/native/pe_image.h"

#include <cstring>

namespace battlecat::native {

namespace {

constexpr uint32_t kPeSignature = 0x00004550;  // "PE\0\0"
constexpr uint16_t kPe32Plus = 0x020b;
constexpr size_t kExceptionDirectoryIndex = 3;
constexpr uint8_t kChainedUnwindInfo = 0x20;  // UNW_FLAG_CHAININFO << 3

}

std::optional<uint32_t> PeImage::ReadU32(size_t offset) const {
    if (offset > image_.size() || image_.size() - offset < 4) {
        return std::nullopt;
    }
    uint32_t value;
    std::memcpy(&value, image_.data() + offset, sizeof(value));
    return value;
}

PeImage::PeImage(std::span<const uint8_t> image) : image_(image) {
    if (image_.size() < 0x40 || image_[0] != 'M' || image_[1] != 'Z') {
        return;
    }
    const auto nt = ReadU32(0x3c);
    if (!nt || *nt > image_.size() || image_.size() - *nt < 24 + 112 + 16 * 8) {
        return;
    }
    if (ReadU32(*nt) != kPeSignature) {
        return;
    }
    const uint16_t sectionCount = static_cast<uint16_t>(image_[*nt + 6] | (image_[*nt + 7] << 8));
    const uint16_t optionalSize = static_cast<uint16_t>(image_[*nt + 20] | (image_[*nt + 21] << 8));
    const size_t optional = *nt + 24;
    if ((image_[optional] | (image_[optional + 1] << 8)) != kPe32Plus) {
        return;
    }
    const size_t directory = optional + 112 + kExceptionDirectoryIndex * 8;
    exceptionDirectory_ = ReadU32(directory).value_or(0);
    exceptionDirectorySize_ = ReadU32(directory + 4).value_or(0);

    const size_t first = optional + optionalSize;
    if (first + static_cast<size_t>(sectionCount) * 40 > image_.size()) {
        return;
    }
    for (uint16_t i = 0; i < sectionCount; ++i) {
        const uint8_t* header = image_.data() + first + i * 40;
        Section section;
        section.name = std::string_view(reinterpret_cast<const char*>(header), strnlen(reinterpret_cast<const char*>(header), 8));
        std::memcpy(&section.size, header + 8, 4);
        std::memcpy(&section.rva, header + 12, 4);
        std::memcpy(&section.characteristics, header + 36, 4);
        sections_.push_back(section);
    }
    valid_ = true;
}

std::optional<Section> PeImage::FindSection(std::string_view name) const {
    for (const Section& section : sections_) {
        if (section.name == name) {
            return section;
        }
    }
    return std::nullopt;
}

std::optional<uint32_t> PeImage::FunctionStart(uint32_t rva) const {
    if (!valid_ || exceptionDirectorySize_ < 12) {
        return std::nullopt;
    }
    size_t low = 0;
    size_t high = exceptionDirectorySize_ / 12;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        const size_t entry = exceptionDirectory_ + middle * 12;
        const auto begin = ReadU32(entry);
        const auto end = ReadU32(entry + 4);
        if (!begin || !end) {
            return std::nullopt;
        }
        if (rva < *begin) {
            high = middle;
        } else if (rva >= *end) {
            low = middle + 1;
        } else {
            uint32_t start = *begin;
            auto unwind = ReadU32(entry + 8);
            // Chained unwind info points at the primary function entry.
            for (unsigned depth = 0; unwind && depth < 8; ++depth) {
                if (*unwind >= image_.size()) {
                    return std::nullopt;
                }
                if ((image_[*unwind] & kChainedUnwindInfo) == 0) {
                    return start;
                }
                const size_t codes = (static_cast<size_t>(image_[*unwind + 2]) + 1) / 2 * 4;
                const size_t chained = *unwind + 4 + codes;
                const auto chainedBegin = ReadU32(chained);
                unwind = ReadU32(chained + 8);
                if (!chainedBegin) {
                    return std::nullopt;
                }
                start = *chainedBegin;
            }
            return std::nullopt;
        }
    }
    return std::nullopt;
}

}
