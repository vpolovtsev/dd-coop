#include "ddcoop/serialization.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace ddcoop {

std::string truncateUtf8(std::string_view s, size_t maxBytes) {
    const size_t limit = std::min(maxBytes, s.size());
    size_t pos = 0;
    while (pos < limit) {
        const auto lead = static_cast<uint8_t>(s[pos]);
        if (lead < 0x80) {
            ++pos;
            continue;
        }
        if (lead < 0xC2 || lead > 0xF4) break;
        const size_t width = lead < 0xE0 ? 2 : (lead < 0xF0 ? 3 : 4);
        if (width > limit - pos) break;
        const auto second = static_cast<uint8_t>(s[pos + 1]);
        // Exclude overlong encodings, surrogate code points and values above U+10FFFF.
        if ((lead == 0xE0 && second < 0xA0) || (lead == 0xED && second >= 0xA0) ||
            (lead == 0xF0 && second < 0x90) || (lead == 0xF4 && second >= 0x90)) break;
        for (size_t i = 1; i < width; ++i) {
            if ((static_cast<uint8_t>(s[pos + i]) & 0xC0) != 0x80) return std::string(s.substr(0, pos));
        }
        pos += width;
    }
    return std::string(s.substr(0, pos));
}

BinaryWriter::BinaryWriter(size_t reserveBytes) {
    buf_.reserve(reserveBytes);
}

void BinaryWriter::clear() noexcept {
    buf_.clear();
}

void BinaryWriter::writeU8(uint8_t v) {
    buf_.push_back(static_cast<std::byte>(v));
}

