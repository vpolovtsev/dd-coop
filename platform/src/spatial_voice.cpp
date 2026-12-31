#include "ddcoop/platform/spatial_voice.hpp"

#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>

#pragma warning(push, 3)
#include <sapi.h>
#pragma warning(pop)

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace ddcoop::platform {
namespace {

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr uint32_t kPcmRate = 22050;

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::wstring escapeXml(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 16);
    for (wchar_t c : s) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        case L'\'': out += L"&apos;"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

void computeGains(const SpatialAudioParams& spatial, float& leftGain, float& rightGain) noexcept {
    if (spatial.isSelf) {
        leftGain = 0.85f;
        rightGain = 0.85f;
        return;
    }
    const float pan = std::clamp(spatial.stereoPan, -1.0f, 1.0f);
    const float att = std::clamp(spatial.attenuation, 0.15f, 1.0f);
    // Constant-power stereo pan law
    const float angle = (pan + 1.0f) * 0.25f * 3.14159265358979323846f;
    leftGain = std::cos(angle) * att;
    rightGain = std::sin(angle) * att;
}

std::vector<int16_t> monoToStereo(const int16_t* mono, size_t frames, const SpatialAudioParams& spatial) {
    float lg = 1.0f, rg = 1.0f;
    computeGains(spatial, lg, rg);
    std::vector<int16_t> stereo(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
        const float sample = static_cast<float>(mono[i]);
        const float l = std::clamp(sample * lg, -32767.0f, 32767.0f);
        const float r = std::clamp(sample * rg, -32767.0f, 32767.0f);
        stereo[i * 2] = static_cast<int16_t>(l);
        stereo[i * 2 + 1] = static_cast<int16_t>(r);
    }
    return stereo;
}

template<typename T>
void releaseCom(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

void selectSapiVoice(ISpVoice* voice, uint32_t voiceTypeId) noexcept {
    IEnumSpObjectTokens* tokens = nullptr;
    ISpObjectTokenCategory* category = nullptr;
    if (FAILED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL,
                                IID_ISpObjectTokenCategory, reinterpret_cast<void**>(&category)))) {
        return;
    }
    if (SUCCEEDED(category->SetId(SPCAT_VOICES, FALSE)) &&
        SUCCEEDED(category->EnumTokens(nullptr, nullptr, &tokens)) && tokens) {
        ULONG count = 0;
        if (SUCCEEDED(tokens->GetCount(&count)) && count > 0) {
            const ULONG target = voiceTypeId % count;
            ISpObjectToken* chosen = nullptr;
            if (SUCCEEDED(tokens->Item(target, &chosen)) && chosen) {
                voice->SetVoice(chosen);
                releaseCom(chosen);
            }
        }
    }
    releaseCom(tokens);
    releaseCom(category);
}

} // namespace

SpatialVoicePlayer::~SpatialVoicePlayer() {
    shutdown();
}

void SpatialVoicePlayer::setEnabled(bool enabled) noexcept {
    enabled_.store(enabled, std::memory_order_relaxed);
    if (!enabled) {
        std::lock_guard lock(mutex_);
        queue_.clear();
        if (activeWaveOut_) {
            waveOutReset(reinterpret_cast<HWAVEOUT>(activeWaveOut_));
        }
    }
}

bool SpatialVoicePlayer::enqueue(const std::string& text,
                                 uint32_t voiceTypeId,
                                 int16_t pitchQ8,
                                 const SpatialAudioParams& spatial,
                                 bool critical) {
    if (!enabled_.load(std::memory_order_relaxed) || stopping_.load(std::memory_order_relaxed) || text.empty()) {
        return false;
    }
    try {
        std::lock_guard lock(mutex_);
        if (stopping_.load(std::memory_order_relaxed)) return false;
        if (!workerStarted_) {
            workerStarted_ = true;
            worker_ = std::thread([this] { workerLoop(); });
        }
        if (queue_.size() >= kMaxQueue) {
            if (critical) {
                auto it = std::find_if(queue_.begin(), queue_.end(), [](const Request& r) { return !r.critical; });
                if (it != queue_.end()) queue_.erase(it);
                else queue_.pop_front();
            } else {
                queue_.pop_front();
            }
        }
        queue_.push_back(Request{text, voiceTypeId, pitchQ8, spatial, critical});
        cv_.notify_one();
        return true;
    } catch (...) {
        return false;
    }
}

