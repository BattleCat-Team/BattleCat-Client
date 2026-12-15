#include "runtime.h"
#include <algorithm>
#include <cctype>
#include <limits>
#include <stdexcept>
#include <winrt/base.h>

namespace upc {
namespace {
constexpr unsigned HeaderSize = 40;
constexpr unsigned MaxFileSize = 32 * 1024 * 1024;
std::filesystem::path path_for(const Context& context, const char* filename) {
    if (!filename) throw std::invalid_argument("Missing save filename.");
    const std::string name(filename);
    if (name.empty() || name.size() > 240 || name == "." || name == ".." || name.back() == '.' || name.back() == ' ' ||
        name.find_first_of("/\\:*?\"<>|") != std::string::npos || std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; }))
        throw std::invalid_argument("Invalid save filename.");
    auto base = name.substr(0, name.find('.'));
    std::transform(base.begin(), base.end(), base.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" || (base.size() == 4 && (base.starts_with("COM") || base.starts_with("LPT")) && base[3] >= '1' && base[3] <= '9'))
        throw std::invalid_argument("Reserved Windows save filename.");
    return context.session->saves / std::filesystem::path(winrt::to_hstring(name).c_str());
}
std::shared_ptr<File> find_file(const std::shared_ptr<Context>& context, int handle) {
    if (!context) return nullptr;
    std::lock_guard<std::mutex> lock(context->mutex);
    const auto found = context->files.find(handle);
    return context->closed || found == context->files.end() ? nullptr : found->second;
}
int os_error() { return GetLastError() == ERROR_FILE_NOT_FOUND ? UPC_Result_NotFound : UPC_Result_CommunicationError; }
}
File::~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
int storage_open(void* handle, const char* filename, unsigned flags, int* output) {
    auto context = acquire(handle);
    if (!context || !output || (flags != 1 && flags != 2)) return UPC_Result_InvalidArgs;
    *output = -1;
    const auto path = path_for(*context, filename);
    std::lock_guard<std::mutex> lock(context->mutex);
    if (context->closed) return UPC_Result_InvalidArgs;
    if (context->files.size() >= 64) return UPC_Result_LimitReached;
    auto file = std::make_shared<File>();
    file->writable = flags == 2;
    file->handle = CreateFileW(path.c_str(), file->writable ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ, nullptr, file->writable ? OPEN_ALWAYS : OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file->handle == INVALID_HANDLE_VALUE) return os_error();
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(file->handle, FileAttributeTagInfo, &info, sizeof(info)) || info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        return UPC_Result_InvalidArgs;
    if (file->writable) {
        unsigned char header[HeaderSize]{}; DWORD written{};
        LARGE_INTEGER start{};
        if (!SetFilePointerEx(file->handle, start, nullptr, FILE_BEGIN) || !SetEndOfFile(file->handle) || !WriteFile(file->handle, header, HeaderSize, &written, nullptr) || written != HeaderSize)
            return UPC_Result_CommunicationError;
    } else {
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file->handle, &size) || size.QuadPart < HeaderSize || size.QuadPart > MaxFileSize + HeaderSize)
            return UPC_Result_CommunicationError;
    }
    int id;
    do { id = static_cast<int>(context->next_file++ & 0x7fffffff); } while (!id || context->files.count(id));
    context->files.emplace(id, std::move(file));
    *output = id;
    return 0;
}
int storage_close(void* handle, int id) {
    auto context = acquire(handle);
    if (!context) return UPC_Result_InvalidArgs;
    std::lock_guard<std::mutex> lock(context->mutex);
    return context->files.erase(id) ? 0 : UPC_Result_InvalidArgs;
}
int storage_delete(void* handle, const char* filename) {
    auto context = acquire(handle);
    if (!context) return UPC_Result_InvalidArgs;
    if (DeleteFileW(path_for(*context, filename).c_str())) return 0;
    return os_error();
}
int storage_list(void* handle, UPC_StorageFileList** output) {
    auto context = acquire(handle);
    if (!context || !output) return UPC_Result_InvalidArgs;
    *output = nullptr;
    struct Entry { std::string name; unsigned size; unsigned long long modified; };
    std::vector<Entry> entries;
    for (const auto& file : std::filesystem::directory_iterator(context->session->saves)) {
        const auto status = file.symlink_status();
        if (!std::filesystem::is_regular_file(status)) continue;
        const auto size = file.file_size();
        if (size < HeaderSize || size > MaxFileSize + HeaderSize) return UPC_Result_CommunicationError;
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (!GetFileAttributesExW(file.path().c_str(), GetFileExInfoStandard, &attributes)) return UPC_Result_CommunicationError;
        ULARGE_INTEGER time{}; time.LowPart = attributes.ftLastWriteTime.dwLowDateTime; time.HighPart = attributes.ftLastWriteTime.dwHighDateTime;
        const auto text = file.path().filename().u8string();
        entries.push_back({std::string(text.begin(), text.end()), static_cast<unsigned>(size - HeaderSize), time.QuadPart / 10000 - 11644473600000ULL});
        if (entries.size() > 1024) return UPC_Result_LimitReached;
    }
    auto release = [](UPC_StorageFileList* value) { UPC_StorageFileListFree(nullptr, value); };
    std::unique_ptr<UPC_StorageFileList, decltype(release)> result(new UPC_StorageFileList{}, release);
    result->list = new UPC_StorageFile*[entries.size()] {};
    result->count = static_cast<unsigned>(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& entry = entries[i];
        result->list[i] = new UPC_StorageFile{};
        result->list[i]->fileNameUtf8 = copy_string(entry.name);
        result->list[i]->legacyNameUtf8 = copy_string(entry.name);
        result->list[i]->size = entry.size; result->list[i]->lastModifiedMs = entry.modified;
    }
    *output = result.release();
    return 0;
}
int storage_read(void* handle, int id, int size, unsigned offset, void* output, int* read, void* callback, void* cookie) {
    auto context = acquire(handle);
    auto file = find_file(context, id);
    if (!file || size < 0 || !read || (size && !output) || offset > MaxFileSize || static_cast<unsigned>(size) > MaxFileSize - offset)
        return UPC_Result_InvalidArgs;
    *read = 0;
    int result = 0;
    {
        std::lock_guard<std::mutex> lock(file->mutex);
        LARGE_INTEGER position{}; position.QuadPart = static_cast<unsigned long long>(offset) + HeaderSize;
        DWORD count{};
        if (!SetFilePointerEx(file->handle, position, nullptr, FILE_BEGIN) || !ReadFile(file->handle, output, size, &count, nullptr)) result = UPC_Result_CommunicationError;
        else *read = static_cast<int>(count);
    }
    return complete(context, callback, cookie, result);
}
int storage_write(void* handle, int id, const void* input, int size, void* callback, void* cookie) {
    auto context = acquire(handle);
    auto file = find_file(context, id);
    if (!file || !file->writable || size < 0 || (size && !input) || static_cast<unsigned>(size) > MaxFileSize) return UPC_Result_InvalidArgs;
    int result = 0;
    {
        std::lock_guard<std::mutex> lock(file->mutex);
        LARGE_INTEGER zero{}, position{};
        DWORD count{};
        if (!SetFilePointerEx(file->handle, zero, &position, FILE_CURRENT) || position.QuadPart < HeaderSize || position.QuadPart + size > MaxFileSize + HeaderSize)
            return UPC_Result_LimitReached;
        if (!WriteFile(file->handle, input, size, &count, nullptr) || count != static_cast<unsigned>(size) || !FlushFileBuffers(file->handle))
            result = UPC_Result_CommunicationError;
    }
    return complete(context, callback, cookie, result);
}
}
