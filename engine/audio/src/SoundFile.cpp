#include "plana/audio/SoundFile.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>

#include "plana/core/ByteIo.h"
#include "plana/platform/FileUtility.h"

namespace plana::audio {

namespace {

void AppendLittleEndian(std::string& Bytes, u32 Value, u32 ByteCount) {
    for (u32 Index = 0; Index < ByteCount; ++Index) {
        Bytes.push_back(static_cast<char>((Value >> (8u * Index)) & 0xFFu));
    }
}

}  // namespace

core::Result<void> WriteWavPcm16(
    const std::filesystem::path& FilePath,
    std::span<const f32> InterleavedSamples,
    u32 Channels,
    u32 SampleRate
) {
    if (Channels == 0u || SampleRate == 0u || (InterleavedSamples.size() % Channels) != 0u) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "WAV: {} samples do not fill {} channels at {} Hz",
                InterleavedSamples.size(),
                Channels,
                SampleRate
            )
        );
    }
    constexpr u32 BytesPerSample = 2;
    const u64 DataBytes = static_cast<u64>(InterleavedSamples.size()) * BytesPerSample;
    if (DataBytes > 0xFFFFFFFFull - 36u) {
        return core::Fail(core::ErrorCode::Unsupported, std::format("WAV: {} bytes of audio is over 4 GB", DataBytes));
    }
    std::string Bytes = "RIFF";
    Bytes.reserve(44u + static_cast<usize>(DataBytes));
    AppendLittleEndian(Bytes, static_cast<u32>(36u + DataBytes), 4);
    Bytes += "WAVEfmt ";
    AppendLittleEndian(Bytes, 16u, 4);
    AppendLittleEndian(Bytes, 1u, 2);  // PCM
    AppendLittleEndian(Bytes, Channels, 2);
    AppendLittleEndian(Bytes, SampleRate, 4);
    AppendLittleEndian(Bytes, SampleRate * Channels * BytesPerSample, 4);
    AppendLittleEndian(Bytes, Channels * BytesPerSample, 2);
    AppendLittleEndian(Bytes, BytesPerSample * 8u, 2);
    Bytes += "data";
    AppendLittleEndian(Bytes, static_cast<u32>(DataBytes), 4);
    for (const f32 Sample : InterleavedSamples) {
        const f32 Clamped = std::clamp(Sample, -1.0f, 1.0f);
        const auto Quantized = static_cast<i16>(std::lround(Clamped * 32767.0f));
        AppendLittleEndian(Bytes, static_cast<u32>(static_cast<u16>(Quantized)), 2);
    }
    return platform::WriteFileAtomic(FilePath, core::TextBytes(Bytes));
}

}  // namespace plana::audio
