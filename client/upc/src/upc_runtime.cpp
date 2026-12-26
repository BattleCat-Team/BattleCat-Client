#include "social.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <new>
#include <stdexcept>

namespace {
    void trace_social(const char* name, const char* message = "") {
        upc::log(upc::Level::Info, "Social", *message ? std::string(name) + ": " + message : std::string(name));
    }

    // The type leads the game's 88-byte event record; overlay events carry no data.
    int next_event(void* context, void* outEvent, bool consume) {
        auto ctx = upc::acquire(context); if (!ctx || !outEvent) return -2;
        std::lock_guard<std::mutex> lock(ctx->mutex);
        if (ctx->events.empty()) return -6;
        std::memset(outEvent, 0, 88);
        *static_cast<unsigned*>(outEvent) = ctx->events.front();
        if (consume) ctx->events.pop_front();
        return 0;
    }
}

UPC_API const char* UPC_ErrorToString(int param_1) {
    return upc::boundary(__FUNCTION__, [&]() -> const char* {
        switch (param_1) {
        case 0: return "Success"; case -1: return "Declined"; case -2: return "Invalid arguments";
        case -3: return "Uninitialized subsystem"; case -4: return "Communication error"; case -5: return "Memory error";
        case -6: return "Not found"; case -7: return "End of file"; case -8: return "Limit reached";
        case -9: return "Unauthorized action"; case -10: return "Internal error"; case -11: return "Aborted";
        case -13: return "Failed precondition"; case -14: return "Unavailable"; default: return "Unknown error";
        }
        });
}

UPC_API int UPC_AchievementImageFree(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_AchievementImageGet(void* context, unsigned, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_AchievementListFree(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_AchievementListGet(void* context, void*, unsigned, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_AchievementUnlock(void* context, unsigned, void* inOptCallback, void* inOptCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inOptCallback, inOptCallbackData);
        });
}

UPC_API int UPC_ApplicationIdGet(void* context, const char** outAppId) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!upc::acquire(context) || !outAppId) return -2;
        *outAppId = "66333333-e688-4d1f-b693-39267e890df2";
        return 0;
        });
}

UPC_API int UPC_AvatarFree(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_AvatarGet(void* context, const char*, unsigned, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_AvatarGet");
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_BlacklistAdd(void* context, void*, void* inOptCallback, void* inOptCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inOptCallback, inOptCallbackData);
        });
}

UPC_API int UPC_BlacklistHas(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_BlacklistHas");
        // The game reads any nonzero result as blocked. BattleCat has no block list.
        return upc::acquire(context) ? 0 : -2;
        });
}

UPC_API int UPC_BlacklistHas_Extended(void* context, void*, void* outIsBlacklisted) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_BlacklistHas_Extended");
        if (!upc::acquire(context) || !outIsBlacklisted) return -2;
        *static_cast<int*>(outIsBlacklisted) = 0;
        return 0;
        });
}

UPC_API void UPC_Cancel(void* context, int inHandle) {
    return upc::boundary(__FUNCTION__, [&]() -> void {
        upc::cancel(context, inHandle);
        });
}

UPC_API void* UPC_ContextCreate(unsigned inVersion, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> void* {
        if (!upc::valid_version(inVersion)) return nullptr;
        return upc::create_context();
        });
}

UPC_API int UPC_ContextFree(void* context) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::close_context(context);
        });
}

UPC_API int UPC_CPUScoreGet(void* context, unsigned*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API const char* UPC_EmailGet(void* context) {
    return upc::boundary(__FUNCTION__, [&]() -> const char* {
        return upc::acquire(context) ? "" : nullptr;
        });
}

UPC_API int UPC_EmailGet_Extended(void* context, const char** outEmail) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!upc::acquire(context) || !outEmail) return -2;
        *outEmail = ""; return 0;
        });
}

UPC_API int UPC_EventNextPeek(void* context, void* outEvent) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return next_event(context, outEvent, false);
        });
}

UPC_API int UPC_EventNextPoll(void* context, void* outEvent) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return next_event(context, outEvent, true);
        });
}

UPC_API int UPC_EventRegisterHandler(void* context, unsigned inType, void* inHandler, void* inOptData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_EventRegisterHandler", std::to_string(inType).c_str());
        auto ctx = upc::acquire(context); if (!ctx || !inHandler) return -2;
        std::lock_guard<std::mutex> lock(ctx->mutex);
        if (ctx->handlers.size() >= 64 && !ctx->handlers.count(inType)) return -8;
        ctx->handlers[inType] = { inHandler, inOptData }; return 0;
        });
}

