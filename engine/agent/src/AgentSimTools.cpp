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
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputPrompt.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::agent {

const core::TypeDescriptor& SimGamepadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimGamepadParams>()
                                                       .Field("Keys", &SimGamepadParams::Keys)
                                                       .Describe("Gamepad KeyCode names held this frame")
                                                       .Field("LeftStick", &SimGamepadParams::LeftStick)
                                                       .Describe("[right, up], each -1 to 1, before the deadzone")
                                                       .Field("RightStick", &SimGamepadParams::RightStick)
                                                       .Field("LeftTrigger", &SimGamepadParams::LeftTrigger)
                                                       .Range(0.0, 1.0)
                                                       .Field("RightTrigger", &SimGamepadParams::RightTrigger)
                                                       .Range(0.0, 1.0)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& SimInputFrameParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SimInputFrameParams>("One frame of input; repeat sends it N frames")
            .Field("MoveAxis", &SimInputFrameParams::MoveAxis)
            .Describe("[right, forward], each -1 to 1")
            .Field("LookDelta", &SimInputFrameParams::LookDelta)
            .Field("Pointer", &SimInputFrameParams::Pointer)
            .Describe("[x, y] pixels of the game view, from its top left; left out = no pointer")
            .Field("Keys", &SimInputFrameParams::Keys)
            .Describe("KeyCode names held this frame")
            .Field("Actions", &SimInputFrameParams::Actions)
            .Describe("Input action names")
            .Field("Axes", &SimInputFrameParams::Axes)
            .Describe("Input axis name -> value")
            .Field("Gamepads", &SimInputFrameParams::Gamepads)
            .Describe("Each local player's gamepad, player 0 first; keys, actions and axes above are player 0's")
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

const core::TypeDescriptor& SimSetSpeedParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimSetSpeedParams>()
                                                       .Field("Speed", &SimSetSpeedParams::Speed)
                                                       .Required()
                                                       .Range(0.05, 4.0)
                                                       .Build();
    return Descriptor;
}

namespace {

struct StagedInputs {
    std::vector<platform::InputFrame> Frames;
    // The input context that answered each action and axis name.
    core::Json ActionContexts = core::Json::MakeObject();
    core::Json AxisContexts = core::Json::MakeObject();
};

[[nodiscard]] core::Result<void> HoldKeys(
    const std::vector<std::string>& KeyNames,
    std::string_view Where,
    platform::KeySet& Held
) {
    for (const std::string& KeyName : KeyNames) {
        const std::optional<platform::KeyCode> Key = core::EnumFromName<platform::KeyCode>(KeyName);
        if (!Key) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("unknown KeyCode name '{}' in '{}'", KeyName, Where)
            );
        }
        Held.Add(*Key);
    }
    return {};
}

// Gives each player a gamepad as the platform does: player 0's is what the frame already does on one.
[[nodiscard]] core::Result<void> HoldGamepads(
    const std::vector<SimGamepadParams>& Gamepads,
    platform::InputFrame& Frame
) {
    if (Gamepads.size() > Frame.PlayerGamepads.size()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "{} entries in 'inputs.gamepads', but at most {} can play",
                Gamepads.size(),
                Frame.PlayerGamepads.size()
            )
        );
    }
    platform::GamepadFrame& First = Frame.PlayerGamepads[0];
    First = platform::GamepadFrame{
        .Connected = Frame.HasGamepadAnalog,
        .RawLeftStick = Frame.RawLeftStick,
        .RawRightStick = Frame.RawRightStick,
    };
    for (const platform::KeyCode Key : core::EnumValues<platform::KeyCode>) {
        if (platform::IsGamepadKey(Key) && Frame.IsKeyDown(Key)) {
            First.KeysDown.Add(Key);
        }
    }
    for (usize Player = 0; Player < Gamepads.size(); ++Player) {
        const SimGamepadParams& Given = Gamepads[Player];
        platform::GamepadFrame& Gamepad = Frame.PlayerGamepads[Player];
        Gamepad.Connected = true;
        Gamepad.RawLeftStick += Given.LeftStick;
        Gamepad.RawRightStick += Given.RightStick;
        Gamepad.RawLeftTrigger = Given.LeftTrigger;
        Gamepad.RawRightTrigger = Given.RightTrigger;
        if (core::Result<void> Held = HoldKeys(Given.Keys, "inputs.gamepads", Gamepad.KeysDown); !Held) {
            return Held;
        }
        Frame.KeysDown.AddAll(Gamepad.KeysDown);
    }
    // A single player reads the frame itself.
    Frame.HasGamepadAnalog = First.Connected;
    Frame.RawLeftStick = First.RawLeftStick;
    Frame.RawRightStick = First.RawRightStick;
    Frame.RawLeftTrigger = First.RawLeftTrigger;
    Frame.RawRightTrigger = First.RawRightTrigger;
    return {};
}

