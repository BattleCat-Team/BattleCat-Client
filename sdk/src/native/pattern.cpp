#include "battlecat/native/pattern.h"

#include <algorithm>
#include <charconv>

namespace battlecat::native {

std::optional<Pattern> Pattern::Parse(std::string_view text) {
    Pattern pattern;
    size_t position = 0;
    while (position < text.size()) {
        if (text[position] == ' ') {
            ++position;
            continue;
        }
        const size_t end = std::min(text.find(' ', position), text.size());
        const std::string_view token = text.substr(position, end - position);
        position = end;
        if (token == "?" || token == "??") {
            pattern.bytes_.push_back(0);
            pattern.wildcard_.push_back(true);
            continue;
        }
        unsigned value = 0;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), value, 16);
        if (token.size() != 2 || result.ec != std::errc{} || result.ptr != token.data() + token.size()) {
            return std::nullopt;
        }
        pattern.bytes_.push_back(static_cast<uint8_t>(value));
        pattern.wildcard_.push_back(false);
    }
    if (pattern.bytes_.empty()) {
        return std::nullopt;
    }
    return pattern;
}

bool Pattern::MatchesAt(std::span<const uint8_t> data, size_t offset) const {
    if (offset > data.size() || data.size() - offset < bytes_.size()) {
        return false;
    }
    for (size_t i = 0; i < bytes_.size(); ++i) {
        if (!wildcard_[i] && data[offset + i] != bytes_[i]) {
            return false;
        }
    }
    return true;
}

std::vector<size_t> Pattern::FindAll(std::span<const uint8_t> data) const {
    std::vector<size_t> matches;
    for (size_t offset = 0; offset + bytes_.size() <= data.size(); ++offset) {
        if (MatchesAt(data, offset)) {
            matches.push_back(offset);
        }
    }
    return matches;
}

}
