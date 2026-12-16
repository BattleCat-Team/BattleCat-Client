#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace bc::Game {

struct CertSites {
    uintptr_t verify = 0;
    uint32_t modeOffset = 0;
    uint32_t resultOffset = 0;
    unsigned verifyCount = 0;

    uintptr_t early = 0;
    unsigned earlyCount = 0;

    uintptr_t remoteCertFile = 0;
    unsigned remoteCertFileCount = 0;

    uintptr_t localCertFile = 0;
    unsigned localCertFileCount = 0;

    bool Ready() const { return verifyCount == 1 && earlyCount == 1; }
};

void ScanCertSites(std::span<const uint8_t> code, uintptr_t rva, CertSites& sites);
bool ResolveCertSites(uintptr_t imageBase, CertSites& sites);

}
