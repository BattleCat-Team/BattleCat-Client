#include "game/lost_sounds.h"
#include <Windows.h>
#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <new>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game::LostSounds {

namespace {

using Signature = std::array<uint8_t, 24>;

// Season 3 (main_1963): fills in a sound event by its GUID. False when the game does not know it.
constexpr uint32_t kFindEventRva = 0x129780;
constexpr Signature kFindEventSig{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89,
    0x74, 0x24, 0x18, 0x48, 0x89, 0x7c, 0x24, 0x20, 0x41, 0x56, 0x48, 0x83};
// AkDecisionTree::ResolvePath: what a switch container plays for the current switches.
constexpr uint32_t kResolveSwitchRva = 0x3587dc0;
constexpr Signature kResolveSwitchSig{
    0x40, 0x53, 0x48, 0x83, 0xec, 0x50, 0x45, 0x8b, 0xd1, 0x4d, 0x8b, 0xd8,
    0x48, 0x8b, 0xd9, 0x44, 0x3b, 0x09, 0x74, 0x08, 0x33, 0xc0, 0x48, 0x83};
// AK::SoundEngine::LoadBankMemoryView, the one that returns at once. The bank stays in our memory.
constexpr uint32_t kLoadBankRva = 0x3546870;
constexpr Signature kLoadBankSig{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89,
    0x74, 0x24, 0x18, 0x48, 0x89, 0x7c, 0x24, 0x20, 0x41, 0x56, 0x48, 0x81};
// CAkAudioLibIndex::GetNodePtrAndAddRef and the index itself.
constexpr uint32_t kFindNodeRva = 0x3570030;
constexpr Signature kFindNodeSig{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89,
    0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xfa, 0x48, 0x8b};
constexpr uint32_t kNodeIndexRva = 0x77c0f38;

struct Guid {
    uint64_t high = 0;
    uint64_t low = 0;
    bool operator==(const Guid&) const = default;
};
constexpr size_t kEventGuidOffset = 8;
constexpr size_t kEventIdOffset = 24;

struct LostEvent {
    Guid guid;
    uint32_t id;
    Guid like;  // An event of the same kind, whose range and bank it gets.
};
constexpr std::array kLostEvents{
    // Set_BC_SW_MUS_IN_Far_Cry_New_Dawn, like the one for the Rabbids.
    LostEvent{{0x45475A0F7FB84452, 0xF1881594A1BFC9BB}, kFarCryEventId, {0x44B19E07ADFE8909, 0x3AE0184E646B65A6}},
    // Play_Prop_Diorama_IP_01, like the display's neighbour, number 3.
    LostEvent{{0x4D42554FB9E97E20, 0xC7958FDB077192AA}, kDisplayEventId, {0x4BF44167AB7548A8, 0x401C77FE2E7B0D96}},
};

constexpr int kSuccess = 1;

using FindEventFn = bool(__fastcall*)(uintptr_t events, const Guid* guid, uintptr_t event, uintptr_t unused);
using ResolveSwitchFn = uint32_t(__fastcall*)(uintptr_t tree, uint32_t container, const uint32_t* path, uint32_t depth,
                                             uint32_t weighted, uintptr_t random, uintptr_t playing);
using BankLoadedFn = void(__cdecl*)(uint32_t bank, const void* memory, int result, void* cookie);
using LoadBankFn = int(__fastcall*)(const void* memory, uint32_t size, BankLoadedFn done, void* cookie, uint32_t* bank);
using FindNodeFn = uintptr_t(__fastcall*)(uintptr_t index, uint32_t id, uint32_t type);

FindEventFn g_origFindEvent = nullptr;
ResolveSwitchFn g_origResolveSwitch = nullptr;
LoadBankFn g_loadBank = nullptr;
FindNodeFn g_findNode = nullptr;

struct AlignedDelete {
    void operator()(uint8_t* at) const { ::operator delete[](at, std::align_val_t{kBankAlignment}); }
};
std::unique_ptr<uint8_t[], AlignedDelete> g_bank;
uint32_t g_bankSize = 0;
std::atomic<bool> g_bankQueued = false;
std::atomic<bool> g_bankLoaded = false;

void __cdecl BankLoaded(uint32_t, const void*, int result, void*) {
    g_bankLoaded = result == kSuccess;
    if (result != kSuccess) {
        Log::Message(Log::Level::Warn, "Practice", BC_XOR("Practice zone fix missing: no Far Cry music (sound engine error %d)").c_str(), result);
    }
}

// The bank's sounds attach themselves to others of the game, so those have to be there first.
void LoadBankOnceReady() {
    if (g_bankQueued) return;
    const uintptr_t index = *reinterpret_cast<const uintptr_t*>(Crc::g_imageBase + kNodeIndexRva);
    const uintptr_t music = index != 0 ? g_findNode(index, kCourseMusicId, 0) : 0;
    if (music == 0) return;
    const uintptr_t counted = music + sizeof(uintptr_t);
    using ReleaseFn = uint32_t(__fastcall*)(uintptr_t);
    reinterpret_cast<ReleaseFn>((*reinterpret_cast<const uintptr_t* const*>(counted))[2])(counted);
    if (g_bankQueued.exchange(true)) return;
    uint32_t bank = 0;
    const int result = g_loadBank(g_bank.get(), g_bankSize, &BankLoaded, nullptr, &bank);
    if (result != kSuccess) BankLoaded(bank, nullptr, result, nullptr);
}

bool __fastcall HookFindEvent(uintptr_t events, const Guid* guid, uintptr_t event, uintptr_t unused) {
    LoadBankOnceReady();
    if (g_origFindEvent(events, guid, event, unused)) return true;
    if (guid == nullptr) return false;
    for (const LostEvent& lost : kLostEvents) {
        if (*guid != lost.guid) continue;
        if (!g_origFindEvent(events, &lost.like, event, unused)) return false;
        *reinterpret_cast<Guid*>(event + kEventGuidOffset) = lost.guid;
        *reinterpret_cast<uint32_t*>(event + kEventIdOffset) = lost.id;
        return true;
    }
    return false;
}

uint32_t __fastcall HookResolveSwitch(uintptr_t tree, uint32_t container, const uint32_t* path, uint32_t depth,
                                      uint32_t weighted, uintptr_t random, uintptr_t playing) {
    if (container == kCourseMusicId && depth == 1 && path != nullptr && *path == kFarCrySwitchId && g_bankLoaded) {
        return kFarCryPlaylistId;
    }
    return g_origResolveSwitch(tree, container, path, depth, weighted, random, playing);
}

bool PrepareBank() {
    std::array<wchar_t, 1024> game{};
    const DWORD length = GetModuleFileNameW(nullptr, game.data(), static_cast<DWORD>(game.size()));
    if (length == 0 || length >= game.size()) return false;
    const std::filesystem::path archives = std::filesystem::path(game.data()).parent_path() / L"hunter" / L"sdf" / L"pc" / L"data";
    const std::vector<uint8_t> bank = BuildBank(ReadAudio(archives, kFarCryAudio), ReadAudio(archives, kDisplayAudio));
    if (bank.empty()) return false;
    g_bank.reset(static_cast<uint8_t*>(::operator new[](bank.size(), std::align_val_t{kBankAlignment})));
    std::copy(bank.begin(), bank.end(), g_bank.get());
    g_bankSize = static_cast<uint32_t>(bank.size());
    return true;
}

bool Matches(Crc::SafeMemoryAccess& memory, uint32_t rva, const Signature& signature) {
    Signature bytes{};
    return memory.Read(rva, bytes.data(), bytes.size()) && bytes == signature;
}

}  // namespace

