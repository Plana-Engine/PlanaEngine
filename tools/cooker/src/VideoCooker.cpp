#include "plana/cooker/VideoCooker.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <thread>

#include "CookerFiles.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/ByteIo.h"
#include "plana/core/EngineRates.h"
#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"

namespace plana::cooker {

namespace {

constexpr u32 IvfHeaderBytes = 32;
constexpr u32 IvfFrameHeaderBytes = 12;
constexpr u32 IvfAv1FourCC = asset::MakeFourCC('A', 'V', '0', '1');
constexpr u32 IvfSignature = asset::MakeFourCC('D', 'K', 'I', 'F');
constexpr u64 MicrosecondsPerSecond = 1'000'000;
constexpr u64 SingleFrameMicroseconds = MicrosecondsPerSecond / 30u;

struct IvfFrame {
    u64 Offset = 0;
    u32 Size = 0;
    u64 Pts = 0;
};

struct IvfVideo {
    u32 Width = 0;
    u32 Height = 0;
    u32 TimebaseNumerator = 0;
    u32 TimebaseDenominator = 0;
    std::vector<IvfFrame> Frames;
};

struct IvfHeader {
    u32 Signature = 0;
    u16 Version = 0;
    u16 HeaderBytes = 0;
    u32 FourCC = 0;
    u16 Width = 0;
    u16 Height = 0;
    u32 TimebaseDenominator = 0;
    u32 TimebaseNumerator = 0;
    u32 FrameCount = 0;
    u32 Unused = 0;
};
static_assert(sizeof(IvfHeader) == IvfHeaderBytes);

[[nodiscard]] core::Result<IvfVideo> ReadIvf(std::span<const u8> Bytes) {
    const IvfHeader Header = core::ReadPod<IvfHeader>(Bytes, 0).value_or(IvfHeader{});
    if (Header.Signature != IvfSignature || Header.HeaderBytes < IvfHeaderBytes || Header.TimebaseDenominator == 0u ||
        Header.TimebaseNumerator == 0u) {
        return core::Fail(core::ErrorCode::InvalidData, "not an IVF file");
    }
    if (Header.FourCC != IvfAv1FourCC) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format("IVF holds {}, not AV1", asset::FourCCText(Header.FourCC))
        );
    }
    IvfVideo Video{
        .Width = Header.Width,
        .Height = Header.Height,
        .TimebaseNumerator = Header.TimebaseNumerator,
        .TimebaseDenominator = Header.TimebaseDenominator,
        .Frames = {},
    };
    usize Offset = Header.HeaderBytes;
    while (Offset < Bytes.size()) {
        const std::optional<u32> Size = core::ReadPod<u32>(Bytes, Offset);
        const std::optional<u64> Pts = core::ReadPod<u64>(Bytes, Offset + 4u);
        if (!Size || !Pts || *Size == 0u || *Size > Bytes.size() - Offset - IvfFrameHeaderBytes) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("IVF frame {} is cut short", Video.Frames.size())
            );
        }
        Video.Frames.push_back(IvfFrame{.Offset = Offset + IvfFrameHeaderBytes, .Size = *Size, .Pts = *Pts});
        Offset += IvfFrameHeaderBytes + *Size;
    }
    if (Video.Frames.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "IVF file has no frames");
    }
    return Video;
}

struct FfmpegRun {
    std::optional<i32> ExitCode;
    std::vector<std::string> ErrorLines;
};

[[nodiscard]] core::Result<FfmpegRun> RunFfmpeg(const std::string& Ffmpeg, std::vector<std::string> Arguments) {
    platform::ChildProcess Process;
    const core::Result<void> Started =
        Process.Start(platform::ProcessLaunchRequest{.ExecutablePath = Ffmpeg, .Arguments = std::move(Arguments)}, "");
    if (!Started) {
        return core::Fail(Started.error().WithContext("ffmpeg did not start"));
    }
    Process.CloseInput();
    // The exit code comes only once the child ended and both pipes are read to the end; IsRunning turns false earlier.
    FfmpegRun Run;
    while (!Run.ExitCode) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::ranges::move(Process.TakeErrorLines(), std::back_inserter(Run.ErrorLines));
        Process.TakeOutputLines();
        Run.ExitCode = Process.GetExitCode();
    }
    std::ranges::move(Process.TakeErrorLines(), std::back_inserter(Run.ErrorLines));
    return Run;
}

