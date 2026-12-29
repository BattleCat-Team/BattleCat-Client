#include "game/practice_area.h"
#include <array>
#include <exception>
#include <vector>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

// Season 3 (main_1963): reads a binary document. It copies what it needs, so the bytes may go afterwards.
constexpr uint32_t kReadDocumentRva = 0x2dbfd90;
constexpr std::array<uint8_t, 24> kReadDocumentSig{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x4c, 0x89, 0x4c, 0x24, 0x20, 0x4c, 0x89,
    0x44, 0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41};

using ReadDocumentFn = bool(__fastcall*)(uintptr_t document, const uint8_t* begin, const uint8_t* end, uint32_t* root);
ReadDocumentFn g_origReadDocument = nullptr;

bool __fastcall HookReadDocument(uintptr_t document, const uint8_t* begin, const uint8_t* end, uint32_t* root) {
    std::vector<uint8_t> reopened;
    try {
        if (begin != nullptr && begin < end) reopened = ReopenAbilityArea({begin, end});
    } catch (const std::exception&) {
        reopened.clear();
    }
    if (reopened.empty()) return g_origReadDocument(document, begin, end, root);
    Log::Message(Log::Level::Info, "Practice", "%s", BC_XOR("Reopened a part of the Abilities & Ultras area").c_str());
    return g_origReadDocument(document, reopened.data(), reopened.data() + reopened.size(), root);
}

}  // namespace

void InstallPracticeAreaPatch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) return;
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    std::array<uint8_t, kReadDocumentSig.size()> bytes{};
    if (!memory.Read(kReadDocumentRva, bytes.data(), bytes.size()) || bytes != kReadDocumentSig) {
        Log::Message(Log::Level::Warn, "Practice", "%s", BC_XOR("The Abilities & Ultras area stays closed: other game version").c_str());
        return;
    }
    if (Hooking::InstallProtected(reinterpret_cast<ReadDocumentFn>(Crc::g_imageBase + kReadDocumentRva),
                                  &HookReadDocument, &g_origReadDocument)) {
        Log::Message(Log::Level::Info, "Practice", "%s", BC_XOR("The Abilities & Ultras area opens with the map").c_str());
    } else {
        Log::Message(Log::Level::Warn, "Practice", "%s", BC_XOR("The Abilities & Ultras area stays closed (hook failed)").c_str());
    }
}

}  // namespace bc::Game
