#include "plana/cooker/AudioCooker.h"

#include <miniaudio.h>
#include <opus.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>

#include "StbVorbisBackend.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/CanonicalJson.h"

namespace plana::cooker {

namespace {

[[nodiscard]] std::string ToLower(std::string_view Text) {
    std::string Lower(Text);
    std::ranges::transform(Lower, Lower.begin(), [](unsigned char Ch) {
        return static_cast<char>(std::tolower(Ch));
    });
    return Lower;
}

[[nodiscard]] std::filesystem::path Utf8ToPath(std::string_view Utf8) {
    const std::u8string_view U8View(reinterpret_cast<const char8_t*>(Utf8.data()), Utf8.size());
    return {U8View};
}

[[nodiscard]] std::string PathToUtf8(const std::filesystem::path& Path) {
    const std::u8string U8Str = Path.generic_u8string();
    return {reinterpret_cast<const char*>(U8Str.data()), U8Str.size()};
}

std::atomic<u64> TempAudioFileCounter{1};

[[nodiscard]] bool WriteFileAtomic(const std::filesystem::path& TargetPath, std::span<const u8> Bytes) {
    std::error_code Ec;
    if (TargetPath.has_parent_path()) {
        std::filesystem::create_directories(TargetPath.parent_path(), Ec);
    }
    std::filesystem::path TempPath = TargetPath;
    TempPath += ".tmp.audio." + std::to_string(TempAudioFileCounter.fetch_add(1, std::memory_order_relaxed));
    {
        std::ofstream Out(TempPath, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) {
            return false;
        }
        Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        if (!Out.good()) {
            Out.close();
            std::filesystem::remove(TempPath, Ec);
            return false;
        }
    }
    std::filesystem::rename(TempPath, TargetPath, Ec);
    if (Ec) {
        std::filesystem::remove(TargetPath, Ec);
        Ec.clear();
        std::filesystem::rename(TempPath, TargetPath, Ec);
        if (Ec) {
            std::filesystem::remove(TempPath, Ec);
            return false;
        }
    }
    return true;
}

// Mono stays mono; everything else becomes stereo (the engine mixes in stereo).
[[nodiscard]] u32 TargetChannels(u32 SourceChannels) noexcept {
    return (SourceChannels == 1u) ? 1u : 2u;
}

// Converts interleaved 16-bit PCM at any rate and channel count to 48 kHz float with TargetChannels.
[[nodiscard]] bool ConvertPcm16(
    std::span<const i16> Samples,
    u32 Channels,
    u32 SampleRate,
    DecodedAudio& OutAudio,
    std::string& OutError
) {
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
        OutError = "audio sample rate / channel conversion setup failed";
        return false;
    }
    const u64 InFrames = Samples.size() / Channels;
    ma_uint64 OutFrames = 0;
    (void)ma_data_converter_get_expected_output_frame_count(&Converter, InFrames, &OutFrames);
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
        OutError = "audio conversion failed";
        return false;
    }
    OutAudio.Samples.resize(static_cast<usize>(FramesOut) * OutChannels);
    return true;
}

[[nodiscard]] bool DecodeWithMiniaudio(
    std::span<const u8> EncodedBytes,
    DecodedAudio& OutAudio,
    std::string& OutError
) {
    // Probe the source channel count first, then decode straight to 48 kHz float with the target channel count.
    ma_decoder Probe{};
    const ma_decoder_config ProbeConfig = ma_decoder_config_init(ma_format_f32, 0, 0);
    if (ma_decoder_init_memory(EncodedBytes.data(), EncodedBytes.size(), &ProbeConfig, &Probe) != MA_SUCCESS) {
        OutError = "unsupported or corrupt audio file (expected WAV, FLAC, MP3 or OGG)";
        return false;
    }
    const u32 SourceChannels = Probe.outputChannels;
    (void)ma_decoder_uninit(&Probe);

    const u32 OutChannels = TargetChannels(SourceChannels);
    const ma_decoder_config Config = ma_decoder_config_init(ma_format_f32, OutChannels, asset::PaudioSampleRate);
    ma_decoder Decoder{};
    if (ma_decoder_init_memory(EncodedBytes.data(), EncodedBytes.size(), &Config, &Decoder) != MA_SUCCESS) {
        OutError = "audio decoder setup failed";
        return false;
    }
    OutAudio.Channels = OutChannels;
    OutAudio.Samples.clear();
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
        OutError = "audio file decoded to no samples";
        return false;
    }
    return true;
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
    const std::string Lower = ToLower(Extension);
    return Lower == ".wav" || Lower == ".flac" || Lower == ".mp3" || Lower == ".ogg";
}

