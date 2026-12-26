#include "plana/cooker/CookerApp.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <format>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "FbxToGltf.h"
#include "UsedEngineAssets.h"
#include "plana/cooker/AudioCooker.h"
#include "plana/cooker/GamePackager.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/LevelFiles.h"
#include "plana/cooker/MaterialCooker.h"
#include "plana/cooker/SeaShoreCooker.h"
#include "plana/cooker/TerrainCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/cooker/VideoCooker.h"
#include "plana/cooker/VmdCooker.h"
#include "plana/cooker/WaterFlowCooker.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"

namespace plana::cooker {

std::string GetCookerUsageText() {
    return "Usage: plana_cooker [options]\n"
           "\n"
           "Offline glTF 2.0, VRM, FBX, Texture, Audio, Video, VMD Motion, River & Terrain Asset Cooker:\n"
           "  --input <FILE|DIR>         Source .gltf/.glb/.vrm/.fbx file or directory to scan "
           "recursively,\n"
           "                             or one .wav/.flac/.mp3/.ogg file (cooked to a .paudio Opus stream)\n"
           "                             or one .vmd motion (baked at 60 keys a second onto --model)\n"
           "                             or one .png/.jpg/.tga image (cooked to an sRGB color texture) or .hdr "
           "panorama\n"
           "                             or one .ies light profile (cooked to a linear lookup texture)\n"
           "                             or one .material.json material instance (cooked to a Material .passet)\n"
           "                             or one .water.json river (its flow is simulated over a cooked terrain model)\n"
           "                             or one .shore.json beach (when waves get to it, over a cooked terrain model)\n"
           "                             or one .terrain.json with its .terrain.heights.png and .terrain.layers.png\n"
           "                             or one .mp4/.mov/.webm/.mkv video (AV1 + Opus through ffmpeg on PATH)\n"
           "  --output <COOKED_DIR>      Destination directory for Content-Addressed .passet "
           "files\n"
           "  --prefix <LOGICAL_PREFIX>  Asset key prefix naming its content root (default: engine://models/<file>,\n"
           "                             engine://music/<file> for audio, engine://motions/<file> for .vmd,\n"
           "                             engine://videos/<file> for a video,\n"
           "                             engine://textures/<file> for an image)\n"
           "  --stamp <FILE>             Write <FILE> after the cook, and the files it read as a Makefile rule to "
           "<FILE>.d\n"
           "  --model <GLTF>             .vmd only: model converted by scripts/content/convert_pmx_to_gltf.py\n"
           "  --model-prefix <PREFIX>    .vmd only: the model's cooked prefix (default: engine://models/<model file>)\n"
           "  --no-lods                  Disable automatic meshoptimizer LOD1..LOD3 generation\n"
           "  --no-mips                  Disable offline mipmap chain generation\n"
           "  --force                    Force recooking even if Content-Addressed file exists\n"
           "  --compress-textures        Store textures as BC7 (BC5 normal maps): shipping cooks; slow to encode\n"
           "  --package <GAME>           Package GAME of the shipping build whose bin folder is --input into the new\n"
           "                             folder --output: the executable and Data/ (<GAME>.pak with the cooked\n"
           "                             shaders and the engine assets the game names, licenses)\n"
           "  --game-source <DIR>        With --package: games/<GAME> of the checkout, whose C++ names assets too\n"
           "  --check-game <DIR>         Fail when a package of games/<GAME> could miss an engine asset the game "
           "names;\n"
           "                             --input is the engine's content folder with its cooked/\n"
           "  --check-engine <DIR>       The same for the C++ in engine/\n"
           "  --list-textures            .fbx only: print the image files it needs beside it as JSON, and cook "
           "nothing\n"
           "  --list-level-files         Print as JSON the content files that each scene of games/<GAME>, the --input, "
           "has "
           "for itself\n"
           "  --json                     Print structured JSON cook report to stdout\n"
           "  -h, --help                 Show this help message\n";
}

namespace {

struct ValueArgument {
    std::string_view Name;
    std::string CookerCliOptions::* Target = nullptr;
};

constexpr std::array<ValueArgument, 12> ValueArguments{{
    {.Name = "--input", .Target = &CookerCliOptions::InputPath},
    {.Name = "-i", .Target = &CookerCliOptions::InputPath},
    {.Name = "--output", .Target = &CookerCliOptions::OutputCookedDirectory},
    {.Name = "-o", .Target = &CookerCliOptions::OutputCookedDirectory},
    {.Name = "--prefix", .Target = &CookerCliOptions::LogicalPrefix},
    {.Name = "--stamp", .Target = &CookerCliOptions::StampPath},
    {.Name = "--model", .Target = &CookerCliOptions::ModelPath},
    {.Name = "--model-prefix", .Target = &CookerCliOptions::ModelPrefix},
    {.Name = "--package", .Target = &CookerCliOptions::PackageGame},
    {.Name = "--game-source", .Target = &CookerCliOptions::GameSourceDirectory},
    {.Name = "--check-game", .Target = &CookerCliOptions::CheckedGame},
    {.Name = "--check-engine", .Target = &CookerCliOptions::CheckedEngine},
}};

struct SwitchArgument {
    std::string_view Name;
    bool CookerCliOptions::* Target = nullptr;
    bool Value = true;
};

constexpr std::array<SwitchArgument, 9> SwitchArguments{{
    {.Name = "-h", .Target = &CookerCliOptions::ShowHelp},
    {.Name = "--help", .Target = &CookerCliOptions::ShowHelp},
    {.Name = "--no-lods", .Target = &CookerCliOptions::GenerateLods, .Value = false},
    {.Name = "--no-mips", .Target = &CookerCliOptions::GenerateMipmaps, .Value = false},
    {.Name = "--force", .Target = &CookerCliOptions::ForceRecook},
    {.Name = "--compress-textures", .Target = &CookerCliOptions::CompressTextures},
    {.Name = "--list-textures", .Target = &CookerCliOptions::ListTextures},
    {.Name = "--list-level-files", .Target = &CookerCliOptions::ListLevelFiles},
    {.Name = "--json", .Target = &CookerCliOptions::PrintJson},
}};

}  // namespace

core::Result<CookerCliOptions> ParseCookerArgs(std::span<const std::string_view> Args) {
    CookerCliOptions Options{};
    for (usize Index = 0; Index < Args.size() && !Options.ShowHelp; ++Index) {
        const std::string_view Arg = Args[Index];
        if (const auto Switch = std::ranges::find(SwitchArguments, Arg, &SwitchArgument::Name);
            Switch != SwitchArguments.end()) {
            Options.*(Switch->Target) = Switch->Value;
            continue;
        }
        const auto Option = std::ranges::find(ValueArguments, Arg, &ValueArgument::Name);
        if (Option == ValueArguments.end()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("Unknown option: '{}'", Arg));
        }
        if (Index + 1 == Args.size()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("Missing value for '{}'", Arg));
        }
        ++Index;
        Options.*(Option->Target) = Args[Index];
    }
    if (Options.ShowHelp) {
        return Options;
    }

    if (Options.InputPath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "--input <FILE|DIR> is required");
    }
    if (!Options.PackageGame.empty() && Options.GameSourceDirectory.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "--package needs --game-source <DIR>, the game's games/<name>");
    }
    if (Options.OutputCookedDirectory.empty()) {
        if (!Options.PackageGame.empty()) {
            return core::Fail(core::ErrorCode::InvalidData, "--package needs --output <DIR>, the package folder");
        }
        Options.OutputCookedDirectory = "content/cooked";
    }
    return Options;
}

