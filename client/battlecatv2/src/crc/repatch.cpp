#include "crc/repatch.h"
#include <algorithm>
#include <utility>

namespace bc::Crc {

namespace {

bool Intersects(uint32_t aStart, uint32_t aLen, uint32_t bStart, uint32_t bLen) {
    const uint64_t aEnd = static_cast<uint64_t>(aStart) + aLen;
    const uint64_t bEnd = static_cast<uint64_t>(bStart) + bLen;
    return aStart < bEnd && bStart < aEnd;
}

}

Repatch::Repatch(MemoryAccess& memory, const Profile& profile) : memory_(memory), profile_(profile) {}

bool Repatch::Load() {
    loaded_ = false;
    if (!profile_.Valid()) {
        return false;
    }
    std::vector<uint8_t> cipher(profile_.tableSize);
    if (!memory_.Read(profile_.tableRva, cipher.data(), cipher.size())) {
        return false;
    }
    uint32_t root = 0;
    if (!memory_.Read(profile_.rootRva, &root, sizeof(root))) {
        return false;
    }
    if (Crc32(cipher) != root) {
        return false;
    }
    table_ = Table::Decrypt(cipher, profile_.seed);
    if (table_.Count() == 0) {
        return false;
    }
    root_ = root;
    loaded_ = true;
    return true;
}

bool Repatch::SignatureMatches(const Signature& expected) const {
    if (!loaded_ || table_.Count() == 0) {
        return false;
    }
    const Record first = table_.At(0);
    return first.rva == expected.firstRva && first.size == expected.firstSize;
}

void Repatch::Stage(uint32_t rva, const uint8_t* bytes, size_t len) {
    pending_.push_back({rva, std::vector<uint8_t>(bytes, bytes + len)});
}

bool Repatch::RecordTouched(const Record& record) const {
    for (const Write& write : pending_) {
        if (Intersects(record.rva, record.size, write.rva, static_cast<uint32_t>(write.bytes.size()))) {
            return true;
        }
    }
    return false;
}

std::vector<uint8_t> Repatch::RecordContent(const Record& record) const {
    std::vector<uint8_t> content(record.size);
    if (!memory_.Read(record.rva, content.data(), content.size())) {
        return {};
    }
    for (const Write& write : pending_) {
        const uint32_t writeLen = static_cast<uint32_t>(write.bytes.size());
        if (!Intersects(record.rva, record.size, write.rva, writeLen)) {
            continue;
        }
        const uint32_t lo = std::max(record.rva, write.rva);
        const uint32_t hi = std::min(record.rva + record.size, write.rva + writeLen);
        std::copy(write.bytes.begin() + (lo - write.rva), write.bytes.begin() + (hi - write.rva), content.begin() + (lo - record.rva));
    }
    return content;
}

bool Repatch::RecomputeAffected(Table& working) const {
    for (size_t i = 0; i < working.Count(); ++i) {
        const Record record = table_.At(i);
        if (record.size == 0 || !RecordTouched(record)) {
            continue;
        }
        const std::vector<uint8_t> content = RecordContent(record);
        if (content.size() != record.size) {
            return false;
        }
        working.SetCrc(i, Crc32(content));
    }
    return true;
}

bool Repatch::ResealRange(uint32_t rva, uint32_t len) {
    if (!loaded_) {
        return false;
    }
    Table working = table_;
    bool touched = false;
    for (size_t i = 0; i < working.Count(); ++i) {
        const Record record = table_.At(i);
        if (record.size == 0 || !Intersects(record.rva, record.size, rva, len)) {
            continue;
        }
        std::vector<uint8_t> content(record.size);
        if (!memory_.Read(record.rva, content.data(), content.size())) {
            return false;
        }
        working.SetCrc(i, Crc32(content));
        touched = true;
    }
    return !touched || (Seal(std::move(working), prepared_) && Finish());
}

bool Repatch::Seal(Table&& table, Reseal& out) const {
    out = {};
    if (!(table == table_)) {
        out.cipher = table.Encrypt(profile_.seed);
        out.root = Crc32(out.cipher);
        out.firstByte = static_cast<uint32_t>(table_.FirstDifferentWord(table)) * 4;
        out.cipher.erase(out.cipher.begin(), out.cipher.begin() + out.firstByte);
    }
    out.table = std::move(table);
    return true;
}

bool Repatch::Prepare() {
    prepared_ = {};
    if (!loaded_) {
        return false;
    }
    Table working = table_;
    const bool computed = RecomputeAffected(working);
    pending_.clear();
    return computed && Seal(std::move(working), prepared_);
}

bool Repatch::Finish() {
    const Reseal sealed = std::move(prepared_);
    prepared_ = {};
    if (sealed.table.Count() == 0) {
        return false;
    }
    if (sealed.cipher.empty()) {
        return true;
    }
    if (!memory_.Write(profile_.tableRva + sealed.firstByte, sealed.cipher.data(), sealed.cipher.size()) ||
        !memory_.Write(profile_.rootRva, &sealed.root, sizeof(sealed.root))) {
        const std::vector<uint8_t> oldCipher = table_.Encrypt(profile_.seed);
        memory_.Write(profile_.tableRva, oldCipher.data(), oldCipher.size());
        memory_.Write(profile_.rootRva, &root_, sizeof(root_));
        return false;
    }
    table_ = sealed.table;
    root_ = sealed.root;
    return true;
}

bool Repatch::Commit() {
    if (!loaded_) {
        return false;
    }
    if (pending_.empty()) {
        return true;
    }

    Table working = table_;
    if (!RecomputeAffected(working)) {
        return false;
    }

    std::vector<std::vector<uint8_t>> originals;
    originals.reserve(pending_.size());
    for (const Write& write : pending_) {
        std::vector<uint8_t> original(write.bytes.size());
        if (!memory_.Read(write.rva, original.data(), original.size())) {
            return false;
        }
        originals.push_back(std::move(original));
    }

    const bool tableChanged = !(working == table_);
    std::vector<uint8_t> cipher;
    uint32_t newRoot = root_;
    uint32_t suffixWord = 0;
    if (tableChanged) {
        cipher = working.Encrypt(profile_.seed);
        newRoot = Crc32(cipher);
        suffixWord = static_cast<uint32_t>(table_.FirstDifferentWord(working));
    }

    for (const Write& write : pending_) {
        if (!memory_.Write(write.rva, write.bytes.data(), write.bytes.size())) {
            for (size_t i = 0; i < originals.size(); ++i) {
                memory_.Write(pending_[i].rva, originals[i].data(), originals[i].size());
            }
            return false;
        }
    }

    bool committed = true;
    if (tableChanged) {
        const uint32_t suffixByte = suffixWord * 4;
        const size_t suffixLen = cipher.size() - suffixByte;
        committed = memory_.Write(profile_.tableRva + suffixByte, cipher.data() + suffixByte, suffixLen) && memory_.Write(profile_.rootRva, &newRoot, sizeof(newRoot));
    }

    if (!committed) {
        const std::vector<uint8_t> oldCipher = table_.Encrypt(profile_.seed);
        memory_.Write(profile_.tableRva, oldCipher.data(), oldCipher.size());
        memory_.Write(profile_.rootRva, &root_, sizeof(root_));
        for (size_t i = 0; i < originals.size(); ++i) {
            memory_.Write(pending_[i].rva, originals[i].data(), originals[i].size());
        }
        return false;
    }

    table_ = working;
    root_ = newRoot;
    pending_.clear();
    return true;
}

}
