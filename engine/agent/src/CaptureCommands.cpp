#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "CommandTargets.h"
#include "EditorCommandGroups.h"
#include "ImageSheet.h"
#include "RecordingMetadata.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/core/AsciiText.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Platform.h"
#include "plana/render/GoldenImage.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/EntityBounds.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr const char* CapturePathHelp = "A capture PNG or a recording's .mp4 or .png, e.g. 'capture/<name>.png'";
constexpr const char* AtSecHelp = "Recordings only: the moment this many seconds into the video (default: its end)";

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
            if (const core::Result<core::Json> Restored =
                    Target.PatchTuning(render_extract::RenderTuningParams::TuningName, core::Json{{ModeKey, Previous}});
                !Restored) {
                PLANA_LOG_ERROR("The view mode stays as the capture set it: {}", Restored.error().Message);
            }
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

void RestoreTunings(runtime::Runtime& TargetRuntime, const core::Json& Tunings, std::vector<std::string>& Warnings) {
    for (const world::TuningSlot& Slot : TargetRuntime.GetWorld().GetTunings()) {
        const core::Json* const Captured = Tunings.Find(Slot.Name);
        if (Captured == nullptr) {
            continue;
        }
        if (const core::Result<core::Json> Patched = TargetRuntime.PatchTuning(Slot.Name, *Captured); !Patched) {
            Warnings.push_back(std::format("{} tuning not restored: {}", Slot.Name, Patched.error().Message));
        }
    }
}

// Returns the players that were asked to show their captured time.
[[nodiscard]] std::vector<world::EntityId> SeekSequences(
    world::World& TargetWorld,
    const core::Json& Sequences,
    std::vector<std::string>& Warnings
) {
    std::vector<world::EntityId> Players;
    for (const core::Json& Entry : Sequences.Elements()) {
        const std::optional<core::Uuid> Id = core::Uuid::Parse(Entry.StringOr("uuid"));
        const std::optional<f32> TimeSec = Entry["time_sec"].AsF32();
        if (!Id || !TimeSec) {
            Warnings.emplace_back("skipped a malformed sequences entry");
            continue;
        }
        const world::EntityId Player = TargetWorld.FindEntityByUuid(*Id);
        if (TargetWorld.TryGet<world::SequencePlayerComponent>(Player) == nullptr) {
            Warnings.push_back(std::format("sequence player {} is not in the loaded scene", Id->ToString()));
            continue;
        }
        TargetWorld.SendRequest(
            world::SequencePlayRequest{
                .Target = TargetWorld.MakeRef(Player),
                .TimeSec = std::max(0.0f, *TimeSec),
                .Paused = true,
            }
        );
        Players.push_back(Player);
    }
    return Players;
}

// Returns how many frames it took.
[[nodiscard]] core::Result<u32> StepUntilClipsLoaded(
    runtime::Runtime& TargetRuntime,
    std::span<const world::EntityId> Players
) {
    const auto IsLoading = [&TargetRuntime](world::EntityId Player) {
        const auto* const Run = TargetRuntime.GetWorld().TryGet<world::SequencePlayerRuntimeComponent>(Player);
        return Run != nullptr && Run->ClipsLoading;
    };
    u32 Frames = 0;
    while (!Players.empty() && Frames < MaxClipWaitFrames) {
        core::Result<runtime::FrameEnd> Ended = TargetRuntime.StepFrame();
        if (!Ended) {
            return core::Fail(std::move(Ended).error().WithContext("waiting for the sequence clips"));
        }
        if (*Ended == runtime::FrameEnd::Quit) {
            break;
        }
        ++Frames;
        if (std::ranges::none_of(Players, IsLoading)) {
            break;
        }
    }
    return Frames;
}

