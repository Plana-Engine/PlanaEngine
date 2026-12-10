#include "plana/cooker/AudioCooker.h"

#include <miniaudio.h>
#include <opus.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>

#include "CookerFiles.h"
#include "StbVorbisBackend.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/Json.h"

namespace plana::cooker {

namespace {

// Mono stays mono; everything else becomes stereo (the engine mixes in stereo).
[[nodiscard]] u32 TargetChannels(u32 SourceChannels) noexcept {
    return (SourceChannels == 1u) ? 1u : 2u;
}

// Converts interleaved 16-bit PCM at any rate and channel count to 48 kHz float with TargetChannels.
[[nodiscard]] core::Result<DecodedAudio> ConvertPcm16(std::span<const i16> Samples, u32 Channels, u32 SampleRate) {
    const u32 OutChannels = TargetChannels(Channels);
    const ma_data_converter_config Config = ma_data_converter_config_init(
        ma_format_s16,
        ma_format_f32,
        Channels,
        OutChannels,
        SampleRate,
        asset::PaudioSampleRate
    );
    ma_data_converter Converter{};
    if (ma_data_converter_init(&Config, nullptr, &Converter) != MA_SUCCESS) {
        return core::Fail(core::ErrorCode::Internal, "audio sample rate / channel conversion setup failed");
    }
    const u64 InFrames = Samples.size() / Channels;
    ma_uint64 OutFrames = 0;
    (void)ma_data_converter_get_expected_output_frame_count(&Converter, InFrames, &OutFrames);
    DecodedAudio OutAudio{};
    OutAudio.Channels = OutChannels;
    OutAudio.Samples.assign(static_cast<usize>(OutFrames + 64u) * OutChannels, 0.0f);
    ma_uint64 FramesIn = InFrames;
    ma_uint64 FramesOut = OutFrames + 64u;
    const ma_result Result = ma_data_converter_process_pcm_frames(
        &Converter,
        Samples.data(),
        &FramesIn,
        OutAudio.Samples.data(),
        &FramesOut
    );
    ma_data_converter_uninit(&Converter, nullptr);
    if (Result != MA_SUCCESS) {
        return core::Fail(core::ErrorCode::InvalidData, "audio conversion failed");
    }
    OutAudio.Samples.resize(static_cast<usize>(FramesOut) * OutChannels);
    return OutAudio;
}

[[nodiscard]] core::Result<DecodedAudio> DecodeWithMiniaudio(std::span<const u8> EncodedBytes) {
    // Probe the source channel count first, then decode straight to 48 kHz float with the target channel count.
    ma_decoder Probe{};
    const ma_decoder_config ProbeConfig = ma_decoder_config_init(ma_format_f32, 0, 0);
    if (ma_decoder_init_memory(EncodedBytes.data(), EncodedBytes.size(), &ProbeConfig, &Probe) != MA_SUCCESS) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "unsupported or corrupt audio file (expected WAV, FLAC, MP3 or OGG)"
        );
    }
    const u32 SourceChannels = Probe.outputChannels;
    (void)ma_decoder_uninit(&Probe);

    const u32 OutChannels = TargetChannels(SourceChannels);
    const ma_decoder_config Config = ma_decoder_config_init(ma_format_f32, OutChannels, asset::PaudioSampleRate);
    ma_decoder Decoder{};
    if (ma_decoder_init_memory(EncodedBytes.data(), EncodedBytes.size(), &Config, &Decoder) != MA_SUCCESS) {
        return core::Fail(core::ErrorCode::InvalidData, "audio decoder setup failed");
    }
    DecodedAudio OutAudio{};
    OutAudio.Channels = OutChannels;
    std::vector<f32> Block(static_cast<usize>(4096u) * OutChannels);
    while (true) {
        ma_uint64 Read = 0;
        const ma_result Result = ma_decoder_read_pcm_frames(&Decoder, Block.data(), 4096u, &Read);
        OutAudio.Samples.insert(
            OutAudio.Samples.end(),
            Block.begin(),
            Block.begin() + static_cast<std::ptrdiff_t>(Read * OutChannels)
        );
        if (Result != MA_SUCCESS || Read == 0u) {
            break;
        }
    }
    (void)ma_decoder_uninit(&Decoder);
    if (OutAudio.Samples.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "audio file decoded to no samples");
    }
    return OutAudio;
}

struct OpusEncoderDeleter {
    void operator()(OpusEncoder* Encoder) const noexcept {
        opus_encoder_destroy(Encoder);
    }
};

void AppendBytes(std::vector<u8>& Out, const void* Data, usize Size) {
    const auto* Bytes = static_cast<const u8*>(Data);
    Out.insert(Out.end(), Bytes, Bytes + Size);
}

}  // namespace