bool DecodeAudioSource(
    std::span<const u8> EncodedBytes,
    std::string_view Extension,
    DecodedAudio& OutAudio,
    std::string& OutError
) {
    if (EncodedBytes.empty()) {
        OutError = "audio file is empty";
        return false;
    }
    if (ToLower(Extension) == ".ogg") {
        std::vector<i16> Pcm;
        u32 Channels = 0;
        u32 SampleRate = 0;
        if (!DecodeOggVorbis(EncodedBytes, Pcm, Channels, SampleRate)) {
            OutError = "corrupt or unsupported OGG Vorbis file";
            return false;
        }
        return ConvertPcm16(Pcm, Channels, SampleRate, OutAudio, OutError);
    }
    return DecodeWithMiniaudio(EncodedBytes, OutAudio, OutError);
}

AudioCookResult CookAudioData(
    const DecodedAudio& Audio,
    const core::Uuid& SourceHash,
    const AudioCookOptions& Options
) {
    AudioCookResult Result{};
    if ((Audio.Channels != 1u && Audio.Channels != 2u) || Audio.Samples.empty() ||
        (Audio.Samples.size() % Audio.Channels) != 0u) {
        Result.ErrorMessage = std::format("audio must be 1 or 2 channel PCM (got {} channels)", Audio.Channels);
        return Result;
    }
    const auto Channels = static_cast<int>(Audio.Channels);
    int OpusError = OPUS_OK;
    const std::unique_ptr<OpusEncoder, OpusEncoderDeleter> Encoder(opus_encoder_create(
        static_cast<opus_int32>(asset::PaudioSampleRate),
        Channels,
        OPUS_APPLICATION_AUDIO,
        &OpusError
    ));
    if (!Encoder || OpusError != OPUS_OK) {
        Result.ErrorMessage = std::format("opus_encoder_create failed: {}", opus_strerror(OpusError));
        return Result;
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
        Result.ErrorMessage = "audio is too long";
        return Result;
    }
    const auto PacketCount = static_cast<u32>(PacketCount64);

    std::vector<u8> Packets;
    std::vector<asset::AudioSeekEntryBinaryDesc> SeekTable;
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
                asset::AudioSeekEntryBinaryDesc{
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
            static_cast<int>(FramesPerPacket),
            PacketBuffer.data(),
            static_cast<opus_int32>(PacketBuffer.size())
        );
        if (Bytes < 0) {
            Result.ErrorMessage = std::format("opus_encode_float failed: {}", opus_strerror(Bytes));
            return Result;
        }
        const auto Length = static_cast<u16>(Bytes);
        AppendBytes(Packets, &Length, sizeof(Length));
        AppendBytes(Packets, PacketBuffer.data(), static_cast<usize>(Bytes));
        if (Packets.size() > 0xFFFFFFFFu) {
            Result.ErrorMessage = "encoded audio is too large";
            return Result;
        }
    }
    if (PreloadHeadBytes == 0u) {
        PreloadHeadBytes = static_cast<u32>(Packets.size());
    }

    const asset::AudioHeaderBinaryDesc Header{
        .SampleRateHz = asset::PaudioSampleRate,
        .ChannelCount = static_cast<u16>(Audio.Channels),
        .EncodingKind = static_cast<u8>(asset::AudioEncodingKind::RawOpus),
        .IsStreaming = 1u,
        .TotalFrames = TotalFrames,
        .PreSkipSamples = static_cast<u32>(PreSkip),
        .PreRollMilliseconds = asset::PaudioPreRollMilliseconds,
        .SeekTableEntryCount = static_cast<u32>(SeekTable.size()),
        .PreloadHeadBytes = PreloadHeadBytes,
    };
    const std::array<asset::AssetChunkWriteInput, 3> Chunks = {{
        {.ChunkId = asset::ChunkAudioHeader,
         .Payload = std::span(reinterpret_cast<const u8*>(&Header), sizeof(Header))},
        {.ChunkId = asset::ChunkAudioSeekTable,
         .Payload = std::span(
             reinterpret_cast<const u8*>(SeekTable.data()),
             SeekTable.size() * sizeof(asset::AudioSeekEntryBinaryDesc)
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
        Result.ErrorMessage = "failed to serialize the .paudio container";
        return Result;
    }
    Result.TotalFrames = TotalFrames;
    Result.PacketCount = PacketCount;
    Result.PreSkipSamples = static_cast<u32>(PreSkip);
    Result.Success = true;
    return Result;
}

AudioCookSummary CookAudioFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDir,
    const AudioCookOptions& Options
) {
    AudioCookSummary Summary{};
    const std::filesystem::path InPath = Utf8ToPath(InputPhysicalPath);
    std::vector<u8> Source;
    {
        std::ifstream In(InPath, std::ios::binary);
        if (!In.is_open()) {
            Summary.ErrorMessage = "cannot open audio source: " + PathToUtf8(InPath);
            return Summary;
        }
        Source.assign(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
    }
    DecodedAudio Audio{};
    if (!DecodeAudioSource(Source, PathToUtf8(InPath.extension()), Audio, Summary.ErrorMessage)) {
        Summary.ErrorMessage = PathToUtf8(InPath) + ": " + Summary.ErrorMessage;
        return Summary;
    }
    const AudioCookResult Cooked = CookAudioData(Audio, asset::ComputeContentHash128(Source), Options);
    if (!Cooked.Success) {
        Summary.ErrorMessage = PathToUtf8(InPath) + ": " + Cooked.ErrorMessage;
        return Summary;
    }

    const std::filesystem::path OutputDir = Utf8ToPath(OutputCookedPhysicalDir);
    const std::string FileName = Cooked.ContentHash.ToString() + ".passet";
    const std::filesystem::path PhysicalOut = OutputDir / FileName;
    std::error_code Ec;
    if (!Options.ForceRecook && std::filesystem::exists(PhysicalOut, Ec) &&
        std::filesystem::file_size(PhysicalOut, Ec) == Cooked.ContainerBytes.size()) {
        Summary.SkippedUpToDate = true;
    } else if (!WriteFileAtomic(PhysicalOut, Cooked.ContainerBytes)) {
        Summary.ErrorMessage = "failed writing cooked file: " + PathToUtf8(PhysicalOut);
        return Summary;
    }

    Summary.LogicalKey = Options.LogicalKey.empty() ? ("music/" + PathToUtf8(InPath.stem())) : Options.LogicalKey;
    Summary.CookedRelativePath = "cooked/" + FileName;
    Summary.ContentHash = Cooked.ContentHash;
    Summary.TotalFrames = Cooked.TotalFrames;
    Summary.Channels = Audio.Channels;

    // Merge into the manifest the glTF cooker writes (same layout: assets / models).
    const std::filesystem::path ManifestFile = OutputDir / "asset_manifest.json";
    Summary.ManifestPath = PathToUtf8(ManifestFile);
    nlohmann::json Manifest{
        {"schema_version", 1},
        {"assets", nlohmann::json::object()},
        {"models", nlohmann::json::object()},
    };
    if (std::filesystem::exists(ManifestFile, Ec)) {
        std::ifstream Existing(ManifestFile);
        const nlohmann::json Parsed = nlohmann::json::parse(Existing, nullptr, false);
        if (Parsed.is_object()) {
            for (const char* Key : {"assets", "models"}) {
                if (Parsed.contains(Key) && Parsed[Key].is_object()) {
                    Manifest[Key] = Parsed[Key];
                }
            }
        }
    }
    Manifest["assets"][Summary.LogicalKey] = {
        {"cooked_path", Summary.CookedRelativePath},
        {"content_hash", Summary.ContentHash.ToString()},
        {"kind", asset::AssetKindToString(asset::AssetKind::Audio)},
    };
    const std::string ManifestText = core::ToCanonicalJsonText(Manifest);
    if (!WriteFileAtomic(
            ManifestFile,
            std::span(reinterpret_cast<const u8*>(ManifestText.data()), ManifestText.size())
        )) {
        Summary.ErrorMessage = "failed writing manifest: " + Summary.ManifestPath;
        return Summary;
    }
    Summary.Success = true;
    return Summary;
}

}  // namespace plana::cooker