void WarnOfMissingClips(
    const world::World& TargetWorld,
    std::span<const world::EntityId> Players,
    std::vector<std::string>& Warnings
) {
    for (const world::EntityId Player : Players) {
        const auto* const Run = TargetWorld.TryGet<world::SequencePlayerRuntimeComponent>(Player);
        if (Run != nullptr && !Run->ClipsReady) {
            Warnings.push_back(
                std::format(
                    "sequence player {} plays without a clip that did not load",
                    TargetWorld.GetUuid(Player).ToString()
                )
            );
        }
    }
}

// Returns the camera that now looks as the captured one did, or an entity that is not valid.
[[nodiscard]] core::Result<world::EntityId> RestoreCamera(
    runtime::Runtime& TargetRuntime,
    const core::Json& Captured,
    std::vector<std::string>& Warnings
) {
    const world::World& TargetWorld = TargetRuntime.GetWorld();
    const std::optional<core::Uuid> Id = core::Uuid::Parse(Captured.StringOr("uuid"));
    world::EntityId Camera = Id ? TargetWorld.FindEntityByUuid(*Id) : world::EntityId{};
    if (TargetWorld.TryGet<world::CameraComponent>(Camera) == nullptr) {
        Camera = world::ActiveCameraOf(TargetWorld);
        Warnings.emplace_back("captured camera is not in the loaded scene; moved the active camera instead");
    }
    if (!TargetWorld.IsAlive(Camera)) {
        Warnings.emplace_back("the loaded scene has no camera; camera not restored");
        return world::EntityId{};
    }
    const core::Json& Components = Captured["components"];
    if (!Components.IsObject()) {
        return world::EntityId{};
    }
    if (core::Result<void> Applied = TargetRuntime.EditEntityComponents(Camera, Components, core::FieldFilter::All);
        !Applied) {
        return core::Fail(core::ErrorCode::InvalidData, "camera: " + Applied.error().Message);
    }
    return Camera;
}

void WarnOfWhatIsNotRestored(const core::Json& Metadata, std::vector<std::string>& Warnings) {
    if (const core::Json* const View = Metadata.Find("view")) {
        Warnings.push_back(
            "captured from a chosen view, not the camera; pass this view to render_capture: " +
            core::ToCompactJsonText(*View)
        );
    }
    if (Metadata["unsaved_scene_edit_entities"].AsU64().value_or(0) > 0) {
        Warnings.emplace_back("the capture had unsaved scene edits that the scene file does not hold");
    }
    if (Metadata["material_overrides"].AsU64().value_or(0) > 0) {
        Warnings.emplace_back("the capture had live material overrides (material_patch) that are not restored");
    }
}

[[nodiscard]] core::Result<core::Json> ApplyCaptureView(runtime::Runtime& TargetRuntime, const core::Json& Metadata) {
    const std::optional<i64> Version = Metadata["version"].AsI64();
    if (!Version) {
        return core::Fail(core::ErrorCode::InvalidData, "capture metadata must be an object with an integer 'version'");
    }
    if (*Version != runtime::CaptureMetadataVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "capture metadata version {} is not supported (this build reads {})",
                *Version,
                runtime::CaptureMetadataVersion
            )
        );
    }
    std::vector<std::string> Warnings;
    RestoreTunings(TargetRuntime, Metadata["tuning"], Warnings);
    const std::vector<world::EntityId> Players =
        SeekSequences(TargetRuntime.GetWorld(), Metadata["sequences"], Warnings);
    const core::Result<u32> FramesStepped = StepUntilClipsLoaded(TargetRuntime, Players);
    if (!FramesStepped) {
        return core::Fail(FramesStepped.error());
    }
    WarnOfMissingClips(TargetRuntime.GetWorld(), Players, Warnings);
    world::EntityId Camera{};
    if (const core::Json& Captured = Metadata["camera"]; Captured.IsObject()) {
        const core::Result<world::EntityId> Restored = RestoreCamera(TargetRuntime, Captured, Warnings);
        if (!Restored) {
            return core::Fail(Restored.error());
        }
        Camera = *Restored;
    }
    WarnOfWhatIsNotRestored(Metadata, Warnings);
    core::Json Restored{
        {"camera_restored", Camera.IsValid()},
        {"camera_uuid", Camera.IsValid() ? TargetRuntime.GetWorld().GetUuid(Camera).ToString() : std::string{}},
        {"sequences_seeked", Players.size()},
        {"frames_stepped", *FramesStepped},
        {"warnings", std::move(Warnings)},
    };
    if (const core::Json& Drawn = Metadata["drawn_camera"]; Drawn.IsObject()) {
        const core::Result<core::WorldPosition64> From =
            core::FieldCodec<core::WorldPosition64>::FromJson(Drawn["position"]);
        const core::Result<core::Vec3> Forward = core::FieldCodec<core::Vec3>::FromJson(Drawn["forward"]);
        if (From && Forward) {
            Restored["drawn_view"] = {
                {"position", Drawn["position"]},
                {"look_at", core::FieldCodec<core::WorldPosition64>::ToJson(From->Translated(*Forward))},
            };
        }
    }
    return Restored;
}

