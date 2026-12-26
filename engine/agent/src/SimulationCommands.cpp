#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CommandTargets.h"
#include "EditorCommandGroups.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/ClosestName.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputPrompt.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

struct StagedInputs {
    std::vector<platform::InputFrame> Frames;
    // The input context that answered each action and axis name.
    core::Json ActionContexts = core::Json::MakeObject();
    core::Json AxisContexts = core::Json::MakeObject();
};

[[nodiscard]] std::string SuggestKeyCode(std::string_view KeyName) {
    const std::string_view Closest = core::FindClosestName(KeyName, core::EnumNames<platform::KeyCode>);
    return Closest.empty() ? " (e.g. KeyW, Space, MouseLeft, GamepadSouth)"
                           : std::format("; did you mean '{}'?", Closest);
}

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
                std::format("unknown KeyCode name '{}' in '{}'{}", KeyName, Where, SuggestKeyCode(KeyName))
            );
        }
        Held.Add(*Key);
    }
    return {};
}

struct SimGamepadParams {
    std::vector<std::string> Keys;
    core::Vec2 LeftStick{0.0f, 0.0f};
    core::Vec2 RightStick{0.0f, 0.0f};
    f32 LeftTrigger = 0.0f;
    f32 RightTrigger = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimGamepadParams>()
                                                           .Field("Keys", &SimGamepadParams::Keys)
                                                           .Describe("Gamepad KeyCode names held this frame")
                                                           .Field("LeftStick", &SimGamepadParams::LeftStick)
                                                           .Describe("[right, up], each -1 to 1, before the deadzone")
                                                           .Field("RightStick", &SimGamepadParams::RightStick)
                                                           .Describe("[right, up], each -1 to 1, before the deadzone")
                                                           .Field("LeftTrigger", &SimGamepadParams::LeftTrigger)
                                                           .Range(0.0, 1.0)
                                                           .Field("RightTrigger", &SimGamepadParams::RightTrigger)
                                                           .Range(0.0, 1.0)
                                                           .Build();
        return Descriptor;
    }
};

struct SimInputFrameParams {
    core::Vec2 MoveAxis{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};
    std::optional<core::Vec2> Pointer;
    std::vector<std::string> Keys;
    std::vector<std::string> Actions;
    std::unordered_map<core::StringId, f32, core::StringIdHasher> Axes;
    std::vector<SimGamepadParams> Gamepads;
    std::string TypedText;
    u32 Repeat = 1;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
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
                .Field("TypedText", &SimInputFrameParams::TypedText)
                .Describe(
                    "Text a person types into the game's text field that was clicked before; keys edit it, e.g. Enter"
                )
                .Field("Repeat", &SimInputFrameParams::Repeat)
                .Range(1.0, 10000.0)
                .Build();
        return Descriptor;
    }
};

struct SimObserveParams {
    std::vector<std::string> Entities;
    std::vector<std::string> EngineState;
    core::Json Query;
    bool Input = false;
    core::Json Capture;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<SimObserveParams>("What to report after stepping")
                .Field("Entities", &SimObserveParams::Entities)
                .Describe("Entities to inspect, by uuid or name")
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
};

struct SimStepParams {
    std::optional<u64> Frames;
    std::vector<SimInputFrameParams> Inputs;
    std::optional<SimObserveParams> Observe;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimStepParams>()
                                                           .Field("Frames", &SimStepParams::Frames)
                                                           .Range(0.0, 100000.0)
                                                           .Describe("Left out: as many as inputs hold, at least 1")
                                                           .Field("Inputs", &SimStepParams::Inputs)
                                                           .Describe("The input of each frame, from the first")
                                                           .Field("Observe", &SimStepParams::Observe)
                                                           .Describe("What to read after the last frame")
                                                           .Build();
        return Descriptor;
    }
};

struct SimSetPausedParams {
    bool Paused = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimSetPausedParams>()
                                                           .Field("Paused", &SimSetPausedParams::Paused)
                                                           .Required()
                                                           .Describe("false lets it run")
                                                           .Build();
        return Descriptor;
    }
};

struct SimSetSpeedParams {
    f64 Speed = 1.0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimSetSpeedParams>()
                                                           .Field("Speed", &SimSetSpeedParams::Speed)
                                                           .Required()
                                                           .Range(0.05, 4.0)
                                                           .Describe("1 is normal speed")
                                                           .Build();
        return Descriptor;
    }
};

struct SimRewindParams {
    f64 TimeSec = 0.0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimRewindParams>()
                                                           .Field("TimeSec", &SimRewindParams::TimeSec)
                                                           .Required()
                                                           .Range(0.0, 3600.0)
                                                           .Describe("Game seconds since the scene started running")
                                                           .Build();
        return Descriptor;
    }
};

