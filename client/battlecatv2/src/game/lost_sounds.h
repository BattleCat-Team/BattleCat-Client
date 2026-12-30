#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace bc::Game::LostSounds {

// The last version of the game dropped two of the Practice Zone's sounds from its sound banks and from its file index:
// the Assault Course's Far Cry New Dawn track and the music of the Far Cry display at the Firing Range. Their audio is
// still in the archives.
struct Audio {
    const char* archive;
    uint64_t offset;
    uint32_t size;
    uint32_t crc;  // As Crc::Crc32 counts it.
};
inline constexpr Audio kFarCryAudio{"sdf-A-0197.sdfdata", 52472911, 4912171, 0x523F2BA9};
inline constexpr Audio kDisplayAudio{"sdf-A-0196.sdfdata", 130846245, 2579621, 0xE05B53FD};

inline constexpr uint32_t kFarCryEventId = 1683736519;
inline constexpr uint32_t kDisplayEventId = 1899648843;
// The Assault Course's music, which plays the track of its switch, and what it had for Far Cry New Dawn.
inline constexpr uint32_t kCourseMusicId = 47440712;
inline constexpr uint32_t kFarCrySwitchId = 325074883;
inline constexpr uint32_t kFarCryPlaylistId = 455185866;

// The sound engine wants a bank in memory to start on such a boundary.
inline constexpr size_t kBankAlignment = 16;

// The audio from the folder of the game's archives, or nothing when they hold something else there.
std::vector<uint8_t> ReadAudio(const std::filesystem::path& archives, const Audio& audio);

// A sound bank with both sounds, or nothing when the audio is not the expected one.
std::vector<uint8_t> BuildBank(std::span<const uint8_t> farCry, std::span<const uint8_t> display);

bool InstallPatch();

}
