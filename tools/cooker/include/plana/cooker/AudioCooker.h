#pragma once

// Audio cooker. Decodes WAV / FLAC / MP3 (miniaudio) and OGG Vorbis (stb_vorbis), resamples to 48 kHz,
// encodes Raw Opus packets with libopus and writes a .paudio container (AssetKind::Audio, layout documented
// next to AudioSeekEntryBinaryDescription in plana/asset/AssetFormat.h).

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

struct AudioCookOptions {
    // Opus target bitrate for stereo music; mono uses half.
    u32 BitrateKbps = 160;
    bool ForceRecook = false;
    std::string LogicalKey;
};

struct DecodedAudio {
    u32 Channels = 0;
    std::vector<f32> Samples;

    [[nodiscard]] u64 GetFrameCount() const noexcept {
        return (Channels > 0u) ? Samples.size() / Channels : 0u;
    }
};

struct CookedAudio {
    core::Uuid ContentHash{};
    std::vector<u8> ContainerBytes;
    u64 TotalFrames = 0;
    u32 PacketCount = 0;
    u32 PreSkipSamples = 0;
};

struct AudioCookSummary {
    std::string LogicalKey;
    std::string CookedRelativePath;
    core::Uuid ContentHash{};
    bool SkippedUpToDate = false;
    u64 TotalFrames = 0;
    u32 Channels = 0;
    std::string ManifestPath;
};

[[nodiscard]] bool IsAudioSourceExtension(std::string_view Extension);

// Decodes an encoded source file held in memory to 48 kHz float PCM (mono stays mono, everything else becomes
// stereo). Extension picks OGG Vorbis; other data goes to miniaudio's WAV / FLAC / MP3 decoders.
[[nodiscard]] core::Result<DecodedAudio> DecodeAudioSource(
    std::span<const u8> EncodedBytes,
    std::string_view Extension
);

[[nodiscard]] core::Result<CookedAudio> CookAudioData(
    const DecodedAudio& Audio,
    const core::Uuid& SourceHash,
    const AudioCookOptions& Options = {}
);

[[nodiscard]] core::Result<AudioCookSummary> CookAudioFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const AudioCookOptions& Options = {}
);

}  // namespace plana::cooker
