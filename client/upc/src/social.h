#pragma once
#include "runtime.h"
#include "../../common/https.h"

namespace upc::social {
battlecat::http::Reply request(Session& session, const std::wstring& path,
    const winrt::Windows::Data::Json::JsonObject* body = nullptr);
battlecat::http::Reply act(Session& session, const std::wstring& operation, const std::wstring& id);
UPC_UserList* friend_list(const winrt::Windows::Data::Json::JsonObject& snapshot);
void show_overlay(std::shared_ptr<Session> session);
void enable_hotkey(std::shared_ptr<Session> session);
void wait_for_attach();
}
