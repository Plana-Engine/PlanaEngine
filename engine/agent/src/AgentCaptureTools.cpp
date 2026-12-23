#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "ImageSheet.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/core/AsciiText.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/EntityBounds.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SequencePlayer.h"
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

    [[nodiscard]] core::Result<void> Apply(const std::optional<std::string>& Mode) {
        if (!Mode.has_value()) {
            return {};
        }
        core::Json Before = CurrentMode();
        if (const core::Result<core::Json> Patched =
                Target.PatchTuning(render_extract::RenderTuningParams::TuningName, core::Json{{ModeKey, *Mode}});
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
        return Target.GetWorld().TuningToJson(
            render_extract::RenderTuningParams::TuningName,
            core::FieldFilter::Saved
        )[ModeKey];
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

constexpr u32 MaxClipWaitFrames = 120;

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

    if (Metadata.Contains("tuning") && Metadata["tuning"].IsObject()) {
        for (const world::TuningSlot& Slot : WorldRef.GetTunings()) {
            const std::string Domain(Slot.Name);
            if (!Metadata["tuning"].Contains(Domain)) {
                continue;
            }
            if (const core::Result<core::Json> Patched = TargetRuntime.PatchTuning(Domain, Metadata["tuning"][Domain]);
                !Patched) {
                Warnings.push_back(std::format("{} tuning not restored: {}", Domain, Patched.error().Message));
            }
        }
    }

    u32 SequencesSeeked = 0;
    std::vector<world::EntityId> WaitForClips;
    if (Metadata.Contains("sequences") && Metadata["sequences"].IsArray()) {
        for (const core::Json& Entry : Metadata["sequences"].Elements()) {
            core::Uuid Id{};
            if (!Entry.IsObject() || !Entry.Contains("uuid") || !Entry["uuid"].IsString() ||
                !core::Uuid::TryParse(*Entry["uuid"].AsString(), Id) || !Entry.Contains("time_sec") ||
                !Entry["time_sec"].IsNumber()) {
                Warnings.emplace_back("skipped a malformed sequences entry");
                continue;
            }
            const world::EntityId Entity = WorldRef.FindEntityByUuid(Id);
            if (WorldRef.TryGet<world::SequencePlayerComponent>(Entity) == nullptr) {
                Warnings.push_back(std::format("sequence player {} is not in the loaded scene", Id.ToString()));
                continue;
            }
            WorldRef.SendRequest(
                world::SequencePlayRequest{
                    .Target = WorldRef.MakeRef(Entity),
                    .TimeSec = std::max(0.0f, Entry["time_sec"].AsF32().value_or(0.0f)),
                    .Paused = true,
                }
            );
            ++SequencesSeeked;
            WaitForClips.push_back(Entity);
        }
    }
    u32 FramesStepped = 0;
    if (SequencesSeeked > 0) {
        while (FramesStepped < MaxClipWaitFrames && TargetRuntime.StepFrame()) {
            ++FramesStepped;
            bool AllReady = true;
            for (const world::EntityId Entity : WaitForClips) {
                const auto* Run = WorldRef.TryGet<world::SequencePlayerRuntimeComponent>(Entity);
                AllReady = AllReady && (Run == nullptr || Run->ClipsReady);
            }
            if (AllReady) {
                break;
            }
        }
    }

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
            if (core::Result<void> Applied =
                    TargetRuntime.EditEntityComponents(Target, CameraJson["components"], core::FieldFilter::All);
                !Applied) {
                return core::Fail(core::ErrorCode::InvalidData, "camera: " + Applied.error().Message);
            }
            CameraRestored = true;
            CameraUuid = WorldRef.GetUuid(Target).ToString();
        }
    }

    if (Metadata.Contains("view")) {
        Warnings.push_back(
            "captured from a chosen view, not the camera; pass this view to render_capture: " +
            core::ToCompactJsonText(Metadata["view"])
        );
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
        {"sequences_seeked", SequencesSeeked},
        {"frames_stepped", FramesStepped},
        {"warnings", Warnings},
    };
}

