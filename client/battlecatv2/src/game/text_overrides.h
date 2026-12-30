#pragma once

namespace bc::Game {

/// Gives the game the chosen server's quest files (BATTLECAT_QUEST_FILES, downloaded by the launcher) in place of its
/// own. Only in memory; installed files stay untouched.
void InstallTextOverrides();

}
