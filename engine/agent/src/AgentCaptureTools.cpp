// Agent capture tools: render_capture, capture_read, capture_restore and perf_inspect.

#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Types.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

std::string EncodeBase64(const std::vector<u8>& Bytes) {
    static constexpr std::string_view Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string Out;
    Out.reserve(((Bytes.size() + 2ULL) / 3ULL) * 4ULL);

    usize Index = 0;
    while (Index + 3 <= Bytes.size()) {
        const u32 Triple = (static_cast<u32>(Bytes[Index]) << 16u) | (static_cast<u32>(Bytes[Index + 1]) << 8u) |
            static_cast<u32>(Bytes[Index + 2]);
        Out.push_back(Alphabet[(Triple >> 18u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 12u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 6u) & 0x3Fu]);
        Out.push_back(Alphabet[Triple & 0x3Fu]);
        Index += 3;
    }

    const usize Remaining = Bytes.size() - Index;
    if (Remaining == 1) {
        const u32 Triple = static_cast<u32>(Bytes[Index]) << 16u;
        Out.push_back(Alphabet[(Triple >> 18u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 12u) & 0x3Fu]);
        Out.push_back('=');
        Out.push_back('=');
    } else if (Remaining == 2) {
        const u32 Triple = (static_cast<u32>(Bytes[Index]) << 16u) | (static_cast<u32>(Bytes[Index + 1]) << 8u);
        Out.push_back(Alphabet[(Triple >> 18u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 12u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 6u) & 0x3Fu]);
        Out.push_back('=');
    }
    return Out;
}

// render_capture `visualization_mode`: switches the "render" Tuning mode for one capture and puts the previous mode
// back when the capture is done (also on failure), so the capture is live-only like the rest of render_capture.
class ScopedVisualizationMode final {
public:
    explicit ScopedVisualizationMode(runtime::RenderTuningStore& InTuning)
        : Tuning(InTuning) {}
    ScopedVisualizationMode(const ScopedVisualizationMode&) = delete;
    ScopedVisualizationMode& operator=(const ScopedVisualizationMode&) = delete;
    ~ScopedVisualizationMode() {
        if (Active && Tuning.GetParams().VisualizationMode != Previous) {
            Tuning.EditParams([this](runtime::RenderTuningParams& Params) {
                Params.VisualizationMode = Previous;
            });
        }
    }

    // Applies Params["visualization_mode"] when present; false (with OutError naming the modes) for an unknown one.
    [[nodiscard]] bool Apply(const core::Json& Params, std::string& OutError) {
        if (!Params.Contains("visualization_mode")) {
            return true;
        }
        const render::VisualizationMode Before = Tuning.GetParams().VisualizationMode;
        std::string PatchError;
        if (!Tuning.PatchFromJson(core::Json{{"visualization_mode", Params["visualization_mode"]}}, PatchError)) {
            OutError = std::format("visualization_mode: {} (modes: {})", PatchError, ListModeNames());
            return false;
        }
        Previous = Before;
        Active = true;
        return true;
    }

private:
    static std::string ListModeNames() {
        std::string Names;
        if (const core::FieldDescriptor* Field =
                runtime::RenderTuningParams::DescribeType().FindField("visualization_mode")) {
            for (const core::EnumEntry& Option : Field->EnumOptions) {
                Names += Names.empty() ? Option.Name : ", " + Option.Name;
            }
        }
        return Names;
    }

    runtime::RenderTuningStore& Tuning;
    render::VisualizationMode Previous = render::VisualizationMode::Lit;
    bool Active = false;
};

}  // namespace

