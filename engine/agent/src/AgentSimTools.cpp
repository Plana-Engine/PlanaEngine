#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

namespace plana::agent {

const core::TypeDescriptor& SimInputFrameParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SimInputFrameParams>("One frame of input; repeat sends it N frames")
            .Field("MoveAxis", &SimInputFrameParams::MoveAxis)
            .Describe("[right, forward], each -1 to 1")
            .Field("LookDelta", &SimInputFrameParams::LookDelta)
            .Field("Pointer", &SimInputFrameParams::Pointer)
            .Describe("[x, y] display pixels")
            .Field("Keys", &SimInputFrameParams::Keys)
            .Describe("KeyCode names held this frame")
            .Field("Actions", &SimInputFrameParams::Actions)
            .Describe("Input action names")
            .Field("Axes", &SimInputFrameParams::Axes)
            .Describe("Input axis name -> value")
            .Field("Repeat", &SimInputFrameParams::Repeat)
            .Range(1.0, 10000.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SimObserveParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimObserveParams>("What to report after stepping")
                                                       .Field("Entities", &SimObserveParams::Entities)
                                                       .Describe("Entity uuids to inspect")
                                                       .Field("EngineState", &SimObserveParams::EngineState)
                                                       .Describe("engine_state part names")
                                                       .Field("Query", &SimObserveParams::Query)
                                                       .Describe("world_query params")
                                                       .Field("Input", &SimObserveParams::Input)
                                                       .Field("Capture", &SimObserveParams::Capture)
                                                       .Describe("true, or render_capture params")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& SimStepParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimStepParams>()
                                                       .Field("Frames", &SimStepParams::Frames)
                                                       .Range(0.0, 100000.0)
                                                       .Field("Inputs", &SimStepParams::Inputs)
                                                       .Field("Observe", &SimStepParams::Observe)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& SimSetPausedParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SimSetPausedParams>().Field("Paused", &SimSetPausedParams::Paused).Required().Build();
    return Descriptor;
}

const core::TypeDescriptor& SimRewindParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimRewindParams>()
                                                       .Field("TimeSec", &SimRewindParams::TimeSec)
                                                       .Required()
                                                       .Range(0.0, 3600.0)
                                                       .Describe("Game seconds since the scene started running")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& SimStopParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimStopParams>().Build();
    return Descriptor;
}

const core::TypeDescriptor& SequencePreviewParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SequencePreviewParams>()
                                                       .Field("Uuid", &SequencePreviewParams::Uuid)
                                                       .Required()
                                                       .Describe("Entity with the SequencePlayer")
                                                       .Field("TimeSec", &SequencePreviewParams::TimeSec)
                                                       .Range(0.0, 86400.0)
                                                       .Field("Playing", &SequencePreviewParams::Playing)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& SimSetSpeedParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimSetSpeedParams>()
                                                       .Field("Speed", &SimSetSpeedParams::Speed)
                                                       .Required()
                                                       .Range(0.05, 4.0)
                                                       .Build();
    return Descriptor;
}

namespace {

struct StagedFrame {
    platform::InputFrame Frame;
    core::Json ActionContexts = core::Json::MakeObject();
    core::Json AxisContexts = core::Json::MakeObject();
};

[[nodiscard]] core::Result<StagedFrame> MakeInputFrame(
    const SimInputFrameParams& Input,
    const platform::InputBindingsParams& Bindings
) {
    StagedFrame Staged;
    platform::InputFrame& Frame = Staged.Frame;
    Frame.MoveAxis = Input.MoveAxis;
    Frame.LookDelta = Input.LookDelta;
    Frame.PointerPosition = Input.Pointer;
    for (const std::string& KeyName : Input.Keys) {
        const std::optional<platform::KeyCode> Key = core::EnumFromName<platform::KeyCode>(KeyName);
        if (!Key) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("unknown KeyCode name '{}' in 'inputs.keys'", KeyName)
            );
        }
        Frame.SetKeyDown(*Key, true);
    }
    for (const std::string& ActionName : Input.Actions) {
        core::Result<core::StringId> Context =
            platform::InputActionMap::ApplyActionToFrame(Bindings, core::StringId::FromText(ActionName), Frame);
        if (!Context) {
            return core::Fail(core::ErrorCode::NotFound, std::format("inputs.actions: {}", Context.error().Message));
        }
        Staged.ActionContexts[ActionName] = Context->GetText();
    }
    for (const auto& [AxisName, AxisValue] : Input.Axes) {
        core::Result<core::StringId> Context =
            platform::InputActionMap::ApplyAxisToFrame(Bindings, AxisName, AxisValue, Frame);
        if (!Context) {
            return core::Fail(core::ErrorCode::NotFound, std::format("inputs.axes: {}", Context.error().Message));
        }
        Staged.AxisContexts[AxisName.GetText()] = Context->GetText();
    }
    return Staged;
}

}  // namespace