UPC_API int UPC_EventUnregisterHandler(void* context, unsigned inType) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        auto ctx = upc::acquire(context); if (!ctx) return -2;
        std::lock_guard<std::mutex> lock(ctx->mutex); ctx->handlers.erase(inType); return 0;
        });
}

UPC_API int UPC_FriendAdd(void* context, void*, void* inOptCallback, void* inOptCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_FriendAdd", "Unavailable");
        return upc::unsupported(context, inOptCallback, inOptCallbackData);
        });
}

UPC_API int UPC_FriendCheck(void* context, char*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_FriendCheck");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_FriendCheck_Extended(void* context, char*, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_FriendCheck_Extended");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_FriendListFree(void* context, void* inFriendList) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!inFriendList) return -2;
        auto friends = static_cast<UPC_UserList*>(inFriendList);
        for (unsigned i = 0; i < friends->count; ++i) UPC_UserFree(context, friends->list[i]);
        delete[] friends->list; delete friends; return 0;
        });
}

UPC_API int UPC_FriendListGet(void* context, unsigned, void* outFriendList, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_FriendListGet");
        auto ctx = upc::acquire(context); if (!ctx || !outFriendList) return -2;
        auto out = static_cast<UPC_UserList**>(outFriendList);
        *out = nullptr;
        return upc::complete_async(ctx, inCallback, inCallbackData, [session = ctx->session, out]() -> upc::Finish {
            const auto reply = upc::social::request(*session, L"snapshot");
            if (reply.status != 200) return {};
            return [snapshot = reply.body, out] { *out = upc::social::friend_list(snapshot); return 0; };
            });
        });
}

UPC_API int UPC_FriendRemove(void* context, void* inUserIdUtf8, void* inOptCallback, void* inOptCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_FriendRemove");
        auto ctx = upc::acquire(context); if (!ctx || !inUserIdUtf8 || !inOptCallback) return -2;
        std::wstring id(winrt::to_hstring(static_cast<const char*>(inUserIdUtf8)));
        return upc::complete_async(ctx, inOptCallback, inOptCallbackData, [session = ctx->session, id]() -> upc::Finish {
            const int result = upc::social::act(*session, L"friends/remove", id).status == 204 ? 0 : -13;
            return [result] { return result; };
            });
        });
}

UPC_API int UPC_GPUScoreGet(void* context, unsigned*, float*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API const char* UPC_IdGet(void* context) {
    return upc::boundary(__FUNCTION__, [&]() -> const char* {
        auto ctx = upc::acquire(context); return ctx ? ctx->session->user.c_str() : nullptr;
        });
}

UPC_API int UPC_IdGet_Extended(void* context, const char** outId) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        auto ctx = upc::acquire(context); if (!ctx || !outId) return -2;
        *outId = ctx->session->user.c_str(); return 0;
        });
}

UPC_API int UPC_Init(unsigned inVersion, int appid) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!upc::valid_version(inVersion)) return 2;
        static std::mutex initialization;
        std::lock_guard<std::mutex> lock(initialization);
        if (upc::initialized()) return 6;
        auto session = upc::load_session(static_cast<unsigned>(appid));
        upc::log(upc::Level::Info, "Account", "Signed in as " + session->name + " on "
            + winrt::to_string(session->server_name) + " (game language " + session->language + ")");
        upc::social::enable_hotkey(session);
        upc::set_session(std::move(session));
        return 0;
        }, 1);
}

UPC_API int UPC_InstallChunkListFree(void*, UPC_InstallChunkList* aChunkList) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!aChunkList) return -2;
        delete[] aChunkList->list; delete aChunkList; return 0;
        });
}

UPC_API int UPC_InstallChunkListGet(void* context, UPC_InstallChunkList** outChunkList) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!upc::acquire(context) || !outChunkList) return -2;
        *outChunkList = new UPC_InstallChunkList{};
        return 0;
        });
}

UPC_API int UPC_InstallChunksOrderUpdate(void* context, void*, unsigned inChunkCount) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!upc::acquire(context)) return -2;
        return inChunkCount == 0 ? 0 : -14;
        });
}

UPC_API int UPC_InstallChunksOrderUpdate_Extended(void* context, void* inChunkIds, unsigned inChunkCount, void*, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return UPC_InstallChunksOrderUpdate(context, inChunkIds, inChunkCount);
        });
}

