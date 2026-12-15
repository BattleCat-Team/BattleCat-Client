// A minimal curl.exe for Wine/Proton prefixes, which contain no System32 curl.exe.
// BattleCat's UPC loader spawns curl.exe for its backend HTTPS requests on Windows 10+
// (client/common/https.cpp); under Proton that spawn fails and the game cannot init its
// Ubisoft Connect session. The play scripts install this shim as curl.exe in the prefix.
//
// Only the --config interface that helper uses is implemented: silent, http1.1, noproxy,
// proto, connect-timeout, max-time, url, write-out (\n escapes and %{http_code}), insecure,
// pinnedpubkey (sha256//<base64> of the server's DER public key), header, data. Requests go
// through WinHTTP with no proxy and no redirect following, like curl without -L. When a pin
// is given the certificate chain is not checked (as with curl -k) but the pin is: a first
// request without headers or body establishes TLS and the presented key is verified before
// the real request, with its Authorization header, is sent.
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace {

void debug_log(const std::string& line) {
    wchar_t path[32768]{};
    if (!GetEnvironmentVariableW(L"BATTLECAT_DEBUG_CURL_SHIM_LOG", path, static_cast<DWORD>(std::size(path)))) return;
    FILE* file = nullptr;
    if (_wfopen_s(&file, path, L"a") == 0 && file) {
        fprintf(file, "%s\n", line.c_str());
        fclose(file);
    }
}

std::string base64(const unsigned char* data, DWORD length) {
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (DWORD i = 0; i < length; i += 3) {
        const unsigned value = data[i] << 16 | (i + 1 < length ? data[i + 1] << 8 : 0) | (i + 2 < length ? data[i + 2] : 0);
        out += digits[(value >> 18) & 63];
        out += digits[(value >> 12) & 63];
        out += i + 1 < length ? digits[(value >> 6) & 63] : '=';
        out += i + 2 < length ? digits[value & 63] : '=';
    }
    return out;
}

// The SHA-256 (base64) of the certificate's DER SubjectPublicKeyInfo, as curl's pinnedpubkey expects.
bool server_key_matches(HINTERNET request, const std::string& pin) {
    PCCERT_CONTEXT certificate = nullptr;
    DWORD size = sizeof(certificate);
    if (!WinHttpQueryOption(request, WINHTTP_OPTION_SERVER_CERT_CONTEXT, &certificate, &size) || !certificate) {
        debug_log("pin: cert context query failed, error " + std::to_string(GetLastError()));
        return false;
    }
    DWORD der_size = 0;
    CryptEncodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO, &certificate->pCertInfo->SubjectPublicKeyInfo, 0, nullptr, nullptr, &der_size);
    std::vector<unsigned char> der(der_size);
    const bool encoded = der_size > 0 && CryptEncodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO,
        &certificate->pCertInfo->SubjectPublicKeyInfo, 0, nullptr, der.data(), &der_size) != FALSE;
    CertFreeCertificateContext(certificate);
    if (!encoded) {
        debug_log("pin: public key encode failed, error " + std::to_string(GetLastError()));
        return false;
    }
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32];
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
              BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0 &&
              BCryptHashData(hash, der.data(), static_cast<ULONG>(der_size), 0) == 0 &&
              BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok) debug_log("pin: hashing the public key failed");
    else if (base64(digest, sizeof(digest)) != pin)
        debug_log("pin: presented sha256//" + base64(digest, sizeof(digest)) + ", expected sha256//" + pin);
    return ok && base64(digest, sizeof(digest)) == pin;
}

// A curl config string value: quoted with backslash escapes, or bare to the end of the line.
std::string unquote(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos) return {};
    const std::string value = text.substr(first);
    if (value[0] != '"') return value;
    std::string out;
    for (size_t i = 1; i < value.size(); ++i) {
        if (value[i] == '\\' && i + 1 < value.size()) {
            const char escaped = value[++i];
            out += escaped == 'n' ? '\n' : escaped == 'r' ? '\r' : escaped == 't' ? '\t' : escaped;
        } else if (value[i] == '"') break;
        else out += value[i];
    }
    return out;
}

std::string expand(const std::string& format, unsigned status) {
    std::string out;
    for (size_t i = 0; i < format.size(); ++i) {
        if (format[i] == '\\' && i + 1 < format.size()) {
            const char escaped = format[++i];
            out += escaped == 'n' ? '\n' : escaped == 'r' ? '\r' : escaped == 't' ? '\t' : escaped;
        } else if (format.compare(i, 12, "%{http_code}") == 0) {
            out += std::to_string(status);
            i += 11;
        } else out += format[i];
    }
    return out;
}

struct Request {
    HINTERNET session = nullptr;
    HINTERNET connect = nullptr;
    const std::wstring& path;
    bool post = false;
    bool insecure = false;