bool InstallPatch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) return false;
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    if (!Matches(memory, kFindEventRva, kFindEventSig) || !Matches(memory, kResolveSwitchRva, kResolveSwitchSig)
        || !Matches(memory, kLoadBankRva, kLoadBankSig) || !Matches(memory, kFindNodeRva, kFindNodeSig)) {
        Log::Message(Log::Level::Warn, "Practice", "%s", BC_XOR("Practice zone fix missing: no Far Cry music (other game version)").c_str());
        return false;
    }
    bool prepared = false;
    try {
        prepared = PrepareBank();
    } catch (const std::exception&) {
    }
    if (!prepared) {
        Log::Message(Log::Level::Warn, "Practice", "%s", BC_XOR("Practice zone fix missing: no Far Cry music (not found in the game's archives)").c_str());
        return false;
    }
    g_loadBank = reinterpret_cast<LoadBankFn>(Crc::g_imageBase + kLoadBankRva);
    g_findNode = reinterpret_cast<FindNodeFn>(Crc::g_imageBase + kFindNodeRva);
    if (!Hooking::InstallProtected(reinterpret_cast<ResolveSwitchFn>(Crc::g_imageBase + kResolveSwitchRva), &HookResolveSwitch, &g_origResolveSwitch)
        || !Hooking::InstallProtected(reinterpret_cast<FindEventFn>(Crc::g_imageBase + kFindEventRva), &HookFindEvent, &g_origFindEvent)) {
        Log::Message(Log::Level::Warn, "Practice", "%s", BC_XOR("Practice zone fix missing: no Far Cry music (hook failed)").c_str());
        return false;
    }
    return true;
}

}  // namespace bc::Game::LostSounds
