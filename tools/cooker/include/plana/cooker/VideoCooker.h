#pragma once

// Video cooker. ffmpeg (found on PATH at cook time; it is never linked or shipped) turns a .mp4/.mov/.webm/.mkv
// into 8-bit 4:2:0 BT.709 AV1 frames in an IVF file and its first sound track into 48 kHz WAV; CookVideoData then
// packs the frames and the sound (Opus, cut or padded with silence to the video's length) into one AssetKind::Video
// container (layout next to VideoHeaderBinaryDescription in plana/asset/AssetFormat.h).

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/cooker/AudioCooker.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

struct VideoCookOptions {
    bool ForceRecook = false;
    std::string LogicalKey;
};

struct CookedVideo {
    core::Uuid ContentHash{};
    std::vector<u8> ContainerBytes;
    u32 Width = 0;
    u32 Height = 0;
    u32 FrameCount = 0;
    u64 DurationMicroseconds = 0;
};

struct VideoCookSummary {
    std::string LogicalKey;
    std::string CookedRelativePath;
    bool SkippedUpToDate = false;
    u32 Width = 0;
    u32 Height = 0;
    u32 FrameCount = 0;
    u64 DurationMicroseconds = 0;
    std::string ManifestPath;
};

[[nodiscard]] bool IsVideoSourceExtension(std::string_view Extension);

// IvfBytes: AV1 in an IVF file, as `ffmpeg -c:v libsvtav1 -f ivf` writes it. Sound with no channels is silence.
[[nodiscard]] core::Result<CookedVideo> CookVideoData(
    std::span<const u8> IvfBytes,
    const DecodedAudio& Sound,
    const core::Uuid& SourceHash
);

[[nodiscard]] core::Result<VideoCookSummary> CookVideoFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const VideoCookOptions& Options = {}
);

}  // namespace plana::cooker