[[nodiscard]] std::string LastLines(const std::vector<std::string>& Lines) {
    std::string Text;
    for (usize Index = Lines.size() > 4u ? Lines.size() - 4u : 0u; Index < Lines.size(); ++Index) {
        Text += (Text.empty() ? "" : " / ") + Lines[Index];
    }
    return Text.empty() ? "no message" : Text;
}

// AV1 encoders in the order tried: SVT-AV1 is fast, libaom is in every ffmpeg build that has AV1 at all.
const std::array<std::vector<std::string>, 2> EncoderArguments = {{
    {"-c:v", "libsvtav1", "-preset", "8", "-crf", "30"},
    {"-c:v", "libaom-av1", "-cpu-used", "6", "-row-mt", "1", "-crf", "30", "-b:v", "0"},
}};

[[nodiscard]] core::Result<void> EncodeAv1(
    const std::string& Ffmpeg,
    const std::string& Input,
    const std::string& Ivf
) {
    std::string Failures;
    for (const std::vector<std::string>& Encoder : EncoderArguments) {
        std::vector<std::string> Arguments = {"-nostdin", "-v", "error", "-y", "-i", Input, "-map", "0:v:0", "-an"};
        Arguments.insert(Arguments.end(), Encoder.begin(), Encoder.end());
        Arguments.insert(
            Arguments.end(),
            {"-g",
             "240",
             "-vf",
             "scale=trunc(iw/2)*2:trunc(ih/2)*2:out_color_matrix=bt709:out_range=tv,format=yuv420p",
             "-colorspace",
             "bt709",
             "-color_primaries",
             "bt709",
             "-color_trc",
             "bt709",
             "-color_range",
             "tv",
             "-f",
             "ivf",
             Ivf}
        );
        const core::Result<FfmpegRun> Run = RunFfmpeg(Ffmpeg, std::move(Arguments));
        if (!Run) {
            return core::Fail(Run.error());
        }
        if (Run->ExitCode == 0) {
            return {};
        }
        Failures += std::format("{} ({}); ", Encoder[1], LastLines(Run->ErrorLines));
    }
    return core::Fail(core::ErrorCode::Unsupported, "ffmpeg could not encode AV1: " + Failures);
}

// The first sound track as 48 kHz stereo WAV; no sound track gives no channels (silence).
[[nodiscard]] core::Result<DecodedAudio> ExtractSound(
    const std::string& Ffmpeg,
    const std::string& Input,
    const std::filesystem::path& Wav
) {
    const core::Result<FfmpegRun> Run = RunFfmpeg(
        Ffmpeg,
        {"-nostdin",
         "-v",
         "error",
         "-y",
         "-i",
         Input,
         "-map",
         "0:a:0?",
         "-vn",
         "-ac",
         "2",
         "-ar",
         std::to_string(core::AudioSampleRateHz),
         // A WAV has no start time: silence fills the time before a sound that starts later than the file.
         "-af",
         "aresample=async=1:first_pts=0",
         "-c:a",
         "pcm_s16le",
         "-f",
         "wav",
         PathToUtf8(Wav)}
    );
    if (!Run) {
        return core::Fail(Run.error());
    }
    if (Run->ExitCode != 0) {
        const bool NoSoundTrack = std::ranges::any_of(Run->ErrorLines, [](const std::string& Line) {
            return Line.contains("does not contain any stream");
        });
        if (NoSoundTrack) {
            return DecodedAudio{};
        }
        return core::Fail(
            core::ErrorCode::InvalidData,
            "ffmpeg could not read the sound: " + LastLines(Run->ErrorLines)
        );
    }
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Wav);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    return DecodeAudioSource(*Bytes, ".wav");
}

[[nodiscard]] std::optional<std::string> FindCookedPathMadeFrom(
    const std::filesystem::path& OutputDirectory,
    std::string_view Key,
    const core::Uuid& SourceHash
) {
    const core::Result<core::Json> Manifest = LoadManifest(ManifestPathIn(OutputDirectory));
    if (!Manifest) {
        return std::nullopt;
    }
    const std::string* CookedPath = (*Manifest)["assets"][std::string(Key)]["cooked_path"].AsString();
    if (CookedPath == nullptr) {
        return std::nullopt;
    }
    std::ifstream In(OutputDirectory / Utf8ToPath(*CookedPath).filename(), std::ios::binary);
    std::array<char, sizeof(asset::AssetContainerHeader)> HeaderText{};
    if (!In.read(HeaderText.data(), HeaderText.size())) {
        return std::nullopt;
    }
    const auto HeaderBytes = std::bit_cast<std::array<u8, sizeof(asset::AssetContainerHeader)>>(HeaderText);
    const std::optional<asset::AssetContainerHeader> Header = core::ReadPod<asset::AssetContainerHeader>(HeaderBytes);
    if (!Header || Header->Kind != asset::AssetKind::Video || Header->SourceHashHigh != SourceHash.High ||
        Header->SourceHashLow != SourceHash.Low) {
        return std::nullopt;
    }
    return *CookedPath;
}

}  // namespace

