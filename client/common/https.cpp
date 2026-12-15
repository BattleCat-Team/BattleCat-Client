#include "https.h"
#include <Windows.h>
#include <algorithm>
#include <stdexcept>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.Collections.h>

namespace battlecat::http {
using winrt::Windows::Data::Json::JsonObject;
std::string Quote(const std::string& value) {
    std::string result = "\"";
    for (char c : value) {
        if (c == '\0') throw std::runtime_error("Invalid backend request.");
        if (c == '\\' || c == '"') result += '\\';
        if (c == '\n') result += "\\n";
        else if (c == '\r') result += "\\r";
        else if (c == '\t') result += "\\t";
        else result += c;
    }
    return result + '"';
}

Reply Request(const std::wstring& serverKey, const std::wstring& origin, const wchar_t* path, const JsonObject* body, const std::wstring& token) {
    const auto tokenUtf8 = winrt::to_string(token);
    if (tokenUtf8.size() > 4096 || !std::all_of(tokenUtf8.begin(), tokenUtf8.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    })) throw std::runtime_error("Invalid saved session.");

    std::string options = "silent\nhttp1.1\nnoproxy = \"*\"\nproto = \"=https\"\nconnect-timeout = 5\nmax-time = 15\n";
    options += "url = " + Quote(winrt::to_string(origin + path)) + "\nwrite-out = \"\\n%{http_code}\"\n";

    if (!serverKey.empty()) {
        const auto key = winrt::to_string(serverKey);
        if (key.size() != 52 || !key.starts_with("sha256//") || key.back() != '=' || !std::all_of(key.begin() + 8, key.end() - 1, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
        })) throw std::runtime_error("Invalid server key.");
        options += "insecure\npinnedpubkey = " + Quote(key) + "\n";
    }

    if (!token.empty()) options += "header = " + Quote("Authorization: Bearer " + tokenUtf8) + "\n";
    if (body) options += "header = \"Content-Type: application/json\"\ndata = " + Quote(winrt::to_string(body->Stringify())) + "\n";
    if (options.size() > 32768) throw std::runtime_error("Backend request is too large.");

    SECURITY_ATTRIBUTES security{ sizeof(security), nullptr, TRUE };
    HANDLE inputRead{}, inputWrite{}, outputRead{}, outputWrite{};
    if (!CreatePipe(&inputRead, &inputWrite, &security, 65536)) throw std::runtime_error("Cannot create backend request pipe.");
    winrt::handle inRead(inputRead), inWrite(inputWrite);
    if (!CreatePipe(&outputRead, &outputWrite, &security, 65536)) throw std::runtime_error("Cannot create backend reply pipe.");
    winrt::handle outRead(outputRead), outWrite(outputWrite);
    SetHandleInformation(inputWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(outputRead, HANDLE_FLAG_INHERIT, 0);
    winrt::handle errorOutput(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, nullptr));
    if (!errorOutput) throw std::runtime_error("Cannot prepare backend connection.");
    SIZE_T size{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size)) throw std::runtime_error("Cannot prepare backend process.");
    struct Cleanup { LPPROC_THREAD_ATTRIBUTE_LIST value; ~Cleanup() { DeleteProcThreadAttributeList(value); } } cleanup{ attributes };
    HANDLE handles[]{ inputRead, outputWrite, errorOutput.get() };
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr))
        throw std::runtime_error("Cannot prepare backend handles.");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = inputRead;
    startup.StartupInfo.hStdOutput = outputWrite;
    startup.StartupInfo.hStdError = errorOutput.get();
    startup.lpAttributeList = attributes;
    wchar_t systemDirectory[MAX_PATH]{};
    if (!GetSystemDirectoryW(systemDirectory, MAX_PATH)) throw std::runtime_error("Cannot locate Windows HTTPS client.");
    const auto executable = std::filesystem::path(systemDirectory) / L"curl.exe";
    std::wstring command = L"\"" + executable.wstring() + L"\" -q --config -";
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &info))
        throw std::runtime_error("The Windows HTTPS client is unavailable. Windows 10 or newer is required.");
    winrt::handle process(info.hProcess), thread(info.hThread);
    inRead.close(); outWrite.close();
    DWORD written{};
    if (!WriteFile(inputWrite, options.data(), static_cast<DWORD>(options.size()), &written, nullptr) || written != options.size()) {
        TerminateProcess(process.get(), 1);
        throw std::runtime_error("Cannot send backend request.");
    }
    inWrite.close();
    std::string output;
    char buffer[4096]; DWORD received{};
    while (ReadFile(outputRead, buffer, sizeof(buffer), &received, nullptr) && received) {
        output.append(buffer, received);
        if (output.size() > 65536) {
            TerminateProcess(process.get(), 1);
            throw std::runtime_error("The backend reply is too large.");
        }
    }
    DWORD code{};
    if (WaitForSingleObject(process.get(), 3000) != WAIT_OBJECT_0 || !GetExitCodeProcess(process.get(), &code)) {
        TerminateProcess(process.get(), 1);
        throw std::runtime_error("The backend connection timed out.");
    }
    if (code) throw std::runtime_error("Cannot establish a trusted HTTPS connection to the selected backend (code " + std::to_string(code) + "). Check its address, certificate and server window.");
    const auto split = output.rfind('\n');
    if (split == std::string::npos || output.size() - split != 4 || !std::all_of(output.begin() + split + 1, output.end(), [](char c) { return c >= '0' && c <= '9'; }))
        throw std::runtime_error("Invalid backend reply.");
    const unsigned status = static_cast<unsigned>(std::stoul(output.substr(split + 1)));
    JsonObject parsed;
    if (status == 204) return { status, parsed };
    if (!JsonObject::TryParse(winrt::to_hstring(output.substr(0, split)), parsed)) throw std::runtime_error("The selected server did not return a valid backend reply.");
    return { status, parsed };
}

}
