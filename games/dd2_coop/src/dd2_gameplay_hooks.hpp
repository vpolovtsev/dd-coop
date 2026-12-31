#pragma once

#include "dd2_sdk_helpers.hpp"

namespace ddcoop::dd2 {

inline thread_local int replicatedGrantDepth{};
inline thread_local int replicatedExpDepth{};
struct ReplicationScope {
    int& depth;
    explicit ReplicationScope(int& counter) : depth(counter) { ++depth; }
    ~ReplicationScope() { --depth; }
};

class Dd2GameplayHooks {
public:
    struct Pickup { int32_t itemId, count; uint32_t eventType; };
    struct Experience { uint32_t xp, dcp; bool kill; };
    struct Subtitle { DialogueEventMsg line; uintptr_t containerIdentity{}; };
    struct Observations {
        std::vector<Pickup> pickups;
        std::vector<Experience> rewards;
        std::vector<Subtitle> dialogue;
    };

    ~Dd2GameplayHooks() { uninstall(); }
    void install();
    void uninstall() noexcept;
    size_t installedCount() const noexcept;
    void setSession(bool active, bool host, bool playing);
    Observations drain();
    static void expectGrant(int32_t itemId, int32_t count);

private:
    struct Hook { sdk::Method method{}; unsigned id{}; };
    std::array<Hook, 8> hooks_{};
};

} // namespace ddcoop::dd2
