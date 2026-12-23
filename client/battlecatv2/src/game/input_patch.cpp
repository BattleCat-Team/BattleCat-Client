#include "game/input_patch.h"
#include <Windows.h>
#include <dxgi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include "crc/bootstrap.h"
#include "crc/memory.h"
#include "game/frame_done.h"
#include "game/frame_pacer.h"
#include "hook/protected.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

using Signature = std::array<uint8_t, 12>;

struct Site {
    uint32_t rva;
    Signature bytes;
};

// Season 3 (main_1963).
constexpr Site kWindowMessage{0x3322aa0, {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x50, 0x10, 0x48, 0x89, 0x48, 0x08, 0x55}};
constexpr Site kHandOverInput{0x32b3270, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x6c, 0x24, 0x18, 0x56, 0x57}};
constexpr Site kReadInput{0x32aacc0, {0x48, 0x8b, 0xc4, 0x55, 0x56, 0x41, 0x57, 0x48, 0x8d, 0x68, 0xa1, 0x48}};
constexpr Site kFrame{0x499140, {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x48, 0x08, 0x55, 0x53, 0x56, 0x57, 0x41}};
constexpr Site kWaitAndPresent{0x343cfa0, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x6c, 0x24, 0x18, 0x57, 0x48}};
constexpr Site kWaitForDisplay{0x343d0e0, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48}};
constexpr Site kPresent{0x34288b0, {0x4c, 0x8b, 0xdc, 0x53, 0x41, 0x56, 0x48, 0x81, 0xec, 0xa8, 0x00, 0x00}};

// ---- Mouse packets are handed over while they keep coming
//
// The window thread queues every message and hands the queue to the main thread only once
// PeekMessage finds nothing more. A mouse above 1000 Hz can keep it from ever running dry: packets
// of a real one came up to 9 ms late, and at a steady 4000 Hz the view stood still for seconds.
// The queue is now also handed over after a mouse packet, at most once per interval. The hand-over
// takes the game's own lock and already ran on this thread.

constexpr int64_t kHandOverIntervalUs = 500;

using WindowMessageFn = int64_t(__fastcall*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
using HandOverInputFn = int64_t(__fastcall*)();

WindowMessageFn g_origWindowMessage = nullptr;
HandOverInputFn g_handOverInput = nullptr;
int64_t g_handOverInterval = 0;
int64_t g_lastHandOver = 0;  // window thread only

int64_t __fastcall HookWindowMessage(int64_t a1, int64_t a2, int64_t message, int64_t a4, int64_t a5, int64_t a6, int64_t a7, int64_t a8) {
    const int64_t result = g_origWindowMessage(a1, a2, message, a4, a5, a6, a7, a8);
    if (static_cast<uint32_t>(message) == WM_INPUT) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (now.QuadPart - g_lastHandOver >= g_handOverInterval) {
            g_handOverInput();
            g_lastHandOver = now.QuadPart;
        }
    }
    return result;
}

// ---- The mouse is read after the waits of a frame, not before
//
// A frame can wait twice after its mouse input was read, and the picture is late by both:
//
// - With DirectX 11 a finished frame is presented by the main thread, and that only gets to it in
//   the next frame: after the sleep of the frame rate limit and after the next read. At 60 fps the
//   work took 2 ms and the picture went out after 16. Here the main thread presents the frame as
//   soon as it is finished and does the limit's sleep itself, all before the next read. The game's
//   own wait function presents finished frames while it waits; it gets a timer to wait for.
//   With DirectX 12 the render thread presents at once.
// - With "Reduce Latency" on, the game waits for the graphics card right before Present. That wait
//   stays where it is but is timed, and FramePacer moves the read closer to it. (Doing the whole
//   wait before the read is simpler, but cost a quarter of the frame rate with DirectX 12 when
//   processor and graphics card were both busy.)

constexpr size_t kWaitHandleOffset = 0x70;
constexpr size_t kReduceLatencyOffset = 0x48;
constexpr size_t kSyncIntervalOffset = 0x0c;
constexpr size_t kSwapChainOffset = 0xe0;
constexpr size_t kFrameRateLimitOffset = 0x244;  // float, FLT_MAX without a limit
constexpr size_t kLastLimitOffset = 0x248;       // when the limit last let a frame go; 0: it does not sleep
constexpr uint32_t kRendererRva = 0x77b4e71;
constexpr uint8_t kDirectX11 = 1;
constexpr DWORD kGameWaitMs = 1000;    // the game's own limit
constexpr double kMaxFinishMs = 20.0;  // for a frame that is never presented
constexpr double kSpinMs = 0.5;        // the timers are about this precise

