#include <cstring>
#include <span>
#include <vector>

#include "crc/finder.h"
#include "crc/repatch.h"
#include "crc/structural_finder.h"
#include "crc/table.h"
#include "test.h"

namespace {

using bc::Crc::Crc32;
using bc::Crc::Profile;
using bc::Crc::Record;
using bc::Crc::Repatch;
using bc::Crc::Signature;
using bc::Crc::Table;

struct FakeImage : bc::Crc::MemoryAccess {
    std::vector<uint8_t> bytes;
    explicit FakeImage(size_t size) : bytes(size, 0) {}

    bool Read(uint32_t rva, void* out, size_t len) override {
        if (static_cast<size_t>(rva) + len > bytes.size()) {
            return false;
        }
        std::memcpy(out, bytes.data() + rva, len);
        return true;
    }
    bool Write(uint32_t rva, const void* in, size_t len) override {
        if (static_cast<size_t>(rva) + len > bytes.size()) {
            return false;
        }
        std::memcpy(bytes.data() + rva, in, len);
        return true;
    }
    uint32_t Crc(uint32_t rva, uint32_t size) const {
        return Crc32(std::span<const uint8_t>(bytes.data() + rva, size));
    }
};

constexpr Profile kProfile{0x400u, 24u, 0x600u, 0x1A2B3C4Du, 0x1000u};

void FillCode(FakeImage& image) {
    for (uint32_t i = 0; i < 16; ++i) {
        image.bytes[0x100 + i] = static_cast<uint8_t>(0x10 + i);
    }
    for (uint32_t i = 0; i < 16; ++i) {
        image.bytes[0x200 + i] = static_cast<uint8_t>(0xA0 + i);
    }
}

void InstallTable(FakeImage& image) {
    const Record records[] = {
        {0x100u, 16u, image.Crc(0x100, 16)},
        {0x200u, 16u, image.Crc(0x200, 16)},
    };
    const Table table = Table::FromRecords(records);
    const std::vector<uint8_t> cipher = table.Encrypt(kProfile.seed);
    image.Write(kProfile.tableRva, cipher.data(), cipher.size());
    const uint32_t root = Crc32(cipher);
    image.Write(kProfile.rootRva, &root, sizeof(root));
}

Table CurrentTable(const FakeImage& image) {
    std::vector<uint8_t> cipher(kProfile.tableSize);
    std::memcpy(cipher.data(), image.bytes.data() + kProfile.tableRva, cipher.size());
    return Table::Decrypt(cipher, kProfile.seed);
}

uint32_t CurrentRoot(const FakeImage& image) {
    uint32_t root = 0;
    std::memcpy(&root, image.bytes.data() + kProfile.rootRva, sizeof(root));
    return root;
}

void Plant(FakeImage& image, uint32_t at, const uint8_t (&marker)[4], uint32_t operand) {
    std::memcpy(image.bytes.data() + at, marker, 4);
    std::memcpy(image.bytes.data() + at + 4, &operand, 4);
}

uint32_t RelativeOperand(uint32_t targetRva, uint32_t markerAt) {
    return static_cast<uint32_t>(static_cast<int32_t>(targetRva) - static_cast<int32_t>(markerAt + 8));
}

}

TEST(crc_table_loads_and_validates_signature) {
    FakeImage image(0x1000);
    FillCode(image);
    InstallTable(image);

    Repatch repatch(image, kProfile);
    CHECK(repatch.Load());
    CHECK(repatch.SignatureMatches(Signature{0x100u, 16u}));
    CHECK(!repatch.SignatureMatches(Signature{0x123u, 16u}));
}

TEST(crc_load_rejects_a_corrupt_root) {
    FakeImage image(0x1000);
    FillCode(image);
    InstallTable(image);
    image.bytes[kProfile.tableRva] ^= 0xFFu;

    Repatch repatch(image, kProfile);
    CHECK(!repatch.Load());
}

