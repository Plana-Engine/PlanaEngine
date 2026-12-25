#pragma once

#include <filesystem>
#include <span>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::audio {

[[nodiscard]] core::Result<void> WriteWavPcm16(
    const std::filesystem::path& FilePath,
    std::span<const f32> InterleavedSamples,
    u32 Channels,
    u32 SampleRate
);

}  // namespace plana::audio