[[nodiscard]] core::Result<world::TransformComponent> MakeViewPose(const CaptureViewParams& View) {
    constexpr f64 MinLookDistanceM = 1e-3;
    if (glm::length(View.LookAt.OffsetFrom(View.Position)) < MinLookDistanceM) {
        return core::Fail(core::ErrorCode::InvalidData, "view: 'position' and 'look_at' are the same point");
    }
    world::TransformComponent Pose{.Position = View.Position};
    Pose.SetLookAt(View.LookAt);
    return Pose;
}

[[nodiscard]] core::Result<void> RenderCaptureImage(
    runtime::Runtime& TargetRuntime,
    const std::optional<CaptureViewParams>& View,
    render::ImageRgba8& OutImage
) {
    bool Rendered = false;
    if (View.has_value()) {
        const core::Result<world::TransformComponent> Pose = MakeViewPose(*View);
        if (!Pose) {
            return core::Fail(Pose.error());
        }
        Rendered = TargetRuntime.RenderAndCaptureFromView(OutImage, *Pose);
    } else {
        Rendered = TargetRuntime.RenderAndCaptureSettled(OutImage);
    }
    if (!Rendered || !OutImage.IsValid()) {
        return core::Fail(core::ErrorCode::DeviceLost, "Failed to render and read back offscreen RGBA8 frame");
    }
    return {};
}

class ScopedHiddenCameraMarkers final {
public:
    explicit ScopedHiddenCameraMarkers(world::World& Target)
        : DebugDraw(*Target.TryGetResource<world::DebugDrawParams>())
        , Previous(DebugDraw.Cameras) {
        DebugDraw.Cameras = false;
    }
    ScopedHiddenCameraMarkers(const ScopedHiddenCameraMarkers&) = delete;
    ScopedHiddenCameraMarkers& operator=(const ScopedHiddenCameraMarkers&) = delete;
    ~ScopedHiddenCameraMarkers() {
        DebugDraw.Cameras = Previous;
    }

private:
    world::DebugDrawParams& DebugDraw;
    bool Previous;
};

struct TurnaroundView {
    std::string_view Name;
    // From the subject toward the camera, in the subject's own axes (it faces -Z, its right is +X).
    core::Vec3 Side;
};

constexpr u32 TurnaroundColumns = 3;
constexpr std::array<TurnaroundView, 6> TurnaroundViews{{
    {.Name = "quarter", .Side = {0.55f, 0.45f, -1.0f}},
    {.Name = "front", .Side = {0.0f, 0.1f, -1.0f}},
    {.Name = "right", .Side = {1.0f, 0.1f, 0.0f}},
    {.Name = "back", .Side = {0.0f, 0.1f, 1.0f}},
    {.Name = "left", .Side = {-1.0f, 0.1f, 0.0f}},
    {.Name = "top", .Side = {0.0f, 1.0f, -0.01f}},
}};
constexpr u32 MaxTurnaroundCellPixels = 512;
constexpr f64 MaxRecordSec = 30.0;

// The middle square of Source.
void DrawTurnaroundCell(const render::ImageRgba8& Source, u32 CellPixels, u32 Index, render::ImageRgba8& Sheet) {
    const u32 Square = std::min(Source.Width, Source.Height);
    DrawSheetCell(
        Source,
        {
            .Left = (Source.Width - Square) / 2u,
            .Top = (Source.Height - Square) / 2u,
            .Width = Square,
            .Height = Square,
        },
        Sheet,
        {
            .Left = (Index % TurnaroundColumns) * CellPixels,
            .Top = (Index / TurnaroundColumns) * CellPixels,
            .Width = CellPixels,
            .Height = CellPixels,
        }
    );
}

[[nodiscard]] core::Quat HeadingOf(const world::World& Source, world::EntityId Entity) {
    const auto* const Global = Source.TryGet<world::GlobalTransformComponent>(Entity);
    if (Global == nullptr) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const core::Vec3 Forward = Global->Rotation * core::Axis::Forward;
    return glm::angleAxis(std::atan2(-Forward.x, -Forward.z), core::Axis::Up);
}

