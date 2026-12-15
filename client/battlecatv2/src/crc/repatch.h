#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "crc/profile.h"
#include "crc/table.h"

namespace bc::Crc {

struct MemoryAccess {
    virtual ~MemoryAccess() = default;
    virtual bool Read(uint32_t rva, void* out, size_t len) = 0;
    virtual bool Write(uint32_t rva, const void* in, size_t len) = 0;
};

class Repatch {
public:
    Repatch(MemoryAccess& memory, const Profile& profile);

    bool Load();
    bool Loaded() const { return loaded_; }
    bool SignatureMatches(const Signature& expected) const;

    void Stage(uint32_t rva, const uint8_t* bytes, size_t len);
    bool Commit();
    bool Empty() const { return pending_.empty(); }

    bool ResealRange(uint32_t rva, uint32_t len);

private:
    struct Write {
        uint32_t rva = 0;
        std::vector<uint8_t> bytes;
    };

    bool RecomputeAffected(Table& working) const;
    bool RecordTouched(const Record& record) const;
    std::vector<uint8_t> RecordContent(const Record& record) const;

    MemoryAccess& memory_;
    Profile profile_;
    Table table_;
    uint32_t root_ = 0;
    bool loaded_ = false;
    std::vector<Write> pending_;
};

}
