#pragma once

#include "ddcoop/voice_subtitle.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace ddcoop::platform {

// Asynchronous 3D stereo-panned voice player using Windows SAPI 5 -> waveOut,
// with graceful fallback to a pitched 3D tone chime or subtitle-only mode.
// Thread and COM are created lazily on first enqueue (never in constructor or DllMain).
class SpatialVoicePlayer {
public:
    SpatialVoicePlayer() = default;
    ~SpatialVoicePlayer();

    SpatialVoicePlayer(const SpatialVoicePlayer&) = delete;
    SpatialVoicePlayer& operator=(const SpatialVoicePlayer&) = delete;

    void setEnabled(bool enabled) noexcept;
    bool isEnabled() const noexcept { return enabled_.load(std::memory_order_relaxed); }

    bool enqueue(const std::string& text,
                 uint32_t voiceTypeId,
                 int16_t pitchQ8,
                 const SpatialAudioParams& spatial,
                 bool critical = false);

    // Cancels pending audio, signals worker exit, and joins cleanly.
    void shutdown() noexcept;

    const char* backendName() const noexcept { return backend_.load(std::memory_order_relaxed); }
    uint64_t playedCount() const noexcept { return playedCount_.load(std::memory_order_relaxed); }

private:
    struct Request {
        std::string text;
        uint32_t voiceTypeId{0};
        int16_t pitchQ8{0};
        SpatialAudioParams spatial{};
        bool critical{false};
    };

    static constexpr size_t kMaxQueue = 4;

    void workerLoop() noexcept;
    bool playWithSapi(const Request& req) noexcept;
    bool playWithTone(const Request& req) noexcept;
    bool playStereoPcm(const int16_t* stereoSamples, size_t frameCount, uint32_t sampleRate) noexcept;

    std::atomic_bool enabled_{false};
    std::atomic_bool stopping_{false};
    std::atomic<const char*> backend_{"subtitle_only"};
    std::atomic_uint64_t playedCount_{0};

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Request> queue_;
    std::thread worker_;
    bool workerStarted_{false};
    void* activeWaveOut_{nullptr}; // HWAVEOUT stored as void* to avoid windows.h in header
};

} // namespace ddcoop::platform
