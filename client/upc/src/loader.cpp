#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

// The game imports this DLL; UbiServices loads uplay_r264.dll by name
BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) { return TRUE; }
