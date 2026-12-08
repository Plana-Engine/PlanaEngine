#include "plana/cooker/CookerApp.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <iostream>
#include <vector>

#include "CookerFiles.h"
#include "plana/cooker/AudioCooker.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/cooker/VmdCooker.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"

namespace plana::cooker {

std::string GetCookerUsageText() {
    return "Usage: plana_cooker [options]\n"
           "\n"
           "Offline glTF 2.0, VRM, Texture, Audio & VMD Motion Asset Cooker:\n"
           "  --input <FILE|DIR>         Source .gltf/.glb/.vrm file or directory to scan "
           "recursively,\n"
           "                             or one .wav/.flac/.mp3/.ogg file (cooked to a .paudio Opus stream)\n"
           "                             or one .vmd motion (baked at 60 Hz onto --model)\n"
           "                             or one .png/.jpg/.tga image (cooked to an sRGB color texture)\n"
           "  --output <COOKED_DIR>      Destination directory for Content-Addressed .passet "
           "files\n"
           "  --prefix <LOGICAL_PREFIX>  Asset key prefix naming its content root (default: engine://models/<stem>,\n"
           "                             engine://music/<stem> for audio, engine://motions/<stem> for .vmd,\n"
           "                             engine://textures/<stem> for an image)\n"
           "  --model <GLTF>             .vmd only: model converted by scripts/convert_pmx_to_gltf.py\n"
           "  --model-prefix <PREFIX>    .vmd only: the model's cooked prefix (default: engine://models/<model stem>)\n"
           "  --no-lods                  Disable automatic meshoptimizer LOD1..LOD3 generation\n"
           "  --no-mips                  Disable offline mipmap chain generation\n"
           "  --force                    Force recooking even if Content-Addressed file exists\n"
           "  --json                     Print structured JSON cook report to stdout\n"
           "  -h, --help                 Show this help message\n";
}

CookerParseResult ParseCookerArgs(std::span<const std::string_view> Args) {
    CookerParseResult Result{};

    for (std::size_t Index = 0; Index < Args.size(); ++Index) {
        const std::string_view Arg = Args[Index];
        auto RequireValue = [&](std::string_view Flag) -> std::string_view {
            if (Index + 1 >= Args.size()) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Missing value for '{}'", Flag);
                return {};
            }
            return Args[++Index];
        };

        if (Arg == "-h" || Arg == "--help") {
            Result.Options.ShowHelp = true;
            return Result;
        } else if (Arg == "--input" || Arg == "-i") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.InputPath = std::string(Value);
        } else if (Arg == "--output" || Arg == "-o") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.OutputCookedDirectory = std::string(Value);
        } else if (Arg == "--prefix") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.LogicalPrefix = std::string(Value);
        } else if (Arg == "--model" || Arg == "--model-prefix") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            (Arg == "--model" ? Result.Options.ModelPath : Result.Options.ModelPrefix) = std::string(Value);
        } else if (Arg == "--no-lods") {
            Result.Options.GenerateLods = false;
        } else if (Arg == "--no-mips") {
            Result.Options.GenerateMipmaps = false;
        } else if (Arg == "--force") {
            Result.Options.ForceRecook = true;
        } else if (Arg == "--json") {
            Result.Options.PrintJson = true;
        } else {
            Result.Ok = false;
            Result.ErrorMessage = std::format("Unknown option: '{}'", Arg);
            return Result;
        }
    }

    if (!Result.Options.ShowHelp) {
        if (Result.Options.InputPath.empty()) {
            Result.Ok = false;
            Result.ErrorMessage = "--input <FILE|DIR> is required";
            return Result;
        }
        if (Result.Options.OutputCookedDirectory.empty()) {
            Result.Options.OutputCookedDirectory = "content/cooked";
        }
    }

    return Result;
}