bool IsAudioSourceExtension(std::string_view Extension) {
    const std::string Lower = ToLowerAscii(Extension);
    return Lower == ".wav" || Lower == ".flac" || Lower == ".mp3" || Lower == ".ogg";
}

core::Result<DecodedAudio> DecodeAudioSource(std::span<const u8> EncodedBytes, std::string_view Extension) {
    if (EncodedBytes.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "audio file is empty");
    }
    if (ToLowerAscii(Extension) == ".ogg") {
        std::vector<i16> Pcm;
        u32 Channels = 0;
        u32 SampleRate = 0;
        if (!DecodeOggVorbis(EncodedBytes, Pcm, Channels, SampleRate)) {
            return core::Fail(core::ErrorCode::InvalidData, "corrupt or unsupported OGG Vorbis file");
        }
        return ConvertPcm16(Pcm, Channels, SampleRate);
    }
    return DecodeWithMiniaudio(EncodedBytes);
}

core::Result<CookedAudio> CookAudioData(
    const DecodedAudio& Audio,
    const core::Uuid& SourceHash,
    const AudioCookOptions& Options
) {
    CookedAudio Result{};
    if ((Audio.Channels != 1u && Audio.Channels != 2u) || Audio.Samples.empty() ||
        (Audio.Samples.size() % Audio.Channels) != 0u) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("audio must be 1 or 2 channel PCM (got {} channels)", Audio.Channels)
        );
    }
    const auto Channels = static_cast<i32>(Audio.Channels);
    i32 OpusError = OPUS_OK;
    const std::unique_ptr<OpusEncoder, OpusEncoderDeleter> Encoder(opus_encoder_create(
        static_cast<opus_int32>(asset::PaudioSampleRate),
        Channels,
        OPUS_APPLICATION_AUDIO,
        &OpusError
    ));
    if (!Encoder || OpusError != OPUS_OK) {
        return core::Fail(
            core::ErrorCode::Internal,
            std::format("opus_encoder_create failed: {}", opus_strerror(OpusError))
        );
    }
    const auto Bitrate = static_cast<opus_int32>(Options.BitrateKbps * 1000u / (Audio.Channels == 1u ? 2u : 1u));
    (void)opus_encoder_ctl(Encoder.get(), OPUS_SET_BITRATE(Bitrate));
    (void)opus_encoder_ctl(Encoder.get(), OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));
    (void)opus_encoder_ctl(Encoder.get(), OPUS_SET_COMPLEXITY(10));
    opus_int32 Lookahead = 0;
    (void)opus_encoder_ctl(Encoder.get(), OPUS_GET_LOOKAHEAD(&Lookahead));

    const u64 TotalFrames = Audio.GetFrameCount();
    const u64 PreSkip = static_cast<u64>(std::max<opus_int32>(Lookahead, 0));
    constexpr u32 FramesPerPacket = asset::PaudioOpusFramesPerPacket;
    // Enough packets that every output frame (encoded frame + PreSkip) is covered.
    const u64 PacketCount64 = (TotalFrames + PreSkip + FramesPerPacket - 1u) / FramesPerPacket;
    if (PacketCount64 > 0xFFFFFFFFu) {
        return core::Fail(core::ErrorCode::Unsupported, "audio is too long");
    }
    const auto PacketCount = static_cast<u32>(PacketCount64);

    std::vector<u8> Packets;
    std::vector<asset::AudioSeekEntryBinaryDescription> SeekTable;
    std::vector<f32> Frame(static_cast<usize>(FramesPerPacket) * Audio.Channels, 0.0f);
    std::array<u8, 4000> PacketBuffer{};
    u32 PreloadHeadBytes = 0;
    for (u32 Packet = 0; Packet < PacketCount; ++Packet) {
        const u64 FirstFrame = static_cast<u64>(Packet) * FramesPerPacket;
        std::ranges::fill(Frame, 0.0f);
        if (FirstFrame < TotalFrames) {
            const u64 Available = std::min<u64>(FramesPerPacket, TotalFrames - FirstFrame);
            const auto Begin = Audio.Samples.begin() + static_cast<std::ptrdiff_t>(FirstFrame * Audio.Channels);
            std::copy(Begin, Begin + static_cast<std::ptrdiff_t>(Available * Audio.Channels), Frame.begin());
        }
        if ((Packet % asset::PaudioSeekIntervalPackets) == 0u) {
            SeekTable.push_back(
                asset::AudioSeekEntryBinaryDescription{
                    .EncodedFrame = FirstFrame,
                    .PacketIndex = Packet,
                    .ByteOffset = static_cast<u32>(Packets.size()),
                }
            );
        }
        if (Packet == asset::PaudioSeekIntervalPackets) {
            PreloadHeadBytes = static_cast<u32>(Packets.size());
        }
        const opus_int32 Bytes = opus_encode_float(
            Encoder.get(),
            Frame.data(),
            static_cast<i32>(FramesPerPacket),
            PacketBuffer.data(),
            static_cast<opus_int32>(PacketBuffer.size())
        );
        if (Bytes < 0) {
            return core::Fail(
                core::ErrorCode::Internal,
                std::format("opus_encode_float failed: {}", opus_strerror(Bytes))
            );
        }
        const auto Length = static_cast<u16>(Bytes);
        AppendBytes(Packets, &Length, sizeof(Length));
        AppendBytes(Packets, PacketBuffer.data(), static_cast<usize>(Bytes));
        if (Packets.size() > 0xFFFFFFFFu) {
            return core::Fail(core::ErrorCode::Unsupported, "encoded audio is too large");
        }
    }
    if (PreloadHeadBytes == 0u) {
        PreloadHeadBytes = static_cast<u32>(Packets.size());
    }

    const asset::AudioHeaderBinaryDescription Header{
        .SampleRateHz = asset::PaudioSampleRate,
        .ChannelCount = static_cast<u16>(Audio.Channels),
        .EncodingKind = static_cast<u8>(asset::AudioEncodingKind::RawOpus),
        .IsStreaming = 1u,
        .TotalFrames = TotalFrames,
        .PreSkipSamples = static_cast<u32>(PreSkip),
        .PreRollMs = asset::PaudioPreRollMs,
        .SeekTableEntryCount = static_cast<u32>(SeekTable.size()),
        .PreloadHeadBytes = PreloadHeadBytes,
    };
    const std::array<asset::AssetChunkWriteInput, 3> Chunks = {{
        {.ChunkId = asset::ChunkAudioHeader,
         .Payload = std::span(reinterpret_cast<const u8*>(&Header), sizeof(Header))},
        {.ChunkId = asset::ChunkAudioSeekTable,
         .Payload = std::span(
             reinterpret_cast<const u8*>(SeekTable.data()),
             SeekTable.size() * sizeof(asset::AudioSeekEntryBinaryDescription)
         )},
        {.ChunkId = asset::ChunkAudioPackets, .Param0 = FramesPerPacket, .Param1 = PacketCount, .Payload = Packets},
    }};
    if (!asset::SerializeAssetContainer(
            asset::AssetKind::Audio,
            SourceHash,
            Chunks,
            Result.ContainerBytes,
            &Result.ContentHash
        )) {
        return core::Fail(core::ErrorCode::Internal, "failed to serialize the .paudio container");
    }
    Result.TotalFrames = TotalFrames;
    Result.PacketCount = PacketCount;
    Result.PreSkipSamples = static_cast<u32>(PreSkip);
    return Result;
}

