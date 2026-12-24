#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/World.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

struct SceneLoadParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneSaveParams {
    std::string Path;
    std::vector<std::string> Uuids;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneChangesParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneDiscardParams {
    std::vector<std::string> Uuids;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneRecoverParams {
    bool Discard = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ContentCheckParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ContentReloadParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TuningSaveParams {
    std::string Domain;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct NavigationBakeParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneReloadParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneClearParams {
    std::string SceneName = "empty";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SimGamepadParams {
    std::vector<std::string> Keys;
    core::Vec2 LeftStick{0.0f, 0.0f};
    core::Vec2 RightStick{0.0f, 0.0f};
    f32 LeftTrigger = 0.0f;
    f32 RightTrigger = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SimInputFrameParams {
    core::Vec2 MoveAxis{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};
    std::optional<core::Vec2> Pointer;
    std::vector<std::string> Keys;
    std::vector<std::string> Actions;
    std::unordered_map<core::StringId, f32, core::StringIdHasher> Axes;
    std::vector<SimGamepadParams> Gamepads;
    u32 Repeat = 1;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SimObserveParams {
    std::vector<std::string> Entities;
    std::vector<std::string> EngineState;
    core::Json Query;
    bool Input = false;
    core::Json Capture;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SimStepParams {
    u64 Frames = 1;
    std::vector<SimInputFrameParams> Inputs;
    std::optional<SimObserveParams> Observe;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SimSetPausedParams {
    bool Paused = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SimRewindParams {
    f64 TimeSec = 0.0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SimStopParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SimSetSpeedParams {
    f64 Speed = 1.0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WorldSendRequestParams {
    std::string Type;
    core::Json Fields = core::Json::MakeObject();

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WorldReadMessagesParams {
    std::string Type;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LogReadParams {
    u64 AfterSequence = 0;
    u32 Limit = 50;
    std::string MinLevel = "warn";
    std::string Contains;
    std::optional<core::LogCategory> Category;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LogSetLevelParams {
    std::string Level;
    std::optional<core::LogCategory> Category;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

inline constexpr core::Vec4 DefaultDebugDrawColor{0.25f, 0.95f, 0.40f, 1.0f};

struct DebugDrawLineParams {
    core::WorldPosition64 Start{};
    core::WorldPosition64 End{};
    core::Vec4 Color = DefaultDebugDrawColor;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DebugDrawBoxParams {
    core::WorldPosition64 Center{};
    core::Vec3 HalfExtents{0.5f, 0.5f, 0.5f};
    core::Vec4 Color = DefaultDebugDrawColor;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DebugDrawSphereParams {
    core::WorldPosition64 Center{};
    f32 Radius = 0.5f;
    core::Vec4 Color = DefaultDebugDrawColor;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DebugDrawAxesParams {
    core::WorldPosition64 Origin{};
    f32 Length = 1.5f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DebugDrawParams {
    bool Clear = false;
    std::optional<DebugDrawLineParams> Line;
    std::optional<DebugDrawBoxParams> Box;
    std::optional<DebugDrawSphereParams> Sphere;
    std::optional<DebugDrawAxesParams> Axes;
    bool DepthTest = true;
    u32 DurationFrames = 1;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditUndoParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditRedoParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditHistoryParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditRevertParams {
    u32 Step = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EngineQuitParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EngineRebuildRestartParams {
    bool Fresh = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CaptureViewParams {
    core::WorldPosition64 Position;
    core::WorldPosition64 LookAt;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RenderCaptureParams {
    std::string Path;
    bool IncludeBase64 = false;
    std::optional<std::string> VisualizationMode;
    std::optional<CaptureViewParams> View;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RenderRecordParams {
    std::string Path;
    f64 DurationSec = 3.0;
    u32 FramesPerSec = 30;
    u32 Stills = 8;
    std::optional<CaptureViewParams> View;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CaptureCompareParams {
    std::string Before;
    std::string After;
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RenderTurnaroundParams {
    std::string Path;
    std::string Uuid;
    std::optional<std::string> VisualizationMode;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CaptureReadParams {
    std::string Path;
    std::optional<f64> AtSec;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CaptureRestoreParams {
    std::string Path;
    std::optional<f64> AtSec;
    bool LoadScene = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PerformanceInspectParams {
    bool ResetPeaks = false;
    u32 TopSystems = 5;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MaterialInspectParams {
    std::string Target;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MaterialPatchParams {
    std::string Path;
    core::Json Fields;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MaterialResetParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MaterialSaveParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HumanoidInspectParams {
    std::string Model;
    bool IncludeJoints = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HumanoidSaveParams {
    std::string Model;
    core::Json Bones;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticleInspectParams {
    std::string Path;
    bool IncludeSchema = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticlePatchParams {
    std::string Path;
    core::Json Patch;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticleResetParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticleSaveParams {
    std::string Path;
    std::string TargetPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticlePlayParams {
    std::string Path;
    std::vector<std::string> OnlyEmitters;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReplaySaveParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReplayPlayParams {
    std::string Path;
    std::optional<f64> WatchLastSec;
    bool RunToEnd = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReplayInspectParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReplayStopParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WorldQueryParams {
    std::string World = "game";
    std::vector<std::string> WithComponents;
    std::vector<std::string> WithoutComponents;
    std::string Name;
    std::string NameContains;
    std::string Tag;
    std::string Uuid;
    bool IncludeComponents = true;
    std::vector<std::string> Components;
    std::vector<std::string> Schemas;
    bool IncludeResources = false;
    u64 Limit = 10000;
    u64 Offset = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EngineStateParams {
    std::string Subsystem = "runtime";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EntityTargetParams {
    std::string Uuid;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LocalPointParams {
    core::WorldPosition64 Position{};
    std::optional<core::Quat> Rotation;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EntityLocalToWorldParams {
    std::string Uuid;
    std::vector<LocalPointParams> Points;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EntitySpawnParams {
    std::string Name;
    std::string Uuid;
    core::Json Components;
    std::optional<core::WorldPosition64> LookAt;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EntityPatchParams {
    std::string Uuid;
    std::optional<std::string> SetName;
    core::Json Components;
    std::vector<std::string> RemoveComponents;
    std::optional<core::WorldPosition64> LookAt;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PrefabSpawnParams {
    std::string Prefab;
    std::string Name;
    std::string Uuid;
    std::string Parent;
    std::optional<core::WorldPosition64> Position;
    std::optional<core::WorldPosition64> LookAt;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PrefabCreateParams {
    std::string Uuid;
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AssetImportParams {
    std::string SourcePath;
    std::string Target;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PrefabThumbnailParams {
    std::string Prefab;
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TuningPatchParams {
    std::string Domain;
    core::Json Patch;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PlaytestRunParams {
    std::string Path;
    u32 Runs = 1;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] core::Result<world::EntityId> ResolveTargetEntity(const world::World& TargetWorld, std::string_view Uuid);

[[nodiscard]] core::Result<std::string> ResolveAgentReadPath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);
[[nodiscard]] core::Result<std::string> ResolveAgentWritePath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);
// The asked path, or the effect that is open by itself for no path.
[[nodiscard]] core::Result<std::string> ResolveParticleEffectPath(
    const runtime::Runtime& Engine,
    std::string_view Path
);
[[nodiscard]] core::Result<std::string> ResolveAgentCapturePngPath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);

}  // namespace plana::agent
