#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

static void callback_published();
#include "runtime.h"

static std::mutex pause_mutex;
static std::condition_variable pause_cv;
static bool pause_enabled = false, published = false, resume_producer = false;
static void callback_published() {
    std::unique_lock<std::mutex> lock(pause_mutex);
    if (!pause_enabled) return;
    published = true;
    pause_cv.notify_all();
    pause_cv.wait(lock, [] { return resume_producer; });
}

static int failures = 0;
static void check(bool ok, const char* name) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}
struct UserRequest { UPC_User* output = nullptr; std::atomic<bool> saw_complete{false}; };
static void user_callback(unsigned long result, void* cookie) {
    auto* r = static_cast<UserRequest*>(cookie);
    r->saw_complete = result == 0 && r->output && r->output->presence &&
        r->output->idUtf8 && r->output->nameUtf8;
}
struct ProductRequest { UPC_ProductList* output = nullptr; std::atomic<bool> saw_complete{false}; };
static void product_callback(unsigned long result, void* cookie) {
    auto* r = static_cast<ProductRequest*>(cookie);
    r->saw_complete = result == 0 && r->output && r->output->count == 1 && r->output->list;
}
struct StreamingRequest { uint32_t output = 0xdeadbeef; std::atomic<bool> saw_complete{false}; };
static void streaming_callback(unsigned long result, void* cookie) {
    auto* r = static_cast<StreamingRequest*>(cookie);
    r->saw_complete = result == 0 && r->output == 0;
}
template<class Start, class Done>
static void publication_test(Start start, Done done, void* ctx, const char* name) {
    {
        std::lock_guard<std::mutex> lock(pause_mutex);
        pause_enabled = true; published = false; resume_producer = false;
    }
    std::thread producer(start);
    {
        std::unique_lock<std::mutex> lock(pause_mutex);
        if (!pause_cv.wait_for(lock, std::chrono::seconds(3), [] { return published; })) {
            std::puts("FAIL publication test timed out"); ++failures;
        }
    }
    UPC_Update(ctx);
    check(done(), name);
    {
        std::lock_guard<std::mutex> lock(pause_mutex);
        resume_producer = true; pause_enabled = false;
    }
    pause_cv.notify_all();
    producer.join();
}

