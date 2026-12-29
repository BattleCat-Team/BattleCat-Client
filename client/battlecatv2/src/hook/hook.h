#pragma once

namespace bc::Hooking {

bool Init();
void Shutdown();

bool Create(void* target, void* detour, void** original);
bool Enable(void* target);
// Turns on all queued hooks together.
bool Queue(void* target);
bool EnableQueued();
bool Disable(void* target);
bool Remove(void* target);

template <typename T>
bool Create(T target, T detour, T* original) {
    return Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

}
