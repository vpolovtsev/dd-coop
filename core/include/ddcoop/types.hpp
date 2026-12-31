#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace ddcoop {

using PlayerId = uint32_t;
using PeerId = uint64_t;
using SessionId = uint64_t;
using Epoch = uint32_t;
using EventId = uint64_t;
using UtteranceId = uint32_t;
using ActorHandle = uint64_t;
using LineKey = uint64_t;
using SimTick = uint32_t;

inline constexpr PlayerId kInvalidPlayerId = 0;
inline constexpr PeerId kInvalidPeerId = 0;
inline constexpr ActorHandle kInvalidActorHandle = 0;
inline constexpr uint32_t kProtocolMagic = 0x43444450u; // 'PDDC'
inline constexpr uint16_t kProtocolVersion = 1;
inline constexpr size_t kMaxDatagramBytes = 1200;
inline constexpr size_t kMaxPartySize = 4;

enum class GameId : uint8_t {
    Unknown = 0,
    DD1_DarkArisen = 1,
    DD2 = 2,
};

enum class ActorKind : uint8_t {
    Unknown = 0,
    Arisen = 1,
    MainPawn = 2,
    Enemy = 3,
    Npc = 4,
};

struct NetId {
    PlayerId ownerPlayerId{kInvalidPlayerId};
    ActorKind kind{ActorKind::Unknown};
    uint16_t index{0};

    constexpr bool operator==(const NetId& other) const noexcept {
        return ownerPlayerId == other.ownerPlayerId && kind == other.kind && index == other.index;
    }
    constexpr bool operator!=(const NetId& other) const noexcept {
        return !(*this == other);
    }
    constexpr bool valid() const noexcept {
        return kind != ActorKind::Unknown && (kind == ActorKind::Enemy || ownerPlayerId != kInvalidPlayerId);
    }
};

struct NetIdHash {
    size_t operator()(const NetId& id) const noexcept {
        uint64_t h = static_cast<uint64_t>(id.ownerPlayerId);
        h = (h << 8) ^ static_cast<uint64_t>(id.kind);
        h = (h << 16) ^ static_cast<uint64_t>(id.index);
        // SplitMix64 avalanche
        h ^= h >> 30;
        h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27;
        h *= 0x94d049bb133111ebULL;
        h ^= h >> 31;
        return static_cast<size_t>(h);
    }
};

struct Vec3 {
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

struct Quat {
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    float w{1.0f};
};

using Sha256Digest = std::array<uint8_t, 32>;

struct GameBuildId {
    GameId game{GameId::Unknown};
    Sha256Digest exeSha256{};
    uint32_t modVersion{2};

    constexpr bool operator==(const GameBuildId& other) const noexcept {
        return game == other.game && exeSha256 == other.exeSha256 && modVersion == other.modVersion;
    }
};

// Known verified executable SHA-256 hashes from local Steam installs.
inline constexpr std::string_view kDd1ExpectedExeSha256Hex =
    "19facc2642f79a09d14ce55eace5f228161f2f8bab60ec67eb3c6196cc6277b8";
inline constexpr std::string_view kDd2ExpectedExeSha256Hex =
    "60666c7fab078b3bb3f83c1d5784e599e0b2088a23d0199a7bb9a428c4bff84a";

} // namespace ddcoop
