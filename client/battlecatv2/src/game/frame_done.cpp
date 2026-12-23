#include "game/frame_done.h"
#include <Windows.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <algorithm>

namespace bc::Game {

namespace {

constexpr DWORD kGiveUpMs = 100;
constexpr int kPauseFrames = 200;  // a minimized game must not wait each frame
constexpr double kMinRefreshMs = 1;

int64_t Ticks() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

int64_t TicksPerSecond() {
    static const int64_t frequency = [] {
        LARGE_INTEGER value;
        QueryPerformanceFrequency(&value);
        return value.QuadPart;
    }();
    return frequency;
}

template <typename T>
void Drop(T*& object) {
    if (object != nullptr) {
        object->Release();
        object = nullptr;
    }
}

}  // namespace

bool FrameDone::Attach(IDXGISwapChain* swapChain) {
    if (swapChain == swapChain_) {
        return fence_ != nullptr;
    }
    swapChain_ = swapChain;
    hasLast_ = false;
    refreshTicks_ = 0;
    refreshCount_ = 0;
    pause_ = 0;
    Drop(fence_);
    Drop(context_);
    if (event_ == nullptr) {
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    ID3D11Device5* device = nullptr;
    if (event_ == nullptr || timer_ == nullptr || FAILED(swapChain->GetDevice(IID_PPV_ARGS(&device)))) {
        return false;
    }
    ID3D11DeviceContext* context = nullptr;
    device->GetImmediateContext(&context);
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&context_))) || FAILED(device->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
        Drop(context_);
    }
    fenceValue_ = 0;
    context->Release();
    device->Release();
    return fence_ != nullptr;
}

bool FrameDone::WaitForLast(IDXGISwapChain* swapChain, unsigned syncInterval) {
    if (!Attach(swapChain)) {
        return false;
    }
    const bool paused = pause_ > 0;
    if (paused) {
        --pause_;
    }
    const bool known = !paused && (syncInterval > 0 ? WaitForDisplay() : WaitForGraphics(kGiveUpMs));
    // Present sends this to the graphics card with the rest of the frame.
    context_->Signal(fence_, ++fenceValue_);
    return known;
}

bool FrameDone::Follow(IDXGISwapChain* swapChain) {
    if (!Attach(swapChain)) {
        return false;
    }
    context_->Signal(fence_, ++fenceValue_);
    return hasLast_;
}

void FrameDone::AfterPresent(IDXGISwapChain* swapChain) {
    hasLast_ = swapChain == swapChain_ && SUCCEEDED(swapChain->GetLastPresentCount(&lastPresent_));
}

bool FrameDone::WaitForGraphics(double timeoutMs) {
    if (!hasLast_) {
        return false;
    }
    if (fence_->GetCompletedValue() >= fenceValue_) {
        return true;
    }
    if (timeoutMs <= 0 || !SetTimer(timeoutMs) || FAILED(fence_->SetEventOnCompletion(fenceValue_, event_))) {
        return false;
    }
    // An earlier wait that gave up can still set the event, so one wait may not be enough.
    const HANDLE handles[] = {event_, timer_};
    while (WaitForMultipleObjects(2, handles, FALSE, kGiveUpMs) == WAIT_OBJECT_0) {
        if (fence_->GetCompletedValue() >= fenceValue_) {
            return true;
        }
    }
    if (timeoutMs >= kGiveUpMs) {
        pause_ = kPauseFrames;
    }
    return false;
}

bool FrameDone::SetTimer(double ms) {
    LARGE_INTEGER due;
    due.QuadPart = -(std::max)(static_cast<int64_t>(ms * 10000), int64_t{1});
    return SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) != FALSE;
}

double FrameDone::RefreshMs() const {
    return refreshTicks_ * 1000.0 / static_cast<double>(TicksPerSecond());
}

bool FrameDone::WaitForDisplay(unsigned framesBefore) {
    if (!hasLast_) {
        return false;
    }
    const int64_t end = Ticks() + TicksPerSecond() * kGiveUpMs / 1000;
    for (;;) {
        DXGI_FRAME_STATISTICS statistics{};
        if (FAILED(swapChain_->GetFrameStatistics(&statistics)) || statistics.SyncQPCTime.QuadPart == 0) {
            return false;
        }
        if (refreshCount_ != 0 && statistics.SyncRefreshCount != refreshCount_) {
            // The shortest one counts: a screen with a variable rate waits for the frame.
            const double ticks = static_cast<double>(statistics.SyncQPCTime.QuadPart - refreshTime_) /
                                 static_cast<double>(statistics.SyncRefreshCount - refreshCount_);
            if (ticks * 1000 > kMinRefreshMs * static_cast<double>(TicksPerSecond())) {
                refreshTicks_ = refreshTicks_ > 0 ? (std::min)(refreshTicks_ * 1.001, ticks) : ticks;
            }
        }
        refreshTime_ = statistics.SyncQPCTime.QuadPart;
        refreshCount_ = statistics.SyncRefreshCount;
        if (static_cast<int>(statistics.PresentCount - (lastPresent_ - framesBefore)) >= 0) {
            return true;
        }
        const int64_t now = Ticks();
        if (now >= end) {
            pause_ = kPauseFrames;
            return false;
        }
        // Sleep to the next refresh, then look often.
        const double tick = static_cast<double>(TicksPerSecond()) / 10000;  // 0.1 ms
        double sleep = 2 * tick;
        if (refreshTicks_ > 10 * tick) {
            const double since = static_cast<double>(now - refreshTime_);
            if (since < refreshTicks_) {
                sleep = (std::max)(sleep, refreshTicks_ - since);
            }
        }
        if (!SetTimer(sleep * 1000 / static_cast<double>(TicksPerSecond()))) {
            return false;
        }
        WaitForSingleObject(timer_, kGiveUpMs);
    }
}

}
