#include "game/build_check.h"

namespace bc::Game::BuildCheck {

Verdict Check(std::string_view buildId, std::span<const battlecat::ClientBuild> known, std::string_view allowedBuilds) {
    bool supported = false;
    for (const auto& build : known) {
        supported = supported || build.appBuildId == buildId;
    }
    if (!supported) return Verdict::NotSupported;
    if (allowedBuilds.empty()) return Verdict::Allowed;
    while (!allowedBuilds.empty()) {
        const size_t comma = allowedBuilds.find(',');
        std::string_view item = allowedBuilds.substr(0, comma);
        while (!item.empty() && item.front() == ' ') item.remove_prefix(1);
        while (!item.empty() && item.back() == ' ') item.remove_suffix(1);
        if (item == buildId) return Verdict::Allowed;
        if (comma == std::string_view::npos) break;
        allowedBuilds.remove_prefix(comma + 1);
    }
    return Verdict::NotAllowed;
}

}
