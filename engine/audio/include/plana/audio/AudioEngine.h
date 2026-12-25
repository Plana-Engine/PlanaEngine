#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/audio/SoundCategory.h"
#include "plana/audio/SpatialMix.h"
#include "plana/core/EngineRates.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::audio {

inline constexpr u32 DefaultChannels = 2;
inline constexpr std::string_view DefaultHeadphoneFilters = "engine://audio/headphones/ku100.filters";

struct AudioEngineConfig {
    u32 SampleRate = core::AudioSampleRateHz;
    u32 Channels = DefaultChannels;
    // The bytes of DefaultHeadphoneFilters; without them SetHeadphones changes nothing.
    std::vector<u8> HeadphoneFilters;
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
    static constexpr bool OutsideSimulation = true;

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

    [[nodiscard]] core::Result<AudioStreamHandle> OpenStreamFromMemory(
        std::vector<u8> EncodedBytes,
        SoundCategory Category,
        std::string_view DebugName
    );
    [[nodiscard]] core::Result<AudioStreamHandle> OpenStreamFromPcm(
        std::vector<f32> InterleavedSamples,
        u32 Channels,
        SoundCategory Category,
        std::string_view DebugName
    );
    void CloseStream(AudioStreamHandle Stream);

    void Play(AudioStreamHandle Stream, u64 DelayFrames = 0);
    void Pause(AudioStreamHandle Stream);
    void SeekToFrame(AudioStreamHandle Stream, u64 Frame);
    [[nodiscard]] bool IsPlaying(AudioStreamHandle Stream) const;
    [[nodiscard]] bool IsAtEnd(AudioStreamHandle Stream) const;
    void SetStreamMix(AudioStreamHandle Stream, const SpatialMix& Mix);
    void SetCategoryGain(SoundCategory Category, f32 Gain);
    void SetMasterGain(f32 Gain);
    // On, a stream with a direction is placed all around the head; off, between the left and right speaker.
    void SetHeadphones(bool Headphones);
    void SetStreamLowPass(AudioStreamHandle Stream, f32 CutoffHz);
    void SetStreamThroughEffects(AudioStreamHandle Stream);
    void SetStreamLooping(AudioStreamHandle Stream, bool Looping);
    void SetEffectsReverb(f32 DecaySec, f32 WetGain);
    [[nodiscard]] u64 GetStreamCursorFrames(AudioStreamHandle Stream) const;
    [[nodiscard]] u64 GetStreamLengthFrames(AudioStreamHandle Stream) const;
    [[nodiscard]] usize GetStreamCount() const noexcept;

    u64 ReadFrames(u32 FrameCount, std::span<f32> Out);
    [[nodiscard]] u64 GetClockFrames() const noexcept;

    // Keeps a copy of all sound mixed from here on, whatever else plays it, until TakeRecordedSamples.
    void StartSampleRecording();
    [[nodiscard]] std::vector<f32> TakeRecordedSamples();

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
