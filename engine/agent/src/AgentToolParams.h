#pragma once

// Reading agent RPC params, shared by the Agent*Tools.cpp files.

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

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneReloadParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneClearParams {
    std::string SceneName = "empty";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SimInputFrameParams {
    core::Vec2 MoveAxis{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};
    core::Vec2 Pointer{0.0f, 0.0f};
    f32 LeftTrigger = 0.0f;
    f32 RightTrigger = 0.0f;
    std::optional<f32> RawLeftTrigger;
    std::optional<f32> RawRightTrigger;
    std::optional<bool> HasGamepadAnalog;
    std::optional<core::Vec2> RawLeftStick;
    std::optional<core::Vec2> RawRightStick;
    std::vector<std::string> Keys;
    std::vector<std::string> Actions;
    std::unordered_map<core::StringId, f32, core::StringIdHasher> Axes;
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

struct DebugDrawParams {
    std::string Kind = "line";
    std::optional<core::WorldPosition64> Start;
    std::optional<core::WorldPosition64> End;
    core::WorldPosition64 Center{};
    core::WorldPosition64 Origin{};
    core::Vec3 HalfExtents{0.5f, 0.5f, 0.5f};
    f32 Radius = 0.5f;
    f32 Length = 1.5f;
    core::Vec4 Color{0.25f, 0.95f, 0.40f, 1.0f};
    bool DepthTest = true;
    u32 DurationFrames = 1;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EngineQuitParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EngineRebuildRestartParams {
    bool Fresh = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RenderCaptureParams {
    std::string OutputPath;
    std::string GoldenPath;
    std::string DiffOutputPath;
    std::optional<f64> MaxRmse;
    std::optional<f64> MinSsim;
    bool IncludeBase64 = false;
    std::optional<std::string> VisualizationMode;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CaptureReadParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CaptureRestoreParams {
    std::string Path;
    bool LoadScene = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PerfInspectParams {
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

class AgentParamsReader final {
public:
    explicit AgentParamsReader(const core::Json& InObject)
        : Object(InObject) {}

    [[nodiscard]] std::string ReadString(std::string_view Key, std::string_view Default = {});
    [[nodiscard]] bool ReadBool(std::string_view Key, bool Default);
    [[nodiscard]] u64 ReadU64(std::string_view Key, u64 Default);
    [[nodiscard]] u32 ReadU32(std::string_view Key, u32 Default);
    [[nodiscard]] f32 ReadF32(std::string_view Key, f32 Default);
    [[nodiscard]] f64 ReadF64(std::string_view Key, f64 Default);

    void Fail(std::string Message);
    [[nodiscard]] core::Result<void> Finish() const;

private:
    const core::Json& Object;
    std::string FirstError;
};

[[nodiscard]] core::Result<world::EntityId> ResolveTargetEntity(world::World& TargetWorld, const core::Json& Params);

[[nodiscard]] core::Result<std::string> ResolveAgentReadPath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);
[[nodiscard]] core::Result<std::string> ResolveAgentWritePath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);

}  // namespace plana::agent