struct CaptureViewParams {
    core::WorldPosition64 Position;
    core::WorldPosition64 LookAt;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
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
};

struct RenderCaptureParams {
    std::string Path;
    bool IncludeBase64 = false;
    std::optional<std::string> VisualizationMode;
    std::optional<CaptureViewParams> View;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<RenderCaptureParams>()
                .Field("Path", &RenderCaptureParams::Path)
                .Describe("PNG to write, e.g. 'capture/<name>.png'")
                .Field("IncludeBase64", &RenderCaptureParams::IncludeBase64)
                .Field("VisualizationMode", &RenderCaptureParams::VisualizationMode)
                .Field("View", &RenderCaptureParams::View)
                .Describe(
                    "Take this one capture from here without moving any camera (default: the active camera). Leaves "
                    "out "
                    "the "
                    "game's UI and depth of field; the field of view stays the active camera's"
                )
                .Build();
        return Descriptor;
    }
};

struct RenderTurnaroundParams {
    std::string Path;
    std::string Uuid;
    std::optional<std::string> VisualizationMode;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<RenderTurnaroundParams>()
                .Field("Path", &RenderTurnaroundParams::Path)
                .Required()
                .Describe("PNG to write, e.g. 'capture/<name>.png'")
                .Field("Uuid", &RenderTurnaroundParams::Uuid)
                .Describe("The entity to look at, with its children; empty is the open prefab")
                .Field("VisualizationMode", &RenderTurnaroundParams::VisualizationMode)
                .Describe("As in render_capture, e.g. WorldNormal or Roughness")
                .Build();
        return Descriptor;
    }
};

struct RenderRecordParams {
    std::string Path;
    f64 DurationSec = 3.0;
    u32 FramesPerSec = 30;
    u32 Stills = 8;
    std::optional<CaptureViewParams> View;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<RenderRecordParams>()
                .Field("Path", &RenderRecordParams::Path)
                .Required()
                .Describe(
                    "'capture/<name>.png' for the sheet of stills alone, 'capture/<name>.mp4' for a video too (its "
                    "sheet "
                    "is <name>.png beside it)"
                )
                .Field("DurationSec", &RenderRecordParams::DurationSec)
                .Range(0.01, static_cast<f64>(MaxRecordingSec))
                .Field("FramesPerSec", &RenderRecordParams::FramesPerSec)
                .Range(10.0, 60.0)
                .Field("Stills", &RenderRecordParams::Stills)
                .Range(1.0, 16.0)
                .Describe("Images on the sheet, spread evenly over the time, left to right and then down")
                .Field("View", &RenderRecordParams::View)
                .Describe("Look from here for the whole recording (default: what the viewport shows)")
                .Build();
        return Descriptor;
    }
};