void SpatialVoicePlayer::shutdown() noexcept {
    std::thread toJoin;
    {
        std::lock_guard lock(mutex_);
        stopping_.store(true, std::memory_order_relaxed);
        queue_.clear();
        if (activeWaveOut_) {
            waveOutReset(reinterpret_cast<HWAVEOUT>(activeWaveOut_));
        }
        if (workerStarted_) {
            toJoin = std::move(worker_);
            workerStarted_ = false;
        }
    }
    cv_.notify_all();
    if (toJoin.joinable()) {
        try {
            toJoin.join();
        } catch (...) {
            // Never propagate from shutdown/destructor.
        }
    }
    stopping_.store(false, std::memory_order_relaxed);
}

void SpatialVoicePlayer::workerLoop() noexcept {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInited = SUCCEEDED(comHr);

    for (;;) {
        Request req;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return stopping_.load(std::memory_order_relaxed) || !queue_.empty(); });
            if (stopping_.load(std::memory_order_relaxed)) break;
            req = std::move(queue_.front());
            queue_.pop_front();
        }
        if (!enabled_.load(std::memory_order_relaxed)) continue;

        bool ok = false;
        if (comInited) {
            ok = playWithSapi(req);
            if (ok) backend_.store("sapi_3d", std::memory_order_relaxed);
        }
        if (!ok && !stopping_.load(std::memory_order_relaxed)) {
            ok = playWithTone(req);
            if (ok) backend_.store("tone_3d", std::memory_order_relaxed);
        }
        if (ok) {
            playedCount_.fetch_add(1, std::memory_order_relaxed);
        } else if (!stopping_.load(std::memory_order_relaxed)) {
            backend_.store("subtitle_only", std::memory_order_relaxed);
        }
    }

    if (comInited) CoUninitialize();
}