[[nodiscard]] core::Result<world::EntityId> FindTurnaroundSubject(
    const runtime::Runtime& TargetRuntime,
    const std::string& UuidText
) {
    if (UuidText.empty()) {
        const world::EntityId Root = TargetRuntime.FindOpenPrefabRoot();
        if (!Root.IsValid()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                "'uuid' of the entity to look at is required while a scene, not a prefab, is loaded"
            );
        }
        return Root;
    }
    core::Uuid Id{};
    if (!core::Uuid::TryParse(UuidText, Id)) {
        return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected 8-4-4-4-12 hex)");
    }
    const world::EntityId Entity = TargetRuntime.GetWorld().FindEntityByUuid(Id);
    if (!Entity.IsValid()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no entity has uuid {}", UuidText));
    }
    return Entity;
}

}  // namespace

const core::TypeDescriptor& RenderTurnaroundParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RenderTurnaroundParams>()
            .Field("OutputPath", &RenderTurnaroundParams::OutputPath)
            .Required()
            .Describe("PNG to write, e.g. 'capture/<name>.png'")
            .Field("Uuid", &RenderTurnaroundParams::Uuid)
            .Describe("The entity to look at, with its children; empty is the open prefab")
            .Field("VisualizationMode", &RenderTurnaroundParams::VisualizationMode)
            .Describe("As in render_capture, e.g. WorldNormal or Roughness")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RenderRecordParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RenderRecordParams>()
            .Field("OutputPath", &RenderRecordParams::OutputPath)
            .Required()
            .Describe(
                "'capture/<name>.png' for the sheet of stills alone, 'capture/<name>.mp4' for a video too (its sheet "
                "is <name>.png beside it)"
            )
            .Field("DurationSec", &RenderRecordParams::DurationSec)
            .Range(0.01, MaxRecordSec)
            .Field("FramesPerSec", &RenderRecordParams::FramesPerSec)
            .Range(10.0, 60.0)
            .Field("Stills", &RenderRecordParams::Stills)
            .Range(1.0, 16.0)
            .Describe("Images on the sheet, spread evenly over the time, left to right and then down")
            .Field("View", &RenderRecordParams::View)
            .Describe("Look from here for the whole recording (default: what the viewport shows)")
            .Field("Queue", &RenderRecordParams::Queue)
            .Describe("Return at once and let the running engine's next frames record")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CaptureViewParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<CaptureViewParams>()
                                                       .Field("Position", &CaptureViewParams::Position)
                                                       .Required()
                                                       .Describe("World position to look from")
                                                       .Field("LookAt", &CaptureViewParams::LookAt)
                                                       .Required()
                                                       .Describe("World position at the center of the image")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& RenderCaptureParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RenderCaptureParams>()
            .Field("OutputPath", &RenderCaptureParams::OutputPath)
            .Describe("PNG to write, e.g. 'capture/<name>.png'")
            .Field("GoldenPath", &RenderCaptureParams::GoldenPath)
            .Describe("Reference PNG to compare against")
            .Field("DiffOutputPath", &RenderCaptureParams::DiffOutputPath)
            .Field("MaxRmse", &RenderCaptureParams::MaxRmse)
            .Field("MinSsim", &RenderCaptureParams::MinSsim)
            .Field("IncludeBase64", &RenderCaptureParams::IncludeBase64)
            .Field("VisualizationMode", &RenderCaptureParams::VisualizationMode)
            .Field("View", &RenderCaptureParams::View)
            .Describe(
                "Take this one capture from here without moving any camera (default: the active camera). Leaves out "
                "the "
                "game's UI and depth of field; the field of view stays the active camera's"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CaptureReadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<CaptureReadParams>()
                                                       .Field("Path", &CaptureReadParams::Path)
                                                       .Required()
                                                       .Describe("A capture PNG, e.g. 'capture/<name>.png'")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& CaptureRestoreParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<CaptureRestoreParams>()
                                                       .Field("Path", &CaptureRestoreParams::Path)
                                                       .Required()
                                                       .Describe("A capture PNG, e.g. 'capture/<name>.png'")
                                                       .Field("LoadScene", &CaptureRestoreParams::LoadScene)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& PerformanceInspectParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<PerformanceInspectParams>()
                                                       .Field("ResetPeaks", &PerformanceInspectParams::ResetPeaks)
                                                       .Field("TopSystems", &PerformanceInspectParams::TopSystems)
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleRenderCapture(const RenderCaptureParams& Params) {
    if (!TargetRuntime.IsGraphicsActive()) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "GPU rendering is inactive on this Runtime instance (start with --render or --window)"
        );
    }

    ScopedVisualizationMode CaptureMode(TargetRuntime);
    if (core::Result<void> Applied = CaptureMode.Apply(Params.VisualizationMode); !Applied) {
        return core::Fail(std::move(Applied).error());
    }

    render::ImageRgba8 Captured{};
    if (core::Result<void> Rendered = RenderCaptureImage(TargetRuntime, Params.View, Captured); !Rendered) {
        return core::Fail(std::move(Rendered).error());
    }

    u64 NonBackgroundPixels = 0;
    f64 LumaSum = 0.0;
    const usize PixelCount = static_cast<usize>(Captured.Width) * Captured.Height;
    for (usize Px = 0; Px < PixelCount; ++Px) {
        const u8 R = Captured.Pixels[Px * 4 + 0];
        const u8 G = Captured.Pixels[Px * 4 + 1];
        const u8 B = Captured.Pixels[Px * 4 + 2];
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

    core::Json Metadata = TargetRuntime.BuildCaptureMetadata();
    if (Params.View.has_value()) {
        Metadata["view"] = {
            {"position", core::FieldCodec<core::WorldPosition64>::ToJson(Params.View->Position)},
            {"look_at", core::FieldCodec<core::WorldPosition64>::ToJson(Params.View->LookAt)},
        };
    }
    const std::string CaptureMetadataText = core::ToCanonicalJsonText(Metadata);

    std::string ResolvedOutputPath;
    if (!Params.OutputPath.empty()) {
        core::Result<std::string> OutputPath = ResolveAgentCapturePngPath(TargetRuntime, Params.OutputPath);
        if (!OutputPath) {
            return core::Fail(std::move(OutputPath).error());
        }
        ResolvedOutputPath = std::move(OutputPath).value();
        if (core::Result<void> Saved = render::SavePng(ResolvedOutputPath, Captured, CaptureMetadataText); !Saved) {
            return core::Fail(std::move(Saved).error());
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
         TargetRuntime.GetWorld().TuningToJson(
             render_extract::RenderTuningParams::TuningName,
             core::FieldFilter::Saved
         )["visualization_mode"]},
    };

    if (!Params.GoldenPath.empty()) {
        const core::Result<std::string> GoldenToLoad = ResolveAgentReadPath(TargetRuntime, Params.GoldenPath);
        if (!GoldenToLoad) {
            return core::Fail(GoldenToLoad.error());
        }

        core::Result<render::ImageRgba8> LoadedGolden = render::LoadPng(*GoldenToLoad);
        if (!LoadedGolden) {
            return core::Fail(std::move(LoadedGolden).error().WithContext("golden reference"));
        }
        const render::ImageRgba8& GoldenImage = *LoadedGolden;

        render::GoldenDiffThresholds Thresholds{};
        Thresholds.MaxRmse = Params.MaxRmse.value_or(Thresholds.MaxRmse);
        Thresholds.MinSsim = Params.MinSsim.value_or(Thresholds.MinSsim);

        render::ImageRgba8 Heatmap{};
        const bool WantDiffImage = !Params.DiffOutputPath.empty();
        std::string DiffPath;
        if (WantDiffImage) {
            core::Result<std::string> ResolvedDiffPath =
                ResolveAgentCapturePngPath(TargetRuntime, Params.DiffOutputPath);
            if (!ResolvedDiffPath) {
                return core::Fail(std::move(ResolvedDiffPath).error());
            }
            DiffPath = std::move(ResolvedDiffPath).value();
        }
        const render::ImageDiffResult Diff =
            render::CompareGoldenImage(Captured, GoldenImage, Thresholds, WantDiffImage ? &Heatmap : nullptr);

        if (WantDiffImage && Heatmap.IsValid()) {
            if (core::Result<void> Saved = render::SavePng(DiffPath, Heatmap); !Saved) {
                return core::Fail(std::move(Saved).error().WithContext("golden diff image"));
            }
            Response["diff_output_path"] = DiffPath;
        }
        Response["golden_diff"] = Diff.ToJson();
    }

    if (Params.IncludeBase64) {
        const core::Result<std::vector<u8>> PngBytes = render::EncodePng(Captured, CaptureMetadataText);
        if (!PngBytes) {
            return core::Fail(PngBytes.error().WithContext("include_base64"));
        }
        Response["png_base64"] = EncodeBase64(*PngBytes);
    }

    return Response;
}