using FrameFn = int64_t(__fastcall*)(char*, int64_t, int64_t, int64_t);
using ReadInputFn = int64_t(__fastcall*)();
using PresentFn = int64_t(__fastcall*)(char*, uint32_t, int64_t, int64_t);
using WaitForDisplayFn = int64_t(__fastcall*)(char*, uint32_t, int64_t, int64_t);
using WaitAndPresentFn = int64_t(__fastcall*)(char*, HANDLE);

struct PresentedFrame {
    double released;
    double waited;
};

FrameFn g_origFrame = nullptr;
ReadInputFn g_origReadInput = nullptr;
PresentFn g_origPresent = nullptr;
WaitAndPresentFn g_origWaitAndPresent = nullptr;
WaitForDisplayFn g_origWaitForDisplay = nullptr;
double g_ticksPerMs = 0;
int64_t g_firstTick = 0;
std::atomic<DWORD> g_mainThread{0};

// Main thread only.
HANDLE g_timer = nullptr;
HANDLE g_presentTimer = nullptr;
FramePacer g_pacer;
FrameDone g_frameDone;
bool g_ownWait = false;        // the last frame was presented with the wait of g_frameDone
bool g_ownWaitVSync = false;
RefreshFit g_refreshFit;
uint32_t g_presentedFrame = 0;
char* g_window = nullptr;     // that the frame was presented to
IDXGISwapChain* g_swapChain = nullptr;
double g_lastRead = 0;
double g_presentStart = 0;     // of the last frame, before and after the wait
double g_presentReleased = 0;
char* g_device = nullptr;     // of DirectX 11
double g_limitInterval = 0;   // 0: no limit
double g_nextFrame = 0;       // when the limit lets the next frame go
bool g_presentingEarly = false;

// From the thread that presents to the main thread.
SRWLOCK g_framesLock = SRWLOCK_INIT;
std::array<PresentedFrame, 8> g_frames{};
size_t g_frameCount = 0;

double NowMs() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart - g_firstTick) / g_ticksPerMs;
}

bool SetTimer(HANDLE timer, double fromNow) {
    LARGE_INTEGER due;
    due.QuadPart = -(std::max)(static_cast<int64_t>(fromNow * 10000), int64_t{1});
    return SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != FALSE;
}

void WaitUntil(double end) {
    const double sleep = end - NowMs() - kSpinMs;
    if (sleep > 0 && SetTimer(g_timer, sleep)) {
        WaitForSingleObject(g_timer, kGameWaitMs);
    }
    while (NowMs() < end) {
        YieldProcessor();
    }
}

bool PresentsOnMainThread() {
    return g_device != nullptr && *reinterpret_cast<const uint8_t*>(Crc::g_imageBase + kRendererRva) == kDirectX11;
}

// The game can make a new swap chain between two frames; the old one is gone then.
void ForgetOldSwapChain() {
    if (g_ownWait && *reinterpret_cast<IDXGISwapChain**>(g_window + kSwapChainOffset) != g_swapChain) {
        g_ownWait = false;
    }
}

bool KeepsOrder() {
    return g_ownWait && g_ownWaitVSync && g_refreshFit.ProcessorBusy();
}

bool StartsAtRefresh() {
    return g_ownWait && g_ownWaitVSync && g_refreshFit.Fits();
}

// Presents the last frame once it is finished, if there is time for that.
void PresentEarly() {
    const double now = NowMs();
    const double limit = g_nextFrame - now - kSpinMs;
    const double finish = g_pacer.Limited() || StartsAtRefresh() ? kMaxFinishMs : 0;
    if ((limit <= 0 && finish <= 0) || !SetTimer(g_presentTimer, (std::max)(limit, finish))) {
        return;
    }
    g_presentingEarly = true;
    g_origWaitAndPresent(g_device, g_presentTimer);
    g_presentingEarly = false;
}

int64_t __fastcall HookWaitAndPresent(char* device, HANDLE handle) {
    if (GetCurrentThreadId() == g_mainThread) {
        g_device = device;
    }
    return g_origWaitAndPresent(device, handle);
}

