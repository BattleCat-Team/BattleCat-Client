#pragma once
#include <filesystem>
#include <string>
#include <winrt/Windows.Data.Json.h>

namespace battlecat::http {
struct Reply { unsigned status; winrt::Windows::Data::Json::JsonObject body; };
// A server key (`sha256//<base64>`) replaces certificate checks: the server must present exactly that
// public key, as servers without a domain sign their own certificates.
Reply Request(const std::wstring& serverKey, const std::wstring& origin, const wchar_t* path, const winrt::Windows::Data::Json::JsonObject* body = nullptr, const std::wstring& token = {});
}