struct SimStopParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SimStopParams>().Build();
        return Descriptor;
    }
};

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
        Gamepad.RawRightStick += core::Vec2{Given.RightStick.x, -Given.RightStick.y};  // raw is down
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

struct SequencePreviewParams {
    std::string Uuid;
    f64 TimeSec = 0.0;
    bool Playing = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SequencePreviewParams>()
                                                           .Field("Uuid", &SequencePreviewParams::Uuid)
                                                           .Required()
                                                           .Describe("Entity with the SequencePlayer, by uuid or name")
                                                           .Field("TimeSec", &SequencePreviewParams::TimeSec)
                                                           .Range(0.0, 86400.0)
                                                           .Describe("The moment to show, from the sequence's start")
                                                           .Field("Playing", &SequencePreviewParams::Playing)
                                                           .Describe("true plays on from there")
                                                           .Build();
        return Descriptor;
    }
};

[[nodiscard]] core::Result<platform::InputFrame> MakeInputFrame(
    const SimInputFrameParams& Input,
    const runtime::Runtime& Engine,
    StagedInputs& Staged
) {
    const auto& Bindings = Engine.GetWorld().GetTuning<platform::InputBindingsParams>();
    const core::StringId PlayerContext = Engine.GetInputContext();
    platform::InputFrame Frame;
    Frame.InjectedMove = Input.MoveAxis;
    Frame.LookDelta = Input.LookDelta;
    if (Input.Pointer.has_value()) {
        Frame.PointerPosition = Engine.GameViewToWindow(*Input.Pointer);
    }
    if (core::Result<void> Held = HoldKeys(Input.Keys, "inputs.keys", Frame.KeysDown); !Held) {
        return core::Fail(std::move(Held).error());
    }
    if (!Input.TypedText.empty()) {
        Frame.Text.Type(Input.TypedText);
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

// A key edits text once when it goes down, like the first press of a real key.
void AddTextEditPresses(const platform::InputFrame& Previous, platform::InputFrame& Frame) {
    using platform::KeyCode;
    for (const KeyCode Key : core::EnumValues<KeyCode>) {
        if (Frame.IsKeyDown(Key) && !Previous.IsKeyDown(Key)) {
            Frame.Text.Edits.push_back({
                .Key = Key,
                .Shift = Frame.IsKeyDown(KeyCode::LeftShift) || Frame.IsKeyDown(KeyCode::RightShift),
                .Control = Frame.IsKeyDown(KeyCode::LeftControl) || Frame.IsKeyDown(KeyCode::RightControl),
            });
        }
    }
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
        if (Input.Repeat == 0u) {
            continue;
        }
        AddTextEditPresses(Staged.Frames.empty() ? platform::InputFrame{} : Staged.Frames.back(), *Frame);
        Staged.Frames.push_back(*Frame);
        // Only the first of the repeated frames types.
        Frame->Text = {};
        Staged.Frames.insert(Staged.Frames.end(), Input.Repeat - 1u, *Frame);
    }
    return Staged;
}

// Each input enters the engine with its own frame, so none is left waiting when the engine stops early.
[[nodiscard]] core::Result<u64> StepFramesWithInputs(
    EditorCommandRegistry& Commands,
    u64 Frames,
    const std::vector<platform::InputFrame>& Inputs
) {
    for (u64 Frame = 0; Frame < Frames; ++Frame) {
        if (Frame < Inputs.size()) {
            Commands.GetRuntime().GetPlatform().InjectGameInput(Inputs[Frame]);
        }
        core::Result<runtime::FrameEnd> Ended = Commands.StepFrame();
        if (!Ended) {
            return core::Fail(std::move(Ended).error().WithContext(std::format("frame {} of {}", Frame + 1u, Frames)));
        }
        if (*Ended == runtime::FrameEnd::Quit) {
            return Frame;
        }
    }
    return Frames;
}

[[nodiscard]] core::Json ValueOrError(core::Result<core::Json> Result) {
    return Result ? *std::move(Result) : core::Json{{"error", Result.error().Message}};
}

core::Json BuildObservation(EditorCommandRegistry& Commands, const SimObserveParams& Specification) {
    core::Json Out = core::Json::MakeObject();
    if (!Specification.Entities.empty()) {
        core::Json Entities = core::Json::MakeArray();
        for (const std::string& Uuid : Specification.Entities) {
            core::Result<core::Json> Inspected =
                Commands.Invoke("entity_inspect", {{"uuid", Uuid}}, Commands.GetRunningSource());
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
            Parts[Name] =
                ValueOrError(Commands.Invoke("engine_state", {{"subsystem", Name}}, Commands.GetRunningSource()));
        }
        Out["engine_state"] = std::move(Parts);
    }
    if (!Specification.Query.IsNull()) {
        core::Result<core::Json> Queried =
            Commands.Invoke("world_query", Specification.Query, Commands.GetRunningSource());
        if (!Queried) {
            Queried = core::Fail(std::move(Queried).error().WithContext("world_query"));
        }
        Out["query"] = ValueOrError(std::move(Queried));
    }
    if (Specification.Input) {
        Out["input"] = Commands.GetRuntime().GetInputActionMap().InspectLastResolved();
    }
    const core::Json& Capture = Specification.Capture;
    if (!Capture.IsNull() && !(Capture.IsBool() && !Capture.AsBool().value_or(false))) {
        Out["capture"] = ValueOrError(Commands.Invoke(
            "render_capture",
            Capture.IsObject() ? Capture : core::Json::MakeObject(),
            Commands.GetRunningSource()
        ));
    }
    return Out;
}

// A rewind replays its ticks over several frames and pauses at their end by itself.
core::Result<void> CheckNotRewinding(const runtime::Runtime& TargetRuntime) {
    if (TargetRuntime.GetRewindTimeline().Seeking) {
        return core::Fail(core::ErrorCode::Refused, "a rewind is replaying its ticks; it pauses when it is done");
    }
    return {};
}

core::Result<core::Json> HandleSimStep(EditorCommandRegistry& Commands, const SimStepParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    if (core::Result<void> Free = CheckNotRewinding(TargetRuntime); !Free) {
        return core::Fail(std::move(Free).error());
    }
    core::Result<StagedInputs> Staged = StageInputs(Params.Inputs, TargetRuntime);
    if (!Staged) {
        return core::Fail(std::move(Staged).error());
    }
    const u64 Frames = Params.Frames.value_or(std::max<u64>(Staged->Frames.size(), 1u));
    if (Staged->Frames.size() > Frames) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "'inputs' hold {} frames but 'frames' is {}: leave 'frames' out to run them all",
                Staged->Frames.size(),
                Frames
            )
        );
    }

    const bool Paused = TargetRuntime.IsSimulationPaused();
    TargetRuntime.RequestSimulationStep(static_cast<u32>(Frames));
    core::Result<u64> Executed = StepFramesWithInputs(Commands, Frames, Staged->Frames);
    if (!Executed) {
        return core::Fail(std::move(Executed).error());
    }
    if (Commands.IsStopAsked()) {
        TargetRuntime.DropSimulationSteps();
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("the person stopped sim_step after {} of {} frames", *Executed, Frames)
        );
    }
    const runtime::RuntimeStats& RStats = TargetRuntime.GetStats();
    core::Json Response{
        {"frames_requested", Frames},
        {"frames_executed", *Executed},
        {"total_frames", RStats.FramesExecuted},
        {"sim_ticks", TargetRuntime.GetSimTick()},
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
        Response["observe"] = BuildObservation(Commands, *Params.Observe);
    }
    return Response;
}