// Exclusive fullscreen with "Reduce Latency": each frame the game waits here until the frame before
// the last one is on the screen, while the last one is not even presented. That order is only good
// when the main thread, and not the graphics card, needs the whole time between two refreshes.
int64_t __fastcall HookWaitForDisplay(char* window, uint32_t frame, int64_t timeout, int64_t a4) {
    if (!g_ownWait || GetCurrentThreadId() != g_mainThread || !PresentsOnMainThread()) {
        return g_origWaitForDisplay(window, frame, timeout, a4);
    }
    ForgetOldSwapChain();
    g_refreshFit.AddProcessor(NowMs() - g_lastRead, g_frameDone.WaitForGraphics(0));
    if (const uint32_t framesBefore = g_presentedFrame - frame; KeepsOrder() && framesBefore <= 1) {
        g_frameDone.WaitForDisplay(framesBefore);
    }
    return 0;
}

// With V-Sync: measures the work for the last frame, and waits until it is on the screen if the next
// one can still make the following refresh. Returns when to read.
double ReadAtRefresh(double read) {
    const bool startsAtRefresh = StartsAtRefresh();
    const double refresh = g_frameDone.RefreshMs();
    const double timeout = startsAtRefresh ? kMaxFinishMs : read - NowMs() - kSpinMs;
    const bool done = g_frameDone.WaitForGraphics(timeout);
    g_refreshFit.AddFrame(done ? g_presentStart - g_lastRead + NowMs() - g_presentReleased : 2 * refresh, refresh);
    return startsAtRefresh && done && g_frameDone.WaitForDisplay() ? (std::max)(NowMs() + g_refreshFit.Spare(), g_nextFrame) : read;
}

int64_t __fastcall HookFrame(char* game, int64_t a2, int64_t a3, int64_t a4) {
    g_mainThread = GetCurrentThreadId();
    const bool limitHere = PresentsOnMainThread();
    if (limitHere) {
        *reinterpret_cast<int64_t*>(game + kLastLimitOffset) = 0;
    }
    const int64_t result = g_origFrame(game, a2, a3, a4);
    const float limit = *reinterpret_cast<const float*>(game + kFrameRateLimitOffset);
    g_limitInterval = limitHere && limit > 0 && limit < (std::numeric_limits<float>::max)() ? 1000.0 / limit : 0;
    return result;
}

int64_t __fastcall HookReadInput() {
    if (PresentsOnMainThread()) {
        ForgetOldSwapChain();
        PresentEarly();
        ForgetOldSwapChain();
    }

    std::array<PresentedFrame, 8> frames;
    AcquireSRWLockExclusive(&g_framesLock);
    const size_t count = g_frameCount;
    std::copy_n(g_frames.begin(), count, frames.begin());
    g_frameCount = 0;
    ReleaseSRWLockExclusive(&g_framesLock);
    for (size_t i = 0; i < count; ++i) {
        g_pacer.AddFrame(frames[i].released, frames[i].waited);
    }

    const double now = (std::max)(NowMs(), g_nextFrame);
    double read = StartsAtRefresh() ? now : g_pacer.NextRead(now);
    if (PresentsOnMainThread() && g_ownWait && g_ownWaitVSync && !KeepsOrder() && g_presentStart >= g_lastRead) {
        read = ReadAtRefresh(read);
    }
    WaitUntil(read);
    g_lastRead = read;
    g_nextFrame = g_limitInterval > 0 ? read + g_limitInterval : 0;
    return g_origReadInput();
}

void AddFrame(double start, double released) {
    AcquireSRWLockExclusive(&g_framesLock);
    if (g_frameCount < g_frames.size()) {
        g_frames[g_frameCount++] = {released, released - start};
    }
    ReleaseSRWLockExclusive(&g_framesLock);
}

