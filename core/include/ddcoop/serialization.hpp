#pragma once

#include "ddcoop/types.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ddcoop {

enum class CodecError : uint8_t {
    None = 0,
    BufferOverflow,
    BufferUnderflow,
    InvalidMagic,
    UnsupportedVersion,
    InvalidEnum,
    StringTooLong,
    LengthMismatch,
    InvalidFloat,
    InvalidUtf8,
};

// Longest complete, valid UTF-8 prefix within the byte budget.
std::string truncateUtf8(std::string_view s, size_t maxBytes);

class BinaryWriter {
public:
    explicit BinaryWriter(size_t reserveBytes = 256);

    void clear() noexcept;
    const std::vector<std::byte>& buffer() const noexcept { return buf_; }
    std::vector<std::byte> take() noexcept { return std::move(buf_); }
    std::span<const std::byte> view() const noexcept { return buf_; }
    size_t size() const noexcept { return buf_.size(); }

    void writeU8(uint8_t v);
    void writeU16(uint16_t v);
    void writeU32(uint32_t v);
    void writeU64(uint64_t v);
    void writeI16(int16_t v);
    void writeI32(int32_t v);
    void writeI64(int64_t v);
    void writeBool(bool v);
    void writeF32(float v);
    void writeVec3(const Vec3& v);
    void writeQuat(const Quat& v);
    void writeNetId(const NetId& id);
    void writeBytes(std::span<const std::byte> bytes);
    bool writeString(std::string_view s, size_t maxBytes = 1024);

    // Patch a previously written u16/u32 at byte offset (for framing/lengths).
    bool patchU16(size_t offset, uint16_t v) noexcept;
    bool patchU32(size_t offset, uint32_t v) noexcept;

private:
    std::vector<std::byte> buf_;
};

class BinaryReader {
public:
    explicit BinaryReader(std::span<const std::byte> data) noexcept;

    size_t remaining() const noexcept { return data_.size() - pos_; }
    size_t position() const noexcept { return pos_; }
    bool ok() const noexcept { return err_ == CodecError::None; }
    CodecError error() const noexcept { return err_; }

    void fail(CodecError err) noexcept;

    bool readU8(uint8_t& out) noexcept;
    bool readU16(uint16_t& out) noexcept;
    bool readU32(uint32_t& out) noexcept;
    bool readU64(uint64_t& out) noexcept;
    bool readI16(int16_t& out) noexcept;
    bool readI32(int32_t& out) noexcept;
    bool readI64(int64_t& out) noexcept;
    bool readBool(bool& out) noexcept;
    bool readF32(float& out) noexcept;
    bool readVec3(Vec3& out) noexcept;
    bool readQuat(Quat& out) noexcept;
    bool readNetId(NetId& out) noexcept;
    bool readBytes(std::span<std::byte> out) noexcept;
    bool readBytes(size_t count, std::vector<std::byte>& out);
    bool readString(std::string& out, size_t maxBytes = 1024);

private:
    std::span<const std::byte> data_;
    size_t pos_{0};
    CodecError err_{CodecError::None};
};

// Pure C++ CRC32 (IEEE 802.3) for fast bulk/packet checks.
uint32_t crc32(std::span<const std::byte> data) noexcept;

} // namespace ddcoop