UPC_API int UPC_InstallChunksPresenceCheck(void* context, void*, unsigned inChunkCount) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!upc::acquire(context)) return -2;
        return inChunkCount == 0 ? 0 : -14;
        });
}

UPC_API const char* UPC_InstallLanguageGet(void* context) {
    return upc::boundary(__FUNCTION__, [&]() -> const char* {
        auto ctx = upc::acquire(context); return ctx ? ctx->session->language.c_str() : nullptr;
        });
}

UPC_API int UPC_InstallLanguageGet_Extended(void* context, const char** outInstallLanguage) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        auto ctx = upc::acquire(context); if (!ctx || !outInstallLanguage) return -2;
        *outInstallLanguage = ctx->session->language.c_str(); return 0;
        });
}

UPC_API int UPC_IsCrossBootAllowed(void* context, unsigned, bool* outIsCrossBootAllowed, void*, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!upc::acquire(context) || !outIsCrossBootAllowed) return -2;
        *outIsCrossBootAllowed = false; return 0;
        });
}

UPC_API int UPC_LaunchApp(void* context, unsigned, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_MultiplayerInvite(void* context, void*, void* inOptCallback, void* inOptCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_MultiplayerInvite");
        return upc::unsupported(context, inOptCallback, inOptCallbackData);
        });
}

UPC_API int UPC_MultiplayerInviteAnswer(void* context, void*, unsigned, void* inOptCallback, void* inOptCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_MultiplayerInviteAnswer");
        return upc::unsupported(context, inOptCallback, inOptCallbackData);
        });
}

UPC_API int UPC_MultiplayerSessionClear(void* context) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_MultiplayerSessionClear");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_MultiplayerSessionClear_Extended(void* context, void*, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_MultiplayerSessionClear_Extended");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_MultiplayerSessionFree(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_MultiplayerSessionGet(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_MultiplayerSessionGet");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_MultiplayerSessionSet(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_MultiplayerSessionSet");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_MultiplayerSessionSet_Extended(void* context, void*, void*, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_MultiplayerSessionSet_Extended");
        return upc::unsupported(context);
        });
}

UPC_API const char* UPC_NameGet(void* context) {
    return upc::boundary(__FUNCTION__, [&]() -> const char* {
        auto ctx = upc::acquire(context); return ctx ? ctx->session->name.c_str() : nullptr;
        });
}

UPC_API int UPC_NameGet_Extended(void* context, const char** outName) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        auto ctx = upc::acquire(context); if (!ctx || !outName) return -2;
        *outName = ctx->session->name.c_str(); return 0;
        });
}

UPC_API int UPC_OverlayFriendInvitationShow(void* context, void*, unsigned) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_OverlayFriendInvitationShow");
        auto ctx = upc::acquire(context); if (!ctx) return -2;
        upc::social::show_overlay(ctx->session);
        return 0;
        });
}

UPC_API int UPC_OverlayFriendInvitationShow_Extended(void* context, void*, unsigned, void*, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_OverlayFriendInvitationShow_Extended");
        auto ctx = upc::acquire(context); if (!ctx) return -2;
        upc::social::show_overlay(ctx->session);
        return 0;
        });
}

UPC_API int UPC_OverlayFriendSelectionFree(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_OverlayFriendSelectionShow(void* context, void*, unsigned, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_OverlayFriendSelectionShow", "Unavailable");
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_OverlayMicroAppShow(void* context, void* inAppName, void*, void* inCallback, void* inOptCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_OverlayMicroAppShow", inAppName ? static_cast<const char*>(inAppName) : "");
        auto ctx = upc::acquire(context); if (!ctx) return -2;
        upc::social::show_overlay(ctx->session);
        return upc::complete(ctx, inCallback, inOptCallbackData, 0);
        });
}

UPC_API int UPC_OverlayNotificationShow(void* context, unsigned) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_OverlayNotificationShow");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_OverlayNotificationShow_Extended(void* context, unsigned, void*, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_OverlayShow(void* context, unsigned, void* inOptCallback, void* inOptCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_OverlayShow");
        auto ctx = upc::acquire(context); if (!ctx) return -2;
        upc::social::show_overlay(ctx->session);
        return upc::complete(ctx, inOptCallback, inOptCallbackData, 0);
        });
}

UPC_API int UPC_ProductConsume(void* context, unsigned, unsigned, void*, void*, void*, void* inCallback, void* inOptCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inOptCallbackData);
        });
}

