#include "game/large_match_ui_patch.h"
#include <array>
#include <cstdint>
#include <exception>
#include <vector>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "game/large_match_ui.h"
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
    std::vector<uint8_t> edited;
    try {
        if (begin != nullptr && begin < end) edited = FitLargeMatches({begin, end});
    } catch (const std::exception&) {
        edited.clear();
    }
    if (edited.empty()) return g_origReadDocument(document, begin, end, root);
    const bool accepted = g_origReadDocument(document, edited.data(), edited.data() + edited.size(), root);
    Log::Message(accepted ? Log::Level::Info : Log::Level::Warn, "UI", accepted ? "Fitted a graph of %zu bytes to large teams" : "The game refused the graph of %zu bytes that was fitted to large teams",
                 static_cast<size_t>(end - begin));
    return accepted;
}

}  // namespace

bool InstallLargeMatchUiPatch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) return false;
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    std::array<uint8_t, kReadDocumentSig.size()> bytes{};
    if (memory.Read(kReadDocumentRva, bytes.data(), bytes.size()) && bytes == kReadDocumentSig
        && Hooking::InstallProtected(reinterpret_cast<ReadDocumentFn>(Crc::g_imageBase + kReadDocumentRva), &HookReadDocument, &g_origReadDocument)) {
        return true;
    }
    Log::Message(Log::Level::Warn, "UI", "%s", BC_XOR("The scoreboard and lineup show large teams incorrectly (hook failed)").c_str());
    return false;
}

}  // namespace bc::Game
