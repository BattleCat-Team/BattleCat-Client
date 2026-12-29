#include "hook/hook.h"
#include <MinHook.h>

namespace bc::Hooking {

bool Init() {
    return MH_Initialize() == MH_OK;
}

void Shutdown() {
    MH_Uninitialize();
}

bool Create(void* target, void* detour, void** original) {
    return MH_CreateHook(target, detour, original) == MH_OK;
}

bool Enable(void* target) {
    return MH_EnableHook(target) == MH_OK;
}

bool Queue(void* target) {
    return MH_QueueEnableHook(target) == MH_OK;
}

bool EnableQueued() {
    return MH_ApplyQueued() == MH_OK;
}

bool Disable(void* target) {
    return MH_DisableHook(target) == MH_OK;
}

bool Remove(void* target) {
    return MH_RemoveHook(target) == MH_OK;
}

}
