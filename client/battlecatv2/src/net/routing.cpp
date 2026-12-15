#include <winsock2.h>
#include <ws2tcpip.h>
#include <winhttp.h>

#include <MinHook.h>

#include <algorithm>
#include <array>
#include <mutex>
#include <vector>

#include "net/routing.h"

namespace bc::Net {
namespace {

std::mutex g_mutex;
std::wstring g_backendWide;
std::string g_backend;
std::wstring g_portWide;
std::string g_portText;
uint16_t g_port = 0;
std::wstring g_proxyHost;
uint16_t g_proxyPort = 0;
sockaddr_in g_proxyAddress{};
std::vector<void*> g_hooks;
decltype(&getaddrinfo) g_originalA;
decltype(&GetAddrInfoW) g_originalW;
decltype(&GetAddrInfoExW) g_originalExW;
decltype(&WinHttpConnect) g_originalConnect;
decltype(&connect) g_originalSocketConnect;
decltype(&WSAConnect) g_originalWSAConnect;

template <class Char>
bool Match(std::basic_string_view<Char> host) {
    if (!host.empty() && host.back() == '.') host.remove_suffix(1);
    constexpr std::array<std::string_view, 3> names{"public-ubiservices.ubi.com", "avatars.ubisoft.com", "avatars.akamai-ubisoft.com"};
    for (const auto name : names) {
        if (host.size() != name.size()) continue;
        bool same = true;
        for (size_t i = 0; i < host.size(); ++i) {
            auto c = host[i];
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (c != name[i]) { same = false; break; }
        }
        if (same) return true;
    }
    return false;
}

template <class Char>
bool HttpsService(const Char* service) {
    if (!service) return false;
    const std::basic_string_view<Char> value(service);
    if (value.size() == 3) return value[0] == '4' && value[1] == '4' && value[2] == '3';
    constexpr std::string_view https = "https";
    if (value.size() != https.size()) return false;
    for (size_t i = 0; i < value.size(); ++i)
        if (value[i] != https[i]) return false;
    return true;
}

const sockaddr* ProxyDestination(const sockaddr* address, int length) {
    if (!address || length < static_cast<int>(sizeof(sockaddr_in)) || address->sa_family != AF_INET) return address;
    const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(address);
    return ntohl(ipv4->sin_addr.s_addr) == INADDR_LOOPBACK && ntohs(ipv4->sin_port) == 11001 ? reinterpret_cast<const sockaddr*>(&g_proxyAddress) : address;
}

int WSAAPI SocketConnect(SOCKET socket, const sockaddr* address, int length) {
    const auto* destination = ProxyDestination(address, length);
    return g_originalSocketConnect(socket, destination, destination == address ? length : static_cast<int>(sizeof(g_proxyAddress)));
}

int WSAAPI SocketWSAConnect(SOCKET socket, const sockaddr* address, int length,
    LPWSABUF callerData, LPWSABUF calleeData, LPQOS sending, LPQOS receiving) {
    const auto* destination = ProxyDestination(address, length);
    return g_originalWSAConnect(socket, destination, destination == address ? length : static_cast<int>(sizeof(g_proxyAddress)), callerData, calleeData, sending, receiving);
}

INT WSAAPI ResolveA(PCSTR node, PCSTR service, const ADDRINFOA* hints, PADDRINFOA* result) {
    const bool redirect = node && Match(std::string_view(node));
    return g_originalA(redirect ? g_backend.c_str() : node, redirect && HttpsService(service) ? g_portText.c_str() : service, hints, result);
}

INT WSAAPI ResolveW(PCWSTR node, PCWSTR service, const ADDRINFOW* hints, PADDRINFOW* result) {
    const bool redirect = node && Match(std::wstring_view(node));
    return g_originalW(redirect ? g_backendWide.c_str() : node, redirect && HttpsService(service) ? g_portWide.c_str() : service, hints, result);
}

INT WSAAPI ResolveExW(PCWSTR node, PCWSTR service, DWORD nameSpace, LPGUID namespaceId,
    const ADDRINFOEXW* hints, PADDRINFOEXW* result, timeval* timeout, LPOVERLAPPED overlapped,
    LPLOOKUPSERVICE_COMPLETION_ROUTINE completion, LPHANDLE cancellation) {
    const bool redirect = node && Match(std::wstring_view(node));
    return g_originalExW(redirect ? g_backendWide.c_str() : node, redirect && HttpsService(service) ? g_portWide.c_str() : service, nameSpace, namespaceId, hints, result, timeout, overlapped, completion, cancellation);
}

HINTERNET WINAPI Connect(HINTERNET session, LPCWSTR hostname, INTERNET_PORT serverPort, DWORD reserved) {
    const bool redirect = hostname && Match(std::wstring_view(hostname));
    return g_originalConnect(session, redirect ? g_backendWide.c_str() : hostname, redirect && serverPort == 443 ? g_port : serverPort, reserved);
}

template <class Function>
bool Add(const wchar_t* module, const char* name, void* detour, Function& original) {
    void* address{};
    if (MH_CreateHookApiEx(module, name, detour, reinterpret_cast<void**>(&original), &address) != MH_OK) return false;
    g_hooks.push_back(address);
    return MH_QueueEnableHook(address) == MH_OK;
}

void Clear() {
    for (auto address : g_hooks) MH_QueueDisableHook(address);
    MH_ApplyQueued();
    for (auto address : g_hooks) MH_RemoveHook(address);
    g_hooks.clear();
}

bool ValidHost(const std::wstring& host) {
    return !host.empty() && host.size() <= 253 && std::all_of(host.begin(), host.end(), [](wchar_t c) {
        return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'.' || c == L'-';
    });
}

}  // namespace

bool Matches(std::wstring_view hostname) { return Match(hostname); }
bool Matches(std::string_view hostname) { return Match(hostname); }

bool InstallRouting(const std::wstring& backendHost, uint16_t backendPort,
                    const std::wstring& proxyListHost, uint16_t proxyListPort) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!ValidHost(backendHost) || !backendPort || !ValidHost(proxyListHost) || !proxyListPort) return false;
    if (!g_hooks.empty()) {
        return g_backendWide == backendHost && g_port == backendPort && g_proxyHost == proxyListHost && g_proxyPort == proxyListPort;
    }
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) return false;
    ADDRINFOW hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    ADDRINFOW* addresses{};
    const auto proxyPortText = std::to_wstring(proxyListPort);
    const auto resolved = GetAddrInfoW(proxyListHost.c_str(), proxyPortText.c_str(), &hints, &addresses);
    if (resolved == 0) {
        g_proxyAddress = *reinterpret_cast<const sockaddr_in*>(addresses->ai_addr);
        FreeAddrInfoW(addresses);
    }
    WSACleanup();
    if (resolved != 0) return false;
    const auto initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) return false;
    if (!LoadLibraryExW(L"winhttp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) ||
        !LoadLibraryExW(L"ws2_32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) return false;
    g_backendWide = backendHost;
    g_backend.resize(backendHost.size());
    std::transform(backendHost.begin(), backendHost.end(), g_backend.begin(), [](wchar_t c) { return static_cast<char>(c); });
    g_port = backendPort;
    g_portText = std::to_string(g_port);
    g_portWide = std::to_wstring(g_port);
    g_proxyHost = proxyListHost;
    g_proxyPort = proxyListPort;
    if (!Add(L"ws2_32.dll", "getaddrinfo", reinterpret_cast<void*>(&ResolveA), g_originalA) ||
        !Add(L"ws2_32.dll", "GetAddrInfoW", reinterpret_cast<void*>(&ResolveW), g_originalW) ||
        !Add(L"ws2_32.dll", "GetAddrInfoExW", reinterpret_cast<void*>(&ResolveExW), g_originalExW) ||
        !Add(L"winhttp.dll", "WinHttpConnect", reinterpret_cast<void*>(&Connect), g_originalConnect) ||
        !Add(L"ws2_32.dll", "connect", reinterpret_cast<void*>(&SocketConnect), g_originalSocketConnect) ||
        !Add(L"ws2_32.dll", "WSAConnect", reinterpret_cast<void*>(&SocketWSAConnect), g_originalWSAConnect) ||
        MH_ApplyQueued() != MH_OK) {
        Clear();
        return false;
    }
    return true;
}

bool InstallRouting(const Config::Values& config) {
    return InstallRouting(config.backendHost, config.backendPort, config.proxyListHost, config.proxyListPort);
}

void RemoveRouting() {
    std::lock_guard<std::mutex> lock(g_mutex);
    Clear();
}

}  // namespace bc::Net
