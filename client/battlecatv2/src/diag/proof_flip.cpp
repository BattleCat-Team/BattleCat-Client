#include "diag/proof_flip.h"

#include <cstdint>

#include "config/settings.h"
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Diag {

void RunProofFlip() {
    if (Crc::g_repatch == nullptr || Crc::g_imageBase == 0) {
        Log::Message(Log::Level::Trace, "Debug", "%s", BC_XOR("Proof-flip test skipped: protection not ready").c_str());
        return;
    }

    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    const uint32_t rva = Settings::kDiagProofFlipRva;
    uint8_t original = 0;
    if (!memory.Read(rva, &original, sizeof(original))) {
        Log::Message(Log::Level::Trace, "Debug", "%s rva=0x%x", BC_XOR("Proof-flip test could not read memory").c_str(), rva);
        return;
    }

    const uint8_t flipped = (original == 0xCC) ? 0x90 : 0xCC;
    Crc::g_repatch->Stage(rva, &flipped, sizeof(flipped));
    const bool resealed = Crc::g_repatch->Commit();
    Log::Message(Log::Level::Trace, "Debug", "%s rva=0x%x %02x->%02x reseal=%d", BC_XOR("Proof-flip test").c_str(), rva, static_cast<unsigned>(original), static_cast<unsigned>(flipped), resealed ? 1 : 0);
}

}