core::Result<core::Json> EditorCommandRegistry::HandleSimStep(const SimStepParams& Params) {
    const u64 Frames = Params.Frames;
    const auto& Bindings = TargetRuntime.GetWorld().GetTuning<platform::InputBindingsParams>();
    core::Json ActionContexts = core::Json::MakeObject();
    core::Json AxisContexts = core::Json::MakeObject();

    std::vector<platform::InputFrame> StagedInputs;
    for (const SimInputFrameParams& Input : Params.Inputs) {
        core::Result<StagedFrame> Staged = MakeInputFrame(Input, Bindings);
        if (!Staged) {
            return core::Fail(std::move(Staged).error());
        }
        for (const auto& [Name, Context] : Staged->ActionContexts.Members()) {
            ActionContexts[Name] = Context;
        }
        for (const auto& [Name, Context] : Staged->AxisContexts.Members()) {
            AxisContexts[Name] = Context;
        }
        if (StagedInputs.size() + Input.Repeat > 100000u) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                "total expanded 'inputs' count exceeds safety cap (100000)"
            );
        }
        StagedInputs.insert(StagedInputs.end(), Input.Repeat, Staged->Frame);
    }

    for (const platform::InputFrame& Frame : StagedInputs) {
        TargetRuntime.GetPlatform().InjectInput(Frame);
    }

    const bool Paused = TargetRuntime.IsSimulationPaused();
    if (Paused) {
        TargetRuntime.RequestSimulationStep(static_cast<u32>(Frames));
    }
    u64 Executed = TargetRuntime.StepFrames(Frames);
    if (Paused) {
        const u64 MaxExtraFrames = (Frames * 64ULL) + 64ULL;
        for (u64 Extra = 0; Extra < MaxExtraFrames && TargetRuntime.GetPendingSimulationSteps() > 0u; ++Extra) {
            if (!TargetRuntime.StepFrame()) {
                break;
            }
            ++Executed;
        }
    }
    const runtime::RuntimeStats& RStats = TargetRuntime.GetStats();
    core::Json Response{
        {"frames_requested", Frames},
        {"frames_executed", Executed},
        {"total_frames", RStats.FramesExecuted},
        {"sim_ticks", RStats.SimTicksExecuted},
        {"simulation_paused", Paused},
        {"game_paused", TargetRuntime.IsGamePaused()},
    };
    if (Paused) {
        Response["paused_ticks_stepped"] = Frames - TargetRuntime.GetPendingSimulationSteps();
    }
    if (!ActionContexts.IsEmpty() || !AxisContexts.IsEmpty()) {
        Response["resolved_inputs"] = {{"actions", std::move(ActionContexts)}, {"axes", std::move(AxisContexts)}};
    }
    if (Params.Observe.has_value()) {
        Response["observe"] = BuildObservation(*Params.Observe);
    }
    return Response;
}

core::Json EditorCommandRegistry::BuildObservation(const SimObserveParams& Specification) {
    core::Json Out = core::Json::MakeObject();
    if (!Specification.Entities.empty()) {
        core::Json Entities = core::Json::MakeArray();
        for (const std::string& Uuid : Specification.Entities) {
            core::Result<core::Json> Inspected = HandleEntityInspect(EntityTargetParams{.Uuid = Uuid});
            if (Inspected) {
                Entities.PushBack(std::move(Inspected).value());
            } else {
                Entities.PushBack({{"query", Uuid}, {"error", Inspected.error().Message}});
            }
        }
        Out["entities"] = std::move(Entities);
    }
    if (!Specification.EngineState.empty()) {
        core::Json Parts = core::Json::MakeObject();
        for (const std::string& Name : Specification.EngineState) {
            core::Result<core::Json> Inspected = HandleEngineState(EngineStateParams{.Subsystem = Name});
            Parts[Name] = Inspected ? std::move(Inspected).value() : core::Json{{"error", Inspected.error().Message}};
        }
        Out["engine_state"] = std::move(Parts);
    }
    if (!Specification.Query.IsNull()) {
        core::Result<core::Json> Queried = Invoke("world_query", Specification.Query, *RunningSource);
        Out["query"] = Queried ? std::move(Queried).value()
                               : core::Json{{"error", std::format("world_query: {}", Queried.error().Message)}};
    }
    if (Specification.Input) {
        Out["input"] = TargetRuntime.GetInputActionMap().InspectLastResolved();
    }
    const core::Json& Capture = Specification.Capture;
    if (!Capture.IsNull() && !(Capture.IsBool() && !Capture.AsBool().value_or(false))) {
        core::Result<RenderCaptureParams> CaptureParams =
            core::FieldCodec<RenderCaptureParams>::FromJson(Capture.IsObject() ? Capture : core::Json::MakeObject());
        core::Result<core::Json> Captured = CaptureParams ? HandleRenderCapture(*CaptureParams)
                                                          : core::Result<core::Json>(core::Fail(CaptureParams.error()));
        Out["capture"] = Captured ? std::move(Captured).value() : core::Json{{"error", Captured.error().Message}};
    }
    return Out;
}

