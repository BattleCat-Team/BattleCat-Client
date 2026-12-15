#pragma once

#include <cstdint>
#include <string_view>

namespace bc::Memory {

class Match {
public:
    Match() = default;
    explicit Match(uintptr_t address) : address_(address), found_(true) {}

    bool Found() const { return found_; }
    uintptr_t GetAddress() const { return address_; }
    explicit operator bool() const { return found_; }

    template <typename T>
    T* As() const { return reinterpret_cast<T*>(address_); }

private:
    uintptr_t address_ = 0;
    bool found_ = false;
};

uintptr_t MainModule();
uintptr_t Module(const wchar_t* name);

Match SearchPattern(std::string_view pattern);
Match SearchPattern(uintptr_t module, std::string_view pattern);

}
