#include <cstring>
#include <map>
#include <string>
#include "game/lost_sounds.h"
#include "test.h"

namespace Lost = bc::Game::LostSounds;

namespace {

uint32_t At(const std::vector<uint8_t>& bytes, size_t offset) {
    uint32_t value = 0;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

}  // namespace

TEST(LostSounds_BankHoldsBothSoundsWhereItsIndexSays) {
    const std::vector<uint8_t> farCry(Lost::kFarCryAudio.size, 0xFC), display(Lost::kDisplayAudio.size, 0xD1);
    const std::vector<uint8_t> bank = Lost::BuildBank(farCry, display);
    std::map<std::string, size_t> chunks;
    size_t end = 0;
    while (end + 8 <= bank.size()) {
        chunks[std::string(bank.begin() + end, bank.begin() + end + 4)] = end + 8;
        end += 8 + At(bank, end + 4);
    }
    CHECK(end == bank.size() && chunks.size() == 4);
    const size_t index = chunks["DIDX"], audio = chunks["DATA"], objects = chunks["HIRC"];
    CHECK(audio % Lost::kBankAlignment == 0 && At(bank, index + 16) % Lost::kBankAlignment == 0);
    CHECK(std::equal(farCry.begin(), farCry.end(), bank.begin() + audio + At(bank, index + 4)));
    CHECK(std::equal(display.begin(), display.end(), bank.begin() + audio + At(bank, index + 16)));

    std::map<uint32_t, size_t> found;
    size_t object = objects + 4;
    for (uint32_t i = 0; i < At(bank, objects); ++i) {
        found[At(bank, object + 5)] = object;
        object += 5 + At(bank, object + 1);
    }
    CHECK(object == bank.size());
    CHECK(found.contains(Lost::kFarCryEventId) && found.contains(Lost::kDisplayEventId) && found.contains(Lost::kFarCryPlaylistId));
    for (const uint32_t event : {Lost::kFarCryEventId, Lost::kDisplayEventId}) {
        const size_t actions = found[event] + 9;
        for (size_t i = 0; i < bank[actions]; ++i) CHECK(found.contains(At(bank, actions + 1 + 4 * i)));
    }
}

TEST(LostSounds_OtherAudioMakesNoBank) {
    CHECK(Lost::BuildBank({}, {}).empty());
}