core::Result<AudioCookSummary> CookAudioFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const AudioCookOptions& Options
) {
    AudioCookSummary Summary{};
    if (!Options.LogicalKey.empty() && !HasContentRoot(Options.LogicalKey)) {
        return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(Options.LogicalKey));
    }
    const std::filesystem::path InPath = Utf8ToPath(InputPhysicalPath);
    std::vector<u8> Source;
    {
        std::ifstream In(InPath, std::ios::binary);
        if (!In.is_open()) {
            return core::Fail(core::ErrorCode::IoFailed, "cannot open audio source: " + PathToUtf8(InPath));
        }
        Source.assign(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
    }
    const core::Result<DecodedAudio> Audio = DecodeAudioSource(Source, PathToUtf8(InPath.extension()));
    if (!Audio) {
        return core::Fail(Audio.error().WithContext(PathToUtf8(InPath)));
    }
    const core::Result<CookedAudio> Cooked = CookAudioData(*Audio, asset::ComputeContentHash128(Source), Options);
    if (!Cooked) {
        return core::Fail(Cooked.error().WithContext(PathToUtf8(InPath)));
    }

    Summary.LogicalKey =
        Options.LogicalKey.empty() ? ("engine://music/" + PathToUtf8(InPath.stem())) : Options.LogicalKey;
    Summary.ContentHash = Cooked->ContentHash;
    Summary.TotalFrames = Cooked->TotalFrames;
    Summary.Channels = Audio->Channels;
    const core::Result<CookedFile> Written = WriteCookedAsset(
        Utf8ToPath(OutputCookedPhysicalDirectory),
        Summary.LogicalKey,
        asset::AssetKind::Audio,
        Cooked->ContentHash,
        Cooked->ContainerBytes,
        Options.ForceRecook
    );
    if (!Written) {
        return core::Fail(Written.error());
    }
    Summary.SkippedUpToDate = Written->SkippedUpToDate;
    Summary.CookedRelativePath = Written->CookedRelativePath;
    Summary.ManifestPath = Written->ManifestPath;
    return Summary;
}

}  // namespace plana::cooker
