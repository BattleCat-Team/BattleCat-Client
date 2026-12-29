#pragma once

namespace bc::Hooking {

bool InstallProtected(void* target, void* detour, void** original);

// Between these two InstallProtected only collects its hooks, which then go in together. The game reads its tamper
// protection's table from front to back, each entry with the help of those before it, and crashes when an entry that it has
// passed changes meanwhile. So the table has to change once, not once per hook.
void BeginProtectedBatch();
bool FinishProtectedBatch();

template <typename T>
bool InstallProtected(T target, T detour, T* original) {
    return InstallProtected(reinterpret_cast<void*>(target), reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

}
