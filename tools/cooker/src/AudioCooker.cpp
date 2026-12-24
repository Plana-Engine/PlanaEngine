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
#include <span>

#include "CookerFiles.h"
#include "StbVorbisBackend.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/ByteIo.h"
#include "plana/core/EngineRates.h"
#include "plana/core/Json.h"

namespace plana::cooker {

namespace {

[[nodiscard]] u32 TargetChannels(u32 SourceChannels) noexcept {
    return (SourceChannels == 1u) ? 1u : 2u;
}

[[nodiscard]] core::Result<DecodedAudio> ConvertPcm16(std::span<const i16> Samples, u32 Channels, u32 SampleRate) {
    const u32 OutChannels = TargetChannels(Channels);
    const ma_data_converter_config Config = ma_data_converter_config_init(
        ma_format_s16,
        ma_format_f32,
        Channels,
        OutChannels,
        SampleRate,
        core::AudioSampleRateHz
    );
    ma_data_converter Converter{};
    if (ma_data_converter_init(&Config, nullptr, &Converter) != MA_SUCCESS) {
        return core::Fail(core::ErrorCode::Internal, "audio sample rate / channel conversion setup failed");
    }
    const u64 InFrames = Samples.size() / Channels;
    ma_uint64 OutFrames = 0;
    ma_data_converter_get_expected_output_frame_count(&Converter, InFrames, &OutFrames);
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
    ma_decoder Probe{};
    const ma_decoder_config ProbeConfig = ma_decoder_config_init(ma_format_f32, 0, 0);
    if (ma_decoder_init_memory(EncodedBytes.data(), EncodedBytes.size(), &ProbeConfig, &Probe) != MA_SUCCESS) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "unsupported or corrupt audio file (expected WAV, FLAC, MP3 or OGG)"
        );
    }
    const u32 SourceChannels = Probe.outputChannels;
    ma_decoder_uninit(&Probe);