[[nodiscard]] core::Result<platform::InputFrame> MakeInputFrame(
    const SimInputFrameParams& Input,
    const runtime::Runtime& Engine,
    StagedInputs& Staged
) {
    const auto& Bindings = Engine.GetWorld().GetTuning<platform::InputBindingsParams>();
    const core::StringId PlayerContext = Engine.GetInputContext();
    platform::InputFrame Frame;
    Frame.MoveAxis = Input.MoveAxis;
    Frame.LookDelta = Input.LookDelta;
    if (Input.Pointer.has_value()) {
        Frame.PointerPosition = Engine.GameViewToWindow(*Input.Pointer);
    }
    if (core::Result<void> Held = HoldKeys(Input.Keys, "inputs.keys", Frame.KeysDown); !Held) {
        return core::Fail(std::move(Held).error());
    }
    for (const std::string& ActionName : Input.Actions) {
        const core::Result<core::StringId> Context = platform::InputActionMap::ApplyActionToFrame(
            Bindings,
            PlayerContext,
            core::StringId::FromText(ActionName),
            Frame
        );
        if (!Context) {
            return core::Fail(core::ErrorCode::NotFound, std::format("inputs.actions: {}", Context.error().Message));
        }
        Staged.ActionContexts[ActionName] = Context->GetText();
    }
    for (const auto& [AxisName, AxisValue] : Input.Axes) {
        const core::Result<core::StringId> Context =
            platform::InputActionMap::ApplyAxisToFrame(Bindings, PlayerContext, AxisName, AxisValue, Frame);
        if (!Context) {
            return core::Fail(core::ErrorCode::NotFound, std::format("inputs.axes: {}", Context.error().Message));
        }
        Staged.AxisContexts[AxisName.GetText()] = Context->GetText();
    }
    if (core::Result<void> Held = HoldGamepads(Input.Gamepads, Frame); !Held) {
        return core::Fail(std::move(Held).error());
    }
    return Frame;
}

[[nodiscard]] core::Result<StagedInputs> StageInputs(
    const std::vector<SimInputFrameParams>& Inputs,
    const runtime::Runtime& Engine
) {
    constexpr usize MaxFrames = 100000;
    StagedInputs Staged;
    for (const SimInputFrameParams& Input : Inputs) {
        core::Result<platform::InputFrame> Frame = MakeInputFrame(Input, Engine, Staged);
        if (!Frame) {
            return core::Fail(std::move(Frame).error());
        }
        if (Staged.Frames.size() + Input.Repeat > MaxFrames) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                "total expanded 'inputs' count exceeds safety cap (100000)"
            );
        }
        Staged.Frames.insert(Staged.Frames.end(), Input.Repeat, *Frame);
    }
    return Staged;
}

