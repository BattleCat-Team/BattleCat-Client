#include <Windows.h>

#include "test.h"
#include "battlecat/native/pattern.h"
#include "battlecat/native/pe_image.h"

using namespace battlecat::native;

namespace {

std::span<const uint8_t> OwnImage() {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    return {base, nt->OptionalHeader.SizeOfImage};
}

}

TEST(PatternsMatchWithWildcards) {
    const auto pattern = Pattern::Parse("48 8b ?? 10 ?");
    CHECK(pattern.has_value() && pattern->Size() == 5);
    const uint8_t data[] = {0x00, 0x48, 0x8b, 0x05, 0x10, 0x99, 0x48, 0x8b, 0x07, 0x11, 0x00};
    const auto matches = pattern->FindAll(data);
    CHECK(matches.size() == 1 && matches[0] == 1);
    CHECK(!Pattern::Parse("48 zz").has_value());
    CHECK(!Pattern::Parse("").has_value());
}

TEST(PeImageReadsSectionsOfALoadedModule) {
    const PeImage image(OwnImage());
    CHECK(image.Valid());
    const auto text = image.FindSection(".text");
    CHECK(text.has_value() && text->Executable());
    CHECK(!image.FindSection(".nothere").has_value());
}

TEST(FunctionStartComesFromUnwindData) {
    const PeImage image(OwnImage());
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    // A non-leaf function is needed so the fixture has unwind metadata.
    const auto function = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&PeImageReadsSectionsOfALoadedModule) - base);
    const auto start = image.FunctionStart(function + 8);
    CHECK(start.has_value() && *start == function);
    CHECK(!image.FunctionStart(0).has_value());
}