namespace {

// The warnings logged while it lives. A --json report carries them, so whoever ran the cooker learns what the cooked
// file does not hold.
class CookWarnings {
public:
    CookWarnings()
        : SinkId(core::Logger::AddSink([this](const core::LogRecord& Record) {
            if (Record.Level >= core::LogLevel::Warn) {
                const std::scoped_lock Lock(Mutex);
                Messages.emplace_back(Record.Message);
            }
        })) {}
    ~CookWarnings() {
        core::Logger::RemoveSink(SinkId);
    }
    CookWarnings(const CookWarnings&) = delete;
    CookWarnings& operator=(const CookWarnings&) = delete;

    [[nodiscard]] std::vector<std::string> Get() const {
        const std::scoped_lock Lock(Mutex);
        return Messages;
    }

private:
    mutable std::mutex Mutex;
    std::vector<std::string> Messages;
    u64 SinkId;
};

void PrintReport(core::Json Report, const CookWarnings& Warnings) {
    Report["warnings"] = Warnings.Get();
    std::cout << core::ToCanonicalJsonText(Report);
}

i32 RunImageCook(const CookerCliOptions& Options, const std::filesystem::path& InPath, const CookWarnings& Warnings) {
    const core::Result<ImageCookSummary> Cooked = CookImageFile(
        PathToUtf8(InPath),
        Options.OutputCookedDirectory,
        Options.LogicalPrefix,
        Options.GenerateMipmaps,
        Options.ForceRecook,
        Options.CompressTextures
    );
    if (!Cooked) {
        std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Cooked.error().Message << "\n";
        return 1;
    }
    const ImageCookSummary& Image = *Cooked;
    if (Options.PrintJson) {
        core::Json Report{
            {"ok", true},
            {"texture_key", Image.LogicalKey},
            {"cooked_path", Image.CookedRelativePath},
            {"width", Image.Width},
            {"height", Image.Height},
            {"skipped_up_to_date", Image.SkippedUpToDate},
            {"manifest_path", Image.ManifestPath},
        };
        PrintReport(std::move(Report), Warnings);
    } else {
        PLANA_LOG_INFO(
            "Cooked texture '{}' -> {} ({}x{}{})",
            Image.LogicalKey,
            Image.CookedRelativePath,
            Image.Width,
            Image.Height,
            Image.SkippedUpToDate ? ", cached" : ""
        );
    }
    return 0;
}

i32 RunAudioCook(const CookerCliOptions& Options, const std::filesystem::path& InPath, const CookWarnings& Warnings) {
    AudioCookOptions AudioOptions{};
    AudioOptions.ForceRecook = Options.ForceRecook;
    AudioOptions.LogicalKey = Options.LogicalPrefix;
    const core::Result<AudioCookSummary> Cooked =
        CookAudioFile(PathToUtf8(InPath), Options.OutputCookedDirectory, AudioOptions);
    if (!Cooked) {
        std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Cooked.error().Message << "\n";
        return 1;
    }
    const AudioCookSummary& Audio = *Cooked;
    if (Options.PrintJson) {
        core::Json Report{
            {"ok", true},
            {"audio_key", Audio.LogicalKey},
            {"cooked_path", Audio.CookedRelativePath},
            {"total_frames", Audio.TotalFrames},
            {"channels", Audio.Channels},
            {"skipped_up_to_date", Audio.SkippedUpToDate},
            {"manifest_path", Audio.ManifestPath},
        };
        PrintReport(std::move(Report), Warnings);
    } else {
        PLANA_LOG_INFO(
            "Cooked audio '{}' -> {} ({} frames, {} ch{})",
            Audio.LogicalKey,
            Audio.CookedRelativePath,
            Audio.TotalFrames,
            Audio.Channels,
            Audio.SkippedUpToDate ? ", cached" : ""
        );
    }
    return 0;
}

i32 RunVmdCook(const CookerCliOptions& Options, const std::filesystem::path& InPath, const CookWarnings& Warnings) {
    if (Options.ModelPath.empty()) {
        std::cerr << "Error: --model <GLTF> is required for .vmd input\n";
        return 1;
    }
    VmdCookOptions VmdOptions{};
    VmdOptions.ForceRecook = Options.ForceRecook;
    VmdOptions.LogicalKey = Options.LogicalPrefix;
    VmdOptions.ModelPrefix = Options.ModelPrefix;
    const core::Result<VmdCookSummary> Cooked =
        CookVmdFile(PathToUtf8(InPath), Options.ModelPath, Options.OutputCookedDirectory, VmdOptions);
    if (!Cooked) {
        std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Cooked.error().Message << "\n";
        return 1;
    }
    const VmdCookSummary& Motion = *Cooked;
    if (Options.PrintJson) {
        core::Json Report{
            {"ok", true},
            {"motion_key", Motion.LogicalKey},
            {"cooked_path", Motion.CookedRelativePath},
            {"duration_sec", Motion.DurationSec},
            {"cut_times", Motion.CutTimes},
            {"bone_channels", Motion.Stats.BoneChannels},
            {"ik_channels", Motion.Stats.IkChannels},
            {"camera_keys", Motion.Stats.CameraKeys},
            {"light_keys", Motion.Stats.LightKeys},
            {"unmatched_bones_cp932_hex", Motion.Stats.UnmatchedBones},
            {"unmatched_morphs_cp932_hex", Motion.Stats.UnmatchedMorphs},
            {"baked_samples", Motion.Stats.BakedSamples},
            {"kept_samples", Motion.Stats.KeptSamples},
            {"skipped_up_to_date", Motion.SkippedUpToDate},
            {"manifest_path", Motion.ManifestPath},
        };
        PrintReport(std::move(Report), Warnings);
    } else {
        PLANA_LOG_INFO(
            "Cooked motion '{}' -> {} ({:.2f} s, {} bone channels, {} cuts, {} unmatched bones, {} unmatched "
            "morphs{})",
            Motion.LogicalKey,
            Motion.CookedRelativePath,
            Motion.DurationSec,
            Motion.Stats.BoneChannels,
            Motion.CutTimes.size(),
            Motion.Stats.UnmatchedBones.size(),
            Motion.Stats.UnmatchedMorphs.size(),
            Motion.SkippedUpToDate ? ", cached" : ""
        );
    }
    return 0;
}

i32 RunVideoCook(const CookerCliOptions& Options, const std::filesystem::path& InPath, const CookWarnings& Warnings) {
    const core::Result<VideoCookSummary> Cooked = CookVideoFile(
        PathToUtf8(InPath),
        Options.OutputCookedDirectory,
        VideoCookOptions{.ForceRecook = Options.ForceRecook, .LogicalKey = Options.LogicalPrefix}
    );
    if (!Cooked) {
        std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Cooked.error().Message << "\n";
        return 1;
    }
    const VideoCookSummary& Video = *Cooked;
    if (Options.PrintJson) {
        core::Json Report{
            {"ok", true},
            {"video_key", Video.LogicalKey},
            {"cooked_path", Video.CookedRelativePath},
            {"skipped_up_to_date", Video.SkippedUpToDate},
            {"manifest_path", Video.ManifestPath},
        };
        if (!Video.SkippedUpToDate) {
            Report["width"] = Video.Width;
            Report["height"] = Video.Height;
            Report["frame_count"] = Video.FrameCount;
            Report["duration_us"] = Video.DurationMicroseconds;
        }
        PrintReport(std::move(Report), Warnings);
    } else if (Video.SkippedUpToDate) {
        PLANA_LOG_INFO("Video '{}' is already cooked from this source", Video.LogicalKey);
    } else {
        PLANA_LOG_INFO(
            "Cooked video '{}' -> {} ({}x{}, {} frames, {:.2f} s)",
            Video.LogicalKey,
            Video.CookedRelativePath,
            Video.Width,
            Video.Height,
            Video.FrameCount,
            static_cast<f64>(Video.DurationMicroseconds) / 1e6
        );
    }
    return 0;
}

i32 RunMaterialCook(
    const CookerCliOptions& Options,
    const std::filesystem::path& InPath,
    const CookWarnings& Warnings,
    std::vector<std::string>& OutSourceFiles
) {
    const core::Result<MaterialCookSummary> Cooked = CookMaterialFile(
        PathToUtf8(InPath),
        Options.OutputCookedDirectory,
        MaterialCookOptions{.ForceRecook = Options.ForceRecook, .LogicalKey = Options.LogicalPrefix}
    );
    if (!Cooked) {
        std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Cooked.error().Message << "\n";
        return 1;
    }
    const MaterialCookSummary& Material = *Cooked;
    OutSourceFiles = Material.ParentFiles;
    if (Options.PrintJson) {
        core::Json Report{
            {"ok", true},
            {"material_key", Material.LogicalKey},
            {"cooked_path", Material.CookedRelativePath},
            {"custom_shader_path", Material.CustomShaderPath},
            {"skipped_up_to_date", Material.SkippedUpToDate},
            {"manifest_path", Material.ManifestPath},
        };
        PrintReport(std::move(Report), Warnings);
    } else if (Material.SkippedUpToDate) {
        PLANA_LOG_INFO("Material '{}' is already cooked from this source", Material.LogicalKey);
    } else {
        PLANA_LOG_INFO("Cooked material '{}' -> {}", Material.LogicalKey, Material.CookedRelativePath);
    }
    return 0;
}

i32 RunTerrainCook(
    const CookerCliOptions& Options,
    const std::filesystem::path& InPath,
    const CookWarnings& Warnings,
    std::vector<std::string>& OutSourceFiles
) {
    const core::Result<TerrainCookSummary> Cooked =
        CookTerrainFile(PathToUtf8(InPath), Options.OutputCookedDirectory, Options.LogicalPrefix, Options.ForceRecook);
    if (!Cooked) {
        std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Cooked.error().Message << "\n";
        return 1;
    }
    OutSourceFiles = Cooked->CompanionFiles;
    if (Options.PrintJson) {
        core::Json Report{
            {"ok", true},
            {"terrain_key", Cooked->LogicalKey},
            {"cooked_path", Cooked->CookedRelativePath},
            {"skipped_up_to_date", Cooked->SkippedUpToDate},
            {"manifest_path", Cooked->ManifestPath},
            {"sample_count_x", Cooked->SampleCountX},
            {"sample_count_z", Cooked->SampleCountZ},
        };
        PrintReport(std::move(Report), Warnings);
    } else {
        PLANA_LOG_INFO(
            "Cooked terrain '{}' -> {} ({} x {} heights)",
            Cooked->LogicalKey,
            Cooked->CookedRelativePath,
            Cooked->SampleCountX,
            Cooked->SampleCountZ
        );
    }
    return 0;
}

i32 RunSeaShoreCook(
    const CookerCliOptions& Options,
    const std::filesystem::path& InPath,
    const CookWarnings& Warnings
) {
    const core::Result<SeaShoreCookSummary> Cooked = CookSeaShoreFile(
        PathToUtf8(InPath),
        Options.OutputCookedDirectory,
        SeaShoreCookOptions{.ForceRecook = Options.ForceRecook, .LogicalKey = Options.LogicalPrefix}
    );
    if (!Cooked) {
        std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Cooked.error().Message << "\n";
        return 1;
    }
    if (Options.PrintJson) {
        core::Json Report{
            {"ok", true},
            {"sea_shore_key", Cooked->LogicalKey},
            {"cooked_path", Cooked->CookedRelativePath},
            {"manifest_path", Cooked->ManifestPath},
            {"cell_count_x", Cooked->CellCountX},
            {"cell_count_z", Cooked->CellCountZ},
            {"level_count", Cooked->LevelCount},
        };
        PrintReport(std::move(Report), Warnings);
    } else {
        PLANA_LOG_INFO(
            "Cooked sea shore '{}' -> {} ({} x {} cells, {} levels)",
            Cooked->LogicalKey,
            Cooked->CookedRelativePath,
            Cooked->CellCountX,
            Cooked->CellCountZ,
            Cooked->LevelCount
        );
    }
    return 0;
}

i32 RunWaterFlowCook(
    const CookerCliOptions& Options,
    const std::filesystem::path& InPath,
    const CookWarnings& Warnings
) {
    const core::Result<WaterFlowCookSummary> Cooked = CookWaterFlowFile(
        PathToUtf8(InPath),
        Options.OutputCookedDirectory,
        WaterFlowCookOptions{.ForceRecook = Options.ForceRecook, .LogicalKey = Options.LogicalPrefix}
    );
    if (!Cooked) {
        std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Cooked.error().Message << "\n";
        return 1;
    }
    const WaterFlowCookSummary& Water = *Cooked;
    if (Options.PrintJson) {
        core::Json Report{
            {"ok", true},
            {"water_flow_key", Water.LogicalKey},
            {"surface_mesh_key", Water.SurfaceMeshKey},
            {"cooked_path", Water.CookedRelativePath},
            {"skipped_up_to_date", Water.SkippedUpToDate},
            {"manifest_path", Water.ManifestPath},
        };
        if (!Water.SkippedUpToDate) {
            Report["cell_count_x"] = Water.CellCountX;
            Report["cell_count_z"] = Water.CellCountZ;
            Report["simulated_sec"] = Water.SimulatedSec;
        }
        PrintReport(std::move(Report), Warnings);
    } else if (Water.SkippedUpToDate) {
        PLANA_LOG_INFO("Water flow '{}' is already cooked from this source", Water.LogicalKey);
    } else {
        PLANA_LOG_INFO(
            "Cooked water flow '{}' -> {} ({} x {} cells, settled within {:.0f} s)",
            Water.LogicalKey,
            Water.CookedRelativePath,
            Water.CellCountX,
            Water.CellCountZ,
            Water.SimulatedSec
        );
    }
    return 0;
}

i32 RunPackage(const CookerCliOptions& Options) {
    const core::Result<GamePackageSummary> Packaged = PackageGame(
        {.BinDirectory = Options.InputPath,
         .GameName = Options.PackageGame,
         .GameSourceDirectory = Options.GameSourceDirectory,
         .OutputDirectory = Options.OutputCookedDirectory}
    );
    if (!Packaged) {
        std::cerr << "Error packaging '" << Options.PackageGame << "': " << Packaged.error().Message << "\n";
        return 1;
    }
    PLANA_LOG_INFO(
        "Packaged '{}' into {} ({} files in {})",
        Options.PackageGame,
        Options.OutputCookedDirectory,
        Packaged->PackedFileCount,
        Packaged->PakPath
    );
    return 0;
}

i32 RunNameCheck(const CookerCliOptions& Options) {
    const std::filesystem::path Content = Utf8ToPath(Options.InputPath);
    const std::filesystem::path Game = Utf8ToPath(Options.CheckedGame);
    const core::Result<void> Checked = Options.CheckedGame.empty()
        ? CheckEngineCode(Content, Utf8ToPath(Options.CheckedEngine))
        : CheckEngineNames({.EngineContent = Content, .GameContent = Game / "content", .GameSource = Game});
    if (!Checked) {
        std::cerr << "Error: " << Checked.error().Message << "\n";
        return 1;
    }
    return 0;
}

i32 RunLevelFileList(const CookerCliOptions& Options) {
    const core::Result<LevelFiles> Levels = FindLevelFiles(Utf8ToPath(Options.InputPath));
    if (!Levels) {
        std::cerr << "Error: " << Levels.error().Message << "\n";
        return 1;
    }
    core::Json Report = core::Json::MakeObject();
    for (const auto& [Level, Files] : *Levels) {
        Report[Level] = Files;
    }
    std::cout << core::ToCanonicalJsonText(Report);
    return 0;
}

struct GltfSource {
    std::filesystem::path File;
    std::string LogicalPrefix;
};

[[nodiscard]] core::Result<std::vector<GltfSource>> FindGltfSources(
    const std::filesystem::path& Directory,
    const std::string& LogicalPrefix
) {
    const std::string BasePrefix = LogicalPrefix.empty() ? std::string("engine://models") : LogicalPrefix;
    std::vector<GltfSource> Sources;
    std::error_code Ec;
    for (std::filesystem::recursive_directory_iterator It(Directory, Ec), End; !Ec && It != End; It.increment(Ec)) {
        const std::filesystem::directory_entry& Entry = *It;
        const std::string Extension = ToLowerAscii(PathToUtf8(Entry.path().extension()));
        std::error_code EntryEc;
        if (!Entry.is_regular_file(EntryEc) || !std::ranges::contains(ModelExtensions, Extension)) {
            continue;
        }
        const std::filesystem::path Name = Entry.path().lexically_relative(Directory);
        Sources.push_back(
            GltfSource{.File = Entry.path(), .LogicalPrefix = std::format("{}/{}", BasePrefix, PathToUtf8(Name))}
        );
    }
    if (Ec) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot list the files in {}: {}", PathToUtf8(Directory), Ec.message())
        );
    }
    std::ranges::sort(Sources, {}, &GltfSource::File);
    return Sources;
}

