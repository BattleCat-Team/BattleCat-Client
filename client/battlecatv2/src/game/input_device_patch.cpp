#include "game/input_device_patch.h"
#include <Windows.h>
#include <array>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "game/world_load_patch.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

// Season 3 (main_1963): tells the server and the player's own profile whether a gamepad is in use. The game only does so
// when the player enters a world or spawns, so a change during play stayed unknown.
constexpr uint32_t kReportDeviceRva = 0x13a8d00;
constexpr std::array<uint8_t, 13> kReportDeviceSig{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xd9
};
constexpr uint32_t kInputManagerRva = 0x706cda8;
constexpr size_t kDeviceOffset = 0x68;
constexpr int kGamepad = 2;
constexpr size_t kConnectionOffset = 0x1b0;
constexpr size_t kInWorldOffset = 0x200;
constexpr uint64_t kReportIntervalMs = 500;

using ReportDeviceFn = void(__fastcall*)(uintptr_t client);

ReportDeviceFn g_report = nullptr;
bool g_isGamepad = false;
uint64_t g_nextReport = 0;

template <typename T>
T At(uintptr_t address) {
    return *reinterpret_cast<const volatile T*>(address);
}

}  // namespace

void InstallInputDevicePatch() {
    if (Crc::g_imageBase == 0 || !IsWorldLoadHookActive()) return;
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    std::array<uint8_t, kReportDeviceSig.size()> actual{};
    if (!memory.Read(kReportDeviceRva, actual.data(), actual.size()) || actual != kReportDeviceSig) {
        Log::Message(Log::Level::Warn, "Input", "%s",
                     BC_XOR("Input device changes during a match are not reported for this game version").c_str());
        return;
    }
    g_report = reinterpret_cast<ReportDeviceFn>(Crc::g_imageBase + kReportDeviceRva);
}

void UpdateInputDevice(uintptr_t client) {
    if (g_report == nullptr || client == 0) return;
    __try {
        const uintptr_t input = At<uintptr_t>(Crc::g_imageBase + kInputManagerRva);
        if (input == 0 || At<uintptr_t>(client + kConnectionOffset) == 0 || At<uintptr_t>(client + kInWorldOffset) == 0) return;
        const bool isGamepad = At<int>(input + kDeviceOffset) == kGamepad;
        const uint64_t now = GetTickCount64();
        if (isGamepad == g_isGamepad || now < g_nextReport) return;
        g_isGamepad = isGamepad;
        g_nextReport = now + kReportIntervalMs;
        g_report(client);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace bc::Game
