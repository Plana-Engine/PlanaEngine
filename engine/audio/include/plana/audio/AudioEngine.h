#pragma once

// plana::audio core: a miniaudio engine (PIMPL, AGENTS.md rule `header-isolation`) that mixes music streams on the
// caller's thread. The engine never runs its own clock: every frame it produces is pulled by ReadFrames, so the same
// calls give the same samples (Headless/CI determinism). The runtime's `audio.update` system pulls one tick's worth of
// frames per fixed tick and publishes the sample clock as the world::AudioClock resource.
//
// Mixing is always offline (miniaudio `noDevice`, no resource manager, no decoding threads). Sound card output
// only listens: with the output ring enabled, every frame ReadFrames mixes is also queued for the card, whose
// callback drains the ring at the device rate. The ring level drives tick pacing (AudioPacer.h), so the device
// clock sets the tick rate without the card ever pulling the mixer itself. PLANA_HEADLESS_ONLY builds have no
// device backend compiled in at all; tests drain the ring with PullOutputFrames as a fake device.

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/EngineRates.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::audio {

inline constexpr u32 DefaultChannels = 2;

struct AudioEngineConfig {
    u32 SampleRate = core::AudioSampleRateHz;
    u32 Channels = DefaultChannels;
};

struct AudioStreamHandle {
    u32 Value = 0;

    [[nodiscard]] bool IsValid() const noexcept {
        return Value != 0u;
    }
    friend bool operator==(AudioStreamHandle, AudioStreamHandle) = default;
};

class AudioEngine final {
public:
    static constexpr std::string_view ServiceName = "AudioEngine";

    AudioEngine();
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;
    AudioEngine(AudioEngine&&) = delete;
    AudioEngine& operator=(AudioEngine&&) = delete;

    [[nodiscard]] core::Result<void> Initialize(const AudioEngineConfig& Config);
    void Shutdown();
    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] u32 GetSampleRate() const noexcept;

    // Opens an encoded stream held in memory: a cooked .paudio container (Raw Opus, the runtime format) or a WAV,
    // FLAC or MP3 file. It decodes on the thread that calls ReadFrames and is converted to the engine's rate and
    // channel count. Streams start paused at frame 0.
    [[nodiscard]] core::Result<AudioStreamHandle> OpenStreamFromMemory(
        std::vector<u8> EncodedBytes,
        std::string_view DebugName
    );
    [[nodiscard]] core::Result<AudioStreamHandle> OpenStreamFromPcm(
        std::vector<f32> InterleavedSamples,
        u32 Channels,
        std::string_view DebugName
    );
    void CloseStream(AudioStreamHandle Stream);

    [[nodiscard]] bool Play(AudioStreamHandle Stream, u64 DelayFrames = 0);
    [[nodiscard]] bool Pause(AudioStreamHandle Stream);
    [[nodiscard]] bool SeekToFrame(AudioStreamHandle Stream, u64 Frame);
    [[nodiscard]] bool IsPlaying(AudioStreamHandle Stream) const;
    [[nodiscard]] bool IsAtEnd(AudioStreamHandle Stream) const;
    [[nodiscard]] bool SetStreamMix(AudioStreamHandle Stream, f32 Gain, f32 Pan);
    [[nodiscard]] bool SetStreamLowPass(AudioStreamHandle Stream, f32 CutoffHz);
    [[nodiscard]] bool SetStreamThroughEffects(AudioStreamHandle Stream);
    [[nodiscard]] bool SetStreamLooping(AudioStreamHandle Stream, bool Looping);
    void SetEffectsReverb(f32 DecaySec, f32 WetGain);
    [[nodiscard]] u64 GetStreamCursorFrames(AudioStreamHandle Stream) const;
    [[nodiscard]] u64 GetStreamLengthFrames(AudioStreamHandle Stream) const;
    [[nodiscard]] usize GetStreamCount() const noexcept;

    u64 ReadFrames(u32 FrameCount, std::span<f32> Out);
    [[nodiscard]] u64 GetClockFrames() const noexcept;

    // Output ring. Enabling it queues every mixed frame for a consumer; a full ring drops the newest frames
    // (counted as overflow). Resets the ring and its counters.
    void EnableOutputRing(u32 CapacityFrames);
    void DisableOutputRing();
    u64 PullOutputFrames(u32 FrameCount, std::span<f32> Out);
    [[nodiscard]] u64 GetOutputBufferedFrames() const noexcept;
    [[nodiscard]] u64 GetOutputPlayedFrames() const noexcept;
    [[nodiscard]] u64 GetOutputUnderrunFrames() const noexcept;
    [[nodiscard]] u64 GetOutputOverflowFrames() const noexcept;
    void SetOutputSuspended(bool Suspended, u32 RefillFrames = 0);
    [[nodiscard]] bool IsOutputSuspended() const noexcept;
    [[nodiscard]] u64 GetOutputRefillFrames() const noexcept;

    [[nodiscard]] core::Result<void> StartDevice(u32 RingFrames, u32 PrefillFrames);
    void StopDevice();
    [[nodiscard]] bool IsDeviceRunning() const noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct Impl;
    std::unique_ptr<Impl> Self;
};

}  // namespace plana::audio
