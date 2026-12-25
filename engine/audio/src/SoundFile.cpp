#include "plana/audio/SoundFile.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>

namespace plana::audio {

namespace {

void WriteLittleEndian(std::ofstream& Stream, u32 Value, u32 ByteCount) {
    for (u32 Index = 0; Index < ByteCount; ++Index) {
        const char Byte = static_cast<char>((Value >> (8u * Index)) & 0xFFu);
        Stream.write(&Byte, 1);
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
    std::ofstream Stream(FilePath, std::ios::binary | std::ios::trunc);
    if (!Stream) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' could not be opened for writing", FilePath.string())
        );
    }
    Stream.write("RIFF", 4);
    WriteLittleEndian(Stream, static_cast<u32>(36u + DataBytes), 4);
    Stream.write("WAVEfmt ", 8);
    WriteLittleEndian(Stream, 16u, 4);
    WriteLittleEndian(Stream, 1u, 2);  // PCM
    WriteLittleEndian(Stream, Channels, 2);
    WriteLittleEndian(Stream, SampleRate, 4);
    WriteLittleEndian(Stream, SampleRate * Channels * BytesPerSample, 4);
    WriteLittleEndian(Stream, Channels * BytesPerSample, 2);
    WriteLittleEndian(Stream, BytesPerSample * 8u, 2);
    Stream.write("data", 4);
    WriteLittleEndian(Stream, static_cast<u32>(DataBytes), 4);
    for (const f32 Sample : InterleavedSamples) {
        const f32 Clamped = std::clamp(Sample, -1.0f, 1.0f);
        const auto Quantized = static_cast<i16>(std::lround(Clamped * 32767.0f));
        WriteLittleEndian(Stream, static_cast<u32>(static_cast<u16>(Quantized)), 2);
    }
    Stream.close();
    if (!Stream) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}': writing the audio failed", FilePath.string()));
    }
    return {};
}

}  // namespace plana::audio
