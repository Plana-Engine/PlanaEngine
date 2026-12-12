// Agent capture tools: render_capture, capture_read, capture_restore and perf_inspect.

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/render/GoldenImage.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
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
    explicit ScopedVisualizationMode(runtime::Runtime& InTarget)
        : Target(InTarget) {}
    ScopedVisualizationMode(const ScopedVisualizationMode&) = delete;
    ScopedVisualizationMode& operator=(const ScopedVisualizationMode&) = delete;
    ~ScopedVisualizationMode() {
        if (Active && CurrentMode() != Previous) {
            (void)Target.PatchTuning(render_extract::RenderTuningParams::TuningName, core::Json{{ModeKey, Previous}});
        }
    }

    // Applies Params["visualization_mode"] when present; InvalidData naming the modes for an unknown one.
    [[nodiscard]] core::Result<void> Apply(const core::Json& Params) {
        if (!Params.Contains("visualization_mode")) {
            return {};
        }
        core::Json Before = CurrentMode();
        if (const core::Result<core::Json> Patched = Target.PatchTuning(
                render_extract::RenderTuningParams::TuningName,
                core::Json{{ModeKey, Params["visualization_mode"]}}
            );
            !Patched) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("visualization_mode: {} (modes: {})", Patched.error().Message, ListModeNames())
            );
        }
        Previous = std::move(Before);
        Active = true;
        return {};
    }

private:
    static constexpr std::string_view ModeKey = "visualization_mode";

    [[nodiscard]] core::Json CurrentMode() const {
        return Target.GetWorld().TuningToJson(render_extract::RenderTuningParams::TuningName)[ModeKey];
    }

    static std::string ListModeNames() {
        std::string Names;
        if (const core::FieldDescriptor* Field =
                render_extract::RenderTuningParams::DescribeType().FindField("visualization_mode")) {
            for (const core::EnumEntry& Option : Field->EnumOptions) {
                Names += Names.empty() ? Option.Name : ", " + Option.Name;
            }
        }
        return Names;
    }

    runtime::Runtime& Target;
    core::Json Previous;
    bool Active = false;
};

// Frames ApplyCaptureView runs at most while waiting for seeked timeline clips to finish loading.
constexpr u32 MaxClipWaitFrames = 120;

// Puts a captured view back on the scene that is already loaded: the world tuning resources, timeline times (seeked
// and paused; steps frames until their clips load) and then the camera. Live only: nothing is recorded for
// scene_save. Returns what was restored and warnings for what could not be.
[[nodiscard]] core::Result<core::Json> ApplyCaptureView(runtime::Runtime& TargetRuntime, const core::Json& Metadata) {
    if (!Metadata.IsObject() || !Metadata.Contains("version") || !Metadata["version"].IsInteger()) {
        return core::Fail(core::ErrorCode::InvalidData, "capture metadata must be an object with an integer 'version'");
    }
    if (Metadata["version"].AsI64().value_or(0) != runtime::CaptureMetadataVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "capture metadata version {} is not supported (this build reads {})",
                Metadata["version"].AsI64().value_or(0),
                runtime::CaptureMetadataVersion
            )
        );
    }
    world::World& WorldRef = TargetRuntime.GetWorld();
    std::vector<std::string> Warnings;

    // 1. Game-wide Tuning: every world tuning resource the capture names ("render": tone mapper, visualization mode,
    // auto exposure, anti-aliasing, ...; "animation": LOD distances).
    if (Metadata.Contains("tuning") && Metadata["tuning"].IsObject()) {
        for (const world::TuningSlot& Slot : WorldRef.GetTunings()) {
            const std::string Domain(Slot.Name);
            if (!Metadata["tuning"].Contains(Domain)) {
                continue;
            }
            // A capture from another commit can name fields this build lacks: report it and keep the rest of the view.
            if (const core::Result<core::Json> Patched = TargetRuntime.PatchTuning(Domain, Metadata["tuning"][Domain]);
                !Patched) {
                Warnings.push_back(std::format("{} tuning not restored: {}", Domain, Patched.error().Message));
            }
        }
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
            if (core::Result<void> Applied = WorldRef.ApplyEntityComponentsJson(Target, CameraJson["components"]);
                !Applied) {
                return core::Fail(core::ErrorCode::InvalidData, "camera: " + Applied.error().Message);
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

    return core::Json{
        {"camera_restored", CameraRestored},
        {"camera_uuid", CameraUuid},
        {"timelines_seeked", TimelinesSeeked},
        {"frames_stepped", FramesStepped},
        {"warnings", Warnings},
    };
}

}  // namespace

