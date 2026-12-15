#pragma once
#include "upc.h"
#include "../../common/game_log.h"
#include <Windows.h>
#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <roapi.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <type_traits>
#include <stdexcept>
#include <winrt/base.h>

namespace upc {
inline constexpr unsigned ApiVersion = 0x02000b01;
inline constexpr unsigned ContextVersion = 0x02000a00;
inline constexpr unsigned CallbackDelayMs = 250;
struct Session {
    std::string user, name, server, mode, language;
    unsigned product = 0;
    std::filesystem::path saves;
    std::wstring origin, access_token, server_key;
    /// The server's name and the links its overlay offers; an empty link is not offered.
    std::wstring server_name, discord_url, github_url;
    /// The server/backend infrastructure version, shown in the overlay; empty when the server omits it.
    std::wstring server_version;
    /// The launcher's copy of the game's menu fonts for the overlay; empty when unavailable.
    std::wstring fonts;
    std::string ticket;
    unsigned long long ticket_expires = 0;
    /// Other players' names by lowercase profile ID; empty for an unknown player.
    std::unordered_map<std::string, std::string> names;
    std::mutex mutex;
    ~Session();
    std::string get_ticket();
    std::string user_name(const std::string& id);
};
std::shared_ptr<Session> load_session(unsigned product);
std::string installation_language(const std::vector<unsigned char>& state);
bool valid_language(const std::string& language);
bool valid_version(unsigned version);
/// Writes a background request's output on the game thread and returns the callback result.
using Finish = std::function<int()>;
struct Completion { int handle, result; UPC_Callback callback; void* cookie;
    unsigned long long due; std::shared_ptr<std::atomic<bool>> canceled; Finish finish{}; };
/// A multithreaded WinRT apartment for the calling thread.
struct Apartment {
    HRESULT result = RoInitialize(RO_INIT_MULTITHREADED);
    Apartment() { if (FAILED(result) && result != RPC_E_CHANGED_MODE) winrt::throw_hresult(result); }
    ~Apartment() {
        if (SUCCEEDED(result)) {
            winrt::clear_factory_cache();
            RoUninitialize();
        }
    }
};
struct File {
    HANDLE handle = INVALID_HANDLE_VALUE;
    bool writable = false;
    std::mutex mutex;
    ~File();
};
struct Context {
    std::shared_ptr<Session> session;
    std::mutex mutex;
    std::recursive_mutex dispatch_mutex;
    bool closed = false, dispatching = false;
    unsigned next_request = 1, next_file = 1;
    std::deque<Completion> callbacks;
    std::unordered_map<int, std::shared_ptr<std::atomic<bool>>> pending;
    std::unordered_map<int, std::shared_ptr<File>> files;
    std::map<unsigned, std::pair<void*, void*>> handlers;
    /// UPC event types waiting for UPC_EventNextPoll.
    std::deque<unsigned> events;
    std::string presence, store_language;
    // UPC_TicketGet hands out pointers; a refresh must not free a ticket the game still reads.
    std::deque<std::string> tickets;
    ~Context();
};
/// UPC_EventType the game waits for after an overlay it opened is closed.
inline constexpr unsigned OverlayHidden = 2001;
/// Queues an event for UPC_EventNextPoll on every context.
void publish_event(unsigned type);
using battlecat::game_log::Level;
/// Writes to the shared game log; tests write nothing.
void log(Level level, const char* area, const std::string& message);
/// Notes in the detailed log which platform functions the game uses, each once.
void log_first_call(const char* function);
std::filesystem::path directory();
bool initialized();
std::shared_ptr<Context> acquire(void* handle);
void set_session(std::shared_ptr<Session> session);
void* create_context();
int close_context(void* handle);
void shutdown();
int complete(const std::shared_ptr<Context>& context, void* callback, void* cookie, int result);
int unsupported(void* handle, void* callback = nullptr, void* cookie = nullptr);
/// Runs `work` on its own thread; UPC_Update then runs what it returns and calls back.
int complete_async(const std::shared_ptr<Context>& context, void* callback, void* cookie, std::function<Finish()> work);
void cancel(void* handle, int request);
int update(void* handle);
template<class Function>
auto boundary(const char* name, Function action, int failure = -4) -> decltype(action()) {
    using Result = decltype(action());
    log_first_call(name);
    auto failed = [&]([[maybe_unused]] int error) -> Result {
        if constexpr (std::is_void_v<Result>) return;
        else if constexpr (std::is_pointer_v<Result>) return nullptr;
        else if constexpr (std::is_same_v<Result, bool>) return false;
        else return failure == -4 ? error : failure;
    };
    auto problem = [&](const std::string& reason) {
        log(Level::Problem, "Platform", std::string("The game's request ") + name + " failed: " + reason);
    };
    try { return action(); }
    catch (const std::invalid_argument& error) { problem(error.what()); return failed(-2); }
    catch (const std::bad_alloc&) { return failed(-5); }
    catch (const winrt::hresult_error& error) { problem(winrt::to_string(error.message())); return failed(-4); }
    catch (const std::exception& error) { problem(error.what()); return failed(-4); }
}
char* copy_string(const std::string& value);
int storage_open(void*, const char*, unsigned, int*);
int storage_close(void*, int);
int storage_delete(void*, const char*);
int storage_list(void*, UPC_StorageFileList**);
int storage_read(void*, int, int, unsigned, void*, int*, void*, void*);
int storage_write(void*, int, const void*, int, void*, void*);
#ifdef UPC_TESTING
extern void (*callback_published)();
#endif
}
