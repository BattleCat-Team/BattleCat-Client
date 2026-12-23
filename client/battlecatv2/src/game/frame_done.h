#pragma once

struct ID3D11DeviceContext4;
struct ID3D11Fence;
struct IDXGISwapChain;

namespace bc::Game {

// Waits until the last presented frame is done, for DirectX 11 swap chains without a frame latency
// handle (exclusive fullscreen): until it is on the screen with V-Sync, until the graphics card
// finished it without. Only for the thread that presents.
class FrameDone {
public:
    // Before a frame is presented. False when the state of the last one is not known.
    bool WaitForLast(IDXGISwapChain* swapChain, unsigned syncInterval);
    // Instead of WaitForLast, to only keep track.
    bool Follow(IDXGISwapChain* swapChain);
    void AfterPresent(IDXGISwapChain* swapChain);

    // For the last presented frame, or one before it.
    bool WaitForGraphics(double timeoutMs);
    bool WaitForDisplay(unsigned framesBefore = 0);

    // The shortest time between two refreshes of the screen; 0 when not known yet.
    double RefreshMs() const;

private:
    bool Attach(IDXGISwapChain* swapChain);
    bool SetTimer(double ms);

    IDXGISwapChain* swapChain_ = nullptr;  // not owned, only compared
    ID3D11Fence* fence_ = nullptr;
    ID3D11DeviceContext4* context_ = nullptr;
    void* event_ = nullptr;
    void* timer_ = nullptr;
    unsigned long long fenceValue_ = 0;
    unsigned lastPresent_ = 0;
    bool hasLast_ = false;
    int pause_ = 0;  // frames to leave alone after a wait without an end

    // The last screen refresh that was seen, and the time between two.
    long long refreshTime_ = 0;
    unsigned refreshCount_ = 0;
    double refreshTicks_ = 0;
};

}
