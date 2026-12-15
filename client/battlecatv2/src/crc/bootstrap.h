#pragma once

#include <cstdint>

#include "crc/repatch.h"

namespace bc::Crc {

extern uintptr_t g_imageBase;
extern Repatch* g_repatch;

bool Bootstrap();

using PatchHook = void (*)();
void SetPatchWindow(PatchHook enter, PatchHook leave);
void EnterPatchWindow();
void LeavePatchWindow();

}
