#include "runtime.h"
#include <crtdbg.h>
#include <cstdio>

static void callback(unsigned long, void*) {}
static bool cycle() {
    auto* ctx = UPC_ContextCreate(upc::ApiVersion, nullptr);
    if (!ctx) return false;
    for (int i = 0; i < 10; ++i) {
        UPC_User* user = nullptr;
        UPC_ProductList* products = nullptr;
        int userHandle = UPC_UserGet(ctx, nullptr, &user, (void*)callback, nullptr);
        int productHandle = UPC_ProductListGet(ctx, nullptr, 0, &products, (void*)callback, nullptr);
        if (userHandle <= 0 || productHandle <= 0 || !user || !products) return false;
        if (i & 1) UPC_Cancel(ctx, userHandle);
        UPC_Update(ctx);
        auto state = upc::acquire(ctx);
        if (!state->callbacks.empty() || !state->pending.empty()) return false;
        UPC_UserFree(ctx, user);
        UPC_ProductListFree(ctx, products);
    }
    UPC_ContextFree(ctx);
    return !upc::acquire(ctx);
}
int main() {
    auto session = std::make_shared<upc::Session>();
    session->name = "stress-player"; session->user = "stress-user"; session->product = 15657;
    upc::set_session(session);
    for (int i = 0; i < 10; ++i) if (!cycle()) return 1;
    _CrtMemState before{}, after{}, difference{};
    _CrtMemCheckpoint(&before);
    for (int i = 0; i < 2000; ++i) if (!cycle()) return 1;
    _CrtMemCheckpoint(&after);
    bool leak = _CrtMemDifference(&difference, &before, &after) != 0;
    std::printf("%s 20,000 UserGet/ProductListGet cycles, 2,000 contexts, canceled callbacks: live CRT allocation delta=%zu bytes/%zu blocks\n",
        leak ? "FAIL" : "PASS", difference.lSizes[_NORMAL_BLOCK], difference.lCounts[_NORMAL_BLOCK]);
    return leak ? 1 : 0;
}
