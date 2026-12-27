#pragma once

#include <cstdint>

namespace bc::Game {

void InstallGlobalChatPatch();
void UpdateGlobalChat(uintptr_t client);

}  // namespace bc::Game