core::Result<core::Json> HandleSimSetPaused(EditorCommandRegistry& Commands, const SimSetPausedParams& Params) {
    if (core::Result<void> Free = CheckNotRewinding(Commands.GetRuntime()); !Free) {
        return core::Fail(std::move(Free).error());
    }
    const bool Previous = Commands.GetRuntime().IsSimulationPaused();
    Commands.GetRuntime().SetSimulationPaused(Params.Paused);
    return core::Json{{"paused", Params.Paused}, {"previous_paused", Previous}};
}

core::Result<core::Json> HandleSimRewind(EditorCommandRegistry& Commands, const SimRewindParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    core::Result<core::Json> Started = TargetRuntime.RewindTo(Params.TimeSec);
    if (!Started) {
        return Started;
    }
    constexpr u32 MaxFrames = 100000;
    for (u32 Frame = 0; Frame < MaxFrames && TargetRuntime.GetRewindTimeline().Seeking; ++Frame) {
        core::Result<runtime::FrameEnd> Ended = Commands.StepFrame();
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

core::Result<core::Json> HandleSimStop(EditorCommandRegistry& Commands, const SimStopParams&) {
    if (Commands.GetRuntime().HasPlayLeftItsScene()) {
        if (core::Result<void> Kept = Commands.CheckNoWorkLost(WorkLostBy::LeavingOpenScene); !Kept) {
            return core::Fail(std::move(Kept).error());
        }
    }
    return Commands.GetRuntime().StopPlay();
}

core::Result<core::Json> HandleSequencePreview(EditorCommandRegistry& Commands, const SequencePreviewParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const core::Result<world::EntityId> Entity = ResolveTargetEntity(TargetRuntime.GetWorld(), Params.Uuid);
    if (!Entity) {
        return core::Fail(Entity.error());
    }
    const core::Uuid Player = TargetRuntime.GetWorld().GetUuid(*Entity);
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
        core::Result<runtime::FrameEnd> Ended = Commands.StepFrame();
        if (!Ended) {
            return core::Fail(std::move(Ended).error().WithContext("waiting for the sequence"));
        }
        if (*Ended == runtime::FrameEnd::Quit) {
            return core::Fail(core::ErrorCode::Cancelled, "the engine stopped while the sequence loaded");
        }
    }
    const std::optional<runtime::SequencePreview> Preview = TargetRuntime.TryGetSequencePreview();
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

core::Result<core::Json> HandleSimSetSpeed(EditorCommandRegistry& Commands, const SimSetSpeedParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const f64 Previous = TargetRuntime.GetPlaySpeed();
    TargetRuntime.SetPlaySpeed(Params.Speed);
    return core::Json{
        {"speed", TargetRuntime.GetPlaySpeed()},
        {"previous_speed", Previous},
        {"paused", TargetRuntime.IsSimulationPaused()},
    };
}

}  // namespace

std::vector<EditorCommand> ListSimulationCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleSimStep>(
            "sim_step",
            "Advance deterministic fixed-timestep simulation by N frames with optional per-frame inputs, "
            "then optionally observe the result in the same call. Each inputs[] entry is one frame "
            "(repeat=N for N frames); without frames it runs as many as inputs hold. An entry has: move_axis, "
            "look_delta (mouse), keys (KeyCode names "
            "such as "
            "\"KeyW\", \"Space\", \"GamepadSouth\", \"MouseLeft\"), pointer ([x, y] pixels of the game view, so a UI "
            "button is clicked with keys [\"MouseLeft\"] and pointer inside its NodeRuntime box, then a frame "
            "with the same pointer and no key) and/or "
            "input action names (actions: [\"jump\"], axes: {\"move_forward\": 1.0}), resolved against the "
            "active input context, then Default, then other contexts. observe: {entities (uuids or names), "
            "query (world_query params), engine_state (part names), input, capture}. While the simulation is "
            "paused (Editor), each frame advances one tick and the simulation stays paused"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleSimSetPaused>(
            "sim_set_paused",
            "Pause the simulation or let it run, like Editor's Play / Pause (F8). sim_step advances a paused "
            "simulation and leaves it paused. The game's own pause menu is separate"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleSimSetSpeed>(
            "sim_set_speed",
            "Set how fast the game plays for watching: 1 normal, below 1 slow motion (each tick advances "
            "less time), above 1 fast forward (more ticks per frame). Range 0.05 to 4; sound plays only "
            "at 1. The person changes it with Ctrl+- / Ctrl+= in Editor; set it back to 1 when you are done. "
            "Headless runs (deterministic clock) keep one tick per sim_step frame and ignore fast forward"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleSimRewind>(
            "sim_rewind",
            "Rewind the simulation to an earlier moment of this scene's play, like the timeline slider of "
            "Editor's paused toolbar: time_sec is game seconds since the scene started running (engine_state "
            "runtime: rewind.length_sec is the latest). The scene's start loads again and the recorded input "
            "replays up to that moment, then the simulation pauses; unsaved scene edits stay unsaved. Later "
            "moments stay reachable until a tick moves game time again (play or sim_step), which starts a new "
            "play from there"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleSimStop>(
            "sim_stop",
            "End play like Editor's Stop: the world goes back to how it was when play started (the scene "
            "file play started in, with every unsaved scene edit, those made while playing included) and the "
            "simulation pauses, ready for editing. What the game itself changed (movement, spawns, health, "
            "game state) is gone; unsaved edits stay unsaved (scene_save keeps them). stopped is false when "
            "play had not started. It also ends a sequence_preview"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleSequencePreview>(
            "sequence_preview",
            "Show one moment of a cutscene without starting the game, like dragging Editor's Timeline: the entity "
            "uuid's SequencePlayer goes to time_sec and its camera, animation and lights show that moment "
            "(render_capture to see it); playing true lets it play on from there with its sound. Only while editing "
            "(sim_stop first). Nothing else in the scene moves, and no save keeps what it moved. Hair and cloth "
            "start from rest at every jump. sim_stop ends it; so does starting play"
        ),
    };
}

}  // namespace plana::agent