bool IsVideoSourceExtension(std::string_view Extension) {
    const std::string Lower = ToLowerAscii(Extension);
    return Lower == ".mp4" || Lower == ".mov" || Lower == ".webm" || Lower == ".mkv";
}

core::Result<CookedVideo> CookVideoData(
    std::span<const u8> IvfBytes,
    const DecodedAudio& Sound,
    const core::Uuid& SourceHash
) {
    const core::Result<IvfVideo> Ivf = ReadIvf(IvfBytes);
    if (!Ivf) {
        return core::Fail(Ivf.error());
    }
    if (Ivf->Width == 0u || Ivf->Height == 0u || Ivf->Width % 2u != 0u || Ivf->Height % 2u != 0u) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("video is {}x{}; width and height must be even", Ivf->Width, Ivf->Height)
        );
    }
    const auto ToMicroseconds = [&](u64 Pts) {
        return Pts * Ivf->TimebaseNumerator * MicrosecondsPerSecond / Ivf->TimebaseDenominator;
    };
    const u64 FirstPts = Ivf->Frames.front().Pts;
    std::vector<asset::VideoFrameBinaryDescription> Frames;
    std::vector<u8> Data;
    Frames.reserve(Ivf->Frames.size());
    for (const IvfFrame& Frame : Ivf->Frames) {
        if (Frame.Pts < FirstPts) {
            return core::Fail(core::ErrorCode::InvalidData, "IVF frames are not in presentation order");
        }
        Frames.push_back(
            asset::VideoFrameBinaryDescription{
                .OffsetBytes = Data.size(),
                .TimeMicroseconds = ToMicroseconds(Frame.Pts - FirstPts),
                .SizeBytes = Frame.Size,
            }
        );
        const std::span<const u8> Bytes = IvfBytes.subspan(Frame.Offset, Frame.Size);
        Data.insert(Data.end(), Bytes.begin(), Bytes.end());
    }
    const u64 LastFrameMicroseconds = Frames.size() > 1u
        ? Frames.back().TimeMicroseconds - Frames[Frames.size() - 2u].TimeMicroseconds
        : SingleFrameMicroseconds;
    const asset::VideoHeaderBinaryDescription Header{
        .Width = Ivf->Width,
        .Height = Ivf->Height,
        .DurationMicroseconds = Frames.back().TimeMicroseconds + std::max<u64>(LastFrameMicroseconds, 1u),
    };

    DecodedAudio Fitted{.Channels = Sound.Channels == 0u ? 2u : Sound.Channels, .Samples = Sound.Samples};
    const u64 SoundFrames = Header.DurationMicroseconds * core::AudioSampleRateHz / MicrosecondsPerSecond;
    Fitted.Samples.resize(static_cast<usize>(SoundFrames * Fitted.Channels), 0.0f);
    const core::Result<CookedAudio> CookedSound = CookAudioData(Fitted, SourceHash);
    if (!CookedSound) {
        return core::Fail(CookedSound.error().WithContext("video sound"));
    }

    const std::array<asset::AssetChunkWriteInput, 4> Chunks = {{
        {.ChunkId = asset::ChunkVideoHeader, .Payload = core::BytesOf(Header)},
        {.ChunkId = asset::ChunkVideoFrames,
         .Param0 = static_cast<u32>(Frames.size()),
         .Payload = core::BytesOfArray(Frames)},
        {.ChunkId = asset::ChunkVideoData, .Payload = Data},
        {.ChunkId = asset::ChunkVideoSound, .Payload = CookedSound->ContainerBytes},
    }};
    core::Result<asset::SerializedAssetContainer> Container =
        asset::SerializeAssetContainer(asset::AssetKind::Video, SourceHash, Chunks);
    if (!Container) {
        return core::Fail(Container.error().WithContext("video container"));
    }
    return CookedVideo{
        .ContentHash = Container->ContentHash,
        .ContainerBytes = std::move(Container->Bytes),
        .Width = Header.Width,
        .Height = Header.Height,
        .FrameCount = static_cast<u32>(Frames.size()),
        .DurationMicroseconds = Header.DurationMicroseconds,
    };
}

