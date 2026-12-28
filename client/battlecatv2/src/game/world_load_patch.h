#pragma once

namespace bc::Game {

void InstallWorldLoadPatch();
bool IsWorldLoadHookActive();
bool IsWorldLoading();

}  // namespace bc::Game
