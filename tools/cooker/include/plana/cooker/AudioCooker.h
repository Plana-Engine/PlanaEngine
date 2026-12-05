#pragma once

// Audio cooker. Decodes WAV / FLAC / MP3 (miniaudio) and OGG Vorbis (stb_vorbis), resamples to 48 kHz,
// encodes Raw Opus packets with libopus and writes a .paudio container (AssetKind::Audio, layout documented
// next to AudioSeekEntryBinaryDescription in plana/asset/AssetFormat.h).

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

struct AudioCookOptions {
    // Opus target bitrate for stereo music; mono uses half.
    u32 BitrateKbps = 160;
    bool ForceRecook = false;
    // Manifest key of the cooked stream ("engine://music/<stem>" when empty); must name its content root.
    std::string LogicalKey;
};

// Interleaved float PCM at 48 kHz.
struct DecodedAudio {
    u32 Channels = 0;
    std::vector<f32> Samples;

    [[nodiscard]] u64 GetFrameCount() const noexcept {
        return (Channels > 0u) ? Samples.size() / Channels : 0u;
    }
};

struct AudioCookResult {
    bool Success = false;
    core::Uuid ContentHash{};
    std::vector<u8> ContainerBytes;
    u64 TotalFrames = 0;
    u32 PacketCount = 0;
    u32 PreSkipSamples = 0;
    std::string ErrorMessage;
};

struct AudioCookSummary {
    bool Success = false;
    std::string LogicalKey;
    std::string CookedRelativePath;
    core::Uuid ContentHash{};
    bool SkippedUpToDate = false;
    u64 TotalFrames = 0;
    u32 Channels = 0;
    std::string ManifestPath;
    std::string ErrorMessage;
};

// True for the source extensions CookAudioFile reads (.wav .flac .mp3 .ogg, any case).
[[nodiscard]] bool IsAudioSourceExtension(std::string_view Extension);

// Decodes an encoded source file held in memory to 48 kHz float PCM (mono stays mono, everything else becomes
// stereo). Extension picks OGG Vorbis; other data goes to miniaudio's WAV / FLAC / MP3 decoders.
[[nodiscard]] bool DecodeAudioSource(
    std::span<const u8> EncodedBytes,
    std::string_view Extension,
    DecodedAudio& OutAudio,
    std::string& OutError
);

// Encodes 48 kHz PCM (1 or 2 channels) to a .paudio container.
[[nodiscard]] AudioCookResult CookAudioData(
    const DecodedAudio& Audio,
    const core::Uuid& SourceHash,
    const AudioCookOptions& Options = {}
);

// Cooks one source file into OutputCookedPhysicalDirectory/<content hash>.passet and merges its entry
// ({"cooked_path", "content_hash", "kind": "Audio"}) into asset_manifest.json there.
[[nodiscard]] AudioCookSummary CookAudioFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const AudioCookOptions& Options = {}
);

}  // namespace plana::cooker
