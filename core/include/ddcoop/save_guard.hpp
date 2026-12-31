#pragma once

#include "ddcoop/types.hpp"

#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ddcoop {

// Pure C++20 SHA-256 (FIPS 180-4) with zero external dependencies.
Sha256Digest sha256(std::span<const std::byte> data) noexcept;
std::string toHex(const Sha256Digest& digest);
bool fromHex(std::string_view hex, Sha256Digest& out) noexcept;

struct SaveFileEntry {
    std::string relativePath; // Forward-slash normalized relative path
    uint64_t sizeBytes{0};
    std::string sha256Hex;
};

struct SaveManifest {
    std::string gameTag;      // "dd1" or "dd2"
    std::string sourceDir;
    std::string createdAtIso;
    uint32_t schemaVersion{1};
    std::vector<SaveFileEntry> files;
};

// Minimal deterministic JSON serialization/deserialization for SaveManifest.
std::string serializeManifestJson(const SaveManifest& manifest);
bool parseManifestJson(std::string_view json, SaveManifest& out, std::string& error);

enum class SaveSanitizerPhase : uint8_t {
    Idle = 0,
    SnapshotCanonical = 1,
    SanitizedForWrite = 2,
    WriteInProgress = 3,
    RebindingCoop = 4,
    Faulted = 5,
};

struct CanonicalPartySnapshot {
    uint64_t snapshotId{0};
    uint32_t arisenLevel{1};
    uint64_t arisenXp{0};
    uint32_t arisenDcp{0};
    uint64_t gold{0};
    uint32_t mainPawnLevel{1};
    uint64_t mainPawnXp{0};
    uint32_t mainPawnDcp{0};
    std::vector<uint32_t> canonicalRentedPawnIds; // Vanilla rented pawns before co-op started
};

struct PartySaveView {
    uint32_t arisenId{0};
    uint32_t mainPawnId{0};
    std::vector<uint32_t> serializedRentedPawnIds;
    bool containsTransientCoopActor{false};
    bool riftUploadPending{false};
};

// Transactional save-compatibility guard ensuring every vanilla save written during co-op
// keeps individual XP/DCP/gold/inventory/quest progress (plus parked Main Pawn progress)
// while omitting transient co-op guest puppets and blocking Capcom/Rift online uploads.
class PreSaveSanitizer {
public:
    SaveSanitizerPhase phase() const;
    bool riftUploadsBlocked() const;
    bool dirtySessionMarker() const;
    bool needsCrashRecoveryCheck() const { return dirtySessionMarker(); }
    // During a write, return its frozen copy. Concurrent progression accrues to the next save.
    CanonicalPartySnapshot canonicalSnapshot() const;

    // Configure a dedicated marker file before entry. An empty path uses memory only.
    bool setDirtyMarkerPath(std::string path);
    static bool detectDirtyMarkerOnDisk(const std::string& path);
    // Offline recovery only, after verifying the backup and live saves. Accepts damaged markers.
    static bool clearDirtyMarkerAfterBackupVerify(const std::string& path);
    // A configured marker must be written successfully. Finding a previous marker returns
    // false in Faulted state, with uploads blocked until verification and clean exit.
    bool enterCoopSession(const CanonicalPartySnapshot& baseline);
    // Only an idle session with successful marker cleanup can release the upload block.
    bool exitCoopSession();
    // Call only after independently verifying the save and restoring the canonical party.
    // Recovery retains the marker and upload block until a clean exit.
    bool recoverFromFaultAfterVerify();

    // Inspect the actual party about to be serialized. Pair each successful begin with one end.
    bool beginVanillaSaveWrite(const PartySaveView& view, std::string& error);
    // Called after the vanilla save write completes (or fails), returning to co-op runtime state.
    bool endVanillaSaveWrite(bool writeSucceeded);

    void recordProgressionForCanonicalSave(uint64_t arisenXpDelta, uint32_t arisenDcpDelta,
                                           uint64_t mainPawnXpDelta, uint32_t mainPawnDcpDelta,
                                           uint64_t goldDelta);

private:
    mutable std::mutex mutex_;
    std::string dirtyMarkerPath_;
    std::optional<CanonicalPartySnapshot> writeSnapshot_;
    SaveSanitizerPhase phase_{SaveSanitizerPhase::Idle};
    bool riftUploadsBlocked_{false};
    bool dirtySessionMarker_{false};
    bool inCoop_{false};
    CanonicalPartySnapshot canonical_{};
    uint32_t savesSanitizedCount_{0};
};

} // namespace ddcoop
