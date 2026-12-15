#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "config/config.h"

namespace bc::Net {

bool Matches(std::wstring_view hostname);
bool Matches(std::string_view hostname);

bool InstallRouting(const Config::Values& config);
bool InstallRouting(const std::wstring& backendHost, uint16_t backendPort, const std::wstring& proxyListHost, uint16_t proxyListPort);
void RemoveRouting();

}
