#include "game/hotkey.h"
#include "test.h"

using bc::Game::Hotkey;
using bc::Game::ParseHotkey;

TEST(HotkeysAreReadWithTheirModifiers) {
    CHECK((ParseHotkey(L"Alt+F5") == Hotkey{.alt = true, .key = 0x74}));
    CHECK((ParseHotkey(L"ctrl+shift+n") == Hotkey{.ctrl = true, .shift = true, .key = 'N'}));
    CHECK((ParseHotkey(L"F24") == Hotkey{.key = 0x87}));
    CHECK((ParseHotkey(L"7") == Hotkey{.key = '7'}));
}

TEST(OtherTextIsNoHotkey) {
    for (const wchar_t* text : {L"", L"Alt", L"Alt+", L"+F5", L"F0", L"F25", L"Alt+F5+", L"Win+F5", L"Alt F5", L"F5x"}) {
        CHECK(!ParseHotkey(text));
    }
}
