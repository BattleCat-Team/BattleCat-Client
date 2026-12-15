#include "game/server_env.h"

#include <Windows.h>

#include <cstdint>
#include <cstring>
#include <string>

#include <battlecat/native/pe_image.h>

#include "config/config.h"
#include "crc/bootstrap.h"
#include "log/logger.h"
#include "str/str.h"

namespace bc::Game {

namespace {

// The native server-environment settings store: the client reads proxylist/connect_local/connect_dev
// from a map<string,string> behind a magic-static singleton. We resolve the store getter + setter in
// the unpacked image and call setter(getter(), "proxylist", host) -- the same store the client's own
// command-line parser fills when launched with -proxylist <host>. Without it the store is empty, the
// UI shows "unknown", and the client falls back to localhost.
using Getter = void*(__fastcall*)();
using Setter = void(__fastcall*)(void* store, const char* key, const char* value);

struct Text {
    const uint8_t* bytes = nullptr;
    uintptr_t rva = 0;
    size_t size = 0;
    uintptr_t base = 0;
};

// lea reg,[rip+disp32] (REX.W 48/4c; opcode 8D; modrm mod=00 rm=101) whose target == strAddr.
bool IsLeaTo(const uint8_t* p, uintptr_t instrAddr, uintptr_t strAddr) {
    if (!(p[0] == 0x48 || p[0] == 0x4c) || p[1] != 0x8d || (p[2] & 0xc7) != 0x05) return false;
    int32_t disp;
    std::memcpy(&disp, p + 3, 4);
    return instrAddr + 7 + static_cast<uintptr_t>(static_cast<int64_t>(disp)) == strAddr;
}

int FindAllCString(uintptr_t base, uintptr_t end, const char* needle, uintptr_t* out, int cap) {
    const size_t len = std::strlen(needle) + 1;
    int n = 0;
    for (uintptr_t cursor = base; cursor + len <= end && n < cap;) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &region, sizeof(region))) break;
        uintptr_t next = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
        if (next > end) next = end;
        if (next <= cursor) break;
        constexpr DWORD kR = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                             PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if (region.State == MEM_COMMIT && (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0 &&
            (region.Protect & kR) != 0) {
            const auto* d = reinterpret_cast<const uint8_t*>(cursor);
            const size_t sz = next - cursor;
            for (size_t i = 0; i + len <= sz && n < cap; ++i)
                if (std::memcmp(d + i, needle, len) == 0) out[n++] = cursor + i;
        }
        cursor = next;
    }
    return n;
}

int CollectLeas(const Text& t, const uintptr_t* targets, int ntargets, uintptr_t* out, int cap) {
    int n = 0;
    for (size_t i = 0; i + 7 <= t.size && n < cap; ++i)
        for (int k = 0; k < ntargets; ++k)
            if (IsLeaTo(t.bytes + i, t.base + t.rva + i, targets[k])) { out[n++] = t.base + t.rva + i; break; }
    return n;
}

// The nearest `call` (E8 rel32) ending at or just before `lea`; its target is the store getter.
uintptr_t CallBefore(const Text& t, uintptr_t lea, uint32_t maxBack) {
    const uintptr_t textStart = t.base + t.rva;
    if (lea < textStart) return 0;
    const size_t leaOff = lea - textStart;
    for (uint32_t d = 5; d <= maxBack && d <= leaOff; ++d) {
        const size_t p = leaOff - d;
        if (t.bytes[p] != 0xe8) continue;
        int32_t rel;
        std::memcpy(&rel, t.bytes + p + 1, 4);
        return textStart + p + 5 + static_cast<int64_t>(rel);
    }
    return 0;
}

bool GetText(uintptr_t base, Text& t) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<uintptr_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const battlecat::native::PeImage image(
        {reinterpret_cast<const uint8_t*>(base), nt->OptionalHeader.SizeOfImage});
    const auto text = image.FindSection(".text");
    if (!text || !text->Executable()) return false;
    t.base = base;
    t.rva = text->rva;
    t.size = text->size;
    t.bytes = reinterpret_cast<const uint8_t*>(base + text->rva);
    return true;
}

// True if `pat` occurs within `window` bytes of fn's start (bounded by .text).
bool HasBytes(const Text& t, uintptr_t fn, const uint8_t* pat, size_t patLen, size_t window) {
    const uintptr_t textStart = t.base + t.rva;
    if (fn < textStart) return false;
    const size_t off = fn - textStart;
    if (off + patLen > t.size) return false;
    size_t hi = off + window;
    if (hi > t.size - patLen) hi = t.size - patLen;
    for (size_t i = off; i <= hi; ++i)
        if (std::memcmp(t.bytes + i, pat, patLen) == 0) return true;
    return false;
}