core::Result<core::Json> EditorCommandRegistry::HandleRenderTurnaround(const RenderTurnaroundParams& Params) {
    if (!TargetRuntime.IsGraphicsActive()) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "GPU rendering is inactive on this Runtime instance (start with --render or --window)"
        );
    }
    const core::Result<world::EntityId> Subject = FindTurnaroundSubject(TargetRuntime, Params.Uuid);
    if (!Subject) {
        return core::Fail(Subject.error());
    }
    const core::Result<std::string> OutputPath = ResolveAgentCapturePngPath(TargetRuntime, Params.OutputPath);
    if (!OutputPath) {
        return core::Fail(OutputPath.error());
    }
    world::World& WorldRef = TargetRuntime.GetWorld();
    const std::vector<world::EntityId> Parts = WorldRef.CollectWithDescendants(*Subject);
    const std::optional<runtime::EntityBounds> Bounds =
        runtime::MeasureEntityBounds(WorldRef, TargetRuntime.GetAssetManager(), Parts);
    if (!Bounds.has_value()) {
        return core::Fail(core::ErrorCode::Refused, "the entity has no Transform, so there is nothing to look at");
    }
    const auto* const Projection =
        WorldRef.TryGet<world::ProjectionComponent>(world::SelectActiveCamera(WorldRef).Entity);
    if (Projection != nullptr && Projection->Kind != world::ProjectionKind::Perspective) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "render_turnaround needs a perspective active camera; this scene's is orthographic"
        );
    }
    const core::Degrees FovY = Projection != nullptr ? Projection->FovYDeg : world::ProjectionComponent{}.FovYDeg;
    const core::Quat Heading = HeadingOf(WorldRef, *Subject);

    ScopedVisualizationMode CaptureMode(TargetRuntime);
    if (core::Result<void> Applied = CaptureMode.Apply(Params.VisualizationMode); !Applied) {
        return core::Fail(std::move(Applied).error());
    }
    const ScopedHiddenCameraMarkers HiddenMarkers(WorldRef);
    render::ImageRgba8 Sheet{};
    u32 CellPixels = 0;
    core::Json Views = core::Json::MakeArray();
    for (u32 Index = 0; Index < TurnaroundViews.size(); ++Index) {
        const TurnaroundView& View = TurnaroundViews[Index];
        const world::TransformComponent Pose = runtime::FrameBounds(*Bounds, core::DVec3{Heading * View.Side}, FovY);
        render::ImageRgba8 Image{};
        if (!TargetRuntime.RenderAndCaptureFromView(Image, Pose) || !Image.IsValid()) {
            return core::Fail(core::ErrorCode::DeviceLost, "Failed to render and read back a turnaround view");
        }
        if (Index == 0u) {
            CellPixels = std::min({Image.Width, Image.Height, MaxTurnaroundCellPixels});
            Sheet = MakeBlankSheet(
                CellPixels * TurnaroundColumns,
                CellPixels * static_cast<u32>(TurnaroundViews.size() / TurnaroundColumns)
            );
        }
        DrawTurnaroundCell(Image, CellPixels, Index, Sheet);
        Views.PushBack({
            {"name", View.Name},
            {"column", Index % TurnaroundColumns},
            {"row", Index / TurnaroundColumns},
            {"position", core::FieldCodec<core::WorldPosition64>::ToJson(Pose.Position)},
        });
    }
    if (core::Result<void> Saved =
            render::SavePng(*OutputPath, Sheet, core::ToCanonicalJsonText(TargetRuntime.BuildCaptureMetadata()));
        !Saved) {
        return core::Fail(std::move(Saved).error());
    }
    return core::Json{
        {"output_path", *OutputPath},
        {"width", Sheet.Width},
        {"height", Sheet.Height},
        {"cell_pixels", CellPixels},
        {"views", std::move(Views)},
        {"look_at", core::FieldCodec<core::WorldPosition64>::ToJson(core::WorldPosition64(Bounds->GetCenter()))},
        {"bounds_min", {Bounds->Min.x, Bounds->Min.y, Bounds->Min.z}},
        {"bounds_max", {Bounds->Max.x, Bounds->Max.y, Bounds->Max.z}},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandleRenderRecord(const RenderRecordParams& Params) {
    const std::filesystem::path Asked(Params.OutputPath);
    const bool Video = core::ToLowerAscii(Asked.extension().string()) == ".mp4";
    core::Result<std::string> SheetPath = ResolveAgentCapturePngPath(
        TargetRuntime,
        Video ? std::filesystem::path(Asked).replace_extension(".png").generic_string() : Params.OutputPath
    );
    if (!SheetPath) {
        return core::Fail(std::move(SheetPath).error().WithContext("output_path (.png or .mp4)"));
    }
    SceneRecording Wanted{
        .SheetPath = *SheetPath,
        .FramesPerSec = Params.FramesPerSec,
        .StillCount = Params.Stills,
    };
    if (Video) {
        Wanted.VideoPath = platform::PathToUtf8(platform::Utf8ToPath(*SheetPath).replace_extension(".mp4"));
    }
    Wanted.FrameCount = std::max(
        Params.Stills,
        static_cast<u32>(std::lround(Params.DurationSec * static_cast<f64>(Params.FramesPerSec)))
    );
    if (Params.View.has_value()) {
        const core::Result<world::TransformComponent> Pose = MakeViewPose(*Params.View);
        if (!Pose) {
            return core::Fail(Pose.error());
        }
        Wanted.View = *Pose;
    }
    if (!TargetRuntime.FindOpenParticleEffect().empty()) {
        TargetRuntime.RestartParticleEffects();
    }
    if (core::Result<void> Started = Recorder->Start(Wanted); !Started) {
        return core::Fail(std::move(Started).error());
    }
    if (Params.Queue) {
        return core::Json{{"queued_frames", Wanted.FrameCount}, {"sheet_path", *SheetPath}};
    }
    while (Recorder->GetPhase() == SceneRecorderPhase::Recording) {
        if (!TargetRuntime.StepFrame()) {
            Recorder->Cancel();
        }
    }
    while (!Recorder->Poll()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return Recorder->GetResult();
}

core::Result<core::Json> EditorCommandRegistry::HandleCaptureRead(const CaptureReadParams& Params) {
    core::Result<core::Json> Metadata = ReadCaptureMetadata(Params.Path);
    if (!Metadata) {
        return core::Fail(std::move(Metadata).error());
    }
    return core::Json{{"metadata", std::move(Metadata).value()}};
}

core::Result<core::Json> EditorCommandRegistry::HandleCaptureRestore(const CaptureRestoreParams& Params) {
    core::Result<core::Json> ReadMetadata = ReadCaptureMetadata(Params.Path);
    if (!ReadMetadata) {
        return core::Fail(std::move(ReadMetadata).error());
    }
    const core::Json Metadata = std::move(ReadMetadata).value();
    const bool LoadScene = Params.LoadScene;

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
    Response["same_tick_rate"] = Metadata["fixed_tick_hz"].AsU64() == TargetRuntime.GetConfig().Project.FixedTickHz;
    return Response;
}

core::Result<core::Json> EditorCommandRegistry::ReadCaptureMetadata(const std::string& Path) {
    const core::Result<std::string> Physical = ResolveAgentReadPath(TargetRuntime, Path);
    if (!Physical) {
        return core::Fail(Physical.error());
    }
    const core::Result<std::string> Text = render::ReadPngCaptureMetadata(*Physical);
    if (!Text) {
        return core::Fail(
            Text.error().Code,
            std::format(
                "'{}' has no '{}' capture metadata ({}); only PNGs the engine saved carry it",
                Path,
                render::CaptureMetadataPngKey,
                Text.error().Message
            )
        );
    }
    core::Json Metadata = core::Json::Parse(*Text).value_or(core::Json());
    if (!Metadata.IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' capture metadata is not a JSON object", Path)
        );
    }
    return Metadata;
}

core::Result<core::Json> EditorCommandRegistry::HandlePerformanceSnapshot(const PerformanceInspectParams& Params) {
    return TargetRuntime.CapturePerformanceSnapshot(
        runtime::PerformanceSnapshotOptions{.ResetPeaks = Params.ResetPeaks, .TopSystems = Params.TopSystems}
    );
}

}  // namespace plana::agent
