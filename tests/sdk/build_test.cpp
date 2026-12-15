#include "test.h"
#include "battlecat/build.h"

using namespace battlecat;

TEST(BuildsAreFoundByNameAndAppBuildId) {
    CHECK(FindBuild("season3") == FindBuild("main_1963"));
    CHECK(FindBuild("season2") == FindBuild("s02_65"));
    CHECK(FindBuild("season3") != nullptr && FindBuild("season2") != nullptr);
    CHECK(FindBuild("beta") == nullptr);
    CHECK(KnownBuilds().size() == 2);
}

TEST(OnlySeason3HasFrontendStreamingAndTheCollisionSite) {
    const ClientBuild& season3 = *FindBuild("season3");
    const ClientBuild& season2 = *FindBuild("season2");
    CHECK(season3.native.worldLoading.streaming.has_value());
    CHECK(!season2.native.worldLoading.streaming.has_value());
    CHECK(season3.native.playerCollisionTeamCheck.has_value());
    CHECK(!season2.native.playerCollisionTeamCheck.has_value());
    CHECK(season3.native.worldLoading.context.cipher == ContextCipher::SubtractRotate);
    CHECK(season2.native.worldLoading.context.cipher == ContextCipher::XorBias);
}