// The setter (store,key,value): lea rdx,[rcx+0x60] + mov rbx,r8 (3rd arg) and no map-empty check
// (which every reader has) -- it always inserts.
bool LooksLikeSetter(const Text& t, uintptr_t fn) {
    static const uint8_t leaMap[] = {0x48, 0x8d, 0x51, 0x60};  // lea rdx,[rcx+0x60]
    static const uint8_t movVal[] = {0x49, 0x8b, 0xd8};        // mov rbx,r8
    static const uint8_t empty[] = {0x83, 0x79, 0x68, 0x00};   // cmp dword [rcx+0x68],0
    return HasBytes(t, fn, leaMap, sizeof(leaMap), 0x24) &&
           HasBytes(t, fn, movVal, sizeof(movVal), 0x24) &&
           !HasBytes(t, fn, empty, sizeof(empty), 0x1a);
}

// Store getter: the connect_local reader calls getter() right before loading the key, and the getter
// opens with a magic-static guard (mov eax,[rip]; cmp eax,2).
uintptr_t ResolveGetter(uintptr_t base, uintptr_t end, const Text& t) {
    uintptr_t keyStr[4];
    const int nkey = FindAllCString(base, end, "connect_local", keyStr, 4);
    uintptr_t leas[8];
    const int nlea = nkey ? CollectLeas(t, keyStr, nkey, leas, 8) : 0;
    if (!nlea) return 0;
    const uintptr_t getter = CallBefore(t, leas[0], 0x14);
    const uintptr_t textStart = t.base + t.rva, textEnd = textStart + t.size;
    if (!getter || getter < textStart || getter + 0x20 >= textEnd) return 0;
    const uint8_t* g = t.bytes + (getter - textStart);
    for (int i = 0; i < 0x1c; ++i)
        if (g[i] == 0x8b && g[i + 1] == 0x05)
            for (int j = i; j < i + 0x14; ++j)
                if (g[j] == 0x83 && g[j + 1] == 0xf8 && g[j + 2] == 0x02) return getter;
    return 0;
}

// Setter: the function a getter caller invokes next that matches the setter signature.
uintptr_t ResolveSetter(const Text& t, uintptr_t getter) {
    const uintptr_t textStart = t.base + t.rva, textEnd = textStart + t.size;
    for (size_t i = 0; i + 5 <= t.size; ++i) {
        if (t.bytes[i] != 0xe8) continue;
        int32_t rel;
        std::memcpy(&rel, t.bytes + i + 1, 4);
        if (textStart + i + 5 + static_cast<int64_t>(rel) != getter) continue;
        for (size_t j = i + 5; j + 5 <= t.size && j <= i + 5 + 0x30; ++j) {
            if (t.bytes[j] != 0xe8) continue;
            int32_t r2;
            std::memcpy(&r2, t.bytes + j + 1, 4);
            const uintptr_t tg = textStart + j + 5 + static_cast<int64_t>(r2);
            if (tg < textStart || tg >= textEnd || tg == getter) continue;
            if (LooksLikeSetter(t, tg)) return tg;
            break;
        }
    }
    return 0;
}

std::string NarrowAscii(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t c : w)
        if (c > 0 && c < 128) s.push_back(static_cast<char>(c));
    return s;
}

// Returns true once proxylist is set; false while the image is still unpacking (caller retries).
bool ApplyInner(uintptr_t base) {
    const uintptr_t end = base + reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew)->OptionalHeader.SizeOfImage;
    Text t;
    if (!GetText(base, t)) return false;

    const uintptr_t getter = ResolveGetter(base, end, t);
    if (!getter) return false;  // not unpacked yet; retry
    const uintptr_t setter = ResolveSetter(t, getter);
    if (!setter) { Log::Message(Log::Level::Warn, "Server", "%s", BC_XOR("Could not tell the game where to find the server list").c_str()); return false; }

    const std::string host = NarrowAscii(Config::Get().proxyListHost);
    if (host.empty()) { Log::Message(Log::Level::Trace, "Server", "%s", BC_XOR("no server-list host configured").c_str()); return true; }
    void* const store = reinterpret_cast<Getter>(getter)();
    if (!store) { Log::Message(Log::Level::Warn, "Server", "%s", BC_XOR("Could not reach the game's server settings").c_str()); return false; }
    reinterpret_cast<Setter>(setter)(store, "proxylist", host.c_str());
    Log::Message(Log::Level::Info, "Server", "%s %s", BC_XOR("Server list points to").c_str(), host.c_str());
    return true;
}

int ApplyGuarded(uintptr_t base) {
    __try {
        return ApplyInner(base) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

}  // namespace

int ApplyServerEnvironment() {
    const uintptr_t base = Crc::g_imageBase;
    if (base == 0) return 0;
    const int result = ApplyGuarded(base);
    if (result < 0) Log::Message(Log::Level::Warn, "Server", "%s", BC_XOR("Could not apply the server-list setting").c_str());
    return result < 0 ? 0 : result;
}

}  // namespace bc::Game
