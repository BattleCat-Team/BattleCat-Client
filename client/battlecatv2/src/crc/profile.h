#pragma once

#include <cstdint>

namespace bc::Crc {

struct Profile {
    uint32_t tableRva = 0;
    uint32_t tableSize = 0;
    uint32_t rootRva = 0;
    uint32_t seed = 0;
    uint32_t textLimit = 0;

    bool Valid() const {
        return tableRva != 0 && tableSize != 0 && tableSize % 12u == 0 && rootRva != 0 && textLimit != 0;
    }
};

struct Signature {
    uint32_t firstRva = 0;
    uint32_t firstSize = 0;
};

}
