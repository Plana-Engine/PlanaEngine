#pragma once

// M8 plana::audio core: a miniaudio engine (PIMPL, AGENTS.md rule 2) that mixes music streams on the caller's
// thread. The engine never runs its own clock: every frame it produces is pulled by ReadFrames, so the same calls
// give the same samples (Headless/CI determinism). The runtime's `audio.update` system pulls one tick's worth of
// frames per fixed tick and publishes the sample clock as the world::AudioClock resource.
//
// M8 A1 is offline only (miniaudio `noDevice`, no resource manager, no decoding threads). Sound card output reads
// the same mixed frames through a ring buffer in a later step (A3); PLANA_HEADLESS_ONLY builds have no device
// backend compiled in at all.

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"

namespace plana::audio {

inline constexpr u32 DefaultSampleRate = 48000;
inline constexpr u32 DefaultChannels = 2;

struct AudioEngineConfig {
    u32 SampleRate = DefaultSampleRate;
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
    AudioEngine();
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;
    AudioEngine(AudioEngine&&) = delete;
    AudioEngine& operator=(AudioEngine&&) = delete;

    [[nodiscard]] bool Initialize(const AudioEngineConfig& Config, std::string& OutError);
    // Closes every stream. Safe to call when not initialized.
    void Shutdown();
    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] u32 GetSampleRate() const noexcept;
    [[nodiscard]] u32 GetChannels() const noexcept;

    // Opens an encoded stream held in memory: a cooked .paudio container (Raw Opus, the runtime format) or a WAV,
    // FLAC or MP3 file. It decodes on the thread that calls ReadFrames and is converted to the engine's rate and
    // channel count. Streams start paused at frame 0.
    [[nodiscard]] AudioStreamHandle OpenStreamFromMemory(
        std::vector<u8> EncodedBytes,
        std::string_view DebugName,
        std::string& OutError
    );
    // Opens interleaved float PCM that is already at the engine's sample rate (generated tones, tests).
    [[nodiscard]] AudioStreamHandle OpenStreamFromPcm(
        std::vector<f32> InterleavedSamples,
        u32 Channels,
        std::string_view DebugName,
        std::string& OutError
    );
    void CloseStream(AudioStreamHandle Stream);

    bool Play(AudioStreamHandle Stream);
    bool Pause(AudioStreamHandle Stream);
    // Moves the stream's read position. Takes effect on the next ReadFrames; the samples after a seek depend only
    // on the target frame, never on where the stream was before.
    bool SeekToFrame(AudioStreamHandle Stream, u64 Frame);
    [[nodiscard]] bool IsPlaying(AudioStreamHandle Stream) const;
    // Stream position in its own frames (engine rate), or 0 for an unknown stream.
    [[nodiscard]] u64 GetStreamCursorFrames(AudioStreamHandle Stream) const;
    // Stream length in engine-rate frames, or 0 when unknown.
    [[nodiscard]] u64 GetStreamLengthFrames(AudioStreamHandle Stream) const;
    [[nodiscard]] usize GetStreamCount() const noexcept;

    // Mixes the next FrameCount frames of every playing stream and advances the engine clock by FrameCount.
    // Out receives interleaved samples (FrameCount * GetChannels() floats) when it is large enough; an empty span
    // mixes and discards. Returns the frames mixed (0 when not initialized).
    u64 ReadFrames(u32 FrameCount, std::span<f32> Out);
    // Frames mixed since Initialize.
    [[nodiscard]] u64 GetClockFrames() const noexcept;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct Impl;
    std::unique_ptr<Impl> Self;
};

}  // namespace plana::audio