    // One request on the connection; with headers and data empty it only establishes TLS.
    HINTERNET open(const std::vector<std::string>& headers, const std::string& data) const {
        HINTERNET request = WinHttpOpenRequest(connect, post ? L"POST" : L"GET", path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!request) return nullptr;
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
        if (insecure) {
            DWORD flags = SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                          SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
            WinHttpSetOption(request, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
        }
        for (const auto& header : headers) {
            const std::wstring wide(header.begin(), header.end());
            WinHttpAddRequestHeaders(request, wide.c_str(), static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
        }
        const bool sent = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            post && !data.empty() ? const_cast<char*>(data.data()) : WINHTTP_NO_REQUEST_DATA,
            static_cast<DWORD>(data.size()), static_cast<DWORD>(data.size()), 0) != FALSE &&
            WinHttpReceiveResponse(request, nullptr) != FALSE;
        if (!sent) { WinHttpCloseHandle(request); return nullptr; }
        return request;
    }

    std::string read(HINTERNET request) const {
        DWORD status = 0, size = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
        std::string body;
        for (;;) {
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(request, &available) || !available) break;
            std::vector<char> chunk(available);
            DWORD received = 0;
            if (!WinHttpReadData(request, chunk.data(), available, &received)) break;
            chunk.resize(received);
            body.append(chunk.begin(), chunk.end());
        }
        return body;
    }

    void close() const {
        if (connect) WinHttpCloseHandle(connect);
        if (session) WinHttpCloseHandle(session);
    }
};

} // namespace

int main() {
    std::string input;
    char buffer[4096];
    size_t count = 0;
    while ((count = fread(buffer, 1, sizeof(buffer), stdin)) > 0) input.append(buffer, count);

    std::map<std::string, std::string> options;
    std::vector<std::string> headers;
    size_t line_at = 0;
    while (line_at < input.size()) {
        const size_t end = input.find('\n', line_at);
        const std::string line = input.substr(line_at, end == std::string::npos ? end : end - line_at);
        line_at = end == std::string::npos ? input.size() : end + 1;
        const size_t equal = line.find('=');
        if (equal == std::string::npos) { options[line] = ""; continue; }
        const std::string key = line.substr(0, line.find_last_not_of(" \t\r", equal - 1) + 1);
        if (key == "header") headers.push_back(unquote(line.substr(equal + 1)));
        else options[key] = unquote(line.substr(equal + 1));
    }
    const std::string& pinned = options["pinnedpubkey"];
    const std::string pin = pinned.starts_with("sha256//") ? pinned.substr(8) : "";
    const bool insecure = options.count("insecure") > 0 || !pin.empty();

    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength =
        parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    const std::wstring url(options["url"].begin(), options["url"].end());
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) return 3;
    const std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);

    Request request{nullptr, nullptr, path, options.count("data") > 0, insecure};
    request.session = WinHttpOpen(L"BattleCatCurlShim", WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!request.session) return 7;
    const int connect_timeout = options.count("connect-timeout") ? std::stoi(options["connect-timeout"]) * 1000 : 0;
    const int total_timeout = options.count("max-time") ? std::stoi(options["max-time"]) * 1000 : 0;
    if (connect_timeout || total_timeout)
        WinHttpSetTimeouts(request.session, connect_timeout, total_timeout, total_timeout, total_timeout);
    request.connect = WinHttpConnect(request.session,
        std::wstring(parts.lpszHostName, parts.dwHostNameLength).c_str(), parts.nPort, 0);
    if (!request.connect) { request.close(); return 7; }

    debug_log(std::string("request ") + (options.count("data") ? "POST" : "GET") + " pin=" + (pin.empty() ? "none" : "present"));
    if (!pin.empty()) {
        HINTERNET probe = request.open({}, "");
        debug_log(std::string("probe ") + (probe ? "opened" : "failed, error " + std::to_string(GetLastError())));
        const bool matches = probe && server_key_matches(probe, pin);
        if (probe) WinHttpCloseHandle(probe);
        if (!matches) { request.close(); return 60; }
    }
    HINTERNET reply = request.open(headers, options["data"]);
    debug_log(std::string("reply ") + (reply ? "opened" : "failed, error " + std::to_string(GetLastError())));
    if (!reply) { request.close(); return 56; }
    const std::string body = request.read(reply);
    debug_log("body " + std::to_string(body.size()) + " bytes: " + body.substr(0, 120));
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(reply, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
    WinHttpCloseHandle(reply);
    request.close();
    fwrite(body.data(), 1, body.size(), stdout);
    const std::string tail = expand(options["write-out"], status);
    fwrite(tail.data(), 1, tail.size(), stdout);
    return 0;
}
