#include "game/placement_patch.h"
#include <Windows.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

// NeXi2k: Season 3 (main_1963) introduced a bug with skills placement hitboxes that make
// them not work properly as they would be placed in the world due to the hitbox clashing
// with the map geometry. This patch will fix that by hooking the placement functions
// that calculates the position of the bounces and the landing position of the skill.
constexpr uint32_t kReleaseRva = 0x1acb180;
constexpr uint32_t kSimulateRva = 0x1ee7970;
constexpr uint32_t kCheckLandingRva = 0x230ac90;
constexpr uint32_t kIsClearRva = 0x23098d0;
constexpr uint32_t kBounceSpeedRva = 0x22fba00;
constexpr uint32_t kSweepRva = 0x232d9f0;
constexpr uint32_t kFlightToRva = 0x22f3050;

using Signature = std::array<uint8_t, 16>;
constexpr Signature kReleaseSig{0x48, 0x89, 0x4c, 0x24, 0x08, 0x55, 0x57, 0x48, 0x8d, 0xac, 0x24, 0x68, 0xff, 0xff, 0xff, 0x48};
constexpr Signature kSimulateSig{0x4c, 0x89, 0x4c, 0x24, 0x20, 0x4c, 0x89, 0x44, 0x24, 0x18, 0x41, 0x54, 0x41, 0x55, 0x41, 0x57};
constexpr Signature kCheckLandingSig{0x40, 0x55, 0x53, 0x56, 0x41, 0x55, 0x41, 0x57, 0x48, 0x8d, 0x6c, 0x24, 0xd9, 0x48, 0x81, 0xec};
constexpr Signature kIsClearSig{0x48, 0x8b, 0xc4, 0x48, 0x89, 0x70, 0x10, 0x48, 0x89, 0x78, 0x18, 0x55, 0x41, 0x56, 0x41, 0x57};
constexpr Signature kBounceSpeedSig{0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x40, 0x0f};
constexpr Signature kSweepSig{0x48, 0x8b, 0xc4, 0x48, 0x89, 0x48, 0x08, 0x55, 0x57, 0x48, 0x8d, 0xa8, 0x78, 0xfc, 0xff, 0xff};
constexpr Signature kFlightToSig{0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x5b, 0x18, 0x49, 0x89, 0x7b, 0x20, 0x55, 0x41, 0x56, 0x41, 0x57};

using ReleaseFn = char(__fastcall*)(uintptr_t controller);
using SimulateFn = char(__fastcall*)(uintptr_t flight, uintptr_t weapon, float* start, float* direction, float speed);
using CheckLandingFn = char(__fastcall*)(uintptr_t world, uint8_t mode, const int* end, char landed, uintptr_t path, uintptr_t rules);
using IsClearFn = char(__fastcall*)(uintptr_t world, uintptr_t at, uintptr_t rotation, uintptr_t rules);
using BounceSpeedFn = float(__fastcall*)(uintptr_t config, float speed, const float* normal, uintptr_t object);
using SweepFn = uintptr_t(__fastcall*)(uintptr_t world, uintptr_t scene, uintptr_t from, uintptr_t to, uintptr_t filter, uintptr_t config,
                                      uintptr_t result);
using FlightToFn = uintptr_t(__fastcall*)(uintptr_t started, uintptr_t direction, uintptr_t from, const float* to, uintptr_t config,
                                         uintptr_t state);

ReleaseFn g_origRelease = nullptr;
SimulateFn g_origSimulate = nullptr;
CheckLandingFn g_origCheckLanding = nullptr;
IsClearFn g_origIsClear = nullptr;
BounceSpeedFn g_origBounceSpeed = nullptr;
SweepFn g_origSweep = nullptr;
FlightToFn g_origFlightTo = nullptr;

struct Point { float x, y, z; };

// The last step of a simulated flight that was tested against the world.
struct Sweep {
    Point from;
    Point to;
    uintptr_t result;
};

// A throw as CanThrow stores it in the weapon controller.
struct StoredThrow {
    bool usable;
    Point start;
    Point direction;
    float speed;
    float angle;
};

thread_local StoredThrow t_stored{};
thread_local bool t_judgesLanding = false;
thread_local Sweep t_sweep{};

template <typename T>
T At(uintptr_t address) {
    return *reinterpret_cast<const volatile T*>(address);
}

Point PointAt(uintptr_t address) {
    return {At<float>(address), At<float>(address + 4), At<float>(address + 8)};
}

float Distance(const Point& a, const Point& b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}