bool AgentDispatcher::HandleRenderCapture(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    if (!TargetRuntime.IsGraphicsActive()) {
        OutError = "GPU rendering is inactive on this Runtime instance (start with --render or --window)";
        return false;
    }

    ScopedVisualizationMode CaptureMode(TargetRuntime.GetRenderTuning());
    if (!CaptureMode.Apply(Params, OutError)) {
        return false;
    }

    render::ImageRgba8 Captured{};
    if (!TargetRuntime.RenderAndCaptureOffscreen(Captured) || !Captured.IsValid()) {
        OutError = "Failed to render and read back offscreen RGBA8 frame";
        return false;
    }

    // Compute quick visual sanity telemetry (non-background pixels & mean luminance).
    u64 NonBackgroundPixels = 0;
    f64 LumaSum = 0.0;
    const usize PixelCount = static_cast<usize>(Captured.Width) * Captured.Height;
    for (usize Px = 0; Px < PixelCount; ++Px) {
        const u8 R = Captured.Pixels[Px * 4 + 0];
        const u8 G = Captured.Pixels[Px * 4 + 1];
        const u8 B = Captured.Pixels[Px * 4 + 2];
        // Clear color is roughly (13, 18, 28)
        if (std::abs(static_cast<i32>(R) - 13) > 4 || std::abs(static_cast<i32>(G) - 18) > 4 ||
            std::abs(static_cast<i32>(B) - 28) > 4) {
            ++NonBackgroundPixels;
        }
        const f64 Luma =
            (0.2126 * static_cast<f64>(R) + 0.7152 * static_cast<f64>(G) + 0.0722 * static_cast<f64>(B)) / 255.0;
        LumaSum += Luma;
    }

    const u32 CenterX = Captured.Width / 2u;
    const u32 CenterY = Captured.Height / 2u;
    const usize CenterOffset = (static_cast<usize>(CenterY) * Captured.Width + CenterX) * 4ULL;
    const core::Json CenterRgba = core::Json::MakeArray({
        Captured.Pixels[CenterOffset + 0],
        Captured.Pixels[CenterOffset + 1],
        Captured.Pixels[CenterOffset + 2],
        Captured.Pixels[CenterOffset + 3],
    });

    // Reproduction info (scene, camera, tick, Tuning, build) inside the PNG for capture_read / capture_restore.
    const std::string CaptureMetadataText = core::ToCanonicalJsonText(TargetRuntime.BuildCaptureMetadata());

    std::string ResolvedOutputPath;
    if (Params.Contains("output_path") && Params["output_path"].IsString() &&
        !Params["output_path"].AsString()->empty()) {
        ResolvedOutputPath = ResolveAgentWritePath(TargetRuntime, *Params["output_path"].AsString(), OutError);
        if (ResolvedOutputPath.empty()) {
            return false;
        }
        if (!render::SavePng(ResolvedOutputPath, Captured, CaptureMetadataText)) {
            OutError = std::format("Failed to save PNG to '{}'", *Params["output_path"].AsString());
            return false;
        }
    }

    OutResult = core::Json{
        {"width", Captured.Width},
        {"height", Captured.Height},
        {"output_path", ResolvedOutputPath},
        {"non_background_pixels", NonBackgroundPixels},
        {"mean_luminance", PixelCount > 0 ? (LumaSum / static_cast<f64>(PixelCount)) : 0.0},
        {"center_pixel_rgba", CenterRgba},
        {"visualization_mode", TargetRuntime.GetRenderTuning().ToJson()["render"]["visualization_mode"]},
    };

    if (Params.Contains("golden_path") && Params["golden_path"].IsString() &&
        !Params["golden_path"].AsString()->empty()) {
        const std::string RawGolden = *Params["golden_path"].AsString();
        const std::string GoldenToLoad = ResolveAgentReadPath(TargetRuntime, RawGolden, OutError);
        if (GoldenToLoad.empty()) {
            return false;
        }

        render::ImageRgba8 GoldenImage{};
        if (!render::LoadPng(GoldenToLoad, GoldenImage)) {
            OutError = std::format("Failed to load golden reference PNG '{}'", RawGolden);
            return false;
        }

        render::GoldenDiffThresholds Thresholds{};
        if (!ReadOptionalF64(Params, "max_rmse", Thresholds.MaxRmse, Thresholds.MaxRmse, OutError) ||
            !ReadOptionalF64(Params, "min_ssim", Thresholds.MinSsim, Thresholds.MinSsim, OutError)) {
            return false;
        }

        render::ImageRgba8 Heatmap{};
        const bool WantDiffImage = Params.Contains("diff_output_path") && Params["diff_output_path"].IsString() &&
            !Params["diff_output_path"].AsString()->empty();
        std::string DiffPath;
        if (WantDiffImage) {
            DiffPath = ResolveAgentWritePath(TargetRuntime, *Params["diff_output_path"].AsString(), OutError);
            if (DiffPath.empty()) {
                return false;
            }
        }
        const render::ImageDiffResult Diff =
            render::CompareGoldenImage(Captured, GoldenImage, Thresholds, WantDiffImage ? &Heatmap : nullptr);

        if (WantDiffImage && Heatmap.IsValid()) {
            if (!render::SavePng(DiffPath, Heatmap)) {
                OutError = std::format("Failed to write the golden diff image '{}'", DiffPath);
                return false;
            }
            OutResult["diff_output_path"] = DiffPath;
        }
        OutResult["golden_diff"] = Diff.ToJson();
    }

    bool IncludeBase64 = false;
    if (!ReadOptionalBool(Params, "include_base64", false, IncludeBase64, OutError)) {
        return false;
    }
    if (IncludeBase64) {
        std::vector<u8> PngBytes;
        if (!render::EncodePng(Captured, CaptureMetadataText, PngBytes)) {
            OutError = "Failed to encode the capture as PNG for include_base64";
            return false;
        }
        OutResult["png_base64"] = EncodeBase64(PngBytes);
    }

    return true;
}