// The frames that ran. While paused, a frame runs a requested tick only when its time has come, so more frames than
// ticks may be needed.
[[nodiscard]] core::Result<u64> StepSimulation(runtime::Runtime& Engine, u64 Frames) {
    const bool Paused = Engine.IsSimulationPaused();
    if (Paused) {
        Engine.RequestSimulationStep(static_cast<u32>(Frames));
    }
    const u64 MaxFrames = Paused ? Frames + (Frames * 64u) + 64u : Frames;
    u64 Executed = 0;
    while (Executed < Frames || (Executed < MaxFrames && Engine.GetPendingSimulationSteps() > 0u)) {
        core::Result<runtime::FrameEnd> Ended = Engine.StepFrame();
        if (!Ended) {
            return core::Fail(
                std::move(Ended).error().WithContext(std::format("frame {} of {}", Executed + 1u, Frames))
            );
        }
        if (*Ended == runtime::FrameEnd::Quit) {
            break;
        }
        ++Executed;
    }
    return Executed;
}

[[nodiscard]] core::Json ValueOrError(core::Result<core::Json> Result) {
    return Result ? *std::move(Result) : core::Json{{"error", Result.error().Message}};
}

}  // namespace

core::Result<core::Json> EditorCommandRegistry::HandleSimStep(const SimStepParams& Params) {
    const u64 Frames = Params.Frames;
    core::Result<StagedInputs> Staged = StageInputs(Params.Inputs, TargetRuntime);
    if (!Staged) {
        return core::Fail(std::move(Staged).error());
    }
    for (const platform::InputFrame& Frame : Staged->Frames) {
        TargetRuntime.GetPlatform().InjectInput(Frame);
    }

    const bool Paused = TargetRuntime.IsSimulationPaused();
    core::Result<u64> Executed = StepSimulation(TargetRuntime, Frames);
    if (!Executed) {
        return core::Fail(std::move(Executed).error());
    }
    const runtime::RuntimeStats& RStats = TargetRuntime.GetStats();
    core::Json Response{
        {"frames_requested", Frames},
        {"frames_executed", *Executed},
        {"total_frames", RStats.FramesExecuted},
        {"sim_ticks", RStats.SimTicksExecuted},
        {"simulation_paused", Paused},
        {"game_paused", TargetRuntime.IsGamePaused()},
    };
    if (Paused) {
        Response["paused_ticks_stepped"] = Frames - TargetRuntime.GetPendingSimulationSteps();
    }
    if (!Staged->ActionContexts.IsEmpty() || !Staged->AxisContexts.IsEmpty()) {
        Response["resolved_inputs"] = {
            {"actions", std::move(Staged->ActionContexts)},
            {"axes", std::move(Staged->AxisContexts)},
        };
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
            Parts[Name] = ValueOrError(HandleEngineState(EngineStateParams{.Subsystem = Name}));
        }
        Out["engine_state"] = std::move(Parts);
    }
    if (!Specification.Query.IsNull()) {
        core::Result<core::Json> Queried = Invoke("world_query", Specification.Query, *RunningSource);
        if (!Queried) {
            Queried = core::Fail(std::move(Queried).error().WithContext("world_query"));
        }
        Out["query"] = ValueOrError(std::move(Queried));
    }
    if (Specification.Input) {
        Out["input"] = TargetRuntime.GetInputActionMap().InspectLastResolved();
    }
    const core::Json& Capture = Specification.Capture;
    if (!Capture.IsNull() && !(Capture.IsBool() && !Capture.AsBool().value_or(false))) {
        const core::Result<RenderCaptureParams> CaptureParams =
            core::FieldCodec<RenderCaptureParams>::FromJson(Capture.IsObject() ? Capture : core::Json::MakeObject());
        Out["capture"] = CaptureParams ? ValueOrError(HandleRenderCapture(*CaptureParams))
                                       : core::Json{{"error", CaptureParams.error().Message}};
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
        core::Result<runtime::FrameEnd> Ended = TargetRuntime.StepFrame();
        if (!Ended) {
            return core::Fail(std::move(Ended).error().WithContext("the rewind stopped while it replayed its ticks"));
        }
        if (*Ended == runtime::FrameEnd::Quit) {
            return core::Fail(core::ErrorCode::Cancelled, "the engine quit while the rewind replayed its ticks");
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
