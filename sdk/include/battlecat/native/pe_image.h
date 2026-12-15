#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace battlecat::native {

struct Section {
    std::string_view name;
    uint32_t rva = 0;
    uint32_t size = 0;
    uint32_t characteristics = 0;

    bool Executable() const { return (characteristics & 0x20000000) != 0; }
};

class PeImage {
public:
    explicit PeImage(std::span<const uint8_t> image);

    bool Valid() const { return valid_; }
    std::span<const uint8_t> Bytes() const { return image_; }
    const std::vector<Section>& Sections() const { return sections_; }
    std::optional<Section> FindSection(std::string_view name) const;

    std::optional<uint32_t> FunctionStart(uint32_t rva) const;

    std::optional<uint32_t> ReadU32(size_t offset) const;

private:
    std::span<const uint8_t> image_;
    std::vector<Section> sections_;
    uint32_t exceptionDirectory_ = 0;
    uint32_t exceptionDirectorySize_ = 0;
    bool valid_ = false;
};

}
