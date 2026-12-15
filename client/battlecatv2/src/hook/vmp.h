#pragma once

namespace bc::Hooking {

// Restores ntdll!NtProtectVirtualMemory's clean syscall stub, removing the guard a
// VMProtect-packed process installs on it. Without this, VirtualProtect on the protected
// image is denied and no .text patch (MinHook enable, CRC reseal) can be written.
// Call once after the image is unpacked and before the first protected write.
bool DisableVmpVirtualProtect();

}
