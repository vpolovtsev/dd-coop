#pragma once

#include "ddcoop/game_adapter.hpp"
#include <reframework/API.hpp>

#include <array>
#include <cstring>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

namespace ddcoop::dd2::sdk {

using Object = REFrameworkManagedObjectHandle;
using Method = REFrameworkMethodHandle;
using Type = REFrameworkTypeDefinitionHandle;

// Managed access is scoped to UpdateBehavior and pre-Terminate cleanup.
class UpdateScope {
public:
    UpdateScope() noexcept;
    ~UpdateScope();
    UpdateScope(const UpdateScope&) = delete;
    UpdateScope& operator=(const UpdateScope&) = delete;
};
bool onUpdate() noexcept;
bool tdbReady();

Type findType(const char* name);
Method findMethod(const char* type, const char* signature, const char* result);
Method findStaticMethod(const char* type, const char* signature, const char* result);
Method findInheritedMethod(const char* type, const char* signature, const char* result);
Method resolveOnlineErrorInvoke(Object onError);
Object getManagedSingleton(const char* type);
bool invokeMethod(Method method, Object self, reframework::InvokeRet& result, std::span<void*> args = {});

template<class T>
std::optional<T> read(Method method, Object self, std::span<void*> args = {}) {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= 128);
    reframework::InvokeRet result{};
    if (!invokeMethod(method, self, result, args)) return std::nullopt;
    T value{};
    std::memcpy(&value, result.bytes.data(), sizeof(T));
    return value;
}

Object getObject(Object self, const char* owner, const char* signature, const char* result,
                 std::span<void*> args = {});
bool isSaveDataManagerBusy();
void verifyTransformMethods();
Object manualPlayer();
CharacterProfileMsg captureProfile(Object character, ActorKind kind);
// Borrowed for this update only. Preserve array indices even for inactive entries.
std::span<const Object> enemies(bool includeDead = false);
bool isEnemyDead(Object enemy);
std::optional<float> enemyHp(Object enemy);
std::optional<Vec3> characterPosition(Object character);
bool setEnemyHp(Object enemy, float hp);
enum class NativeRewardResult { Applied, Busy, Failed };
NativeRewardResult addExpAndJobPoint(uint32_t charaId, int32_t xp, int32_t dcp);
bool addExpNotice(int32_t arisenXp, int32_t pawnXp);
bool addGetGoldNotice(int32_t gold);
bool addGetItemNotice(int32_t itemId, int32_t count);
struct ItemInfo { bool cash{}; };
std::optional<ItemInfo> verifiedItem(int32_t itemId);
bool canGrantItem(int32_t itemId, int32_t count, uint32_t charaId);
// Call only after a loot table has resolved to a verified DD2 item.
bool grantVerifiedItem(int32_t itemId, int32_t count);
struct MotionStats {
    uint64_t bankChecks{}, bankHits{}, motionHardSeeks{};
    double bankHitRate() const noexcept {
        return bankChecks ? 100.0 * static_cast<double>(bankHits) / static_cast<double>(bankChecks) : 0.0;
    }
};
struct MotionOverrides {
    uintptr_t motion{}, upperLayer{};
    std::optional<uint32_t> rootMode;
    std::optional<float> upperBlend;
    uint64_t releaseStartMs{};
};
void suppressRootMotion(Object character, MotionOverrides&);
void restoreMotionOverrides(Object character, MotionOverrides&);
MotionSample sampleMotionLayer(Object character, uint32_t index);
enum class Playback { Action, Locomotion, Learned, Probe };
bool applyMotionLayer(Object character, uint32_t index, const MotionSample&, MotionStats&,
                      Playback playback, MotionOverrides* overrides = nullptr);
void resetMotionSpeed(Object character, uint32_t index);
void applyLocomotion(Object character, const ActorStateSample&);
Object component(Object character, const char* type);
bool resetPawnLostTimer(uint32_t id);

struct VisualState {
    std::array<uint32_t, 40> styles{};
    uint32_t visor{}, right{}, left{}, charaId{};
};
bool swapVisuals(Object character, const CharacterProfileMsg&, std::optional<VisualState>& original,
                 bool& disabled);
bool restoreVisuals(Object character, const VisualState& original);
WorldStateSyncMsg sampleWorld();
bool applyWorldLook(const WorldStateSyncMsg&);
bool releaseTimeLook();
bool releaseWeather();
bool warpToHost(Vec3 position, Quat rotation);
using Guid = std::array<uint8_t, 16>;
std::string localizedMessage(Guid guid);
bool playDialogue(const DialogueEventMsg&);
// An observed pawn line uses the tagged voice profile in the high word and the
// actual Wwise trigger in the low word. Legacy callouts (keys 1..9) never qualify.
inline constexpr uint32_t kPawnVoiceTag = 0xD2000000u;
inline bool isPawnTalkLine(const VoiceIntentMsg& intent) noexcept {
    return intent.fromLiveAiPawn && (static_cast<uint32_t>(intent.lineKey >> 32) & 0xFF000000u) == kPawnVoiceTag &&
           static_cast<uint32_t>(intent.lineKey) != 0;
}
std::optional<uint32_t> capturePawnVoice(Object character);
Object pawnTalkContainer(uint32_t voiceTypeId);
bool playPawnVoice(Object character, const VoiceGrantMsg& grant);
Object playerExpRecipient();
bool isClimbingCharacter(Object character);
bool comebackMainPawn();
struct FollowWake {
    bool resetOk{}, followOk{}, navStartOk{};
    bool pawnWarpOk{}, moveTargetOk{}, orderComeOk{};
    std::optional<bool> naviConnect, failedToWp;
    std::optional<float> playerNaviDist, distToPlayer;
    std::optional<int32_t> activeOrder;
};
FollowWake wakeMainPawnFollow(Object character);
FollowWake sampleMainPawnFollow(Object character);
struct ActiveQuestState {
    uint32_t questId{};
    uint32_t stage{};
    uint8_t kind{};
};
std::vector<ActiveQuestState> sampleActiveQuests();
bool validPose(Vec3 position, Quat rotation);
ActorStateSample sampleTransform(Object character, uint32_t* motionBankId = nullptr);
void clearMotionHistory();
bool usesUniversalPosition() noexcept;
// Borrowed handles for this update only.
struct PawnCharacters {
    Object manager{};
    Object main{};
    std::array<Object, 2> support{};
    unsigned count{};
    Object previous{};
    bool listComplete{};
};
PawnCharacters findPawns(uintptr_t previous = 0);
Object partyPawnCharacter(uint32_t id);
std::optional<uint32_t> characterId(Object character);
std::optional<std::vector<uint32_t>> readCanonicalPartyIds();
bool isGamePlaying();
bool isInGamePhase();
bool isTitleMenuPhase();
int32_t flowPhase();
bool isTitleEnvComplete();
bool startLatestSave();
void expireTitleStart() noexcept;
void shutdownTitleHook() noexcept;
bool triggerAutosave();
bool triggerOnlineTest();
bool nudgeMainPawn(float dx, float dz);
bool testDismissPawn(uint32_t& charId);
enum class TransformResult { Failed, Deferred, Applied };
TransformResult applyTransform(Object character, const ActorStateSample& state, bool allowPawnWarp = true);
uint64_t safeWarpCount() noexcept;

} // namespace ddcoop::dd2::sdk
