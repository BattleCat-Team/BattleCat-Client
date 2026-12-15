#include "runtime.h"
#include "../../common/https.h"
#include <ShlObj.h>
#include <roapi.h>
#include <winhttp.h>
#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <winrt/Windows.Foundation.Collections.h>

namespace upc {
namespace {
using winrt::Windows::Data::Json::JsonObject;
std::wstring environment(const wchar_t* key, bool required = true) {
    const auto length = GetEnvironmentVariableW(key, nullptr, 0);
    if (!length && !required) return {};
    if (!length || length > 8192) throw std::runtime_error("Start the game with BattleCatLauncher.exe; the launcher session is missing.");
    std::wstring value(length, L'\0');
    const auto read = GetEnvironmentVariableW(key, value.data(), length);
    if (!read || read >= length) throw std::runtime_error("Invalid launcher session.");
    value.resize(read);
    return value;
}
bool uuid(const std::string& text) {
    if (text.size() != 36) return false;
    for (size_t i = 0; i < text.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (text[i] != '-') return false; }
        else if (!((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'f'))) return false;
    }
    return true;
}
unsigned long long unix_time() {
    FILETIME file{}; GetSystemTimeAsFileTime(&file);
    ULARGE_INTEGER value{}; value.LowPart = file.dwLowDateTime; value.HighPart = file.dwHighDateTime;
    return value.QuadPart / 10000000 - 11644473600ULL;
}
unsigned long long expiry(const std::wstring& text) {
    SYSTEMTIME value{};
    unsigned year, month, day, hour, minute, second;
    if (text.size() != 24 || text.back() != 'Z' || swscanf_s(text.c_str(), L"%u-%u-%uT%u:%u:%u", &year, &month, &day, &hour, &minute, &second) != 6)
        throw std::runtime_error("Invalid ticket expiry from the backend.");
    value.wYear = static_cast<WORD>(year); value.wMonth = static_cast<WORD>(month); value.wDay = static_cast<WORD>(day);
    value.wHour = static_cast<WORD>(hour); value.wMinute = static_cast<WORD>(minute); value.wSecond = static_cast<WORD>(second);
    FILETIME file{};
    if (!SystemTimeToFileTime(&value, &file)) throw std::runtime_error("Invalid backend expiry date.");
    ULARGE_INTEGER result{}; result.LowPart = file.dwLowDateTime; result.HighPart = file.dwHighDateTime;
    return result.QuadPart / 10000000 - 11644473600ULL;
}
/// The backend's name rule: 1-64 UTF-8 bytes without control characters. Anything else never reaches the game.
bool valid_name(const std::string& name) {
    return !name.empty() && name.size() <= 64 && std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; });
}
JsonObject request(Session& session, const wchar_t* path, const JsonObject* body = nullptr) {
    const auto reply = battlecat::http::Request(session.server_key, session.origin, path, body, session.access_token);
    if (reply.status != 200) throw std::runtime_error("The backend rejected the R2 session (HTTP " + std::to_string(reply.status) + ").");
    return reply.body;
}
std::string installed_language() {
    const auto game_directory = directory();
    wchar_t override_language[32]{};
    const DWORD override_length = GetEnvironmentVariableW(L"BATTLECAT_INSTALL_LANGUAGE", override_language, 32);
    if (override_length) {
        auto language = override_length < 32 ? winrt::to_string(override_language) : std::string();
        if (!valid_language(language)) throw std::runtime_error("Invalid installLanguage in the launcher settings.");
        return language;
    }
    const auto state_path = game_directory / L"uplay_install.state";
    std::ifstream file(state_path, std::ios::binary | std::ios::ate);
    if (!file || file.tellg() < 0 || file.tellg() > 1024 * 1024)
        throw std::runtime_error("Missing installer language; set installLanguage in the launcher settings.");
    std::vector<unsigned char> state(static_cast<size_t>(file.tellg()));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(state.data()), state.size())) throw std::runtime_error("Cannot read uplay_install.state.");
    return installation_language(state);
}
}