static std::atomic<int> active{0}, maximum_active{0}, delivered{0};
static void slow_callback(unsigned long, void*) {
    int n = ++active;
    int prev = maximum_active.load();
    while (prev < n && !maximum_active.compare_exchange_weak(prev, n)) {}
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    --active; ++delivered;
}
static std::atomic<int> nested_depth{0}, maximum_nested{0};
static void reentrant_callback(unsigned long, void* ctx) {
    int depth = ++nested_depth;
    if (depth > maximum_nested) maximum_nested = depth;
    if (depth == 1) {
        upc::complete(upc::acquire(ctx), (void*)reentrant_callback, ctx, 0);
        UPC_Update(ctx);
    }
    --nested_depth;
}
static std::atomic<int> after_free{0};
static void free_context_callback(unsigned long, void* ctx) { UPC_ContextFree(ctx); }
static void after_free_callback(unsigned long, void*) { ++after_free; }
static std::atomic<int> canceled_delivered{0};
static void canceled_callback(unsigned long, void*) { ++canceled_delivered; }
int main() {
    auto session = std::make_shared<upc::Session>();
    session->user = "test-user"; session->name = "test-player"; session->product = 15657;
    session->language = "de-DE";
    session->saves = std::filesystem::temp_directory_path() / ("battlecat-r2-storage-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directory(session->saves);
    upc::set_session(session);
    upc::callback_published = callback_published;
    auto* ctx = UPC_ContextCreate(upc::ApiVersion, nullptr);
    check(upc::installation_language({0x08, 1, 0x1a, 5, 'd', 'e', '-', 'D', 'E'}) == "de-DE",
        "installer language is read from its protobuf field, not a guessed operating-system language");
    for (const auto& invalid : std::vector<std::vector<unsigned char>>{{}, {0x1a, 5, 'd'}, {0}, {0x80}, {0x1a, 2, 'x', 'x'}}) {
        bool rejected = false;
        try { upc::installation_language(invalid); } catch (const std::exception&) { rejected = true; }
        check(rejected, "malformed or missing installer language is rejected");
    }
    session->ticket = "first-ticket"; session->ticket_expires = ~0ULL;
    const char* issued = UPC_TicketGet(ctx);
    session->ticket = "refreshed-ticket";
    const char* refreshed = UPC_TicketGet(ctx);
    check(issued && refreshed && std::string(issued) == "first-ticket" && std::string(refreshed) == "refreshed-ticket",
        "a refreshed ticket leaves the previously returned ticket readable");
    check(UPC_TicketGet(ctx) == refreshed, "an unchanged ticket keeps its pointer");
    char store_language[] = "en-US";
    check(UPC_StoreLanguageSet(ctx, store_language) == 0 && std::string(UPC_InstallLanguageGet(ctx)) == "de-DE",
        "store language does not overwrite installation language");
    UPC_User* foreign = reinterpret_cast<UPC_User*>(1);
    char foreign_id[] = "someone-else";
    check(UPC_UserGet(ctx, foreign_id, &foreign, nullptr, nullptr) == -6 && !foreign,
        "a foreign profile cannot be fabricated from the signed-in user's name");
    session->names["0f8fad5b-d9cb-469f-a165-70867728950e"] = "Beta";
    char other_id[] = "0F8FAD5B-D9CB-469F-A165-70867728950E";
    UPC_User* resolved = nullptr;
    check(UPC_UserGet(ctx, other_id, &resolved, nullptr, nullptr) == 0 && resolved && std::string(resolved->nameUtf8) == "Beta"
        && std::string(resolved->idUtf8) == other_id, "another player resolves by profile ID in either case, with the backend's name");
    UPC_UserFree(ctx, resolved);
    char filename[] = "settings.save", traversal[] = "../outside.save";
    int file = -1, invalid_file = -1;
    check(UPC_StorageFileOpen(ctx, traversal, 2, &invalid_file) == -2 && invalid_file == -1,
        "save names cannot escape the profile directory");
    char reserved[] = "NUL.save";
    check(UPC_StorageFileOpen(ctx, reserved, 2, &invalid_file) == -2, "save names cannot open Windows devices");
    check(UPC_StorageFileOpen(ctx, filename, 2, &file) == 0, "a save opens with a context-owned handle");
    auto* other = UPC_ContextCreate(upc::ApiVersion, nullptr);
    char first[] = "first", second[] = "second", read[20]{}; int bytes = 0;
    check(UPC_StorageFileWrite(other, file, first, 5, nullptr, nullptr) == -2,
        "another context cannot write through a save handle it does not own");
    check(UPC_StorageFileWrite(ctx, file, first, 5, nullptr, nullptr) == 0 &&
        UPC_StorageFileWrite(ctx, file, second, 6, nullptr, nullptr) == 0 && UPC_StorageFileClose(ctx, file) == 0,
        "successive save writes append payload without inserting another header");
    check(UPC_StorageFileOpen(ctx, filename, 1, &file) == 0 &&
        UPC_StorageFileRead(ctx, file, 11, 0, read, &bytes, nullptr, nullptr) == 0 &&
        bytes == 11 && std::string(read, bytes) == "firstsecond", "save payload and offsets round-trip");
    check(UPC_StorageFileWrite(ctx, file, first, 5, nullptr, nullptr) == -2, "a read handle cannot write");
    UPC_StorageFileList* files = nullptr;
    check(UPC_StorageFileListGet(ctx, &files) == 0 && files->count == 1 && files->list[0]->size == 11,
        "save listing reports logical payload sizes");
    UPC_StorageFileListFree(ctx, files);
    UPC_StorageFileClose(ctx, file);
    UPC_StorageFileDelete(ctx, filename);
    UPC_ContextFree(other);
    std::filesystem::remove(session->saves);
    for (int i = 0; i < 1024; ++i) {
        auto request = upc::complete(upc::acquire(ctx), (void*)canceled_callback, nullptr, 0);
        UPC_Cancel(ctx, request);
    }
    UPC_User* excess = reinterpret_cast<UPC_User*>(1);
    check(UPC_UserGet(ctx, nullptr, &excess, (void*)canceled_callback, nullptr) == -8 && !excess,
        "canceled queued callbacks remain bounded and a rejected UserGet leaves no allocation behind");
    unsigned char event[0x58];
    check(UPC_EventNextPoll(ctx, event) == -6, "an empty event queue reports no event");
    upc::acquire(ctx)->events.assign({2000, 2001});
    check(UPC_EventNextPeek(ctx, event) == 0 && *reinterpret_cast<unsigned*>(event) == 2000 &&
        UPC_EventNextPoll(ctx, event) == 0 && *reinterpret_cast<unsigned*>(event) == 2000 &&
        UPC_EventNextPoll(ctx, event) == 0 && *reinterpret_cast<unsigned*>(event) == 2001 &&
        UPC_EventNextPoll(ctx, event) == -6, "overlay events arrive in order and peeking keeps them queued");
    UPC_Update(ctx);
    unsigned streaming_type = 0xdeadbeef;
    int streaming_result = UPC_StreamingTypeGet(ctx, &streaming_type, nullptr, nullptr);
    check(streaming_result == 0 && streaming_type == 0, "desktop StreamingTypeGet returns None without a callback");
    check(UPC_StreamingTypeGet(nullptr, &streaming_type, nullptr, nullptr) == -2 &&
        UPC_StreamingTypeGet(ctx, nullptr, nullptr, nullptr) == -2,
        "StreamingTypeGet rejects invalid context and output");
    StreamingRequest streaming;
    publication_test([&] { UPC_StreamingTypeGet(ctx, &streaming.output, (void*)streaming_callback, &streaming); },
        [&] { return streaming.saw_complete.load(); }, ctx, "StreamingTypeGet publishes None before successful callback");
    StreamingRequest canceled_streaming;
    int streaming_handle = UPC_StreamingTypeGet(ctx, &canceled_streaming.output,
        (void*)streaming_callback, &canceled_streaming);
    check(streaming_handle > 0, "StreamingTypeGet returns a real cancel handle");
    UPC_Cancel(ctx, streaming_handle);
    UPC_Update(ctx);
    check(!canceled_streaming.saw_complete.load(), "StreamingTypeGet cancellation suppresses delivery");
    int handle1 = upc::complete(upc::acquire(ctx), (void*)canceled_callback, nullptr, 0);
    int handle2 = upc::complete(upc::acquire(ctx), (void*)canceled_callback, nullptr, 0);
    check(handle1 > 0 && handle2 > 0 && handle1 != handle2, "concurrent async operations have distinct cancel handles");
    UPC_Cancel(ctx, handle1);
    UPC_Update(ctx);
    check(canceled_delivered == 1, "Cancel suppresses only its own pending callback");
    UserRequest u;
    publication_test([&] { UPC_UserGet(ctx, nullptr, &u.output, (void*)user_callback, &u); },
        [&] { return u.saw_complete.load(); }, ctx, "UserGet output exists before callback publication");
    UPC_UserFree(ctx, u.output);
    ProductRequest p;
    publication_test([&] { UPC_ProductListGet(ctx, nullptr, 0, &p.output, (void*)product_callback, &p); },
        [&] { return p.saw_complete.load(); }, ctx, "ProductListGet output exists before callback publication");
    UPC_ProductListFree(ctx, p.output);

    for (int i = 0; i < 8; ++i) {
        upc::complete(upc::acquire(ctx), (void*)slow_callback, nullptr, 0);
        // A context must not dispatch two callback batches simultaneously.
        static std::vector<std::thread> workers;
        workers.emplace_back([&] { UPC_Update(ctx); });
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        if (i == 7) { for (auto& w : workers) w.join(); workers.clear(); }
    }
    while (delivered < 8) UPC_Update(ctx);
    check(maximum_active == 1 && delivered == 8, "concurrent Update calls serialize callback delivery exactly once");
    upc::complete(upc::acquire(ctx), (void*)reentrant_callback, ctx, 0);
    UPC_Update(ctx);
    check(maximum_nested == 1, "callback reentry does not recursively dispatch newly queued callbacks");
    UPC_ContextFree(ctx);
    auto* freeing = UPC_ContextCreate(upc::ApiVersion, nullptr);
    upc::complete(upc::acquire(freeing), (void*)free_context_callback, freeing, 0);
    upc::complete(upc::acquire(freeing), (void*)after_free_callback, nullptr, 0);
    UPC_Update(freeing);
    check(after_free == 0, "freeing a context inside its callback cancels the rest of the batch");
    check(UPC_Update(freeing) < 0, "Update rejects a freed context without dereferencing it");
    auto* replacement = UPC_ContextCreate(upc::ApiVersion, nullptr);
    check(replacement != freeing && UPC_Update(freeing) == -2, "freed context handles cannot alias newly created contexts");
    UPC_ContextFree(replacement);
    return failures ? 1 : 0;
}
