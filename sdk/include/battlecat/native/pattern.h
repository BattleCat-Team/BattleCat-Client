#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace battlecat::native {

class Pattern {
public:
    // ? and ?? match any byte
    static std::optional<Pattern> Parse(std::string_view text);

    size_t Size() const { return bytes_.size(); }
    bool MatchesAt(std::span<const uint8_t> data, size_t offset) const;

    std::vector<size_t> FindAll(std::span<const uint8_t> data) const;

private:
    std::vector<uint8_t> bytes_;
    std::vector<bool> wildcard_;
};

}