    const u32 OutChannels = TargetChannels(SourceChannels);
    const ma_decoder_config Config = ma_decoder_config_init(ma_format_f32, OutChannels, core::AudioSampleRateHz);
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
    ma_decoder_uninit(&Decoder);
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

namespace {

using OpusEncoderOwner = std::unique_ptr<OpusEncoder, OpusEncoderDeleter>;

[[nodiscard]] core::Result<OpusEncoderOwner> MakeOpusEncoder(u32 Channels, u32 BitrateKbps) {
    i32 OpusError = OPUS_OK;
    OpusEncoderOwner Encoder(opus_encoder_create(
        static_cast<opus_int32>(core::AudioSampleRateHz),
        static_cast<i32>(Channels),
        OPUS_APPLICATION_AUDIO,
        &OpusError
    ));
    if (!Encoder || OpusError != OPUS_OK) {
        return core::Fail(
            core::ErrorCode::Internal,
            std::format("opus_encoder_create failed: {}", opus_strerror(OpusError))
        );
    }
    const auto Bitrate = static_cast<opus_int32>(BitrateKbps * 1000u / (Channels == 1u ? 2u : 1u));
    opus_encoder_ctl(Encoder.get(), OPUS_SET_BITRATE(Bitrate));
    opus_encoder_ctl(Encoder.get(), OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));
    opus_encoder_ctl(Encoder.get(), OPUS_SET_COMPLEXITY(10));
    return Encoder;
}

// Each packet is stored as its 16-bit length and its bytes.
struct OpusStream {
    std::vector<u8> Packets;
    std::vector<asset::AudioSeekEntryBinaryDescription> SeekTable;
    // The bytes before the second seek point, which is as much as a player loads ahead.
    u32 PreloadHeadBytes = 0;
};

// The samples of one packet, with silence past the end of the audio.
void CopyPacketSamples(const DecodedAudio& Audio, u64 FirstFrame, std::span<f32> OutSamples) {
    const usize First = std::min<usize>(FirstFrame * Audio.Channels, Audio.Samples.size());
    const std::span<const f32> Rest = std::span(Audio.Samples).subspan(First);
    const auto Copied = std::ranges::copy(Rest.first(std::min(Rest.size(), OutSamples.size())), OutSamples.begin());
    std::fill(Copied.out, OutSamples.end(), 0.0f);
}

[[nodiscard]] core::Result<OpusStream> EncodePackets(OpusEncoder& Encoder, const DecodedAudio& Audio, u32 PacketCount) {
    constexpr u32 FramesPerPacket = asset::PaudioOpusFramesPerPacket;
    OpusStream Stream;
    std::vector<f32> PacketSamples(static_cast<usize>(FramesPerPacket) * Audio.Channels);
    std::array<u8, 4000> PacketBuffer{};
    for (u32 Packet = 0; Packet < PacketCount; ++Packet) {
        const u64 FirstFrame = static_cast<u64>(Packet) * FramesPerPacket;
        if ((Packet % asset::PaudioSeekIntervalPackets) == 0u) {
            Stream.SeekTable.push_back(
                asset::AudioSeekEntryBinaryDescription{
                    .EncodedFrame = FirstFrame,
                    .PacketIndex = Packet,
                    .ByteOffset = static_cast<u32>(Stream.Packets.size()),
                }
            );
        }
        CopyPacketSamples(Audio, FirstFrame, PacketSamples);
        const opus_int32 Bytes = opus_encode_float(
            &Encoder,
            PacketSamples.data(),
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
        AppendBytes(Stream.Packets, &Length, sizeof(Length));
        AppendBytes(Stream.Packets, PacketBuffer.data(), Length);
        if (Stream.Packets.size() > 0xFFFFFFFFu) {
            return core::Fail(core::ErrorCode::Unsupported, "encoded audio is too large");
        }
    }
    Stream.PreloadHeadBytes =
        Stream.SeekTable.size() > 1u ? Stream.SeekTable[1].ByteOffset : static_cast<u32>(Stream.Packets.size());
    return Stream;
}

}  // namespace

core::Result<CookedAudio> CookAudioData(
    const DecodedAudio& Audio,
    const core::Uuid& SourceHash,
    const AudioCookOptions& Options
) {
    if ((Audio.Channels != 1u && Audio.Channels != 2u) || Audio.Samples.empty() ||
        (Audio.Samples.size() % Audio.Channels) != 0u) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("audio must be 1 or 2 channel PCM (got {} channels)", Audio.Channels)
        );
    }
    const core::Result<OpusEncoderOwner> Encoder = MakeOpusEncoder(Audio.Channels, Options.BitrateKbps);
    if (!Encoder) {
        return core::Fail(Encoder.error());
    }
    opus_int32 Lookahead = 0;
    opus_encoder_ctl(Encoder->get(), OPUS_GET_LOOKAHEAD(&Lookahead));
    const auto PreSkip = static_cast<u32>(std::max<opus_int32>(Lookahead, 0));
    constexpr u32 FramesPerPacket = asset::PaudioOpusFramesPerPacket;
    const u64 TotalFrames = Audio.GetFrameCount();
    const u64 WantedPackets = (TotalFrames + PreSkip + FramesPerPacket - 1u) / FramesPerPacket;
    if (WantedPackets > 0xFFFFFFFFu) {
        return core::Fail(core::ErrorCode::Unsupported, "audio is too long");
    }
    const auto PacketCount = static_cast<u32>(WantedPackets);
    const core::Result<OpusStream> Stream = EncodePackets(**Encoder, Audio, PacketCount);
    if (!Stream) {
        return core::Fail(Stream.error());
    }

    const asset::AudioHeaderBinaryDescription Header{
        .SampleRateHz = core::AudioSampleRateHz,
        .ChannelCount = static_cast<u16>(Audio.Channels),
        .EncodingKind = static_cast<u8>(asset::AudioEncodingKind::RawOpus),
        .IsStreaming = 1u,
        .TotalFrames = TotalFrames,
        .PreSkipSamples = PreSkip,
        .PreRollMs = asset::PaudioPreRollMs,
        .SeekTableEntryCount = static_cast<u32>(Stream->SeekTable.size()),
        .PreloadHeadBytes = Stream->PreloadHeadBytes,
    };
    const std::array<asset::AssetChunkWriteInput, 3> Chunks = {{
        {.ChunkId = asset::ChunkAudioHeader, .Payload = core::BytesOf(Header)},
        {.ChunkId = asset::ChunkAudioSeekTable, .Payload = core::BytesOfArray(Stream->SeekTable)},
        {.ChunkId = asset::ChunkAudioPackets,
         .Param0 = FramesPerPacket,
         .Param1 = PacketCount,
         .Payload = Stream->Packets},
    }};
    core::Result<asset::SerializedAssetContainer> Container =
        asset::SerializeAssetContainer(asset::AssetKind::Audio, SourceHash, Chunks);
    if (!Container) {
        return core::Fail(Container.error().WithContext(".paudio container"));
    }
    CookedAudio Cooked{};
    Cooked.ContainerBytes = std::move(Container->Bytes);
    Cooked.ContentHash = Container->ContentHash;
    Cooked.TotalFrames = TotalFrames;
    Cooked.PacketCount = PacketCount;
    Cooked.PreSkipSamples = PreSkip;
    return Cooked;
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