i32 ListTexturesOfFbx(const std::filesystem::path& File) {
    const core::Result<FbxTextureFiles> Textures = ListFbxTextureFiles(File);
    if (!Textures) {
        std::cerr << "Error: " << Textures.error().Message << "\n";
        return 1;
    }
    core::Json Found = core::Json::MakeArray();
    for (const std::filesystem::path& Texture : Textures->Found) {
        Found.PushBack(PathToUtf8(Texture));
    }
    std::cout << core::ToCanonicalJsonText(core::Json{{"found", std::move(Found)}, {"missing", Textures->Missing}});
    return 0;
}

i32 RunGltfCook(
    const CookerCliOptions& Options,
    const std::vector<GltfSource>& Sources,
    const CookWarnings& Warnings,
    std::vector<std::string>& OutSourceFiles
) {
    if (Sources.empty()) {
        std::cerr << "Error: No .gltf, .glb, .vrm or .fbx files found in " << Options.InputPath << "\n";
        return 1;
    }
    GltfCookSummary Total{};
    core::Json Humanoids = core::Json::MakeArray();
    for (const GltfSource& Source : Sources) {
        GltfCookOptions GltfOptions{};
        GltfOptions.GenerateLods = Options.GenerateLods;
        GltfOptions.GenerateMipmaps = Options.GenerateMipmaps;
        GltfOptions.ForceRecook = Options.ForceRecook;
        GltfOptions.CompressTextures = Options.CompressTextures;
        GltfOptions.LogicalPrefix = Source.LogicalPrefix;
        const core::Result<GltfCookSummary> Cooked =
            CookGltfFile(PathToUtf8(Source.File), Options.OutputCookedDirectory, GltfOptions);
        if (!Cooked) {
            std::cerr << "Error cooking '" << PathToUtf8(Source.File) << "': " << Cooked.error().Message << "\n";
            return 1;
        }
        OutSourceFiles.push_back(PathToUtf8(Source.File));
        OutSourceFiles.insert(OutSourceFiles.end(), Cooked->CompanionFiles.begin(), Cooked->CompanionFiles.end());
        Total.MeshesCooked += Cooked->MeshesCooked;
        Total.TexturesCooked += Cooked->TexturesCooked;
        Total.MaterialsCooked += Cooked->MaterialsCooked;
        Total.SkeletonsCooked += Cooked->SkeletonsCooked;
        Total.AnimationsCooked += Cooked->AnimationsCooked;
        Total.SkippedUpToDateCount += Cooked->SkippedUpToDateCount;
        Total.ManifestPath = Cooked->ManifestPath;
        if (Cooked->Humanoid.has_value()) {
            Humanoids.PushBack({
                {"model", Cooked->Humanoid->Model},
                {"mapped_bones", Cooked->Humanoid->MappedBones},
                {"missing_required_bones", Cooked->Humanoid->MissingRequiredBones},
            });
        }
    }
    if (Options.PrintJson) {
        core::Json Report{
            {"ok", true},
            {"files_processed", Sources.size()},
            {"meshes_cooked", Total.MeshesCooked},
            {"textures_cooked", Total.TexturesCooked},
            {"materials_cooked", Total.MaterialsCooked},
            {"skeletons_cooked", Total.SkeletonsCooked},
            {"animations_cooked", Total.AnimationsCooked},
            {"humanoids", std::move(Humanoids)},
            {"skipped_up_to_date", Total.SkippedUpToDateCount},
            {"manifest_path", Total.ManifestPath},
        };
        PrintReport(std::move(Report), Warnings);
        return 0;
    }
    PLANA_LOG_INFO(
        "Cooked {} glTF file(s): {} meshes, {} textures, {} materials, {} skeletons, {} animations ({} cached)",
        Sources.size(),
        Total.MeshesCooked,
        Total.TexturesCooked,
        Total.MaterialsCooked,
        Total.SkeletonsCooked,
        Total.AnimationsCooked,
        Total.SkippedUpToDateCount
    );
    return 0;
}

