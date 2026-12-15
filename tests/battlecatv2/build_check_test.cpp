#include <battlecat/build.h>

#include "game/build_check.h"
#include "test.h"

namespace {

using bc::Game::BuildCheck::Check;
using bc::Game::BuildCheck::Verdict;

}

TEST(BuildsThisClientSupportsAreAllowedWithoutAServerList) {
    CHECK(Check("main_1963", battlecat::KnownBuilds(), "") == Verdict::Allowed);
    CHECK(Check("s02_65", battlecat::KnownBuilds(), "") == Verdict::Allowed);
}

TEST(BuildsThisClientDoesNotSupportAreRefusedEvenWhenTheServerListsThem) {
    CHECK(Check("main_2000", battlecat::KnownBuilds(), "") == Verdict::NotSupported);
    CHECK(Check("main_2000", battlecat::KnownBuilds(), "main_1963,main_2000") == Verdict::NotSupported);
    CHECK(Check("", battlecat::KnownBuilds(), "") == Verdict::NotSupported);
}

TEST(TheServerListDecidesAmongSupportedBuilds) {
    CHECK(Check("main_1963", battlecat::KnownBuilds(), "main_1963") == Verdict::Allowed);
    CHECK(Check("s02_65", battlecat::KnownBuilds(), "main_1963, s02_65") == Verdict::Allowed);
    CHECK(Check("s02_65", battlecat::KnownBuilds(), "main_1963") == Verdict::NotAllowed);
    CHECK(Check("s02_65", battlecat::KnownBuilds(), "s02_650") == Verdict::NotAllowed);
    CHECK(Check("main_1963", battlecat::KnownBuilds(), ",") == Verdict::NotAllowed);
}
