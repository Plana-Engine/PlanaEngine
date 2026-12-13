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

// One stream opened on an AudioEngine. Value 0 is never a valid stream.
struct AudioStreamHandle {
    u32 Value = 0;

    [[nodiscard]] bool IsValid() const noexcept {
        return Value != 0u;
    }
    friend bool operator==(AudioStreamHandle, AudioStreamHandle) = default;
};

class AudioEngine final {
public:
    // An engine service (plana::world EngineService): the audio.update system declares it to mix the tick's frames.
    static constexpr std::string_view ServiceName = "AudioEngine";

    AudioEngine();
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;
    AudioEngine(AudioEngine&&) = delete;
    AudioEngine& operator=(AudioEngine&&) = delete;

    [[nodiscard]] core::Result<void> Initialize(const AudioEngineConfig& Config);
    // Closes every stream. Safe to call when not initialized.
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
    // Opens interleaved float PCM that is already at the engine's sample rate (generated tones, tests).
    [[nodiscard]] core::Result<AudioStreamHandle> OpenStreamFromPcm(
        std::vector<f32> InterleavedSamples,
        u32 Channels,
        std::string_view DebugName
    );
    void CloseStream(AudioStreamHandle Stream);

    // Starts the stream DelayFrames after the current engine clock (sample-exact; 0 = with the next mixed frame).
    [[nodiscard]] bool Play(AudioStreamHandle Stream, u64 DelayFrames = 0);
    [[nodiscard]] bool Pause(AudioStreamHandle Stream);
    // Moves the stream's read position. Takes effect on the next ReadFrames; the samples after a seek depend only
    // on the target frame, never on where the stream was before.
    [[nodiscard]] bool SeekToFrame(AudioStreamHandle Stream, u64 Frame);
    [[nodiscard]] bool IsPlaying(AudioStreamHandle Stream) const;
    // Whether the stream played to its end (a one-shot sound that is done).
    [[nodiscard]] bool IsAtEnd(AudioStreamHandle Stream) const;
    // Sets how loud the stream plays (linear gain) and where it sits between the speakers (-1 left .. 1 right,
    // balance: the far side is turned down). Takes effect on the next ReadFrames.
    [[nodiscard]] bool SetStreamMix(AudioStreamHandle Stream, f32 Gain, f32 Pan);
    // Muffles the stream through a low-pass filter at CutoffHz (above 0; clamped below the Nyquist frequency). A stream
    // has no filter until the first call; Inspect lists its cutoff as low_pass_hz (0 = none).
    [[nodiscard]] bool SetStreamLowPass(AudioStreamHandle Stream, f32 CutoffHz);
    // Plays the stream through the effects bus, which adds the room reverb (SetEffectsReverb): sound effects, not
    // music. Inspect lists through_effects.
    [[nodiscard]] bool SetStreamThroughEffects(AudioStreamHandle Stream);
    // Plays the stream over and over from its start when it reaches its end (it never IsAtEnd).
    [[nodiscard]] bool SetStreamLooping(AudioStreamHandle Stream, bool Looping);
    // The effects bus's reverb: a tail falling 60 dB in DecaySec, played at WetGain next to the dry sound (0 = none,
    // the starting value). Takes effect on the next ReadFrames.
    void SetEffectsReverb(f32 DecaySec, f32 WetGain);
    // Stream position in its own frames (engine rate), or 0 for an unknown stream.
    [[nodiscard]] u64 GetStreamCursorFrames(AudioStreamHandle Stream) const;
    // Stream length in engine-rate frames, or 0 when unknown.
    [[nodiscard]] u64 GetStreamLengthFrames(AudioStreamHandle Stream) const;
    [[nodiscard]] usize GetStreamCount() const noexcept;

    // Mixes the next FrameCount frames of every playing stream and advances the engine clock by FrameCount.
    // Out receives interleaved samples (FrameCount * channel count floats) when it is large enough; an empty span
    // mixes and discards. Returns the frames mixed (0 when not initialized).
    u64 ReadFrames(u32 FrameCount, std::span<f32> Out);
    // Frames mixed since Initialize.
    [[nodiscard]] u64 GetClockFrames() const noexcept;

    // Output ring. Enabling it queues every mixed frame for a consumer; a full ring drops the newest frames
    // (counted as overflow). Resets the ring and its counters.
    void EnableOutputRing(u32 CapacityFrames);
    void DisableOutputRing();
    // Consumer side, called by the sound card callback (or a test standing in for one): fills Out with the next
    // queued frames and silence after them. Returns the frames that came from the ring; the rest count as underrun.
    u64 PullOutputFrames(u32 FrameCount, std::span<f32> Out);
    [[nodiscard]] u64 GetOutputBufferedFrames() const noexcept;
    // Frames the consumer has taken, underrun silence included: the device's own clock.
    [[nodiscard]] u64 GetOutputPlayedFrames() const noexcept;
    [[nodiscard]] u64 GetOutputUnderrunFrames() const noexcept;
    [[nodiscard]] u64 GetOutputOverflowFrames() const noexcept;
    // While suspended, ReadFrames still mixes and advances the clock but queues nothing for the consumer: the runtime
    // suspends output while the simulation runs at any speed other than real time (paused, slow motion, fast
    // forward), when ticks no longer produce audio at the device rate. Resuming tops the ring up with silence to
    // RefillFrames so playback restarts at the pacer's target latency instead of crackling while it catches up.
    void SetOutputSuspended(bool Suspended, u32 RefillFrames = 0);
    [[nodiscard]] bool IsOutputSuspended() const noexcept;
    // Silence frames queued by resumes (not mixed, so not on the engine clock).
    [[nodiscard]] u64 GetOutputRefillFrames() const noexcept;

    // Opens the default playback device at the engine's rate and channel count, resets the output ring to
    // RingFrames capacity, and queues PrefillFrames of silence so playback starts at the pacer's target latency.
    // Fails in PLANA_HEADLESS_ONLY builds and on machines without a sound card.
    [[nodiscard]] core::Result<void> StartDevice(u32 RingFrames, u32 PrefillFrames);
    void StopDevice();
    [[nodiscard]] bool IsDeviceRunning() const noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct Impl;
    std::unique_ptr<Impl> Self;
};

}  // namespace plana::audio