bool valid_version(unsigned version) { return version == ApiVersion || version == ContextVersion; }
bool valid_language(const std::string& value) {
    return value.size() == 5 && value[2] == '-' && value[0] >= 'a' && value[0] <= 'z' && value[1] >= 'a' && value[1] <= 'z' &&
        value[3] >= 'A' && value[3] <= 'Z' && value[4] >= 'A' && value[4] <= 'Z' && IsValidLocaleName(winrt::to_hstring(value).c_str());
}
std::string installation_language(const std::vector<unsigned char>& state) {
    size_t offset = 0;
    auto varint = [&]() {
        unsigned long long value = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            if (offset >= state.size()) throw std::runtime_error("Truncated installer state.");
            const auto byte = state[offset++];
            if (shift == 63 && byte > 1) throw std::runtime_error("Invalid installer integer.");
            value |= static_cast<unsigned long long>(byte & 127) << shift;
            if (!(byte & 128)) return value;
        }
        throw std::runtime_error("Invalid installer integer.");
    };
    std::string language;
    while (offset < state.size()) {
        const auto tag = varint();
        if (!(tag >> 3)) throw std::runtime_error("Invalid installer field.");
        const auto wire = tag & 7;
        if (wire == 0) { varint(); continue; }
        const auto length = wire == 2 ? varint() : wire == 1 ? 8 : wire == 5 ? 4 : throw std::runtime_error("Invalid installer wire type.");
        if (length > state.size() - offset) throw std::runtime_error("Truncated installer field.");
        if ((tag >> 3) == 3 && wire == 2) {
            if (!language.empty() || length > 16) throw std::runtime_error("Invalid installer language.");
            language.assign(reinterpret_cast<const char*>(state.data() + offset), static_cast<size_t>(length));
        }
        offset += static_cast<size_t>(length);
    }
    if (!valid_language(language)) throw std::runtime_error("Installer state has no valid language.");
    return language;
}
Session::~Session() {
    SecureZeroMemory(access_token.data(), access_token.size() * sizeof(wchar_t));
    SecureZeroMemory(ticket.data(), ticket.size());
}
std::string Session::get_ticket() {
    std::lock_guard<std::mutex> lock(mutex);
    if (ticket.empty() || unix_time() + 30 >= ticket_expires) {
        Apartment apartment;
        JsonObject body;
        auto reply = request(*this, L"/revival/v1/auth/bootstrap-ticket", &body);
        auto value = winrt::to_string(reply.GetNamedString(L"ticket"));
        auto expires = expiry(reply.GetNamedString(L"expiresAt").c_str());
        if (value.empty() || value.size() > 4096 || expires <= unix_time()) throw std::runtime_error("Invalid backend game ticket.");
        ticket = std::move(value); ticket_expires = expires;
    }
    return ticket;
}
/// The game resolves other players through Ubisoft Connect; their names come from the backend.
std::string Session::user_name(const std::string& id) {
    if (!uuid(id)) return {};
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (const auto found = names.find(id); found != names.end()) return found->second;
    }
    Apartment apartment;
    const std::wstring path = L"/revival/v1/auth/users/" + std::wstring(winrt::to_hstring(id));
    const auto reply = battlecat::http::Request(server_key, origin, path.c_str(), nullptr, access_token);
    std::string player;
    if (reply.status == 200) {
        player = winrt::to_string(reply.body.GetNamedString(L"name"));
        if (!valid_name(player)) throw std::runtime_error("The backend sent an invalid player name.");
    } else if (reply.status != 404) throw std::runtime_error("The backend refused a player name (HTTP " + std::to_string(reply.status) + ").");
    log(Level::Detail, "Players", player.empty() ? "The server does not know player " + id : "Player " + id + " is " + player);
    std::lock_guard<std::mutex> lock(mutex);
    return names.emplace(id, player).first->second;
}
std::shared_ptr<Session> load_session(unsigned product) {
    if (product != 15657) throw std::runtime_error("Unsupported R2 product ID.");
    auto session = std::make_shared<Session>();
    session->product = product;
    session->language = installed_language();
    session->origin = environment(L"BATTLECAT_BACKEND_URL");
    session->server_key = environment(L"BATTLECAT_SERVER_KEY", false);
    session->access_token = environment(L"BATTLECAT_ACCESS_TOKEN");
    session->server = winrt::to_string(environment(L"BATTLECAT_SERVER_ID"));
    session->mode = winrt::to_string(environment(L"BATTLECAT_MODE"));
    const auto expected_user = winrt::to_string(environment(L"BATTLECAT_USER_ID"));
    if (!uuid(session->server) || !uuid(expected_user) || (session->mode != "open" && session->mode != "accounts" && session->mode != "discord"))
        throw std::runtime_error("Invalid launcher identity.");
    URL_COMPONENTS url{}; url.dwStructSize = sizeof(url);
    url.dwHostNameLength = url.dwUserNameLength = url.dwPasswordLength = url.dwUrlPathLength = url.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(session->origin.c_str(), 0, 0, &url) || url.nScheme != INTERNET_SCHEME_HTTPS ||
        !url.dwHostNameLength || url.dwUserNameLength || url.dwPasswordLength || url.dwExtraInfoLength ||
        (url.dwUrlPathLength && std::wstring_view(url.lpszUrlPath, url.dwUrlPathLength) != L"/"))
        throw std::runtime_error("Invalid backend HTTPS address.");
    session->server_name = environment(L"BATTLECAT_SERVER_NAME");
    session->discord_url = environment(L"BATTLECAT_DISCORD_URL", false);
    session->github_url = environment(L"BATTLECAT_GITHUB_URL", false);
    session->server_version = environment(L"BATTLECAT_SERVER_VERSION", false);
    if (session->server_version.size() > 32) session->server_version.clear();
    session->fonts = environment(L"BATTLECAT_FONTS", false);
    if (session->server_name.empty() || session->server_name.size() > 64) throw std::runtime_error("Invalid server name.");
    for (const auto* link : {&session->discord_url, &session->github_url}) {
        URL_COMPONENTS parts{}; parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength = static_cast<DWORD>(-1);
        if (!link->empty() && (!WinHttpCrackUrl(link->c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS ||
            !parts.dwHostNameLength || parts.dwUserNameLength || parts.dwPasswordLength))
            throw std::runtime_error("Invalid overlay link from the launcher.");
    }
    Apartment apartment;
    const auto identity = request(*session, L"/revival/v1/auth/session");
    const auto user = identity.GetNamedObject(L"user");
    session->user = winrt::to_string(user.GetNamedString(L"id"));
    session->name = winrt::to_string(user.GetNamedString(L"username"));
    if (session->user != expected_user || !valid_name(session->name))
        throw std::runtime_error("The backend profile does not match the launcher session.");
    session->get_ticket();
    wchar_t appdata[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appdata))) throw std::runtime_error("Cannot locate the player save directory.");
    // Keep the existing profile save directory across the rename.
    session->saves = std::filesystem::path(appdata) / L"XDefiantRevival" / session->server / session->mode / session->user / std::to_string(product);
    std::filesystem::create_directories(session->saves);
    return session;
}
}
