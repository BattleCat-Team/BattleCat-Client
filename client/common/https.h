#pragma once
#include <filesystem>
#include <string>
#include <winrt/Windows.Data.Json.h>

namespace battlecat::http {
struct Reply { unsigned status; winrt::Windows::Data::Json::JsonObject body; };
Reply Request(const std::wstring& serverKey, const std::wstring& origin, const wchar_t* path, const winrt::Windows::Data::Json::JsonObject* body = nullptr, const std::wstring& token = {});
}
