#pragma once

namespace bc::Game {

// Sets the client's native server-environment store so proxylist = the launcher's proxy host (the
// store the client's own -proxylist command-line arg would fill). Without it the client reports an
// empty environment ("unknown") and falls back to localhost. Resolves the store getter + setter in
// the unpacked image, so call it after CRC is ready; returns >0 once the value is set, 0 while the
// image is still unpacking (retry).
int ApplyServerEnvironment();

}  // namespace bc::Game
