#pragma once

namespace bc::Hooking {

bool InstallProtected(void* target, void* detour, void** original);

template <typename T>
bool InstallProtected(T target, T detour, T* original) {
    return InstallProtected(reinterpret_cast<void*>(target), reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

}