int64_t __fastcall HookPresent(char* window, uint32_t frame, int64_t a3, int64_t a4) {
    HANDLE& handle = *reinterpret_cast<HANDLE*>(window + kWaitHandleOffset);
    const HANDLE own = handle;
    const bool reduceLatency = *reinterpret_cast<const int32_t*>(window + kReduceLatencyOffset) != 0;
    const bool mainThread = GetCurrentThreadId() == g_mainThread;
    int64_t result = 0;
    if (reduceLatency && own != nullptr) {
        if (mainThread) {
            g_ownWait = false;
        }
        // The game's wait, done here to time it.
        const double start = NowMs();
        WaitForSingleObject(own, kGameWaitMs);
        const double released = NowMs();
        AddFrame(start, released);
        handle = nullptr;  // Present waits only when there is one
        result = g_origPresent(window, frame, a3, a4);
        handle = own;
    } else if (IDXGISwapChain* swapChain = *reinterpret_cast<IDXGISwapChain**>(window + kSwapChainOffset);
               reduceLatency && swapChain != nullptr && mainThread && PresentsOnMainThread()) {
        // The game has no wait in exclusive fullscreen.
        const double start = NowMs();
        const uint32_t syncInterval = *reinterpret_cast<const uint32_t*>(window + kSyncIntervalOffset);
        const bool wait = syncInterval == 0 || !KeepsOrder();
        const bool known = wait ? g_frameDone.WaitForLast(swapChain, syncInterval) : g_frameDone.Follow(swapChain);
        const double released = NowMs();
        g_ownWait = known;
        g_ownWaitVSync = syncInterval > 0;
        g_window = window;
        g_swapChain = swapChain;
        g_presentedFrame = frame;
        g_presentStart = start;
        g_presentReleased = released;
        if (known && wait) {
            AddFrame(start, released);
        }
        result = g_origPresent(window, frame, a3, a4);
        g_frameDone.AfterPresent(swapChain);
    } else {
        if (mainThread) {
            g_ownWait = false;
        }
        result = g_origPresent(window, frame, a3, a4);
    }
    if (mainThread && g_presentingEarly) {
        SetTimer(g_presentTimer, g_nextFrame - NowMs() - kSpinMs);
    }
    return result;
}

// ---- Installation

bool Matches(Crc::SafeMemoryAccess& memory, const Site& site) {
    Signature actual{};
    return memory.Read(site.rva, actual.data(), actual.size()) && actual == site.bytes;
}

template <typename T>
bool Install(const Site& site, T detour, T* original) {
    return Hooking::InstallProtected(reinterpret_cast<T>(Crc::g_imageBase + site.rva), detour, original);
}

}  // namespace

void InstallInputPatch() {
    if (Crc::g_imageBase == 0 || Crc::g_repatch == nullptr) {
        Log::Message(Log::Level::Warn, "Input", "%s", BC_XOR("Mouse input fixes skipped: tamper protection is not ready").c_str());
        return;
    }
    Crc::SafeMemoryAccess memory(Crc::g_imageBase);
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    g_ticksPerMs = static_cast<double>(frequency.QuadPart) / 1000.0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    g_firstTick = now.QuadPart;

    if (!Matches(memory, kWindowMessage) || !Matches(memory, kHandOverInput)) {
        Log::Message(Log::Level::Warn, "Input", "%s", BC_XOR("The fix for fast mice is not available for this game version").c_str());
    } else {
        g_handOverInterval = frequency.QuadPart * kHandOverIntervalUs / 1000000;
        g_handOverInput = reinterpret_cast<HandOverInputFn>(Crc::g_imageBase + kHandOverInput.rva);
        if (Install(kWindowMessage, &HookWindowMessage, &g_origWindowMessage)) {
            Log::Message(Log::Level::Info, "Input", "%s", BC_XOR("Fix for fast mice is active").c_str());
        } else {
            Log::Message(Log::Level::Warn, "Input", "%s", BC_XOR("Could not turn on the fix for fast mice (hook failed)").c_str());
        }
    }

    if (!Matches(memory, kReadInput) || !Matches(memory, kPresent) || !Matches(memory, kFrame) || !Matches(memory, kWaitAndPresent) ||
        !Matches(memory, kWaitForDisplay)) {
        Log::Message(Log::Level::Warn, "Input", "%s", BC_XOR("The input delay fix is not available for this game version").c_str());
        return;
    }
    g_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    g_presentTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (g_timer == nullptr || g_presentTimer == nullptr) {
        Log::Message(Log::Level::Warn, "Input", "%s", BC_XOR("The input delay fix needs Windows 10 version 1803 or newer").c_str());
        return;
    }
    // HookWaitAndPresent comes last: without it the others leave DirectX 11 as it was.
    if (Install(kPresent, &HookPresent, &g_origPresent) && Install(kReadInput, &HookReadInput, &g_origReadInput) &&
        Install(kFrame, &HookFrame, &g_origFrame) && Install(kWaitForDisplay, &HookWaitForDisplay, &g_origWaitForDisplay) &&
        Install(kWaitAndPresent, &HookWaitAndPresent, &g_origWaitAndPresent)) {
        Log::Message(Log::Level::Info, "Input", "%s", BC_XOR("Input delay fix is active").c_str());
    } else {
        Log::Message(Log::Level::Warn, "Input", "%s", BC_XOR("Could not turn on the input delay fix (hook failed)").c_str());
    }
}

}  // namespace bc::Game