UPC_API int UPC_ProductConsumeSignatureFree(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_ProductListFree(void*, UPC_ProductList* inProductList) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!inProductList) return -2;
        for (unsigned i = 0; i < inProductList->count; ++i) delete inProductList->list[i];
        delete[] inProductList->list; delete inProductList; return 0;
        });
}

UPC_API int UPC_ProductListGet(void* context, char* inOptUserIdUtf8, unsigned, UPC_ProductList** outProductList, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        auto ctx = upc::acquire(context); if (!ctx || !outProductList) return -2;
        *outProductList = nullptr;
        if (inOptUserIdUtf8 && *inOptUserIdUtf8 && ctx->session->user != inOptUserIdUtf8)
            return upc::complete(ctx, inCallback, inCallbackData, -6);
        auto release = [](UPC_ProductList* value) { UPC_ProductListFree(nullptr, value); };
        std::unique_ptr<UPC_ProductList, decltype(release)> products(new UPC_ProductList{}, release);
        products->list = new UPC_Product * [1] {};
        products->count = 1;
        products->list[0] = new UPC_Product{ ctx->session->product, 1, 1, 3, 0, 1 };
        *outProductList = products.release();
        const auto request = upc::complete(ctx, inCallback, inCallbackData, 0);
        if (request < 0) { UPC_ProductListFree(context, *outProductList); *outProductList = nullptr; }
        return request;
        });
}

UPC_API int UPC_RichPresenceSet(void* context, unsigned inId, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_RichPresenceSet");
        auto ctx = upc::acquire(context); if (!ctx) return -2;
        std::lock_guard<std::mutex> lock(ctx->mutex); ctx->presence = std::to_string(inId); return 0;
        });
}

UPC_API int UPC_RichPresenceSet_Extended(void* context, unsigned inId, void* inOptTokenList, void*, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return UPC_RichPresenceSet(context, inId, inOptTokenList);
        });
}

UPC_API int UPC_ShowBrowserUrl(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_ShowBrowserUrl");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_OverlayBrowserUrlShow(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_OverlayBrowserUrlShow");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_StorageFileClose(void* context, unsigned inHandle) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::storage_close(context, static_cast<int>(inHandle));
        });
}

UPC_API int UPC_StorageFileDelete(void* context, char* inFileNameUtf8) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::storage_delete(context, inFileNameUtf8);
        });
}

UPC_API int UPC_StorageFileListFree(void*, UPC_StorageFileList* inStorageFileList) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!inStorageFileList) return -2;
        for (unsigned i = 0; i < inStorageFileList->count; ++i) {
            auto file = inStorageFileList->list[i];
            if (file) { delete[] file->fileNameUtf8; delete[] file->legacyNameUtf8; delete file; }
        }
        delete[] inStorageFileList->list; delete inStorageFileList; return 0;
        });
}

UPC_API int UPC_StorageFileListGet(void* context, UPC_StorageFileList** outStorageFileList) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::storage_list(context, outStorageFileList);
        });
}

UPC_API int UPC_StorageFileOpen(void* context, char* inFileNameUtf8, unsigned inFlags, int* outHandle) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::storage_open(context, inFileNameUtf8, inFlags, outHandle);
        });
}

UPC_API int UPC_StorageFileRead(void* context, int inHandle, int inBytesToRead, unsigned inBytesReadOffset, void* outData, int* outBytesRead, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::storage_read(context, inHandle, inBytesToRead, inBytesReadOffset, outData, outBytesRead, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StorageFileWrite(void* context, int inHandle, void* inData, int inSize, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::storage_write(context, inHandle, inData, inSize, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StoreCheckout(void* context, unsigned) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API bool UPC_StoreIsEnabled(void*) {
    return upc::boundary(__FUNCTION__, [&]() -> bool {
        return false;
        });
}

UPC_API int UPC_StoreIsEnabled_Extended(void* context, int* outEnabled) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!upc::acquire(context) || !outEnabled) return -2;
        *outEnabled = 0; return 0;
        });
}

UPC_API int UPC_StoreLanguageSet(void* context, char* inLanguageCountryCode) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        auto ctx = upc::acquire(context);
        if (!ctx || !inLanguageCountryCode || !upc::valid_language(inLanguageCountryCode)) return -2;
        std::lock_guard<std::mutex> lock(ctx->mutex); ctx->store_language = inLanguageCountryCode; return 0;
        });
}