TEST(repatch_rewrites_the_touched_record_and_keeps_the_table_valid) {
    FakeImage image(0x1000);
    FillCode(image);
    InstallTable(image);

    const uint32_t untouched = CurrentTable(image).At(0).crc;

    Repatch repatch(image, kProfile);
    CHECK(repatch.Load());
    const uint8_t patch[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    repatch.Stage(0x204, patch, sizeof(patch));
    CHECK(repatch.Commit());

    uint8_t written[4] = {0, 0, 0, 0};
    image.Read(0x204, written, sizeof(written));
    CHECK(std::memcmp(written, patch, sizeof(patch)) == 0);

    const Table after = CurrentTable(image);
    CHECK(after.At(0).crc == untouched);
    CHECK(after.At(1).crc == image.Crc(0x200, 16));
    CHECK(CurrentRoot(image) == Crc32(after.Encrypt(kProfile.seed)));

    Repatch reload(image, kProfile);
    CHECK(reload.Load());
}

TEST(repatch_outside_any_record_leaves_the_table_untouched) {
    FakeImage image(0x1000);
    FillCode(image);
    InstallTable(image);
    const std::vector<uint8_t> before(image.bytes.begin() + kProfile.tableRva,
                                      image.bytes.begin() + kProfile.tableRva + kProfile.tableSize);

    Repatch repatch(image, kProfile);
    CHECK(repatch.Load());
    const uint8_t patch[2] = {0x11, 0x22};
    repatch.Stage(0x300, patch, sizeof(patch));
    CHECK(repatch.Commit());

    uint8_t written[2] = {0, 0};
    image.Read(0x300, written, sizeof(written));
    CHECK(std::memcmp(written, patch, sizeof(patch)) == 0);
    const std::vector<uint8_t> after(image.bytes.begin() + kProfile.tableRva,
                                     image.bytes.begin() + kProfile.tableRva + kProfile.tableSize);
    CHECK(before == after);
}

TEST(reseal_rebuilds_the_table_after_an_external_write) {
    FakeImage image(0x1000);
    FillCode(image);
    InstallTable(image);

    Repatch repatch(image, kProfile);
    CHECK(repatch.Load());

    image.bytes[0x208] = 0x77;
    CHECK(repatch.ResealRange(0x208, 1));

    const Table after = CurrentTable(image);
    CHECK(after.At(0).crc == Crc32(std::span<const uint8_t>(image.bytes.data() + 0x100, 16)));
    CHECK(after.At(1).crc == image.Crc(0x200, 16));
    CHECK(CurrentRoot(image) == Crc32(after.Encrypt(kProfile.seed)));

    Repatch reload(image, kProfile);
    CHECK(reload.Load());
}

TEST(prepared_table_goes_in_only_after_the_code_and_fits_it) {
    FakeImage image(0x1000);
    FillCode(image);
    InstallTable(image);
    Repatch repatch(image, kProfile);
    CHECK(repatch.Load());
    CHECK(!repatch.Finish());

    const std::vector<uint8_t> before = image.bytes;
    const uint8_t jump[5] = {0xe9, 1, 2, 3, 4};
    repatch.Stage(0x20e, jump, sizeof(jump));
    repatch.Stage(0x100, jump, sizeof(jump));
    CHECK(repatch.Prepare());
    CHECK(image.bytes == before);
    image.Write(0x20e, jump, sizeof(jump));
    image.Write(0x100, jump, sizeof(jump));
    CHECK(repatch.Finish());
    CHECK(CurrentTable(image).At(0).crc == image.Crc(0x100, 16));
    CHECK(CurrentTable(image).At(1).crc == image.Crc(0x200, 16));
    Repatch reload(image, kProfile);
    CHECK(reload.Load());

    const std::vector<uint8_t> sealed = image.bytes;
    repatch.Stage(0x300, jump, sizeof(jump));
    CHECK(repatch.Prepare() && repatch.Finish());
    CHECK(image.bytes == sealed);
}

TEST(finder_resolves_anchors_from_string_patterns_and_validates) {
    using bc::Crc::BuildPatterns;
    using bc::Crc::FindProfile;
    using bc::Crc::OperandKind;

    FakeImage image(0x1000);
    FillCode(image);
    InstallTable(image);

    const uint8_t tableMarker[4] = {0xA1, 0xB2, 0xC3, 0xD4};
    const uint8_t seedMarker[4] = {0xE1, 0xE2, 0xE3, 0xE4};
    const uint8_t rootMarker[4] = {0xA5, 0xB6, 0xC7, 0xD8};
    Plant(image, 0x500, tableMarker, RelativeOperand(kProfile.tableRva, 0x500));
    Plant(image, 0x520, seedMarker, kProfile.seed);
    Plant(image, 0x540, rootMarker, RelativeOperand(kProfile.rootRva, 0x540));

    BuildPatterns patterns{};
    patterns.name = "test";
    patterns.tableRva = {"A1 B2 C3 D4 ?? ?? ?? ??", 4, OperandKind::RipRelative};
    patterns.rootRva = {"A5 B6 C7 D8 ?? ?? ?? ??", 4, OperandKind::RipRelative};
    patterns.seed = {"E1 E2 E3 E4 ?? ?? ?? ??", 4, OperandKind::RawU32};
    patterns.tableSize = kProfile.tableSize;
    patterns.textLimit = kProfile.textLimit;
    patterns.signature = Signature{0x100u, 16u};

    const std::optional<Profile> found = FindProfile(std::span<const uint8_t>(image.bytes), image, patterns);
    CHECK(found.has_value());
    if (found) {
        CHECK(found->tableRva == kProfile.tableRva);
        CHECK(found->rootRva == kProfile.rootRva);
        CHECK(found->seed == kProfile.seed);
    }

    patterns.seed = {"11 22 33 44 ?? ?? ?? ??", 4, OperandKind::RawU32};
    CHECK(!FindProfile(std::span<const uint8_t>(image.bytes), image, patterns).has_value());
}

TEST(structural_finder_recovers_table_seed_and_root_without_patterns) {
    const uint32_t seed = 0x12345678u;
    const uint32_t imageSize = 0x4000u;
    const uint32_t tableRva = 0x2000u;
    const uint32_t rootRva = 0x100u;
    const uint32_t textLimit = 0x800u;

    FakeImage image(imageSize);
    std::vector<Record> records;
    for (uint32_t i = 0; i < 16; ++i) {
        records.push_back({0x1000u + i * 0x80u, i == 0 ? 32u : 16u, i * 7u + 1u});
    }
    const Table table = Table::FromRecords(records);
    const std::vector<uint8_t> cipher = table.Encrypt(seed);
    image.Write(tableRva, cipher.data(), cipher.size());
    const uint32_t root = Crc32(cipher);
    image.Write(rootRva, &root, sizeof(root));

    bc::Crc::StructuralParams params{};
    params.firstRecordSize = 32;
    params.textLimit = textLimit;
    params.imageSize = imageSize;
    params.minRecords = 8;

    const std::optional<Profile> found = bc::Crc::FindStructural(std::span<const uint8_t>(image.bytes), image, params);
    CHECK(found.has_value());
    if (found) {
        CHECK(found->tableRva == tableRva);
        CHECK(found->seed == seed);
        CHECK(found->rootRva == rootRva);
        CHECK(found->tableSize == 16u * 12u);
    }
}

int main() {
    return test::RunAll();
}