namespace {

[[nodiscard]] core::Result<CookedVideo> ConvertAndCookIn(
    const std::filesystem::path& Scratch,
    const std::string& Ffmpeg,
    const std::filesystem::path& InPath,
    const core::Uuid& SourceHash
) {
    const std::filesystem::path Ivf = Scratch / "video.ivf";
    if (core::Result<void> Encoded = EncodeAv1(Ffmpeg, PathToUtf8(InPath), PathToUtf8(Ivf)); !Encoded) {
        return core::Fail(std::move(Encoded).error());
    }
    const core::Result<DecodedAudio> Sound = ExtractSound(Ffmpeg, PathToUtf8(InPath), Scratch / "sound.wav");
    if (!Sound) {
        return core::Fail(Sound.error());
    }
    const core::Result<std::vector<u8>> IvfBytes = platform::ReadFileBytes(Ivf);
    if (!IvfBytes) {
        return core::Fail(IvfBytes.error());
    }
    return CookVideoData(*IvfBytes, *Sound, SourceHash);
}

[[nodiscard]] core::Result<CookedVideo> ConvertAndCook(
    const std::filesystem::path& InPath,
    const core::Uuid& SourceHash
) {
    const std::string Ffmpeg = platform::FindExecutableOnPath("ffmpeg");
    if (Ffmpeg.empty()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            "cooking a video needs ffmpeg on PATH (Windows: `winget install ffmpeg`, then open a new terminal; Linux: "
            "`apt install ffmpeg`); the game itself does not"
        );
    }
    std::error_code Error;
    // One folder per cook: two cooks of the same source (parallel builds or tests) must not share ffmpeg's files.
    const std::filesystem::path Scratch =
        std::filesystem::temp_directory_path(Error) / ("plana_video_" + core::Uuid::NewRandom().ToString());
    std::filesystem::create_directories(Scratch, Error);
    if (Error) {
        return core::Fail(core::ErrorCode::IoFailed, "cannot make the scratch folder " + PathToUtf8(Scratch));
    }
    core::Result<CookedVideo> Cooked = ConvertAndCookIn(Scratch, Ffmpeg, InPath, SourceHash);
    std::filesystem::remove_all(Scratch, Error);
    if (!Cooked) {
        return core::Fail(std::move(Cooked).error().WithContext(PathToUtf8(InPath)));
    }
    return Cooked;
}

}  // namespace

core::Result<VideoCookSummary> CookVideoFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const VideoCookOptions& Options
) {
    const std::filesystem::path InPath = Utf8ToPath(InputPhysicalPath);
    VideoCookSummary Summary{
        .LogicalKey =
            Options.LogicalKey.empty() ? ("engine://videos/" + PathToUtf8(InPath.stem())) : Options.LogicalKey,
    };
    if (!HasContentRoot(Summary.LogicalKey)) {
        return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(Summary.LogicalKey));
    }
    const std::filesystem::path OutputDirectory = Utf8ToPath(OutputCookedPhysicalDirectory);
    const core::Result<std::vector<u8>> Source = platform::ReadFileBytes(InPath);
    if (!Source) {
        return core::Fail(Source.error());
    }
    const core::Uuid SourceHash = asset::ComputeContentHash128(*Source);
    if (!Options.ForceRecook) {
        if (std::optional<std::string> CookedPath =
                FindCookedPathMadeFrom(OutputDirectory, Summary.LogicalKey, SourceHash)) {
            Summary.SkippedUpToDate = true;
            Summary.CookedRelativePath = std::move(*CookedPath);
            Summary.ManifestPath = PathToUtf8(ManifestPathIn(OutputDirectory));
            return Summary;
        }
    }

    const core::Result<CookedVideo> Cooked = ConvertAndCook(InPath, SourceHash);
    if (!Cooked) {
        return core::Fail(Cooked.error());
    }

    const core::Result<CookedFile> Written = WriteCookedAsset(
        OutputDirectory,
        Summary.LogicalKey,
        asset::AssetKind::Video,
        Cooked->ContentHash,
        Cooked->ContainerBytes,
        Options.ForceRecook
    );
    if (!Written) {
        return core::Fail(Written.error());
    }
    Summary.CookedRelativePath = Written->CookedRelativePath;
    Summary.ManifestPath = Written->ManifestPath;
    Summary.Width = Cooked->Width;
    Summary.Height = Cooked->Height;
    Summary.FrameCount = Cooked->FrameCount;
    Summary.DurationMicroseconds = Cooked->DurationMicroseconds;
    return Summary;
}

}  // namespace plana::cooker
