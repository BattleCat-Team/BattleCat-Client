#pragma once
#include "runtime.h"
#include "../../common/https.h"

// The BattleCat social service behind the game's Ubisoft Connect friend and overlay calls.
namespace upc::social {
/// A request under /revival/v1/social/. Blocks; call it off the game thread.
battlecat::http::Reply request(Session& session, const std::wstring& path,
    const winrt::Windows::Data::Json::JsonObject* body = nullptr);
/// `operation` is "friends/<action>" or "party/<action>"; `id` is empty for actions without a target.
battlecat::http::Reply act(Session& session, const std::wstring& operation, const std::wstring& id);
/// The friend list in the layout the game reads; release it with UPC_FriendListFree.
UPC_UserList* friend_list(const winrt::Windows::Data::Json::JsonObject& snapshot);
/// Opens the in-game Social panel over the game's frame.
void show_overlay(std::shared_ptr<Session> session);
}