namespace {

// --input <image>: one color texture.
i32 RunImageCook(const CookerCliOptions& Options, const std::filesystem::path& InPath) {
    const ImageCookSummary Image = CookImageFile(
        PathToUtf8(InPath),
        Options.OutputCookedDirectory,
        Options.LogicalPrefix,
        Options.GenerateMipmaps,
        Options.ForceRecook
    );
    if (!Image.Success) {
        std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Image.ErrorMessage << "\n";
        return 1;
    }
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
            Cooker,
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

}  // namespace

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
i32 RunCookerCli(std::span<const std::string_view> Args) {
    const CookerParseResult Parsed = ParseCookerArgs(Args);
    if (!Parsed.Ok) {
        std::cerr << "Error: " << Parsed.ErrorMessage << "\n\n" << GetCookerUsageText();
        return 1;
    }
    if (Parsed.Options.ShowHelp) {
        std::cout << GetCookerUsageText();
        return 0;
    }

    if (Parsed.Options.PrintJson) {
        core::Logger::SetConsoleEnabled(false);
    }

    std::error_code Ec;
    const std::filesystem::path InPath = Utf8ToPath(Parsed.Options.InputPath);
    if (!std::filesystem::exists(InPath, Ec)) {
        std::cerr << "Error: Input path not found: " << PathToUtf8(InPath) << "\n";
        return 1;
    }

    const bool IsInputDirectory = std::filesystem::is_directory(InPath, Ec);

    // A single audio source becomes a .paudio stream keyed by --prefix (default engine://music/<stem>).
    if (!IsInputDirectory && IsAudioSourceExtension(PathToUtf8(InPath.extension()))) {
        AudioCookOptions AudioOptions{};
        AudioOptions.ForceRecook = Parsed.Options.ForceRecook;
        AudioOptions.LogicalKey = Parsed.Options.LogicalPrefix;
        const AudioCookSummary Audio =
            CookAudioFile(PathToUtf8(InPath), Parsed.Options.OutputCookedDirectory, AudioOptions);
        if (!Audio.Success) {
            std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Audio.ErrorMessage << "\n";
            return 1;
        }
        if (Parsed.Options.PrintJson) {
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
                Cooker,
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
    // A single image becomes a color texture keyed by --prefix (default engine://textures/<stem>).
    if (!IsInputDirectory && IsImageSourceExtension(PathToUtf8(InPath.extension()))) {
        return RunImageCook(Parsed.Options, InPath);
    }
    // A .vmd motion is baked onto the converted model given by --model.
    if (!IsInputDirectory && IsVmdExtension(PathToUtf8(InPath.extension()))) {
        if (Parsed.Options.ModelPath.empty()) {
            std::cerr << "Error: --model <GLTF> is required for .vmd input\n";
            return 1;
        }
        VmdCookOptions VmdOptions{};
        VmdOptions.ForceRecook = Parsed.Options.ForceRecook;
        VmdOptions.LogicalKey = Parsed.Options.LogicalPrefix;
        VmdOptions.ModelPrefix = Parsed.Options.ModelPrefix;
        const VmdCookSummary Motion =
            CookVmdFile(PathToUtf8(InPath), Parsed.Options.ModelPath, Parsed.Options.OutputCookedDirectory, VmdOptions);
        if (!Motion.Success) {
            std::cerr << "Error cooking '" << PathToUtf8(InPath) << "': " << Motion.ErrorMessage << "\n";
            return 1;
        }
        if (Parsed.Options.PrintJson) {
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
                Cooker,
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
        GltfCookOptions Options{};
        Options.GenerateLods = Parsed.Options.GenerateLods;
        Options.GenerateMipmaps = Parsed.Options.GenerateMipmaps;
        Options.ForceRecook = Parsed.Options.ForceRecook;
        if (!IsInputDirectory) {
            Options.LogicalPrefix = Parsed.Options.LogicalPrefix;
        } else {
            std::filesystem::path RelativePath = std::filesystem::relative(File, InPath, Ec);
            if (Ec || RelativePath.empty()) {
                RelativePath = File.filename();
                Ec.clear();
            }
            RelativePath.replace_extension();
            const std::string RelativeNoExtension = PathToUtf8(RelativePath);
            const std::string BasePrefix =
                Parsed.Options.LogicalPrefix.empty() ? std::string("engine://models") : Parsed.Options.LogicalPrefix;
            Options.LogicalPrefix = BasePrefix;
            Options.LogicalPrefix += '/';
            Options.LogicalPrefix += RelativeNoExtension;
        }

        const GltfCookSummary Summary = CookGltfFile(PathToUtf8(File), Parsed.Options.OutputCookedDirectory, Options);
        if (!Summary.Success) {
            std::cerr << "Error cooking '" << PathToUtf8(File) << "': " << Summary.ErrorMessage << "\n";
            return 1;
        }

        TotalMeshes += Summary.MeshesCooked;
        TotalTextures += Summary.TexturesCooked;
        TotalMaterials += Summary.MaterialsCooked;
        TotalSkeletons += Summary.SkeletonsCooked;
        TotalAnimations += Summary.AnimationsCooked;
        TotalSkipped += Summary.SkippedUpToDateCount;
        LastManifest = Summary.ManifestPath;
    }

    if (Parsed.Options.PrintJson) {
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
            Cooker,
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

}  // namespace plana::cooker
