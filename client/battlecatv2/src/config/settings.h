#pragma once

#include <cstdint>

#include "log/logger.h"

namespace bc::Settings {

inline constexpr bool kConsoleLog = true;
inline constexpr bool kFileLog = true;
inline constexpr Log::Level kLogLevel = Log::Level::Info;
inline constexpr bool kResolveCrc = true;
inline constexpr bool kDisableVmpVirtualProtect = true;
inline constexpr bool kDiagProofFlip = false;
inline constexpr uint32_t kDiagProofFlipRva = 0x3544b28;
inline constexpr bool kSetServerEnv = true;
inline constexpr bool kFinishSupersededFrontendStreaming = true;

inline constexpr wchar_t kLogFileName[] = L"battlecatv2.log";
inline constexpr wchar_t kConsoleTitle[] = L"BattleCat";

inline constexpr uint16_t kDefaultBackendPort = 443;
inline constexpr uint16_t kDefaultProxyListPort = 11001;

}
