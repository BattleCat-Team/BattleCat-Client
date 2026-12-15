#include "battlecat/build.h"

namespace battlecat {

namespace {

#include "generated/builds.inc"

}

std::span<const ClientBuild> KnownBuilds() {
    return kBuilds;
}

const ClientBuild* FindBuild(std::string_view key) {
    for (const ClientBuild& build : kBuilds) {
        if (build.name == key || build.appBuildId == key) {
            return &build;
        }
    }
    return nullptr;
}

}
