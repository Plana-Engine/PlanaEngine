#pragma once

// OGG Vorbis decoding through stb_vorbis, compiled in the stb_vorbis_backend target (third-party code, warnings
// off). Only the cooker reads OGG; the runtime plays cooked .paudio.

#include <span>
#include <vector>

#include "plana/core/Types.h"

namespace plana::cooker {

[[nodiscard]] bool DecodeOggVorbis(
    std::span<const u8> EncodedBytes,
    std::vector<i16>& OutSamples,
    u32& OutChannels,
    u32& OutSampleRate
);

}  // namespace plana::cooker