void BinaryWriter::writeU16(uint16_t v) {
    writeU8(static_cast<uint8_t>(v & 0xFFu));
    writeU8(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void BinaryWriter::writeU32(uint32_t v) {
    writeU8(static_cast<uint8_t>(v & 0xFFu));
    writeU8(static_cast<uint8_t>((v >> 8) & 0xFFu));
    writeU8(static_cast<uint8_t>((v >> 16) & 0xFFu));
    writeU8(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void BinaryWriter::writeU64(uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        writeU8(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

void BinaryWriter::writeI16(int16_t v) {
    writeU16(static_cast<uint16_t>(v));
}

void BinaryWriter::writeI32(int32_t v) {
    writeU32(static_cast<uint32_t>(v));
}

void BinaryWriter::writeI64(int64_t v) {
    writeU64(static_cast<uint64_t>(v));
}

void BinaryWriter::writeBool(bool v) {
    writeU8(v ? 1u : 0u);
}

void BinaryWriter::writeF32(float v) {
    writeU32(std::bit_cast<uint32_t>(v));
}

void BinaryWriter::writeVec3(const Vec3& v) {
    writeF32(v.x);
    writeF32(v.y);
    writeF32(v.z);
}

void BinaryWriter::writeQuat(const Quat& v) {
    writeF32(v.x);
    writeF32(v.y);
    writeF32(v.z);
    writeF32(v.w);
}

void BinaryWriter::writeNetId(const NetId& id) {
    writeU32(id.ownerPlayerId);
    writeU8(static_cast<uint8_t>(id.kind));
    writeU16(id.index);
}

void BinaryWriter::writeBytes(std::span<const std::byte> bytes) {
    buf_.insert(buf_.end(), bytes.begin(), bytes.end());
}

bool BinaryWriter::writeString(std::string_view s, size_t maxBytes) {
    if (s.size() > maxBytes || s.size() > 0xFFFFu) {
        return false;
    }
    writeU16(static_cast<uint16_t>(s.size()));
    for (char c : s) {
        writeU8(static_cast<uint8_t>(c));
    }
    return true;
}

bool BinaryWriter::patchU16(size_t offset, uint16_t v) noexcept {
    if (offset + 2 > buf_.size()) {
        return false;
    }
    buf_[offset] = static_cast<std::byte>(v & 0xFFu);
    buf_[offset + 1] = static_cast<std::byte>((v >> 8) & 0xFFu);
    return true;
}

bool BinaryWriter::patchU32(size_t offset, uint32_t v) noexcept {
    if (offset + 4 > buf_.size()) {
        return false;
    }
    buf_[offset] = static_cast<std::byte>(v & 0xFFu);
    buf_[offset + 1] = static_cast<std::byte>((v >> 8) & 0xFFu);
    buf_[offset + 2] = static_cast<std::byte>((v >> 16) & 0xFFu);
    buf_[offset + 3] = static_cast<std::byte>((v >> 24) & 0xFFu);
    return true;
}

BinaryReader::BinaryReader(std::span<const std::byte> data) noexcept : data_(data) {}

void BinaryReader::fail(CodecError err) noexcept {
    if (err_ == CodecError::None) {
        err_ = err;
    }
}

bool BinaryReader::readU8(uint8_t& out) noexcept {
    if (!ok() || remaining() < 1) {
        fail(CodecError::BufferUnderflow);
        return false;
    }
    out = std::to_integer<uint8_t>(data_[pos_++]);
    return true;
}

bool BinaryReader::readU16(uint16_t& out) noexcept {
    if (!ok() || remaining() < 2) {
        fail(CodecError::BufferUnderflow);
        return false;
    }
    const uint16_t b0 = std::to_integer<uint16_t>(data_[pos_]);
    const uint16_t b1 = std::to_integer<uint16_t>(data_[pos_ + 1]);
    pos_ += 2;
    out = static_cast<uint16_t>(b0 | (b1 << 8));
    return true;
}

bool BinaryReader::readU32(uint32_t& out) noexcept {
    if (!ok() || remaining() < 4) {
        fail(CodecError::BufferUnderflow);
        return false;
    }
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        v |= static_cast<uint32_t>(std::to_integer<uint8_t>(data_[pos_ + i])) << (i * 8);
    }
    pos_ += 4;
    out = v;
    return true;
}

bool BinaryReader::readU64(uint64_t& out) noexcept {
    if (!ok() || remaining() < 8) {
        fail(CodecError::BufferUnderflow);
        return false;
    }
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(std::to_integer<uint8_t>(data_[pos_ + i])) << (i * 8);
    }
    pos_ += 8;
    out = v;
    return true;
}

bool BinaryReader::readI16(int16_t& out) noexcept {
    uint16_t u = 0;
    if (!readU16(u)) return false;
    out = static_cast<int16_t>(u);
    return true;
}

bool BinaryReader::readI32(int32_t& out) noexcept {
    uint32_t u = 0;
    if (!readU32(u)) return false;
    out = static_cast<int32_t>(u);
    return true;
}

bool BinaryReader::readI64(int64_t& out) noexcept {
    uint64_t u = 0;
    if (!readU64(u)) return false;
    out = static_cast<int64_t>(u);
    return true;
}

bool BinaryReader::readBool(bool& out) noexcept {
    uint8_t u = 0;
    if (!readU8(u)) return false;
    if (u > 1u) {
        fail(CodecError::InvalidEnum);
        return false;
    }
    out = (u != 0u);
    return true;
}

bool BinaryReader::readF32(float& out) noexcept {
    uint32_t u = 0;
    if (!readU32(u)) return false;
    out = std::bit_cast<float>(u);
    if (!std::isfinite(out)) {
        fail(CodecError::InvalidFloat);
        return false;
    }
    return true;
}

bool BinaryReader::readVec3(Vec3& out) noexcept {
    return readF32(out.x) && readF32(out.y) && readF32(out.z);
}

bool BinaryReader::readQuat(Quat& out) noexcept {
    return readF32(out.x) && readF32(out.y) && readF32(out.z) && readF32(out.w);
}

bool BinaryReader::readNetId(NetId& out) noexcept {
    uint8_t kind = 0;
    if (!readU32(out.ownerPlayerId) || !readU8(kind) || !readU16(out.index)) {
        return false;
    }
    if (kind > static_cast<uint8_t>(ActorKind::Npc)) {
        fail(CodecError::InvalidEnum);
        return false;
    }
    out.kind = static_cast<ActorKind>(kind);
    return true;
}

bool BinaryReader::readBytes(std::span<std::byte> out) noexcept {
    if (!ok() || remaining() < out.size()) {
        fail(CodecError::BufferUnderflow);
        return false;
    }
    if (!out.empty()) {
        std::memcpy(out.data(), data_.data() + pos_, out.size());
        pos_ += out.size();
    }
    return true;
}

bool BinaryReader::readBytes(size_t count, std::vector<std::byte>& out) {
    if (!ok() || remaining() < count) {
        fail(CodecError::BufferUnderflow);
        return false;
    }
    out.resize(count);
    if (count > 0) {
        std::memcpy(out.data(), data_.data() + pos_, count);
        pos_ += count;
    }
    return true;
}

namespace {
bool isValidUtf8(const std::string_view s) noexcept {
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80) {
            ++i;
        } else if ((b0 & 0xE0) == 0xC0) {
            if (i + 1 >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            if ((b1 & 0xC0) != 0x80) return false;
            const uint32_t cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
            if (cp < 0x80) return false;
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0) {
            if (i + 2 >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
            const uint32_t cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0) {
            if (i + 3 >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            const unsigned char b3 = static_cast<unsigned char>(s[i + 3]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return false;
            const uint32_t cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
            if (cp < 0x10000 || cp > 0x10FFFF) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}
} // namespace

bool BinaryReader::readString(std::string& out, size_t maxBytes) {
    uint16_t len = 0;
    if (!readU16(len)) return false;
    if (len > maxBytes) {
        fail(CodecError::StringTooLong);
        return false;
    }
    if (remaining() < len) {
        fail(CodecError::BufferUnderflow);
        return false;
    }
    const std::string_view sv(reinterpret_cast<const char*>(data_.data() + pos_), len);
    if (!isValidUtf8(sv)) {
        fail(CodecError::InvalidUtf8);
        return false;
    }
    out.assign(sv);
    pos_ += len;
    return true;
}

uint32_t crc32(std::span<const std::byte> data) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (std::byte b : data) {
        crc ^= std::to_integer<uint32_t>(b);
        for (int i = 0; i < 8; ++i) {
            const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

} // namespace ddcoop
