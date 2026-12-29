#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace bc::Game {

// A key with modifiers. `key` is a Windows virtual key code.
struct Hotkey {
    bool alt = false;
    bool ctrl = false;
    bool shift = false;
    uint8_t key = 0;

    bool operator==(const Hotkey&) const = default;
};

// Reads "Alt+F5": any of Alt, Ctrl and Shift, then F1 to F24, a letter or a digit. Upper and lower case are the same.
inline std::optional<Hotkey> ParseHotkey(std::wstring_view text) {
    const auto upper = [](wchar_t c) { return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c; };
    const auto is = [&](std::wstring_view part, std::wstring_view name) {
        if (part.size() != name.size()) return false;
        for (size_t i = 0; i < part.size(); ++i) {
            if (upper(part[i]) != name[i]) return false;
        }
        return true;
    };

    Hotkey hotkey;
    for (size_t plus = text.find(L'+'); plus != std::wstring_view::npos; plus = text.find(L'+')) {
        const std::wstring_view part = text.substr(0, plus);
        if (is(part, L"ALT")) hotkey.alt = true;
        else if (is(part, L"CTRL")) hotkey.ctrl = true;
        else if (is(part, L"SHIFT")) hotkey.shift = true;
        else return std::nullopt;
        text.remove_prefix(plus + 1);
    }

    if (text.empty() || text.size() > 3) return std::nullopt;
    const wchar_t first = upper(text[0]);
    if (text.size() == 1) {
        if ((first < L'A' || first > L'Z') && (first < L'0' || first > L'9')) return std::nullopt;
        hotkey.key = static_cast<uint8_t>(first);
        return hotkey;
    }
    int number = 0;
    for (const wchar_t digit : text.substr(1)) {
        if (digit < L'0' || digit > L'9') return std::nullopt;
        number = number * 10 + (digit - L'0');
    }
    if (first != L'F' || number < 1 || number > 24) return std::nullopt;
    hotkey.key = static_cast<uint8_t>(0x70 + number - 1);  // VK_F1
    return hotkey;
}

}  // namespace bc::Game