core::Result<core::Json> AgentDispatcher::HandleRenderCapture(const core::Json& Params) {
    if (!TargetRuntime.IsGraphicsActive()) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "GPU rendering is inactive on this Runtime instance (start with --render or --window)"
        );
    }

    ScopedVisualizationMode CaptureMode(TargetRuntime);
    if (core::Result<void> Applied = CaptureMode.Apply(Params); !Applied) {
        return core::Fail(std::move(Applied).error());
    }

    render::ImageRgba8 Captured{};
    if (!TargetRuntime.RenderAndCaptureOffscreen(Captured) || !Captured.IsValid()) {
        return core::Fail(core::ErrorCode::DeviceLost, "Failed to render and read back offscreen RGBA8 frame");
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
        core::Result<std::string> OutputPath = ResolveAgentWritePath(TargetRuntime, *Params["output_path"].AsString());
        if (!OutputPath) {
            return core::Fail(std::move(OutputPath).error());
        }
        ResolvedOutputPath = std::move(OutputPath).value();
        if (!render::SavePng(ResolvedOutputPath, Captured, CaptureMetadataText)) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("Failed to save PNG to '{}'", *Params["output_path"].AsString())
            );
        }
    }

    core::Json Response{
        {"width", Captured.Width},
        {"height", Captured.Height},
        {"output_path", ResolvedOutputPath},
        {"non_background_pixels", NonBackgroundPixels},
        {"mean_luminance", PixelCount > 0 ? (LumaSum / static_cast<f64>(PixelCount)) : 0.0},
        {"center_pixel_rgba", CenterRgba},
        {"visualization_mode",
         TargetRuntime.GetWorld().TuningToJson(render_extract::RenderTuningParams::TuningName)["visualization_mode"]},
    };

    if (Params.Contains("golden_path") && Params["golden_path"].IsString() &&
        !Params["golden_path"].AsString()->empty()) {
        const std::string RawGolden = *Params["golden_path"].AsString();
        const core::Result<std::string> GoldenToLoad = ResolveAgentReadPath(TargetRuntime, RawGolden);
        if (!GoldenToLoad) {
            return core::Fail(GoldenToLoad.error());
        }

        render::ImageRgba8 GoldenImage{};
        if (!render::LoadPng(*GoldenToLoad, GoldenImage)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("Failed to load golden reference PNG '{}'", RawGolden)
            );
        }

        render::GoldenDiffThresholds Thresholds{};
        AgentParamsReader ThresholdReader(Params);
        Thresholds.MaxRmse = ThresholdReader.ReadF64("max_rmse", Thresholds.MaxRmse);
        Thresholds.MinSsim = ThresholdReader.ReadF64("min_ssim", Thresholds.MinSsim);
        if (core::Result<void> Read = ThresholdReader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }

        render::ImageRgba8 Heatmap{};
        const bool WantDiffImage = Params.Contains("diff_output_path") && Params["diff_output_path"].IsString() &&
            !Params["diff_output_path"].AsString()->empty();
        std::string DiffPath;
        if (WantDiffImage) {
            core::Result<std::string> ResolvedDiffPath =
                ResolveAgentWritePath(TargetRuntime, *Params["diff_output_path"].AsString());
            if (!ResolvedDiffPath) {
                return core::Fail(std::move(ResolvedDiffPath).error());
            }
            DiffPath = std::move(ResolvedDiffPath).value();
        }
        const render::ImageDiffResult Diff =
            render::CompareGoldenImage(Captured, GoldenImage, Thresholds, WantDiffImage ? &Heatmap : nullptr);

        if (WantDiffImage && Heatmap.IsValid()) {
            if (!render::SavePng(DiffPath, Heatmap)) {
                return core::Fail(
                    core::ErrorCode::IoFailed,
                    std::format("Failed to write the golden diff image '{}'", DiffPath)
                );
            }
            Response["diff_output_path"] = DiffPath;
        }
        Response["golden_diff"] = Diff.ToJson();
    }

    AgentParamsReader Reader(Params);
    const bool IncludeBase64 = Reader.ReadBool("include_base64", false);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (IncludeBase64) {
        std::vector<u8> PngBytes;
        if (!render::EncodePng(Captured, CaptureMetadataText, PngBytes)) {
            return core::Fail(core::ErrorCode::InvalidData, "Failed to encode the capture as PNG for include_base64");
        }
        Response["png_base64"] = EncodeBase64(PngBytes);
    }

    return Response;
}

