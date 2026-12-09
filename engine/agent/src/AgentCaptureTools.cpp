// Agent capture tools: render_capture, capture_read, capture_restore and perf_inspect.

#include <algorithm>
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
#include "plana/core/Uuid.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/EngineTuningStore.h"
#include "plana/world/TimelineComponent.h"
#include "plana/world/World.h"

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

// Frames ApplyCaptureView runs at most while waiting for seeked timeline clips to finish loading.
constexpr u32 MaxClipWaitFrames = 120;

// Puts a captured view back on the scene that is already loaded: "engine" / "render" Tuning, timeline times (seeked
// and paused; steps frames until their clips load) and then the camera. Live only: nothing is recorded for
// scene_save. OutResult lists what was restored and warnings for what could not be.
[[nodiscard]] bool ApplyCaptureView(
    runtime::Runtime& TargetRuntime,
    const core::Json& Metadata,
    core::Json& OutResult,
    std::string& OutError
) {
    if (!Metadata.IsObject() || !Metadata.Contains("version") || !Metadata["version"].IsInteger()) {
        OutError = "capture metadata must be an object with an integer 'version'";
        return false;
    }
    if (Metadata["version"].AsI64().value_or(0) != runtime::CaptureMetadataVersion) {
        OutError = std::format(
            "capture metadata version {} is not supported (this build reads {})",
            Metadata["version"].AsI64().value_or(0),
            runtime::CaptureMetadataVersion
        );
        return false;
    }
    world::World& WorldRef = TargetRuntime.GetWorld();
    std::vector<std::string> Warnings;

    // 1. Engine-wide Tuning: "engine" (simulation speed, free camera) and "render" (tone mapper, visualization mode,
    // auto exposure, anti-aliasing, ...).
    if (Metadata.Contains("tuning") && Metadata["tuning"].IsObject()) {
        const auto RestoreDomain = [&](const std::string& Domain, auto& Store) {
            if (!Metadata["tuning"].Contains(Domain)) {
                return;
            }
            // A capture from another commit can name fields this build lacks: report it and keep the rest of the view.
            std::string TuningError;
            if (!Store.PatchFromJson(Metadata["tuning"][Domain], TuningError)) {
                Warnings.push_back(std::format("{} tuning not restored: {}", Domain, TuningError));
            }
        };
        RestoreDomain(std::string{world::EngineTuningParams::DomainKey()}, TargetRuntime.GetEngineTuning());
        RestoreDomain(std::string{runtime::RenderTuningParams::DomainKey()}, TargetRuntime.GetRenderTuning());
    }

    // 2. Timelines: seek to the captured time and hold there (paused), so the pose matches the picture.
    u32 TimelinesSeeked = 0;
    std::vector<world::EntityId> WaitForClips;
    if (Metadata.Contains("timelines") && Metadata["timelines"].IsArray()) {
        for (const core::Json& Entry : Metadata["timelines"].Elements()) {
            core::Uuid Id{};
            if (!Entry.IsObject() || !Entry.Contains("uuid") || !Entry["uuid"].IsString() ||
                !core::Uuid::TryParse(*Entry["uuid"].AsString(), Id) || !Entry.Contains("time_sec") ||
                !Entry["time_sec"].IsNumber()) {
                Warnings.emplace_back("skipped a malformed timelines entry");
                continue;
            }
            const world::EntityId Entity = WorldRef.FindEntityByUuid(Id);
            auto* Timeline = WorldRef.TryGet<world::TimelineComponent>(Entity);
            if (Timeline == nullptr) {
                Warnings.push_back(std::format("timeline {} is not in the loaded scene", Id.ToString()));
                continue;
            }
            WorldRef.SendRequest(
                world::TimelineSeekRequest{
                    .Target = WorldRef.MakeRef(Entity),
                    .TimeSec = std::max(0.0f, Entry["time_sec"].AsF32().value_or(0.0f)),
                }
            );
            Timeline->Playing = false;
            ++TimelinesSeeked;
            if (!Timeline->ClipPath.empty() || !Timeline->CameraClipPath.empty()) {
                WaitForClips.push_back(Entity);
            }
        }
    }
    u32 FramesStepped = 0;
    if (TimelinesSeeked > 0) {
        // A seek applies on the next tick (a paused simulation still runs it, with zero dt). Keep stepping (bounded)
        // until the clips that pose the scene have loaded.
        while (FramesStepped < MaxClipWaitFrames && TargetRuntime.StepFrame()) {
            ++FramesStepped;
            bool AllReady = true;
            for (const world::EntityId Entity : WaitForClips) {
                const auto* TimelineRun = WorldRef.TryGet<world::TimelineRuntimeComponent>(Entity);
                AllReady = AllReady && (TimelineRun == nullptr || TimelineRun->ClipReady);
            }
            if (AllReady) {
                break;
            }
        }
    }

    // 3. Camera last, so a timeline camera clip cannot move it again before the next capture.
    bool CameraRestored = false;
    std::string CameraUuid;
    if (Metadata.Contains("camera") && Metadata["camera"].IsObject()) {
        const core::Json& CameraJson = Metadata["camera"];
        world::EntityId Target{};
        core::Uuid Id{};
        if (CameraJson.Contains("uuid") && CameraJson["uuid"].IsString() &&
            core::Uuid::TryParse(*CameraJson["uuid"].AsString(), Id)) {
            Target = WorldRef.FindEntityByUuid(Id);
        }
        if (!WorldRef.IsAlive(Target) || WorldRef.TryGet<world::CameraComponent>(Target) == nullptr) {
            Target = world::ActiveCameraOf(WorldRef);
            Warnings.emplace_back("captured camera is not in the loaded scene; moved the active camera instead");
        }
        if (!WorldRef.IsAlive(Target)) {
            Warnings.emplace_back("the loaded scene has no camera; camera not restored");
        } else if (CameraJson.Contains("components") && CameraJson["components"].IsObject()) {
            // Not recorded in GetSceneEdits(): a restored view is live state that scene_save never writes.
            if (!WorldRef.ValidateEntityComponentsJson(Target, CameraJson["components"], OutError) ||
                !WorldRef.ApplyEntityComponentsJson(Target, CameraJson["components"], OutError)) {
                OutError = "camera: " + OutError;
                return false;
            }
            CameraRestored = true;
            CameraUuid = WorldRef.GetUuid(Target).ToString();
        }
    }

    if (Metadata.Contains("unsaved_scene_edit_entities") && Metadata["unsaved_scene_edit_entities"].IsNumber() &&
        Metadata["unsaved_scene_edit_entities"].AsU64().value_or(0) > 0) {
        Warnings.emplace_back("the capture had unsaved scene edits that the scene file does not hold");
    }
    if (Metadata.Contains("material_overrides") && Metadata["material_overrides"].IsNumber() &&
        Metadata["material_overrides"].AsU64().value_or(0) > 0) {
        Warnings.emplace_back("the capture had live material overrides (material_patch) that are not restored");
    }

    OutResult = core::Json{
        {"camera_restored", CameraRestored},
        {"camera_uuid", CameraUuid},
        {"timelines_seeked", TimelinesSeeked},
        {"frames_stepped", FramesStepped},
        {"warnings", Warnings},
    };
    return true;
}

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
    if (!ApplyCaptureView(TargetRuntime, Metadata, Applied, OutError)) {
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