i32 RunFileCook(
    const CookerCliOptions& Options,
    const std::filesystem::path& File,
    const CookWarnings& Warnings,
    std::vector<std::string>& OutSourceFiles
) {
    const std::string Extension = PathToUtf8(File.extension());
    if (IsAudioSourceExtension(Extension)) {
        return RunAudioCook(Options, File, Warnings);
    }
    if (IsImageSourceExtension(Extension)) {
        return RunImageCook(Options, File, Warnings);
    }
    if (IsVideoSourceExtension(Extension)) {
        return RunVideoCook(Options, File, Warnings);
    }
    if (IsVmdExtension(Extension)) {
        return RunVmdCook(Options, File, Warnings);
    }
    if (Options.ListTextures) {
        return ListTexturesOfFbx(File);
    }
    if (IsMaterialInstanceFileName(PathToUtf8(File.filename()))) {
        return RunMaterialCook(Options, File, Warnings, OutSourceFiles);
    }
    if (IsTerrainFileName(PathToUtf8(File.filename()))) {
        return RunTerrainCook(Options, File, Warnings, OutSourceFiles);
    }
    if (IsWaterFlowFileName(PathToUtf8(File.filename()))) {
        return RunWaterFlowCook(Options, File, Warnings);
    }
    if (IsSeaShoreFileName(PathToUtf8(File.filename()))) {
        return RunSeaShoreCook(Options, File, Warnings);
    }
    return RunGltfCook(
        Options,
        {GltfSource{.File = File, .LogicalPrefix = Options.LogicalPrefix}},
        Warnings,
        OutSourceFiles
    );
}

}  // namespace