struct CaptureReadParams {
    std::string Path;
    std::optional<f64> AtSec;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<CaptureReadParams>()
                                                           .Field("Path", &CaptureReadParams::Path)
                                                           .Required()
                                                           .Describe(CapturePathHelp)
                                                           .Field("AtSec", &CaptureReadParams::AtSec)
                                                           .AtLeast(0.0)
                                                           .Describe(AtSecHelp)
                                                           .Build();
        return Descriptor;
    }
};

struct CaptureRestoreParams {
    std::string Path;
    std::optional<f64> AtSec;
    bool LoadScene = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<CaptureRestoreParams>()
                                                           .Field("Path", &CaptureRestoreParams::Path)
                                                           .Required()
                                                           .Describe(CapturePathHelp)
                                                           .Field("AtSec", &CaptureRestoreParams::AtSec)
                                                           .AtLeast(0.0)
                                                           .Describe(AtSecHelp)
                                                           .Field("LoadScene", &CaptureRestoreParams::LoadScene)
                                                           .Build();
        return Descriptor;
    }
};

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
    if (!View.has_value()) {
        return TargetRuntime.RenderAndCaptureSettled(OutImage);
    }
    const core::Result<world::TransformComponent> Pose = MakeViewPose(*View);
    if (!Pose) {
        return core::Fail(Pose.error());
    }
    return TargetRuntime.RenderAndCaptureFromView(OutImage, *Pose);
}

struct PixelSummary {
    u64 NonBackground = 0;
    f64 MeanLuminance = 0.0;
};

[[nodiscard]] PixelSummary SummarizePixels(const render::ImageRgba8& Image) {
    constexpr std::array<i32, 3> BackgroundRgb{13, 18, 28};
    constexpr i32 BackgroundTolerance = 4;
    PixelSummary Summary;
    f64 LuminanceSum = 0.0;
    const usize PixelCount = static_cast<usize>(Image.Width) * Image.Height;
    for (usize Pixel = 0; Pixel < PixelCount; ++Pixel) {
        const std::span<const u8> Rgb = std::span(Image.Pixels).subspan(Pixel * 4u, 3u);
        bool IsBackground = true;
        for (usize Channel = 0; Channel < Rgb.size(); ++Channel) {
            IsBackground = IsBackground &&
                std::abs(static_cast<i32>(Rgb[Channel]) - BackgroundRgb[Channel]) <= BackgroundTolerance;
        }
        Summary.NonBackground += IsBackground ? 0u : 1u;
        LuminanceSum += (0.2126 * static_cast<f64>(Rgb[0]) + 0.7152 * static_cast<f64>(Rgb[1]) +
                         0.0722 * static_cast<f64>(Rgb[2])) /
            255.0;
    }
    Summary.MeanLuminance = PixelCount > 0 ? LuminanceSum / static_cast<f64>(PixelCount) : 0.0;
    return Summary;
}

[[nodiscard]] core::Json ReadCenterPixel(const render::ImageRgba8& Image) {
    const usize Center = static_cast<usize>(Image.Height / 2u) * Image.Width + Image.Width / 2u;
    const std::span<const u8> Rgba = std::span(Image.Pixels).subspan(Center * 4u, 4u);
    return core::Json::MakeArray({Rgba[0], Rgba[1], Rgba[2], Rgba[3]});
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
    const std::optional<core::Uuid> Id = core::Uuid::Parse(UuidText);
    if (!Id.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected 8-4-4-4-12 hex)");
    }
    const world::EntityId Entity = TargetRuntime.GetWorld().FindEntityByUuid(*Id);
    if (!Entity.IsValid()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no entity has uuid {}", UuidText));
    }
    return Entity;
}