bool AgentDispatcher::HandleCaptureRead(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    core::Json Metadata;
    if (!ReadCaptureMetadataParam(Params, Metadata, OutError)) {
        return false;
    }
    OutResult = core::Json{{"metadata", std::move(Metadata)}};
    return true;
}

bool AgentDispatcher::HandleCaptureRestore(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    core::Json Metadata;
    if (!ReadCaptureMetadataParam(Params, Metadata, OutError)) {
        return false;
    }
    bool LoadScene = true;
    if (!ReadOptionalBool(Params, "load_scene", true, LoadScene, OutError)) {
        return false;
    }

    std::string ScenePath;
    if (Metadata.Contains("scene") && Metadata["scene"].IsString()) {
        ScenePath = *Metadata["scene"].AsString();
    }
    bool SceneLoaded = false;
    if (LoadScene && !ScenePath.empty()) {
        if (ResolveAgentReadPath(TargetRuntime, ScenePath, OutError).empty()) {
            OutError += "; pass load_scene=false to restore onto the scene that is already loaded";
            return false;
        }
        if (!TargetRuntime.LoadScene(ScenePath, OutError)) {
            return false;
        }
        SceneLoaded = true;
    }

    core::Json Applied;
    if (!TargetRuntime.ApplyCaptureView(Metadata, Applied, OutError)) {
        return false;
    }

    const core::BuildInfo Build = core::GetBuildInfo();
    std::string CapturedCommit;
    std::string CapturedConfig;
    if (Metadata.Contains("build") && Metadata["build"].IsObject()) {
        const core::Json& BuildJson = Metadata["build"];
        if (BuildJson.Contains("commit") && BuildJson["commit"].IsString()) {
            CapturedCommit = *BuildJson["commit"].AsString();
        }
        if (BuildJson.Contains("config") && BuildJson["config"].IsString()) {
            CapturedConfig = *BuildJson["config"].AsString();
        }
    }
    OutResult = std::move(Applied);
    OutResult["scene"] = ScenePath;
    OutResult["scene_loaded"] = SceneLoaded;
    OutResult["captured_build"] = Metadata.Contains("build") ? Metadata["build"] : core::Json(nullptr);
    OutResult["current_build"] = {
        {"commit", Build.Commit},
        {"dirty", Build.Dirty},
        {"config", Build.Config},
    };
    OutResult["same_commit"] = !CapturedCommit.empty() && CapturedCommit == Build.Commit;
    OutResult["same_config"] = !CapturedConfig.empty() && CapturedConfig == Build.Config;
    return true;
}

bool AgentDispatcher::ReadCaptureMetadataParam(
    const core::Json& Params,
    core::Json& OutMetadata,
    std::string& OutError
) {
    if (!Params.Contains("path") || !Params["path"].IsString()) {
        OutError = "missing string parameter 'path' (a capture PNG, e.g. 'captures/<name>.png')";
        return false;
    }
    const auto& Path = *Params["path"].AsString();
    const std::string Physical = ResolveAgentReadPath(TargetRuntime, Path, OutError);
    if (Physical.empty()) {
        return false;
    }
    std::string Text;
    if (!render::ReadPngCaptureMetadata(Physical, Text)) {
        OutError = std::format(
            "'{}' has no '{}' capture metadata (not a PNG, or saved by something other than the engine)",
            Path,
            render::CaptureMetadataPngKey
        );
        return false;
    }
    OutMetadata = core::Json::Parse(Text).value_or(core::Json());
    if (!OutMetadata.IsObject()) {
        OutError = std::format("'{}' capture metadata is not a JSON object", Path);
        return false;
    }
    return true;
}

bool AgentDispatcher::HandlePerformanceSnapshot(
    const core::Json& Params,
    core::Json& OutResult,
    std::string& OutError
) {
    bool ResetPeaks = false;
    if (!ReadOptionalBool(Params, "reset_peaks", false, ResetPeaks, OutError)) {
        return false;
    }
    bool IncludeGpu = true;
    if (!ReadOptionalBool(Params, "gpu", true, IncludeGpu, OutError)) {
        return false;
    }
    OutResult = TargetRuntime.CapturePerformanceSnapshot(ResetPeaks, IncludeGpu);
    return true;
}

}  // namespace plana::agent