bool SpatialVoicePlayer::playStereoPcm(const int16_t* stereoSamples, size_t frameCount, uint32_t sampleRate) noexcept {
    if (!stereoSamples || frameCount == 0 || stopping_.load(std::memory_order_relaxed)) return false;

    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = sampleRate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = static_cast<WORD>(wf.nChannels * (wf.wBitsPerSample / 8));
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

    HANDLE doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!doneEvent) return false;

    HWAVEOUT hwo = nullptr;
    const MMRESULT openRes = waveOutOpen(&hwo, WAVE_MAPPER, &wf,
                                         reinterpret_cast<DWORD_PTR>(doneEvent), 0, CALLBACK_EVENT);
    if (openRes != MMSYSERR_NOERROR || !hwo) {
        CloseHandle(doneEvent);
        return false;
    }

    {
        std::lock_guard lock(mutex_);
        if (stopping_.load(std::memory_order_relaxed)) {
            waveOutClose(hwo);
            CloseHandle(doneEvent);
            return false;
        }
        activeWaveOut_ = hwo;
    }

    WAVEHDR hdr{};
    hdr.lpData = const_cast<LPSTR>(reinterpret_cast<const char*>(stereoSamples));
    hdr.dwBufferLength = static_cast<DWORD>(frameCount * 2 * sizeof(int16_t));
    ResetEvent(doneEvent);
    bool ok = false;
    if (waveOutPrepareHeader(hwo, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
        if (waveOutWrite(hwo, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
            const DWORD timeoutMs = static_cast<DWORD>(std::min<uint64_t>(10000, (frameCount * 1000) / sampleRate + 500));
            DWORD waited = 0;
            while (waited < timeoutMs && !stopping_.load(std::memory_order_relaxed) &&
                   !(hdr.dwFlags & WHDR_DONE)) {
                WaitForSingleObject(doneEvent, 50);
                waited += 50;
            }
            ok = (hdr.dwFlags & WHDR_DONE) != 0 || stopping_.load(std::memory_order_relaxed);
        }
        if (!(hdr.dwFlags & WHDR_DONE)) waveOutReset(hwo);
        waveOutUnprepareHeader(hwo, &hdr, sizeof(hdr));
    }

    {
        std::lock_guard lock(mutex_);
        activeWaveOut_ = nullptr;
    }
    waveOutClose(hwo);
    CloseHandle(doneEvent);
    return ok;
}

bool SpatialVoicePlayer::playWithSapi(const Request& req) noexcept {
    ISpVoice* voice = nullptr;
    ISpStream* spStream = nullptr;
    IStream* memStream = nullptr;
    bool ok = false;

    try {
        if (FAILED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL,
                                    IID_ISpVoice, reinterpret_cast<void**>(&voice))) || !voice) {
            return false;
        }
        if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &memStream)) || !memStream) {
            releaseCom(voice);
            return false;
        }
        if (FAILED(CoCreateInstance(CLSID_SpStream, nullptr, CLSCTX_ALL,
                                    IID_ISpStream, reinterpret_cast<void**>(&spStream))) || !spStream) {
            releaseCom(memStream);
            releaseCom(voice);
            return false;
        }

        WAVEFORMATEX wf{};
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.nChannels = 1;
        wf.nSamplesPerSec = kPcmRate;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = 2;
        wf.nAvgBytesPerSec = kPcmRate * 2;

        if (SUCCEEDED(spStream->SetBaseStream(memStream, SPDFID_WaveFormatEx, &wf)) &&
            SUCCEEDED(voice->SetOutput(spStream, TRUE))) {
            selectSapiVoice(voice, req.voiceTypeId);
            const int pitchBias = static_cast<int>(req.voiceTypeId % 5u) - 2; // -2..+2
            const int pitchFromQ8 = std::clamp(static_cast<int>(req.pitchQ8 / 64), -8, 8);
            const int xmlPitch = std::clamp(pitchBias + pitchFromQ8, -10, 10);
            voice->SetRate(0);
            voice->SetVolume(90);

            const std::wstring wText = escapeXml(utf8ToWide(req.text));
            if (!wText.empty()) {
                const std::wstring xml = L"<pitch absmiddle=\"" + std::to_wstring(xmlPitch) + L"\">" +
                                         wText + L"</pitch>";
                if (SUCCEEDED(voice->Speak(xml.c_str(), SPF_IS_XML, nullptr))) {
                    STATSTG stat{};
                    LARGE_INTEGER zero{};
                    if (SUCCEEDED(memStream->Seek(zero, STREAM_SEEK_SET, nullptr)) &&
                        SUCCEEDED(memStream->Stat(&stat, STATFLAG_NONAME)) &&
                        stat.cbSize.QuadPart >= 2 && stat.cbSize.QuadPart <= 1024 * 1024) {
                        const size_t bytes = static_cast<size_t>(stat.cbSize.QuadPart) & ~size_t{1};
                        std::vector<int16_t> mono(bytes / 2);
                        ULONG readBytes = 0;
                        if (SUCCEEDED(memStream->Read(mono.data(), static_cast<ULONG>(bytes), &readBytes)) &&
                            readBytes >= 2) {
                            const size_t frames = readBytes / 2;
                            const auto stereo = monoToStereo(mono.data(), frames, req.spatial);
                            ok = playStereoPcm(stereo.data(), frames, kPcmRate);
                        }
                    }
                }
            }
        }
    } catch (...) {
        ok = false;
    }

    releaseCom(spStream);
    releaseCom(memStream);
    releaseCom(voice);
    return ok;
}

bool SpatialVoicePlayer::playWithTone(const Request& req) noexcept {
    try {
        constexpr uint32_t kRate = 22050;
        constexpr size_t kFrames = kRate / 5; // 200ms soft chime
        const float voiceOffset = static_cast<float>(req.voiceTypeId % 8u) * 35.0f;
        const float pitchFactor = std::pow(2.0f, std::clamp(static_cast<float>(req.pitchQ8) / 2048.0f, -0.5f, 0.5f));
        const float baseFreq = (req.critical ? 520.0f : 360.0f) * pitchFactor + voiceOffset;

        std::vector<int16_t> mono(kFrames);
        for (size_t i = 0; i < kFrames; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kRate);
            const float env = std::sin(3.14159265358979323846f * (static_cast<float>(i) / static_cast<float>(kFrames)));
            const float sample = std::sin(kTwoPi * baseFreq * t) * env * 4500.0f;
            mono[i] = static_cast<int16_t>(std::clamp(sample, -32767.0f, 32767.0f));
        }
        const auto stereo = monoToStereo(mono.data(), kFrames, req.spatial);
        return playStereoPcm(stereo.data(), kFrames, kRate);
    } catch (...) {
        return false;
    }
}

} // namespace ddcoop::platform
