#pragma once

#include "ddcoop/platform/udp_loopback.hpp"
#include "ddcoop/progression.hpp"
#include "ddcoop/save_guard.hpp"
#include "ddcoop/voice.hpp"

namespace ddcoop::dd2 {

// In-process diagnostics only. No game adapter, Steam or save handles.
class Dd2SessionHost {
public:
    bool start();
    void tick();
    void stop();

private:
    platform::UdpLoopbackTransport udp_;
    SessionStateMachine session_;
    VoiceArbiter voice_;
    ProgressionTracker progression_;
    PreSaveSanitizer sanitizer_;
    uint64_t startMs_{};
    PingMsg pending_{};
    uint32_t received_{};
    bool waiting_{};
};

} // namespace ddcoop::dd2