// The device's shape is a capsule whose bottom is meant to end about 10 cm above the floor. On edges and small bumps the
// flight ends lower, and beside a wall it ends too close to it. A few millimetres of either inside the capsule refuse a place
// that has room. Such a place has room a hand's breadth away, unlike a narrow gap or the inside of an object.
bool HasRoomBeside(uintptr_t world, uintptr_t at, uintptr_t rotation, uintptr_t rules) {
    constexpr std::array kHeights{0.f, 0.05f, 0.1f, 0.15f, 0.2f};
    constexpr std::array kDistances{0.f, 0.08f, 0.15f};
    constexpr int kDirections = 8;
    const Point place = PointAt(at);
    for (const float distance : kDistances) {
        for (const float height : kHeights) {
            for (int direction = 0; direction < (distance > 0.f ? kDirections : 1); ++direction) {
                const float angle = static_cast<float>(direction) * 6.2831853f / kDirections;
                const Point moved{place.x + distance * std::sin(angle), place.y + height, place.z + distance * std::cos(angle)};
                if (g_origIsClear(world, reinterpret_cast<uintptr_t>(&moved), rotation, rules) != 0) return true;
            }
        }
    }
    return false;
}

char __fastcall HookIsClear(uintptr_t world, uintptr_t at, uintptr_t rotation, uintptr_t rules) {
    const char result = g_origIsClear(world, at, rotation, rules);
    // The simulated flight asks the same question at every touch, to choose between resting there and bouncing off
    if (result != 0 || !t_judgesLanding) return result;
    return HasRoomBeside(world, at, rotation, rules) ? 1 : 0;
}

bool PlacesShape(uintptr_t config) {
    const uintptr_t rules = At<uintptr_t>(config + 296);
    return rules != 0 && At<uint8_t>(rules + 128) != 0;
}