i32 RunCookerCli(std::span<const std::string_view> Args) {
    const core::Result<CookerCliOptions> ParsedOptions = ParseCookerArgs(Args);
    if (!ParsedOptions) {
        std::cerr << "Error: " << ParsedOptions.error().Message << "\n\n" << GetCookerUsageText();
        return 1;
    }
    const CookerCliOptions& Options = *ParsedOptions;
    if (Options.ShowHelp) {
        std::cout << GetCookerUsageText();
        return 0;
    }
    const CookWarnings Warnings;

    std::error_code Ec;
    const std::filesystem::path Input = Utf8ToPath(Options.InputPath);
    if (!std::filesystem::exists(Input, Ec)) {
        std::cerr << "Error: Input path not found: " << PathToUtf8(Input) << "\n";
        return 1;
    }
    if (!Options.CheckedGame.empty() || !Options.CheckedEngine.empty()) {
        return RunNameCheck(Options);
    }
    if (Options.ListLevelFiles) {
        return RunLevelFileList(Options);
    }
    if (!Options.PackageGame.empty()) {
        return RunPackage(Options);
    }
    std::vector<std::string> SourceFiles;
    i32 ExitCode = 0;
    if (std::filesystem::is_directory(Input, Ec)) {
        const core::Result<std::vector<GltfSource>> Sources = FindGltfSources(Input, Options.LogicalPrefix);
        if (!Sources) {
            std::cerr << "Error: " << Sources.error().Message << "\n";
            return 1;
        }
        ExitCode = RunGltfCook(Options, *Sources, Warnings, SourceFiles);
    } else {
        ExitCode = RunFileCook(Options, Input, Warnings, SourceFiles);
    }
    if (ExitCode != 0 || Options.StampPath.empty()) {
        return ExitCode;
    }
    if (const core::Result<void> Written = WriteCookStamp(Utf8ToPath(Options.StampPath), SourceFiles); !Written) {
        std::cerr << "Error: " << Written.error().Message << "\n";
        return 1;
    }
    return 0;
}

}  // namespace plana::cooker
