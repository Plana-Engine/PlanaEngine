#include "plana/cooker/CookerApp.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "plana/cooker/AudioCooker.h"
#include "plana/cooker/GamePackager.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/MaterialCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/cooker/VideoCooker.h"
#include "plana/cooker/VmdCooker.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"

namespace plana::cooker {

std::string GetCookerUsageText() {
    return "Usage: plana_cooker [options]\n"
           "\n"
           "Offline glTF 2.0, VRM, Texture, Audio, Video & VMD Motion Asset Cooker:\n"
           "  --input <FILE|DIR>         Source .gltf/.glb/.vrm file or directory to scan "
           "recursively,\n"
           "                             or one .wav/.flac/.mp3/.ogg file (cooked to a .paudio Opus stream)\n"
           "                             or one .vmd motion (baked at 60 keys a second onto --model)\n"
           "                             or one .png/.jpg/.tga image (cooked to an sRGB color texture)\n"
           "                             or one .ies light profile (cooked to a linear lookup texture)\n"
           "                             or one .material.json material instance (cooked to a Material .passet)\n"
           "                             or one .mp4/.mov/.webm/.mkv video (AV1 + Opus through ffmpeg on PATH)\n"
           "  --output <COOKED_DIR>      Destination directory for Content-Addressed .passet "
           "files\n"
           "  --prefix <LOGICAL_PREFIX>  Asset key prefix naming its content root (default: engine://models/<stem>,\n"
           "                             engine://music/<stem> for audio, engine://motions/<stem> for .vmd,\n"
           "                             engine://videos/<stem> for a video,\n"
           "                             engine://textures/<stem> for an image)\n"
           "  --model <GLTF>             .vmd only: model converted by scripts/convert_pmx_to_gltf.py\n"
           "  --model-prefix <PREFIX>    .vmd only: the model's cooked prefix (default: engine://models/<model stem>)\n"
           "  --no-lods                  Disable automatic meshoptimizer LOD1..LOD3 generation\n"
           "  --no-mips                  Disable offline mipmap chain generation\n"
           "  --force                    Force recooking even if Content-Addressed file exists\n"
           "  --compress-textures        Store textures as BC7 (BC5 normal maps): shipping cooks; slow to encode\n"
           "  --package <GAME>           Package GAME of the shipping build whose bin folder is --input into the new\n"
           "                             folder --output: the executable and Data/ (<GAME>.pak with the cooked\n"
           "                             shaders, licenses)\n"
           "  --json                     Print structured JSON cook report to stdout\n"
           "  -h, --help                 Show this help message\n";
}

core::Result<CookerCliOptions> ParseCookerArgs(std::span<const std::string_view> Args) {
    CookerCliOptions Options{};

    for (std::size_t Index = 0; Index < Args.size(); ++Index) {
        const std::string_view Arg = Args[Index];
        const auto TakeValue = [&]() -> std::optional<std::string> {
            if (Index + 1 >= Args.size()) {
                return std::nullopt;
            }
            return std::string(Args[++Index]);
        };
        const auto MissingValue = [Arg]() {
            return core::Fail(core::ErrorCode::InvalidData, std::format("Missing value for '{}'", Arg));
        };

        if (Arg == "-h" || Arg == "--help") {
            Options.ShowHelp = true;
            return Options;
        }
        std::string* ValueTarget = nullptr;
        if (Arg == "--input" || Arg == "-i") {
            ValueTarget = &Options.InputPath;
        } else if (Arg == "--output" || Arg == "-o") {
            ValueTarget = &Options.OutputCookedDirectory;
        } else if (Arg == "--prefix") {
            ValueTarget = &Options.LogicalPrefix;
        } else if (Arg == "--model") {
            ValueTarget = &Options.ModelPath;
        } else if (Arg == "--model-prefix") {
            ValueTarget = &Options.ModelPrefix;
        } else if (Arg == "--package") {
            ValueTarget = &Options.PackageGame;
        } else if (Arg == "--no-lods") {
            Options.GenerateLods = false;
        } else if (Arg == "--no-mips") {
            Options.GenerateMipmaps = false;
        } else if (Arg == "--force") {
            Options.ForceRecook = true;
        } else if (Arg == "--compress-textures") {
            Options.CompressTextures = true;
        } else if (Arg == "--json") {
            Options.PrintJson = true;
        } else {
            return core::Fail(core::ErrorCode::InvalidData, std::format("Unknown option: '{}'", Arg));
        }
        if (ValueTarget != nullptr) {
            std::optional<std::string> Value = TakeValue();
            if (!Value) {
                return MissingValue();
            }
            *ValueTarget = std::move(*Value);
        }
    }

    if (Options.InputPath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "--input <FILE|DIR> is required");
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

i32 RunImageCook(const CookerCliOptions& Options, const std::filesystem::path& InPath) {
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
        const core::Json Report{
            {"ok", true},
            {"texture_key", Image.LogicalKey},
            {"cooked_path", Image.CookedRelativePath},
            {"width", Image.Width},
            {"height", Image.Height},
            {"skipped_up_to_date", Image.SkippedUpToDate},
            {"manifest_path", Image.ManifestPath},
        };
        std::cout << core::ToCanonicalJsonText(Report);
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

i32 RunAudioCook(const CookerCliOptions& Options, const std::filesystem::path& InPath) {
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
        const core::Json Report{
            {"ok", true},
            {"audio_key", Audio.LogicalKey},
            {"cooked_path", Audio.CookedRelativePath},
            {"total_frames", Audio.TotalFrames},
            {"channels", Audio.Channels},
            {"skipped_up_to_date", Audio.SkippedUpToDate},
            {"manifest_path", Audio.ManifestPath},
        };
        std::cout << core::ToCanonicalJsonText(Report);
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

i32 RunVmdCook(const CookerCliOptions& Options, const std::filesystem::path& InPath) {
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
        const core::Json Report{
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
        std::cout << core::ToCanonicalJsonText(Report);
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

i32 RunVideoCook(const CookerCliOptions& Options, const std::filesystem::path& InPath) {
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
        const core::Json Report{
            {"ok", true},
            {"video_key", Video.LogicalKey},
            {"cooked_path", Video.CookedRelativePath},
            {"width", Video.Width},
            {"height", Video.Height},
            {"frame_count", Video.FrameCount},
            {"duration_us", Video.DurationMicroseconds},
            {"skipped_up_to_date", Video.SkippedUpToDate},
            {"manifest_path", Video.ManifestPath},
        };
        std::cout << core::ToCanonicalJsonText(Report);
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

i32 RunMaterialCook(const CookerCliOptions& Options, const std::filesystem::path& InPath) {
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
    if (Options.PrintJson) {
        const core::Json Report{
            {"ok", true},
            {"material_key", Material.LogicalKey},
            {"cooked_path", Material.CookedRelativePath},
            {"custom_shader_path", Material.CustomShaderPath},
            {"skipped_up_to_date", Material.SkippedUpToDate},
            {"manifest_path", Material.ManifestPath},
        };
        std::cout << core::ToCanonicalJsonText(Report);
    } else if (Material.SkippedUpToDate) {
        PLANA_LOG_INFO("Material '{}' is already cooked from this source", Material.LogicalKey);
    } else {
        PLANA_LOG_INFO("Cooked material '{}' -> {}", Material.LogicalKey, Material.CookedRelativePath);
    }
    return 0;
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

    if (Options.PrintJson) {
        core::Logger::SetConsoleEnabled(false);
    }

    std::error_code Ec;
    const std::filesystem::path InPath = Utf8ToPath(Options.InputPath);
    if (!std::filesystem::exists(InPath, Ec)) {
        std::cerr << "Error: Input path not found: " << PathToUtf8(InPath) << "\n";
        return 1;
    }

    const bool IsInputDirectory = std::filesystem::is_directory(InPath, Ec);

    if (!Options.PackageGame.empty()) {
        const core::Result<GamePackageSummary> Packaged =
            PackageGame(Options.InputPath, Options.PackageGame, Options.OutputCookedDirectory);
        if (!Packaged) {
            std::cerr << "Error packaging '" << Options.PackageGame << "': " << Packaged.error().Message << "\n";
            return 1;
        }
        PLANA_LOG_INFO(
            "Packaged '{}' into {} ({} files in {}, {} files copied)",
            Options.PackageGame,
            Options.OutputCookedDirectory,
            Packaged->PackedFileCount,
            Packaged->PakPath,
            Packaged->CopiedFileCount
        );
        return 0;
    }

    if (!IsInputDirectory && IsAudioSourceExtension(PathToUtf8(InPath.extension()))) {
        return RunAudioCook(Options, InPath);
    }
    if (!IsInputDirectory && IsImageSourceExtension(PathToUtf8(InPath.extension()))) {
        return RunImageCook(Options, InPath);
    }
    if (!IsInputDirectory && IsVideoSourceExtension(PathToUtf8(InPath.extension()))) {
        return RunVideoCook(Options, InPath);
    }
    if (!IsInputDirectory && IsVmdExtension(PathToUtf8(InPath.extension()))) {
        return RunVmdCook(Options, InPath);
    }
    if (!IsInputDirectory && IsMaterialInstanceFileName(PathToUtf8(InPath.filename()))) {
        return RunMaterialCook(Options, InPath);
    }
    std::vector<std::filesystem::path> GltfFiles;
    if (IsInputDirectory) {
        for (const auto& Entry : std::filesystem::recursive_directory_iterator(InPath, Ec)) {
            if (!Entry.is_regular_file(Ec)) {
                continue;
            }
            const std::string Extension = ToLowerAscii(PathToUtf8(Entry.path().extension()));
            if (Extension == ".gltf" || Extension == ".glb" || Extension == ".vrm") {
                GltfFiles.push_back(Entry.path());
            }
        }
        std::ranges::sort(GltfFiles);
    } else {
        GltfFiles.push_back(InPath);
    }

    if (GltfFiles.empty()) {
        std::cerr << "Error: No .gltf, .glb, or .vrm files found in " << PathToUtf8(InPath) << "\n";
        return 1;
    }

    u32 TotalMeshes = 0;
    u32 TotalTextures = 0;
    u32 TotalMaterials = 0;
    u32 TotalSkeletons = 0;
    u32 TotalAnimations = 0;
    u32 TotalSkipped = 0;
    std::string LastManifest;

    for (const std::filesystem::path& File : GltfFiles) {
        GltfCookOptions GltfOptions{};
        GltfOptions.GenerateLods = Options.GenerateLods;
        GltfOptions.GenerateMipmaps = Options.GenerateMipmaps;
        GltfOptions.ForceRecook = Options.ForceRecook;
        GltfOptions.CompressTextures = Options.CompressTextures;
        if (!IsInputDirectory) {
            GltfOptions.LogicalPrefix = Options.LogicalPrefix;
        } else {
            std::filesystem::path RelativePath = std::filesystem::relative(File, InPath, Ec);
            if (Ec || RelativePath.empty()) {
                RelativePath = File.filename();
                Ec.clear();
            }
            RelativePath.replace_extension();
            const std::string RelativeNoExtension = PathToUtf8(RelativePath);
            const std::string BasePrefix =
                Options.LogicalPrefix.empty() ? std::string("engine://models") : Options.LogicalPrefix;
            GltfOptions.LogicalPrefix = BasePrefix;
            GltfOptions.LogicalPrefix += '/';
            GltfOptions.LogicalPrefix += RelativeNoExtension;
        }

        const core::Result<GltfCookSummary> Cooked =
            CookGltfFile(PathToUtf8(File), Options.OutputCookedDirectory, GltfOptions);
        if (!Cooked) {
            std::cerr << "Error cooking '" << PathToUtf8(File) << "': " << Cooked.error().Message << "\n";
            return 1;
        }
        const GltfCookSummary& Summary = *Cooked;

        TotalMeshes += Summary.MeshesCooked;
        TotalTextures += Summary.TexturesCooked;
        TotalMaterials += Summary.MaterialsCooked;
        TotalSkeletons += Summary.SkeletonsCooked;
        TotalAnimations += Summary.AnimationsCooked;
        TotalSkipped += Summary.SkippedUpToDateCount;
        LastManifest = Summary.ManifestPath;
    }

    if (Options.PrintJson) {
        const core::Json Report{
            {"ok", true},
            {"files_processed", GltfFiles.size()},
            {"meshes_cooked", TotalMeshes},
            {"textures_cooked", TotalTextures},
            {"materials_cooked", TotalMaterials},
            {"skeletons_cooked", TotalSkeletons},
            {"animations_cooked", TotalAnimations},
            {"skipped_up_to_date", TotalSkipped},
            {"manifest_path", LastManifest},
        };
        std::cout << core::ToCanonicalJsonText(Report);
    } else {
        PLANA_LOG_INFO(
            "Cooked {} glTF file(s): {} meshes, {} textures, {} materials, {} "
            "skeletons, {} animations ({} cached)",
            GltfFiles.size(),
            TotalMeshes,
            TotalTextures,
            TotalMaterials,
            TotalSkeletons,
            TotalAnimations,
            TotalSkipped
        );
    }

    return 0;
}

i32 RunMaterialCook(const CookerCliOptions& Options, const std::filesystem::path& InPath) {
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
    if (Options.PrintJson) {
        const core::Json Report{
            {"ok", true},
            {"material_key", Material.LogicalKey},
            {"cooked_path", Material.CookedRelativePath},
            {"custom_shader_path", Material.CustomShaderPath},
            {"skipped_up_to_date", Material.SkippedUpToDate},
            {"manifest_path", Material.ManifestPath},
        };
        std::cout << core::ToCanonicalJsonText(Report);
    } else if (Material.SkippedUpToDate) {
        PLANA_LOG_INFO("Material '{}' is already cooked from this source", Material.LogicalKey);
    } else {
        PLANA_LOG_INFO("Cooked material '{}' -> {}", Material.LogicalKey, Material.CookedRelativePath);
    }
    return 0;
}

}  // namespace plana::cooker