core::Result<core::Json> HandleRenderCapture(EditorCommandRegistry& Commands, const RenderCaptureParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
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

    core::Json Metadata = TargetRuntime.BuildCaptureMetadata();
    if (Params.View.has_value()) {
        Metadata["view"] = {
            {"position", core::FieldCodec<core::WorldPosition64>::ToJson(Params.View->Position)},
            {"look_at", core::FieldCodec<core::WorldPosition64>::ToJson(Params.View->LookAt)},
        };
    }
    const std::string CaptureMetadataText = core::ToCanonicalJsonText(Metadata);

    std::string ResolvedOutputPath;
    if (!Params.Path.empty()) {
        core::Result<std::string> OutputPath = ResolveAgentCapturePngPath(TargetRuntime, Params.Path);
        if (!OutputPath) {
            return core::Fail(std::move(OutputPath).error());
        }
        ResolvedOutputPath = std::move(OutputPath).value();
        if (core::Result<void> Saved = render::SavePng(ResolvedOutputPath, Captured, CaptureMetadataText); !Saved) {
            return core::Fail(std::move(Saved).error());
        }
    }

    const PixelSummary Pixels = SummarizePixels(Captured);
    core::Json Response{
        {"width", Captured.Width},
        {"height", Captured.Height},
        {"path", ResolvedOutputPath},
        {"non_background_pixels", Pixels.NonBackground},
        {"mean_luminance", Pixels.MeanLuminance},
        {"center_pixel_rgba", ReadCenterPixel(Captured)},
        {"visualization_mode",
         TargetRuntime.GetWorld().TuningToJson(
             render_extract::RenderTuningParams::TuningName,
             core::FieldFilter::Saved
         )["visualization_mode"]},
    };

    if (Params.IncludeBase64) {
        const core::Result<std::vector<u8>> PngBytes = render::EncodePng(Captured, CaptureMetadataText);
        if (!PngBytes) {
            return core::Fail(PngBytes.error().WithContext("include_base64"));
        }
        Response["png_base64"] = EncodeBase64(*PngBytes);
    }

    return Response;
}

core::Result<core::Json> HandleRenderTurnaround(EditorCommandRegistry& Commands, const RenderTurnaroundParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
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
    const core::Result<std::string> OutputPath = ResolveAgentCapturePngPath(TargetRuntime, Params.Path);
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
        if (core::Result<void> Captured = TargetRuntime.RenderAndCaptureFromView(Image, Pose); !Captured) {
            return core::Fail(std::move(Captured).error().WithContext("turnaround view"));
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
        {"path", *OutputPath},
        {"width", Sheet.Width},
        {"height", Sheet.Height},
        {"cell_pixels", CellPixels},
        {"views", std::move(Views)},
        {"look_at", core::FieldCodec<core::WorldPosition64>::ToJson(core::WorldPosition64(Bounds->GetCenter()))},
        {"bounds_min", {Bounds->Min.x, Bounds->Min.y, Bounds->Min.z}},
        {"bounds_max", {Bounds->Max.x, Bounds->Max.y, Bounds->Max.z}},
    };
}