// A wall takes most of a device's speed at each touch. Below a minimum speed (El Remedio: 0.5 m/s) the flight ends at that
// touch, even halfway up a wall, where nothing can be placed. Such a device keeps a little speed instead, so that it falls on
// until it touches a floor. Floors still stop it, and throwables without a shape to place are left alone.
float __fastcall HookBounceSpeed(uintptr_t config, float speed, const float* normal, uintptr_t object) {
    constexpr float kKeptSpeed = 1.f;
    constexpr int kMostBounces = 30;
    float result = g_origBounceSpeed(config, speed, normal, object);
    __try {
        if (!PlacesShape(config)) return result;
        const float floor = At<float>(config + 268);
        if (result <= 0.f && normal[1] < floor && At<float>(config + 216) > 0.f) {
            result = kKeptSpeed;
            // The game builds this configuration anew for each simulation.
            if (At<int>(config + 272) < kMostBounces) *reinterpret_cast<int*>(config + 272) = kMostBounces;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return result;
}

uintptr_t __fastcall HookSweep(uintptr_t world, uintptr_t scene, uintptr_t from, uintptr_t to, uintptr_t filter, uintptr_t config,
                               uintptr_t result) {
    t_sweep = {PointAt(from), PointAt(to), result};
    return g_origSweep(world, scene, from, to, filter, config, result);
}

// A device flies as its whole shape, so where it touches a wall its centre is still away
// from the wall. The game goes on from the touched point itself, 3 cm off the surface, as if the device were a dot. That puts
// the shape inside the wall, where it hits the wall's faces from behind until its speed is gone: the preview runs along the wall
// and ends there. This gives the place of the centre at the touch, as the game itself does where a device comes to rest.
bool CentreAtTouch(const float* point, uintptr_t config, Point& centre) {
    constexpr float kOffSurface = 0.03f;
    constexpr float kBefore = 0.02f;
    __try {
        if (t_sweep.result == 0 || !PlacesShape(config)) return false;
        const uintptr_t hit = t_sweep.result + 16;
        const Point touched = PointAt(hit);
        const Point normal = PointAt(hit + 12);
        const Point expected{touched.x + normal.x * kOffSurface, touched.y + normal.y * kOffSurface, touched.z + normal.z * kOffSurface};
        if (!(Distance({point[0], point[1], point[2]}, expected) < 0.001f)) return false;
        const Point& from = t_sweep.from;
        const Point& to = t_sweep.to;
        const float length = Distance(from, to);
        const float travelled = At<float>(hit + 32) - kBefore;
        const float share = length > 0.f && travelled > 0.f ? std::fmin(travelled / length, 1.f) : 0.f;
        centre = {from.x + (to.x - from.x) * share, from.y + (to.y - from.y) * share, from.z + (to.z - from.z) * share};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uintptr_t __fastcall HookFlightTo(uintptr_t started, uintptr_t direction, uintptr_t from, const float* to, uintptr_t config,
                                  uintptr_t state) {
    Point centre{};
    return g_origFlightTo(started, direction, from, CentreAtTouch(to, config, centre) ? &centre.x : to, config, state);
}

char __fastcall HookCheckLanding(uintptr_t world, uint8_t mode, const int* end, char landed, uintptr_t path, uintptr_t rules) {
    t_judgesLanding = true;
    const char result = g_origCheckLanding(world, mode, end, landed, path, rules);
    t_judgesLanding = false;
    return result;
}

// Remembers the throw that the press stored, and has Release ask Simulate even when the preview is refused by now.
StoredThrow ReadStored(uintptr_t controller) {
    __try {
        const uintptr_t aim = At<uintptr_t>(controller + 126256);
        const uintptr_t flight = aim != 0 ? At<uintptr_t>(aim + 128) : 0;
        if (flight == 0 || At<uint8_t>(controller + 127238) == 0 || At<uint8_t>(controller + 120096) != 0) return {};
        const StoredThrow stored{true, PointAt(controller + 127240), PointAt(controller + 127264), At<float>(controller + 127300),
                                 At<float>(controller + 127304)};
        *reinterpret_cast<uint8_t*>(flight + 87) = 1;
        return stored;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return {};
    }
}

// Puts the stored throw in place of the refused one. Release keeps the speed and the angle beside the start.
bool UseStored(const StoredThrow& stored, float* start, float* direction, float speed) {
    constexpr size_t kSpeedOffset = 320 / sizeof(float);
    constexpr size_t kAngleOffset = 328 / sizeof(float);
    __try {
        if (start[kSpeedOffset] != speed) return false;
        start[0] = stored.start.x; start[1] = stored.start.y; start[2] = stored.start.z;
        direction[0] = stored.direction.x; direction[1] = stored.direction.y; direction[2] = stored.direction.z;
        start[kSpeedOffset] = stored.speed;
        start[kAngleOffset] = stored.angle;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

char __fastcall HookSimulate(uintptr_t flight, uintptr_t weapon, float* start, float* direction, float speed) {
    const char result = g_origSimulate(flight, weapon, start, direction, speed);
    if (result != 0 || !t_stored.usable) return result;
    return UseStored(t_stored, start, direction, speed) ? 1 : result;
}

char __fastcall HookRelease(uintptr_t controller) {
    t_stored = ReadStored(controller);
    const char result = g_origRelease(controller);
    t_stored = {};
    return result;
}

bool Matches(Crc::SafeMemoryAccess& memory, uint32_t rva, const Signature& signature) {
    Signature actual{};
    return memory.Read(rva, actual.data(), actual.size()) && actual == signature;
}

template <typename Fn>
bool Hook(uint32_t rva, Fn detour, Fn* original) {
    return Hooking::InstallProtected(reinterpret_cast<Fn>(Crc::g_imageBase + rva), detour, original);
}

}  // namespace

bool InstallPlacementPatch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) return false;
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    const bool known = Matches(memory, kReleaseRva, kReleaseSig) && Matches(memory, kSimulateRva, kSimulateSig)
        && Matches(memory, kCheckLandingRva, kCheckLandingSig) && Matches(memory, kIsClearRva, kIsClearSig)
        && Matches(memory, kBounceSpeedRva, kBounceSpeedSig) && Matches(memory, kSweepRva, kSweepSig)
        && Matches(memory, kFlightToRva, kFlightToSig);
    if (!known || !Hook(kIsClearRva, &HookIsClear, &g_origIsClear) || !Hook(kCheckLandingRva, &HookCheckLanding, &g_origCheckLanding)
        || !Hook(kSweepRva, &HookSweep, &g_origSweep) || !Hook(kFlightToRva, &HookFlightTo, &g_origFlightTo)
        || !Hook(kBounceSpeedRva, &HookBounceSpeed, &g_origBounceSpeed) || !Hook(kSimulateRva, &HookSimulate, &g_origSimulate)
        || !Hook(kReleaseRva, &HookRelease, &g_origRelease)) {
        Log::Message(Log::Level::Warn, "Placement", "%s", BC_XOR("Ability placement fix is not available for this game version").c_str());
        return false;
    }
    Log::Message(Log::Level::Info, "Placement", "%s", BC_XOR("Ability wall bounce and placement fixes are active").c_str());
    return true;
}

}  // namespace bc::Game
