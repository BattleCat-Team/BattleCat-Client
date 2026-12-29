#include "game/noclip.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "game/hotkey.h"
#include "hook/protected.h"
#include "log/logger.h"

// Flies the own soldier through walls to look around a map. Only Debug builds have this file.
//
// The game moves a soldier with a character proxy, which sweeps its shape through the world up to a number of
// times per step. With none allowed, the proxy stays where it is put, and the game takes that as the soldier's
// position.

namespace bc::Game {

namespace {

// Season 3 (main_1963)
constexpr uint32_t kMoveSoldierRva = 0x11FDB60;  // Moves one soldier for a frame
constexpr std::array<uint8_t, 16> kMoveSoldierSig{
    0x48, 0x89, 0x74, 0x24, 0x18, 0x55, 0x57, 0x41,
    0x57, 0x48, 0x8d, 0xac, 0x24, 0x00, 0xff, 0xff};
constexpr uint32_t kReadCameraRva = 0x18D4900;   // Copies the transform of the player's camera
constexpr std::array<uint8_t, 16> kReadCameraSig{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74,
    0x24, 0x10, 0x4c, 0x89, 0x74, 0x24, 0x18, 0x4c};
constexpr uint32_t kGameRootRva = 0x73B1738;

constexpr size_t kMovementAgent = 80;
constexpr size_t kMovementController = 712;
constexpr size_t kControllerProxy = 608;
constexpr size_t kProxyPosition = 144;
constexpr size_t kProxyVelocity = 192;
constexpr size_t kProxyMaxSweeps = 352;

constexpr wchar_t kHotkeyVariable[] = L"BATTLECAT_DEBUG_NOCLIP_KEY";
constexpr Hotkey kDefaultHotkey{.alt = true, .key = VK_F5};
constexpr float kSpeed = 12.f;  // Metres per second
constexpr float kFastSpeed = 40.f;
constexpr float kLongestStep = 0.1f;  // Seconds

// Rows: right, up, forward, position
struct alignas(16) Transform {
    float rows[4][4];
};

using MoveSoldierFn = void(__fastcall*)(uintptr_t movement);
using ReadCameraFn = Transform*(__fastcall*)(Transform* camera);

MoveSoldierFn g_origMoveSoldier = nullptr;
ReadCameraFn g_readCamera = nullptr;
uintptr_t g_base = 0;
Hotkey g_hotkey = kDefaultHotkey;

// Only used while the own soldier moves, which the game does once per frame.
bool g_active = false;
bool g_hotkeyWasDown = false;
int64_t g_lastMove = 0;

template <typename T>
T& At(uintptr_t address) {
    return *reinterpret_cast<T*>(address);
}

// The game keeps the pointer to its world mixed with up to two keys, each with its own mode.
uintptr_t World() {
    const uintptr_t root = std::rotr(At<uint64_t>(g_base + kGameRootRva) - At<uint64_t>(g_base + kGameRootRva + 8), 9);
    if (root == 0) return 0;
    const uintptr_t keys = root + 1760;
    uint64_t world = At<uint64_t>(keys + 48);
    const int count = (std::max)(At<uint8_t>(keys + 40) & 3, 1);
    for (int i = count; i > 0; --i) {
        const uint64_t key = At<uint64_t>(keys + 16 * i);
        const int mode = At<uint8_t>(keys + 16 * i - 7) & 3;
        if (mode == 0) world = world - key - 0x429E0ACA7F8CB710;
        else if (mode == 1) world = (world - key) ^ 0x4850B782369EA882;
    }
    return world;
}

uintptr_t OwnAgent() {
    const uintptr_t world = World();
    if (world == 0) return 0;
    const uintptr_t client = At<uint64_t>(world + 1488) ^ At<uint64_t>(world + 1496) ^ 0x7ABE9754C3A072E7;
    if (client == 0) return 0;
    const uintptr_t player = At<uint64_t>(client + 2328) - At<uint64_t>(client + 2336) - 0x5706C69C8D5EF847;
    if (player == 0) return 0;
    const uintptr_t reference = At<uintptr_t>(player + 1224);
    return reference == 0 ? 0 : At<uintptr_t>(reference + 48);
}

bool GameHasFocus() {
    DWORD process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    return process == GetCurrentProcessId();
}

bool Down(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }

float Axis(int positive, int negative) { return static_cast<float>(Down(positive)) - static_cast<float>(Down(negative)); }

void ReadHotkey(bool focus) {
    const bool down = focus && Down(g_hotkey.key) && Down(VK_MENU) == g_hotkey.alt && Down(VK_CONTROL) == g_hotkey.ctrl &&
        Down(VK_SHIFT) == g_hotkey.shift;
    if (down && !g_hotkeyWasDown) {
        g_active = !g_active;
        Log::Message(Log::Level::Info, "Noclip", "%s", g_active ? "Noclip is on" : "Noclip is off");
    }
    g_hotkeyWasDown = down;
}

float SecondsSinceLastMove() {
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    const float seconds = static_cast<float>(now.QuadPart - g_lastMove) / static_cast<float>(frequency.QuadPart);
    g_lastMove = now.QuadPart;
    return std::clamp(seconds, 0.f, kLongestStep);
}

// Moves the proxy where the keys say: ahead and to the side as the camera looks, up and down along +Y.
void Fly(uintptr_t proxy, float seconds) {
    const float ahead = Axis('W', 'S'), right = Axis('D', 'A'), up = Axis(VK_SPACE, VK_CONTROL);
    Transform camera{};
    g_readCamera(&camera);
    float direction[3]{};
    for (int axis = 0; axis < 3; ++axis) direction[axis] = camera.rows[2][axis] * ahead + camera.rows[0][axis] * right;
    direction[1] += up;
    const float length = std::hypot(direction[0], direction[1], direction[2]);
    if (length < 1e-3f) return;
    const float step = (Down(VK_SHIFT) ? kFastSpeed : kSpeed) * seconds / length;
    float* position = &At<float>(proxy + kProxyPosition);
    for (int axis = 0; axis < 3; ++axis) position[axis] += direction[axis] * step;
}

// The proxy to hold still during this move, or 0 to let the game move the soldier.
uintptr_t PrepareMove(uintptr_t movement) {
    __try {
        const uintptr_t agent = At<uintptr_t>(movement + kMovementAgent);
        if (agent == 0 || agent != OwnAgent()) return 0;
        const bool focus = GameHasFocus();
        ReadHotkey(focus);
        const float seconds = SecondsSinceLastMove();
        if (!g_active) return 0;
        const uintptr_t controller = At<uintptr_t>(movement + kMovementController);
        const uintptr_t proxy = controller == 0 ? 0 : At<uintptr_t>(controller + kControllerProxy);
        if (proxy == 0) return 0;
        if (focus) Fly(proxy, seconds);
        return proxy;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void __fastcall HookMoveSoldier(uintptr_t movement) {
    const uintptr_t proxy = PrepareMove(movement);
    if (proxy == 0) {
        g_origMoveSoldier(movement);
        return;
    }
    auto& maxSweeps = At<int32_t>(proxy + kProxyMaxSweeps);
    const int32_t sweeps = maxSweeps;
    maxSweeps = 0;
    g_origMoveSoldier(movement);
    maxSweeps = sweeps;
    // No fall speed is left over when noclip ends.
    std::fill_n(&At<float>(proxy + kProxyVelocity), 4, 0.f);
}

void LoadHotkey() {
    wchar_t text[32]{};
    const DWORD length = GetEnvironmentVariableW(kHotkeyVariable, text, static_cast<DWORD>(std::size(text)));
    if (length == 0) return;
    const std::optional<Hotkey> hotkey = length < std::size(text) ? ParseHotkey({text, length}) : std::nullopt;
    if (hotkey) g_hotkey = *hotkey;
    else Log::Message(Log::Level::Warn, "Noclip", "%s", "BATTLECAT_DEBUG_NOCLIP_KEY is not a key such as Alt+F5; using Alt+F5");
}

}  // namespace

void InstallNoclip() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) {
        Log::Message(Log::Level::Warn, "Noclip", "%s", "Noclip is not available: tamper protection is not ready");
        return;
    }
    g_base = Crc::g_imageBase;
    Crc::SafeMemoryAccess memory(g_base);
    const auto matches = [&](uint32_t rva, const std::array<uint8_t, 16>& expected) {
        std::array<uint8_t, 16> bytes{};
        return memory.Read(rva, bytes.data(), bytes.size()) && bytes == expected;
    };
    if (!matches(kMoveSoldierRva, kMoveSoldierSig) || !matches(kReadCameraRva, kReadCameraSig)) {
        Log::Message(Log::Level::Warn, "Noclip", "%s", "Noclip is not available for this game version");
        return;
    }
    LoadHotkey();
    g_readCamera = reinterpret_cast<ReadCameraFn>(g_base + kReadCameraRva);
    if (!Hooking::InstallProtected(reinterpret_cast<MoveSoldierFn>(g_base + kMoveSoldierRva), &HookMoveSoldier, &g_origMoveSoldier)) {
        Log::Message(Log::Level::Warn, "Noclip", "%s", "Noclip is not available (hook failed)");
        return;
    }
    Log::Message(Log::Level::Info, "Noclip", "%s", "Noclip is ready (Debug build)");
}

}  // namespace bc::Game