core::Result<core::Json> HandleRenderRecord(EditorCommandRegistry& Commands, const RenderRecordParams& Params) {
    SceneRecording Wanted{
        .FramesPerSec = Params.FramesPerSec,
        .FrameCount = std::max(
            Params.Stills,
            static_cast<u32>(std::lround(Params.DurationSec * static_cast<f64>(Params.FramesPerSec)))
        ),
        .StillCount = Params.Stills,
    };
    if (Params.View.has_value()) {
        const core::Result<world::TransformComponent> Pose = MakeViewPose(*Params.View);
        if (!Pose) {
            return core::Fail(Pose.error());
        }
        Wanted.View = *Pose;
    }
    if (core::Result<void> Started = Commands.StartRecording(Params.Path, std::move(Wanted)); !Started) {
        return core::Fail(std::move(Started).error());
    }
    while (Commands.GetRecorder().GetPhase() == SceneRecorderPhase::Recording) {
        core::Result<runtime::FrameEnd> Ended = Commands.StepFrame();
        if (!Ended) {
            Commands.GetRecorder().Cancel();
            return core::Fail(std::move(Ended).error().WithContext("recording"));
        }
        if (*Ended == runtime::FrameEnd::Quit) {
            Commands.GetRecorder().Cancel();
        } else if (Commands.GetRuntime().GetPlatform().GetWindowWidth() == 0u) {
            Commands.GetRecorder().Cancel();
            return core::Fail(core::ErrorCode::Cancelled, "the window was minimized, so there is nothing to record");
        }
    }
    while (!Commands.GetRecorder().Poll()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return Commands.GetRecorder().GetResult();
}

core::Result<core::Json> HandleCaptureRead(EditorCommandRegistry& Commands, const CaptureReadParams& Params) {
    core::Result<core::Json> Metadata = ReadCaptureMetadata(Commands.GetRuntime(), Params.Path, Params.AtSec);
    if (!Metadata) {
        return core::Fail(std::move(Metadata).error());
    }
    ShortenRecording(*Metadata);
    return core::Json{{"metadata", std::move(Metadata).value()}};
}

core::Result<core::Json> HandleCaptureRestore(EditorCommandRegistry& Commands, const CaptureRestoreParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    core::Result<core::Json> ReadMetadata = ReadCaptureMetadata(Commands.GetRuntime(), Params.Path, Params.AtSec);
    if (!ReadMetadata) {
        return core::Fail(std::move(ReadMetadata).error());
    }
    const core::Json Metadata = std::move(ReadMetadata).value();
    const std::string ScenePath = Metadata.StringOr("scene");
    const bool LoadScene = Params.LoadScene && !ScenePath.empty();
    if (LoadScene) {
        if (const core::Result<std::string> Physical = ResolveAgentReadPath(TargetRuntime, ScenePath); !Physical) {
            return core::Fail(
                Physical.error().Code,
                Physical.error().Message + "; pass load_scene=false to restore onto the scene that is already loaded"
            );
        }
        if (core::Result<void> Kept = Commands.CheckNoWorkLost(WorkLostBy::OpeningAnotherScene); !Kept) {
            return core::Fail(std::move(Kept).error());
        }
        if (core::Result<void> Loaded = TargetRuntime.LoadScene(ScenePath); !Loaded) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Loaded).error().Message);
        }
    }

    core::Result<core::Json> Applied = ApplyCaptureView(TargetRuntime, Metadata);
    if (!Applied) {
        return core::Fail(std::move(Applied).error());
    }

    const core::BuildInfo Build = core::GetBuildInfo();
    const core::Json& CapturedBuild = Metadata["build"];
    core::Json Response = std::move(Applied).value();
    Response["scene"] = ScenePath;
    Response["scene_loaded"] = LoadScene;
    Response["captured_build"] = CapturedBuild;
    Response["current_build"] = {
        {"commit", Build.Commit},
        {"dirty", Build.Dirty},
        {"config", Build.Config},
    };
    Response["same_commit"] = !Build.Commit.empty() && CapturedBuild.StringOr("commit") == Build.Commit;
    Response["same_config"] = !Build.Config.empty() && CapturedBuild.StringOr("config") == Build.Config;
    Response["same_tick_rate"] = Metadata["fixed_tick_hz"].AsU64() == TargetRuntime.GetConfig().Project.FixedTickHz;
    return Response;
}

}  // namespace

core::Result<void> EditorCommandRegistry::StartRecording(const std::string& OutputPath, SceneRecording Wanted) {
    const std::filesystem::path Asked(OutputPath);
    const bool Video = core::ToLowerAscii(Asked.extension().string()) == ".mp4";
    core::Result<std::string> SheetPath = ResolveAgentCapturePngPath(
        TargetRuntime,
        Video ? std::filesystem::path(Asked).replace_extension(".png").generic_string() : OutputPath
    );
    if (!SheetPath) {
        return core::Fail(std::move(SheetPath).error().WithContext("path (.png or .mp4)"));
    }
    Wanted.SheetPath = *SheetPath;
    if (Video) {
        Wanted.VideoPath = platform::PathToUtf8(platform::Utf8ToPath(*SheetPath).replace_extension(".mp4"));
    }
    core::Result<void> Started = Recorder->Start(Wanted);
    if (Started && !TargetRuntime.FindOpenParticleEffect().empty()) {
        TargetRuntime.GetParticleEffectEdits().RestartAll();
    }
    return Started;
}

