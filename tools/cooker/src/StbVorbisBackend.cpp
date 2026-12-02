// stb_vorbis implementation translation unit (stb_vorbis_backend target, warnings and clang-tidy off).

#include "StbVorbisBackend.h"

#include <cstdlib>
#include <stb_vorbis.c>

namespace plana::cooker {

bool DecodeOggVorbis(
    std::span<const u8> EncodedBytes,
    std::vector<i16>& OutSamples,
    u32& OutChannels,
    u32& OutSampleRate
) {
    int Channels = 0;
    int SampleRate = 0;
    short* Decoded = nullptr;
    const int Frames = stb_vorbis_decode_memory(
        EncodedBytes.data(),
        static_cast<int>(EncodedBytes.size()),
        &Channels,
        &SampleRate,
        &Decoded
    );
    if (Frames <= 0 || Decoded == nullptr || Channels <= 0 || SampleRate <= 0) {
        std::free(Decoded);
        return false;
    }
    OutSamples.assign(Decoded, Decoded + (static_cast<std::size_t>(Frames) * static_cast<std::size_t>(Channels)));
    std::free(Decoded);
    OutChannels = static_cast<u32>(Channels);
    OutSampleRate = static_cast<u32>(SampleRate);
    return true;
}

}  // namespace plana::cooker
