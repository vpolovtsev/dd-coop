#pragma once

#include "dd2_sdk_helpers.hpp"

#include <array>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <vector>

namespace ddcoop::dd2 {

class Dd2CoopRuntime;

class Dd2SaveGate {
public:
    struct Hook {
        const char* owner;
        const char* signature;
        const char* result;
        REFPreHookFn pre;
        REFPostHookFn post;
        REFrameworkMethodHandle method{};
        unsigned int hookId{};
    };

    Dd2SaveGate();
    void install();
    bool beginPartyRefresh();
    bool recoverFault(const std::filesystem::path& marker, uint64_t verifiedSaveCount);
    void checkSaveCounter();
    void dispatchPendingCallbacks();
    bool setRuntime(Dd2CoopRuntime* runtime, bool terminating = false);
    void uninstall() noexcept;
    bool hooksArmed() const noexcept { return hooksArmed_; }
    const auto& hooks() const noexcept { return hooks_; }
    bool isSaveWriteInProgress() const noexcept { return saveWriteInProgress_ != 0; }
    bool riftUploadsBlocked() const noexcept { return riftUploadsBlocked_; }
    SaveMode saveMode() const noexcept { return saveMode_; }
    uint64_t vetoedSaves() const noexcept { return vetoedSaves_; }
    uint64_t observed() const noexcept { return saveObserveCount_; }
    uint64_t blockedOnline() const noexcept { return blockedOnlinePlayCount_; }
    uint64_t blockedCache() const noexcept { return blockedPawnCacheCount_; }
    uint64_t blockedPlague() const noexcept { return blockedDragonsplagueCount_; }
    bool setSaveMode(SaveMode mode);
    bool setRiftUploadsBlocked(bool blocked);
    bool testGates(bool coop) const noexcept;

private:
    enum class Action { Request, Save, Online, Cache, Plague };
    template<Action action>
    static int pre(int, void**, REFrameworkTypeDefinitionHandle*, unsigned long long) noexcept;
    static void postSave(void**, REFrameworkTypeDefinitionHandle, unsigned long long) noexcept;

    // Synchronize publication and teardown with callbacks already in flight.
    static inline std::mutex callbackMutex_;
    static inline Dd2SaveGate* active_{};
    std::vector<REFrameworkManagedObjectHandle> pendingOnlineErrors_;
    Dd2CoopRuntime* runtime_{};
    bool saveBegan_{};
    bool refreshingParty_{};
    std::atomic_bool hooksArmed_{};
    uint64_t saveWriteStartMs_{};
    bool staleSaveWarned_{};
    std::atomic_uint32_t saveWriteInProgress_{};
    std::atomic_uint64_t saveObserveCount_{};
    std::atomic_bool riftUploadsBlocked_{};
    std::atomic_bool saveSanitized_{};
    std::atomic<SaveMode> saveMode_{SaveMode::VanillaSinglePlayer};
    std::atomic_uint64_t blockedOnlinePlayCount_{};
    std::atomic_uint64_t blockedPawnCacheCount_{};
    std::atomic_uint64_t blockedDragonsplagueCount_{};
    std::atomic_uint64_t vetoedSaves_{};
    std::array<Hook, 10> hooks_{{
        {"app.SaveDataManager", "requestSave(System.Int32,app.SaveDataManager.SaveLoadRequestArgs,System.UInt32[])",
         "System.Void", pre<Action::Request>, nullptr},
        {"app.SaveDataManager", "requestSaveAuto(app.SaveDataManager.SaveLoadRequestArgs,System.UInt32[])",
         "System.Void", pre<Action::Request>, nullptr},
        {"app.SaveDataManager", "requestSaveManual(System.Int32,app.SaveDataManager.SaveLoadRequestArgs,System.UInt32[])",
         "System.Void", pre<Action::Request>, nullptr},
        {"app.SaveDataManager", "requestSaveSlot(System.Int32,app.SaveDataManager.SaveLoadRequestArgs,System.UInt32[])",
         "System.Void", pre<Action::Request>, nullptr},
        {"app.SaveDataManager", "saveGameSaveData()", "System.Void", pre<Action::Save>, postSave},
        {"app.PawnManager", "saveGameSaveData()", "app.SaveDataBase", pre<Action::Save>, postSave},
        {"app.NetworkManager", "requestOnlinePlay(System.Action,System.Action`1<app.network.NetworkError.ErrorCause>,System.Boolean,System.Boolean)",
         "System.Void", pre<Action::Online>, nullptr},
        {"app.OnlinePawnCacheManager", "addRequestQueue(app.CacheRequestParam)", "System.Void", pre<Action::Cache>, nullptr},
        {"app.OnlinePawnCacheManager", "execQueue(app.CacheRequestParam)", "System.Void", pre<Action::Cache>, nullptr},
        {"app.PossessionManager", "addPossessionPointLevelCheck(System.Int32)", "System.Void", pre<Action::Plague>, nullptr}
    }};
};

} // namespace ddcoop::dd2