core::Result<core::Json> EditorCommandRegistry::HandleSimSetPaused(const SimSetPausedParams& Params) {
    const bool Previous = TargetRuntime.IsSimulationPaused();
    TargetRuntime.SetSimulationPaused(Params.Paused);
    return core::Json{{"paused", Params.Paused}, {"previous_paused", Previous}};
}

core::Result<core::Json> EditorCommandRegistry::HandleSimRewind(const SimRewindParams& Params) {
    core::Result<core::Json> Started = TargetRuntime.RewindTo(Params.TimeSec);
    if (!Started) {
        return Started;
    }
    constexpr u32 MaxFrames = 100000;
    for (u32 Frame = 0; Frame < MaxFrames && TargetRuntime.GetRewindTimeline().Seeking; ++Frame) {
        if (!TargetRuntime.StepFrame()) {
            return core::Fail(core::ErrorCode::Internal, "the engine stopped while the rewind replayed its ticks");
        }
    }
    const runtime::RewindTimeline Timeline = TargetRuntime.GetRewindTimeline();
    return core::Json{
        {"time_sec", Timeline.CurrentSec},
        {"length_sec", Timeline.LengthSec},
        {"simulation_paused", TargetRuntime.IsSimulationPaused()},
        {"warnings", (*Started)["warnings"]},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandleSimStop(const SimStopParams&) {
    return TargetRuntime.StopPlay();
}

core::Result<core::Json> EditorCommandRegistry::HandleSequencePreview(const SequencePreviewParams& Params) {
    const core::Uuid Player = core::Uuid::Parse(Params.Uuid).value_or(core::Uuid{});
    if (core::Result<void> Started = TargetRuntime.PreviewSequence(Player, Params.TimeSec, Params.Playing); !Started) {
        return core::Fail(std::move(Started).error());
    }
    const world::World& World = TargetRuntime.GetWorld();
    const auto IsShown = [&] {
        const auto* const Run = World.TryGet<world::SequencePlayerRuntimeComponent>(World.FindEntityByUuid(Player));
        return Run != nullptr && Run->Started && Run->ClipsReady;
    };
    // The next tick takes the jump, and clips may still load after it.
    constexpr u32 MaxFrames = 600;
    for (u32 Frame = 0; Frame < MaxFrames && (Frame == 0 || !IsShown()); ++Frame) {
        if (!TargetRuntime.StepFrame()) {
            return core::Fail(core::ErrorCode::Internal, "the engine stopped while the sequence loaded");
        }
    }
    const std::optional<runtime::SequencePreview> Preview = TargetRuntime.GetSequencePreview();
    if (!Preview.has_value()) {
        return core::Fail(core::ErrorCode::Internal, "the scene loaded again, which ended the preview");
    }
    const std::optional<runtime::SequenceInfo> Sequence =
        TargetRuntime.DescribeSequence(World.FindEntityByUuid(Player));
    return core::Json{
        {"time_sec", Preview->TimeSec},
        {"length_sec", Sequence.has_value() ? Sequence->LengthSec : 0.0},
        {"playing", Preview->Playing},
        {"clips_ready", IsShown()},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandleSimSetSpeed(const SimSetSpeedParams& Params) {
    const f64 Previous = TargetRuntime.GetPlaySpeed();
    TargetRuntime.SetPlaySpeed(Params.Speed);
    return core::Json{
        {"speed", TargetRuntime.GetPlaySpeed()},
        {"previous_speed", Previous},
        {"paused", TargetRuntime.IsSimulationPaused()},
    };
}

}  // namespace plana::agent
