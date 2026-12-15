#include "runtime.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <string_view>
#include <thread>
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace upc {
namespace {
std::mutex contexts_mutex;
std::shared_ptr<Session> current_session;
std::unordered_map<void*, std::shared_ptr<Context>> contexts;
std::uintptr_t next_context = 0;
}
#ifdef UPC_TESTING
void (*callback_published)() = nullptr;
#endif
std::filesystem::path directory() {
    wchar_t executable[32768]{};
    const auto length = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), executable, 32768);
    if (!length || length == 32768) throw std::runtime_error("Cannot locate the R2 runtime.");
    return std::filesystem::path(executable).parent_path();
}
void log(Level level, const char* area, const std::string& message) {
#ifndef UPC_TESTING
    battlecat::game_log::Write(level, area, "%s", message.c_str());
#else
    (void)level; (void)area; (void)message;
#endif
}
Context::~Context() {
    for (auto& ticket : tickets) SecureZeroMemory(ticket.data(), ticket.size());
}
std::shared_ptr<Context> acquire(void* handle) {
    std::lock_guard<std::mutex> lock(contexts_mutex);
    const auto found = contexts.find(handle);
    return found == contexts.end() ? nullptr : found->second;
}
void set_session(std::shared_ptr<Session> session) {
    std::lock_guard<std::mutex> lock(contexts_mutex);
    current_session = std::move(session);
}
void log_first_call(const char* function) {
    static std::mutex mutex;
    static std::set<std::string_view> called;
    std::lock_guard<std::mutex> lock(mutex);
    if (called.insert(function).second) log(Level::Detail, "Platform", std::string("The game uses ") + function);
}
bool initialized() {
    std::lock_guard<std::mutex> lock(contexts_mutex);
    return current_session != nullptr;
}
void* create_context() {
    std::lock_guard<std::mutex> lock(contexts_mutex);
    if (!current_session || contexts.size() >= 64) return nullptr;
    auto context = std::make_shared<Context>();
    context->session = current_session;
    const auto handle = reinterpret_cast<void*>(++next_context);
    contexts.emplace(handle, std::move(context));
    return handle;
}
int close_context(void* handle) {
    auto context = acquire(handle);
    if (!context) return UPC_Result_InvalidArgs;
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        context->closed = true;
        for (auto& [_, canceled] : context->pending) canceled->store(true);
        context->pending.clear(); context->callbacks.clear(); context->handlers.clear(); context->files.clear(); context->events.clear();
    }
    std::lock_guard<std::recursive_mutex> dispatch(context->dispatch_mutex);
    std::lock_guard<std::mutex> lock(contexts_mutex);
    contexts.erase(handle);
    return 0;
}
void publish_event(unsigned type) {
    std::lock_guard<std::mutex> lock(contexts_mutex);
    for (const auto& [_, context] : contexts) {
        std::lock_guard<std::mutex> context_lock(context->mutex);
        if (context->events.size() < 64) context->events.push_back(type);
    }
}
void shutdown() {
    std::vector<void*> handles;
    {
        std::lock_guard<std::mutex> lock(contexts_mutex);
        current_session.reset();
        for (const auto& [handle, _] : contexts) handles.push_back(handle);
    }
    for (void* handle : handles) close_context(handle);
}
int complete(const std::shared_ptr<Context>& context, void* callback, void* cookie, int result) {
    if (!context) return UPC_Result_InvalidArgs;
    if (!callback) return result;
    int handle;
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        if (context->closed) return UPC_Result_InvalidArgs;
        if (context->callbacks.size() >= 1024) return UPC_Result_LimitReached;
        do { handle = static_cast<int>(context->next_request++ & 0x7fffffff); }
        while (!handle || context->pending.count(handle));
        try {
            auto canceled = std::make_shared<std::atomic<bool>>(false);
            context->pending.emplace(handle, canceled);
            context->callbacks.push_back({handle, result, reinterpret_cast<UPC_Callback>(callback), cookie,
#ifdef UPC_TESTING
            GetTickCount64(),
#else
            GetTickCount64() + CallbackDelayMs,
#endif
                std::move(canceled)});
        } catch (const std::bad_alloc&) {
            context->pending.erase(handle);
            return -5;
        }
    }
#ifdef UPC_TESTING
    if (callback_published) callback_published();
#endif
    return handle;
}
int unsupported(void* handle, void* callback, void* cookie) {
    return complete(acquire(handle), callback, cookie, UPC_Result_Unavailable);
}
int complete_async(const std::shared_ptr<Context>& context, void* callback, void* cookie, std::function<Finish()> work) {
    if (!context || !callback) return UPC_Result_InvalidArgs;
    int handle;
    auto canceled = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        if (context->closed) return UPC_Result_InvalidArgs;
        if (context->pending.size() >= 1024) return UPC_Result_LimitReached;
        do { handle = static_cast<int>(context->next_request++ & 0x7fffffff); }
        while (!handle || context->pending.count(handle));
        context->pending.emplace(handle, canceled);
    }
    std::thread([context, handle, callback, cookie, canceled, work = std::move(work)] {
        Finish finish;
        try {
            Apartment apartment;
            finish = work();
        } catch (const winrt::hresult_error& error) {
            log(Level::Problem, "Platform", "A request to the server failed: " + winrt::to_string(error.message()));
        } catch (const std::exception& error) {
            log(Level::Problem, "Platform", std::string("A request to the server failed: ") + error.what());
        }
        std::lock_guard<std::mutex> lock(context->mutex);
        if (context->closed || canceled->load()) return;
        context->callbacks.push_back({handle, UPC_Result_CommunicationError, reinterpret_cast<UPC_Callback>(callback), cookie,
            0, canceled, std::move(finish)});
    }).detach();
    return handle;
}
void cancel(void* handle, int request) {
    auto context = acquire(handle);
    if (!context) return;
    std::lock_guard<std::mutex> lock(context->mutex);
    const auto pending = context->pending.find(request);
    if (pending != context->pending.end()) { pending->second->store(true); context->pending.erase(pending); }
}
int update(void* handle) {
    auto context = acquire(handle);
    if (!context) return UPC_Result_InvalidArgs;
    std::lock_guard<std::recursive_mutex> dispatch(context->dispatch_mutex);
    size_t count;
    const auto now = GetTickCount64();
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        if (context->closed) return UPC_Result_InvalidArgs;
        if (context->dispatching) return 0;
        context->dispatching = true;
        count = context->callbacks.size();
    }
    struct EndDispatch { Context& context; ~EndDispatch() { std::lock_guard<std::mutex> lock(context.mutex); context.dispatching = false; } } guard{*context};
    for (size_t i = 0; i < count; ++i) {
        Completion completion{};
        {
            std::lock_guard<std::mutex> lock(context->mutex);
            if (context->closed || context->callbacks.empty() || context->callbacks.front().due > now) break;
            completion = std::move(context->callbacks.front()); context->callbacks.pop_front();
            context->pending.erase(completion.handle);
        }
        if (completion.canceled->load()) continue;
        if (completion.finish) completion.result = completion.finish();
        completion.callback(completion.result, completion.cookie);
    }
    return 0;
}
char* copy_string(const std::string& value) {
    auto result = new char[value.size() + 1];
    std::memcpy(result, value.c_str(), value.size() + 1);
    return result;
}
}