core::Result<core::Json> AgentDispatcher::HandleCaptureRead(const core::Json& Params) {
    core::Result<core::Json> Metadata = ReadCaptureMetadataParam(Params);
    if (!Metadata) {
        return core::Fail(std::move(Metadata).error());
    }
    return core::Json{{"metadata", std::move(Metadata).value()}};
}

core::Result<core::Json> AgentDispatcher::HandleCaptureRestore(const core::Json& Params) {
    core::Result<core::Json> ReadMetadata = ReadCaptureMetadataParam(Params);
    if (!ReadMetadata) {
        return core::Fail(std::move(ReadMetadata).error());
    }
    const core::Json Metadata = std::move(ReadMetadata).value();
    AgentParamsReader Reader(Params);
    const bool LoadScene = Reader.ReadBool("load_scene", true);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    std::string ScenePath;
    if (Metadata.Contains("scene") && Metadata["scene"].IsString()) {
        ScenePath = *Metadata["scene"].AsString();
    }
    bool SceneLoaded = false;
    if (LoadScene && !ScenePath.empty()) {
        if (const core::Result<std::string> Physical = ResolveAgentReadPath(TargetRuntime, ScenePath); !Physical) {
            return core::Fail(
                Physical.error().Code,
                Physical.error().Message + "; pass load_scene=false to restore onto the scene that is already loaded"
            );
        }
        if (core::Result<void> Loaded = TargetRuntime.LoadScene(ScenePath); !Loaded) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Loaded).error().Message);
        }
        SceneLoaded = true;
    }

    core::Result<core::Json> Applied = ApplyCaptureView(TargetRuntime, Metadata);
    if (!Applied) {
        return core::Fail(std::move(Applied).error());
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
    core::Json Response = std::move(Applied).value();
    Response["scene"] = ScenePath;
    Response["scene_loaded"] = SceneLoaded;
    Response["captured_build"] = Metadata.Contains("build") ? Metadata["build"] : core::Json(nullptr);
    Response["current_build"] = {
        {"commit", Build.Commit},
        {"dirty", Build.Dirty},
        {"config", Build.Config},
    };
    Response["same_commit"] = !CapturedCommit.empty() && CapturedCommit == Build.Commit;
    Response["same_config"] = !CapturedConfig.empty() && CapturedConfig == Build.Config;
    // Tick numbers and simulated time of the capture only line up with this run at the same tick rate.
    Response["same_tick_rate"] = Metadata["fixed_tick_hz"].AsU64() == TargetRuntime.GetConfig().Project.FixedTickHz;
    return Response;
}

core::Result<core::Json> AgentDispatcher::ReadCaptureMetadataParam(const core::Json& Params) {
    if (!Params.Contains("path") || !Params["path"].IsString()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "missing string parameter 'path' (a capture PNG, e.g. 'captures/<name>.png')"
        );
    }
    const auto& Path = *Params["path"].AsString();
    const core::Result<std::string> Physical = ResolveAgentReadPath(TargetRuntime, Path);
    if (!Physical) {
        return core::Fail(Physical.error());
    }
    std::string Text;
    if (!render::ReadPngCaptureMetadata(*Physical, Text)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "'{}' has no '{}' capture metadata (not a PNG, or saved by something other than the engine)",
                Path,
                render::CaptureMetadataPngKey
            )
        );
    }
    core::Json Metadata = core::Json::Parse(Text).value_or(core::Json());
    if (!Metadata.IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' capture metadata is not a JSON object", Path)
        );
    }
    return Metadata;
}

core::Result<core::Json> AgentDispatcher::HandlePerformanceSnapshot(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const bool ResetPeaks = Reader.ReadBool("reset_peaks", false);
    const bool IncludeGpu = Reader.ReadBool("gpu", true);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return TargetRuntime.CapturePerformanceSnapshot(ResetPeaks, IncludeGpu);
}

}  // namespace plana::agent
