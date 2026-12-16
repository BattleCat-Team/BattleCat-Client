#pragma once

namespace bc::Diag {

// Writes the exception, the faulting module and offset and the call chain into the game log, and a minidump into the
// logs folder, before the game's own unhandled-exception filter runs. Filters the game installs later are chained
// behind it.
bool InstallCrashReport();

}
