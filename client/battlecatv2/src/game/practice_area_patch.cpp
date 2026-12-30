#include "game/practice_area.h"
#include "game/ally_health.h"
#include "game/input_device_icon.h"
#include <array>
#include <cstddef>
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

// Whether the navigation counts the polygon under a place as reachable. It was built with the area closed and counts none
// of its floor, so no ability could be placed there.
constexpr uint32_t kIsReachableRva = 0x338a2e0;
constexpr std::array<uint8_t, 24> kIsReachableSig{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x50, 0x8b, 0x5a,
    0x18, 0x48, 0x8b, 0xf9, 0x83, 0xfb, 0xff, 0x75, 0x0d, 0x32, 0xc0, 0x48};
struct NavigationPlace {
    uint8_t header[12];
    float x, y, z;
    uint32_t polygon;
};
static_assert(offsetof(NavigationPlace, polygon) == 24);
constexpr uint32_t kNoPolygon = 0xffffffff;
// How many separate floors the navigation of the Practice Zone's map has, which tells it from other maps.
constexpr int32_t kPracticeFloors = 2535;

bool OnPracticeMap(uintptr_t navigation) {
    const uintptr_t mesh = *reinterpret_cast<const uintptr_t*>(navigation + 48);
    if (mesh == 0) return false;
    const uintptr_t info = *reinterpret_cast<const uintptr_t*>(mesh + 16);
    return info != 0 && *reinterpret_cast<const int32_t*>(info + 116) == kPracticeFloors;
}

using IsReachableFn = bool(__fastcall*)(uintptr_t navigation, const NavigationPlace* place);
IsReachableFn g_origIsReachable = nullptr;

bool __fastcall HookIsReachable(uintptr_t navigation, const NavigationPlace* place) {
    if (g_origIsReachable(navigation, place)) return true;
    if (place->polygon == kNoPolygon || !OnAbilityAreaFloor(place->x, place->y, place->z)) return false;
    return OnPracticeMap(navigation);
}

// Finds the closest floor around a place, which Legion is placed by. `reachableOnly` leaves out the floor that the
// navigation counts as unreachable.
constexpr uint32_t kFindFloorRva = 0x3372ea0;
constexpr std::array<uint8_t, 24> kFindFloorSig{
    0x48, 0x8b, 0xc4, 0x48, 0x89, 0x70, 0x10, 0x57, 0x48, 0x81, 0xec, 0x10,
    0x01, 0x00, 0x00, 0x48, 0x8b, 0x49, 0x30, 0x48, 0x8b, 0xf2, 0x0f, 0x29};
using FindFloorFn = bool(__fastcall*)(uintptr_t navigation, const float* at, float radius, float height, uint64_t unused,
                                      NavigationPlace* found, bool reachableOnly);
FindFloorFn g_origFindFloor = nullptr;

bool __fastcall HookFindFloor(uintptr_t navigation, const float* at, float radius, float height, uint64_t unused,
                              NavigationPlace* found, bool reachableOnly) {
    if (g_origFindFloor(navigation, at, radius, height, unused, found, reachableOnly)) return true;
    return reachableOnly && OnAbilityAreaFloor(at[0], at[1], at[2]) && OnPracticeMap(navigation)
        && g_origFindFloor(navigation, at, radius, height, unused, found, false);
}

bool __fastcall HookReadDocument(uintptr_t document, const uint8_t* begin, const uint8_t* end, uint32_t* root) {
    std::vector<uint8_t> reopened;
    try {
        if (begin != nullptr && begin < end) {
            reopened = ReopenAbilityArea({begin, end});
            if (reopened.empty()) reopened = ShowAllyHealth({begin, end});
            if (reopened.empty()) reopened = ShowInputDevices({begin, end});
        }
    } catch (const std::exception&) {
        reopened.clear();
    }
    if (reopened.empty()) return g_origReadDocument(document, begin, end, root);
    return g_origReadDocument(document, reopened.data(), reopened.data() + reopened.size(), root);
}

}  // namespace

bool InstallPracticeAreaPatch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) return false;
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    std::array<uint8_t, kReadDocumentSig.size()> bytes{};
    if (!memory.Read(kReadDocumentRva, bytes.data(), bytes.size()) || bytes != kReadDocumentSig) {
        Log::Message(Log::Level::Warn, "Practice", "%s", BC_XOR("Practice zone fix missing: Abilities & Ultras stays closed (other game version)").c_str());
        return false;
    }
    if (!Hooking::InstallProtected(reinterpret_cast<ReadDocumentFn>(Crc::g_imageBase + kReadDocumentRva),
                                   &HookReadDocument, &g_origReadDocument)) {
        Log::Message(Log::Level::Warn, "Practice", "%s", BC_XOR("Practice zone fix missing: Abilities & Ultras stays closed (hook failed)").c_str());
        return false;
    }
    if (!memory.Read(kIsReachableRva, bytes.data(), bytes.size()) || bytes != kIsReachableSig
        || !Hooking::InstallProtected(reinterpret_cast<IsReachableFn>(Crc::g_imageBase + kIsReachableRva), &HookIsReachable, &g_origIsReachable)
        || !memory.Read(kFindFloorRva, bytes.data(), bytes.size()) || bytes != kFindFloorSig
        || !Hooking::InstallProtected(reinterpret_cast<FindFloorFn>(Crc::g_imageBase + kFindFloorRva), &HookFindFloor, &g_origFindFloor)) {
        Log::Message(Log::Level::Warn, "Practice", "%s", BC_XOR("Practice zone fix missing: abilities cannot be placed in Abilities & Ultras").c_str());
        return false;
    }
    return true;
}

}  // namespace bc::Game
