#pragma once

struct ID3D11DeviceContext4;
struct ID3D11Fence;
struct IDXGISwapChain;

namespace bc::Game {

class FrameDone {
public:
    bool WaitForLast(IDXGISwapChain* swapChain, unsigned syncInterval);
    bool Follow(IDXGISwapChain* swapChain);
    void AfterPresent(IDXGISwapChain* swapChain);

    bool WaitForGraphics(double timeoutMs);
    bool WaitForDisplay(unsigned framesBefore = 0);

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

    long long refreshTime_ = 0;
    unsigned refreshCount_ = 0;
    double refreshTicks_ = 0;
};

}