UPC_API int UPC_StorePartnerGet(void* context) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_StorePartnerGet_Extended(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_StoreProductDetailsShow(void* context, unsigned) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_StoreProductListFree(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_StoreProductListGet(void* context, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StoreProductsShow(void* context, unsigned*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_StreamingCurrentUserCountryFree(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_StreamingCurrentUserCountryGet(void* context, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StreamingDeviceTypeGet(void* context, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StreamingInputGamepadTypeGet(void* context, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StreamingInputTypeGet(void* context, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StreamingNetworkDelayForInputGet(void* context, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StreamingNetworkDelayForVideoGet(void* context, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StreamingNetworkDelayRoundtripGet(void* context, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StreamingResolutionFree(void* context, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}

UPC_API int UPC_StreamingResolutionGet(void* context, void*, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context, inCallback, inCallbackData);
        });
}

UPC_API int UPC_StreamingTypeGet(void* context, void* outType, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        auto ctx = upc::acquire(context); if (!ctx || !outType) return -2;
        *static_cast<unsigned*>(outType) = 0;
        return upc::complete(ctx, inCallback, inCallbackData, 0);
        });
}

UPC_API const char* UPC_TicketGet(void* context) {
    return upc::boundary(__FUNCTION__, [&]() -> const char* {
        auto ctx = upc::acquire(context); if (!ctx) return nullptr;
        auto ticket = ctx->session->get_ticket();
        std::lock_guard<std::mutex> lock(ctx->mutex);
        if (ctx->tickets.empty() || ctx->tickets.back() != ticket) ctx->tickets.push_back(std::move(ticket));
        return ctx->tickets.back().c_str();
        });
}

UPC_API int UPC_TicketGet_Extended(void* context, const char** outTicket) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!outTicket) return -2;
        *outTicket = UPC_TicketGet(context); return *outTicket ? 0 : -4;
        });
}

UPC_API void UPC_Uninit(void) {
    return upc::boundary(__FUNCTION__, [&]() -> void {
        upc::shutdown();
        });
}

UPC_API int UPC_Update(void* context) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::update(context);
        });
}

UPC_API int UPC_UserFree(void*, UPC_User* inUser) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        if (!inUser) return -2;
        delete[] inUser->idUtf8; delete[] inUser->nameUtf8;
        if (inUser->presence) {
            delete[] inUser->presence->detailsUtf8; delete[] inUser->presence->titleNameUtf8;
            delete[] inUser->presence->multiplayerId; delete inUser->presence;
        }
        delete inUser; return 0;
        });
}

UPC_API int UPC_UserGet(void* context, char* inOptUserIdUtf8, UPC_User** outUser, void* inCallback, void* inCallbackData) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        upc::social::wait_for_attach();
        trace_social("UPC_UserGet");
        auto ctx = upc::acquire(context); if (!ctx || !outUser) return -2;
        *outUser = nullptr;
        std::string id = inOptUserIdUtf8 && *inOptUserIdUtf8 ? inOptUserIdUtf8 : ctx->session->user;
        std::string key = id;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const auto name = key == ctx->session->user ? ctx->session->name : ctx->session->user_name(key);
        if (name.empty()) return upc::complete(ctx, inCallback, inCallbackData, -6);
        auto release = [](UPC_User* value) { UPC_UserFree(nullptr, value); };
        std::unique_ptr<UPC_User, decltype(release)> user(new UPC_User{}, release);
        user->presence = new UPC_Presence{};
        // UPC_OnlineStatus: 1 = Offline, 8 = Online; reporting Offline sets the client's 0x20000 offline flag.
        user->presence->onlineStatus = 8; user->presence->titleId = ctx->session->product;
        user->presence->detailsUtf8 = upc::copy_string(""); user->presence->titleNameUtf8 = upc::copy_string("XDefiant");
        user->idUtf8 = upc::copy_string(id); user->nameUtf8 = upc::copy_string(name);
        *outUser = user.release();
        const auto request = upc::complete(ctx, inCallback, inCallbackData, 0);
        if (request < 0) { UPC_UserFree(context, *outUser); *outUser = nullptr; }
        return request;
        });
}

UPC_API int UPC_UserPlayedWithAdd(void* context, char*, int) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        trace_social("UPC_UserPlayedWithAdd");
        return upc::unsupported(context);
        });
}

UPC_API int UPC_UserPlayedWithAdd_Extended(void* context, char*, int, void*, void*) {
    return upc::boundary(__FUNCTION__, [&]() -> int {
        return upc::unsupported(context);
        });
}