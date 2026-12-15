#pragma once

#include <cstddef>
#include <cstdint>
#include <windows.h>

#include "crc/repatch.h"

namespace bc::Crc {

    class SafeMemoryAccess final : public MemoryAccess {
    public:
        explicit SafeMemoryAccess(uintptr_t imageBase);

        bool Read(uint32_t rva, void* out, size_t len) override;
        bool Write(uint32_t rva, const void* in, size_t len) override;

    private:
        bool ReadRaw(uintptr_t addr, void* buf, size_t len);
        bool WriteRaw(uintptr_t addr, const void* data, size_t len);

        uintptr_t base_;
    };

}