std::vector<EditorCommand> ListCaptureCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleRenderCapture>(
            "render_capture",
            "Save what the window shows as a PNG: the scene and the game's UI, and in the Editor the whole window with "
            "its panels. capture_compare shows what changed between two of them. "
            "Paths are logical VFS paths only: write PNGs under "
            "'capture/<name>.png' (absolute and '..' paths are rejected). visualization_mode renders "
            "this one capture in a Visualization mode and then restores the current one: Lit, Unlit, "
            "BaseColor, LightingOnly, DetailLighting, WorldNormal, OrmMaterial, Roughness, Metallic, "
            "ShadingModel, Wireframe, MeshLod, SceneDepth, MotionVectors, LightComplexity, "
            "CsmCascades, ScreenOcclusion, ScreenReflections, ToonRamp, ToonShadow, ToonFaceSdf, ToonTones, PartRole "
            "(colors: "
            "world_query include_resources: render visualization_mode description). To keep a mode on, "
            "tuning_patch render {\"visualization_mode\": ...}. The PNG metadata records the mode"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleRenderTurnaround>(
            "render_turnaround",
            "See an entity (with its children) or the open prefab from every side in one PNG: a 3x2 sheet framed "
            "to fit it, quarter / front / right on top, back / left / top below, always from the same places so "
            "two sheets compare before and after an edit. Moves no camera. Uses the scene's own light; other "
            "entities may stand in the way (a prefab open by itself has none). A closer look from one side is "
            "render_capture with view: this result's position and look_at"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleRenderRecord>(
            "render_record",
            "Record a few seconds of the viewport: one PNG sheet of stills spread over the time, which shows how "
            "something moves at a glance, and an .mp4 beside it when path ends in .mp4 (needs ffmpeg), "
            "with the game's sound. The answer's sound part says in numbers what a listener would hear: loudness and "
            "peak in dB (0 is full scale, -60 and below silence), left/right balance (-1 to 1), clipped samples "
            "(crackling), low/middle/high shares and the levels every quarter second. The game runs on at its exact "
            "speed however slowly the frames draw, and pauses again if it was paused. An effect open by itself starts "
            "from its first frame, so two recordings compare"
        ),
        MakeCommand<EditorCommandKind::Query, &HandleCaptureRead>(
            "capture_read",
            "Read the reproduction info inside an engine capture PNG (render_capture, the PrtScr key or the "
            "Editor's capture button): build commit/config, scene, frame/sim_tick, camera Transform/Camera, "
            "timeline times, engine and render Tuning (tone_mapper, visualization_mode, ...). A recording "
            "(render_record or the Editor's record button) also has the input, the log and, every tenth of a "
            "second, the camera, the game time, the frame time and where the moving entities were: start here "
            "when a person shows a bug in a video, then at_sec for the moment it happens and replay_play for "
            "the same play again. path is a logical VFS path such as 'capture/<name>.png'"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleCaptureRestore>(
            "capture_restore",
            "Put the view of an engine capture PNG back: loads its scene (load_scene=false keeps the "
            "loaded one), applies its engine and render Tuning, seeks its sequences to the captured time "
            "(paused) and moves the camera there; then render_capture shows the same view. Live only "
            "(never saved by scene_save). Physics and SpringBone state are not restored, and live "
            "material_patch / unsaved entity edits are only reported in warnings. A picture taken through the "
            "Editor's own camera needs render_capture with view = drawn_view of the reply. Check same_commit "
            "and same_config in the reply before comparing pixels"
        ),
    };
}

}  // namespace plana::agent
