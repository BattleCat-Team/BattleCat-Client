#pragma once

#include <cstdint>

namespace bc::Game {

void InstallInputDevicePatch();
void UpdateInputDevice(uintptr_t client);

}  // namespace bc::Game
