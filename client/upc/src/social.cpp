#include "social.h"
#include <winrt/Windows.Foundation.Collections.h>

namespace upc::social {
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;
namespace {
// UPC_User and UPC_Presence values, as the game's friend list reader maps them.
constexpr unsigned Friend = 3, Offline = 1, Online = 8;
}

battlecat::http::Reply request(Session& session, const std::wstring& path, const JsonObject* body) {
    return battlecat::http::Request(session.server_key, session.origin, (L"/revival/v1/social/" + path).c_str(),
        body, session.access_token);
}

battlecat::http::Reply act(Session& session, const std::wstring& operation, const std::wstring& id) {
    JsonObject body;
    if (!id.empty()) body.SetNamedValue(L"id", JsonValue::CreateStringValue(id));
    return request(session, operation, &body);
}

UPC_UserList* friend_list(const JsonObject& snapshot) {
    const auto friends = snapshot.GetNamedArray(L"friends");
    auto release = [](UPC_UserList* list) { UPC_FriendListFree(nullptr, list); };
    std::unique_ptr<UPC_UserList, decltype(release)> list(new UPC_UserList{}, release);
    list->list = new UPC_User*[friends.Size()]{};
    for (const auto& value : friends) {
        const auto player = value.GetObject();
        const bool playing = player.GetNamedBoolean(L"online");
        auto user = new UPC_User{};
        list->list[list->count++] = user;
        user->idUtf8 = copy_string(winrt::to_string(player.GetNamedString(L"userId")));
        user->nameUtf8 = copy_string(winrt::to_string(player.GetNamedString(L"username")));
        user->relationship = Friend;
        user->presence = new UPC_Presence{};
        user->presence->onlineStatus = playing ? Online : Offline;
        user->presence->detailsUtf8 = copy_string("");
        user->presence->titleNameUtf8 = copy_string(playing ? "XDefiant" : "");
    }
    return list.release();
}
}
