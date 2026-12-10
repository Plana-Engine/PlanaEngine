// Agent simulation tools: sim_step with its observation, sim_set_speed and timeline_inspect.

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/TimelineComponent.h"
#include "plana/world/World.h"

namespace plana::agent {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
core::Result<core::Json> AgentDispatcher::HandleSimStep(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const u64 Frames = Reader.ReadU64("frames", 1);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (Frames > 100000ULL) {
        return core::Fail(core::ErrorCode::InvalidData, "'frames' exceeds single-call safety cap (100000)");
    }

    // Validate 'observe' before stepping: the step itself cannot be rolled back.
    const core::Json* Observe = nullptr;
    if (Params.Contains("observe") && !Params["observe"].IsNull()) {
        if (core::Result<void> Valid = ValidateObserveSpecification(Params["observe"]); !Valid) {
            return core::Fail(std::move(Valid).error());
        }
        Observe = &Params["observe"];
    }

    const platform::InputActionMap& Actions = TargetRuntime.GetInputActionMap();
    core::Json ActionContexts = core::Json::MakeObject();
    core::Json AxisContexts = core::Json::MakeObject();

    std::vector<platform::InputFrame> StagedInputs;
    if (Params.Contains("inputs") && !Params["inputs"].IsNull()) {
        if (!Params["inputs"].IsArray()) {
            return core::Fail(core::ErrorCode::InvalidData, "'inputs' must be an array of InputFrame objects");
        }
        StagedInputs.reserve(Params["inputs"].Size());
        for (const core::Json& InObject : Params["inputs"].Elements()) {
            if (!InObject.IsObject()) {
                return core::Fail(core::ErrorCode::InvalidData, "each entry in 'inputs' must be an object");
            }
            platform::InputFrame Frame{};
            if (InObject.Contains("move_axis") && !InObject["move_axis"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["move_axis"], Frame.MoveAxis, Error)) {
                    return core::Fail(core::ErrorCode::InvalidData, std::format("inputs.move_axis: {}", Error));
                }
            }
            if (InObject.Contains("look_delta") && !InObject["look_delta"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["look_delta"], Frame.LookDelta, Error)) {
                    return core::Fail(core::ErrorCode::InvalidData, std::format("inputs.look_delta: {}", Error));
                }
            }
            AgentParamsReader InputReader(InObject);
            Frame.LeftTrigger = InputReader.ReadF32("left_trigger", 0.0f);
            Frame.RightTrigger = InputReader.ReadF32("right_trigger", 0.0f);
            Frame.RawLeftTrigger = InputReader.ReadF32("raw_left_trigger", 0.0f);
            Frame.RawRightTrigger = InputReader.ReadF32("raw_right_trigger", 0.0f);
            Frame.HasGamepadAnalog = InputReader.ReadBool("has_gamepad_analog", false);
            if (core::Result<void> Read = InputReader.Finish(); !Read) {
                return core::Fail(std::move(Read).error());
            }
            const bool ExplicitGamepadFlag =
                InObject.Contains("has_gamepad_analog") && !InObject["has_gamepad_analog"].IsNull();
            if (!ExplicitGamepadFlag &&
                ((InObject.Contains("raw_left_trigger") && !InObject["raw_left_trigger"].IsNull()) ||
                 (InObject.Contains("raw_right_trigger") && !InObject["raw_right_trigger"].IsNull()))) {
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("raw_left_stick") && !InObject["raw_left_stick"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["raw_left_stick"], Frame.RawLeftStick, Error)) {
                    return core::Fail(core::ErrorCode::InvalidData, std::format("inputs.raw_left_stick: {}", Error));
                }
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("raw_right_stick") && !InObject["raw_right_stick"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["raw_right_stick"], Frame.RawRightStick, Error)) {
                    return core::Fail(core::ErrorCode::InvalidData, std::format("inputs.raw_right_stick: {}", Error));
                }
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("keys") && !InObject["keys"].IsNull()) {
                if (!InObject["keys"].IsArray()) {
                    return core::Fail(core::ErrorCode::InvalidData, "'inputs.keys' must be an array of KeyCode names");
                }
                for (const auto& KeyName : InObject["keys"].Elements()) {
                    // The tool schema already refuses non-string entries.
                    const std::optional<platform::KeyCode> Key =
                        core::EnumFromName<platform::KeyCode>(*KeyName.AsString());
                    if (!Key) {
                        return core::Fail(core::ErrorCode::InvalidData, "unknown KeyCode name in 'inputs.keys'");
                    }
                    Frame.SetKeyDown(*Key, true);
                }
            }
            if (InObject.Contains("actions") && !InObject["actions"].IsNull()) {
                if (!InObject["actions"].IsArray()) {
                    return core::Fail(
                        core::ErrorCode::InvalidData,
                        "'inputs.actions' must be an array of input action names"
                    );
                }
                for (const auto& ActionName : InObject["actions"].Elements()) {
                    if (!ActionName.IsString()) {
                        return core::Fail(core::ErrorCode::InvalidData, "'inputs.actions' entries must be strings");
                    }
                    const auto& NameRef = *ActionName.AsString();
                    std::string Context;
                    if (std::string Error; !Actions.ApplyActionToFrame(NameRef, Frame, Context, Error)) {
                        return core::Fail(core::ErrorCode::NotFound, std::format("inputs.actions: {}", Error));
                    }
                    ActionContexts[NameRef] = Context;
                }
            }
            if (InObject.Contains("axes") && !InObject["axes"].IsNull()) {
                if (!InObject["axes"].IsObject()) {
                    return core::Fail(
                        core::ErrorCode::InvalidData,
                        "'inputs.axes' must be an object of axis name -> number"
                    );
                }
                for (const auto& AxisItem : InObject["axes"].Members()) {
                    const std::string& AxisName = AxisItem.first;
                    const core::Json& AxisValue = AxisItem.second;
                    if (!AxisValue.IsNumber()) {
                        return core::Fail(
                            core::ErrorCode::InvalidData,
                            std::format("inputs.axes.{} must be a number", AxisName)
                        );
                    }
                    std::string Context;
                    if (std::string Error;
                        !Actions.ApplyAxisToFrame(AxisName, AxisValue.AsF32().value_or(0.0f), Frame, Context, Error)) {
                        return core::Fail(core::ErrorCode::NotFound, std::format("inputs.axes: {}", Error));
                    }
                    AxisContexts[AxisName] = Context;
                }
            }
            const u32 RepeatCount = InputReader.ReadU32("repeat", 1u);
            if (core::Result<void> Read = InputReader.Finish(); !Read) {
                return core::Fail(std::move(Read).error());
            }
            if (RepeatCount == 0u || RepeatCount > 10000u) {
                return core::Fail(core::ErrorCode::InvalidData, "'inputs.repeat' must be in 1..10000");
            }
            if (StagedInputs.size() + RepeatCount > 100000u) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    "total expanded 'inputs' count exceeds safety cap (100000)"
                );
            }
            for (u32 Rep = 0; Rep < RepeatCount; ++Rep) {
                StagedInputs.push_back(Frame);
            }
        }
    }

    for (const platform::InputFrame& Frame : StagedInputs) {
        TargetRuntime.GetPlatform().InjectInput(Frame);
    }

    // While the simulation is paused (DevTools F9), each requested frame advances one fixed tick at normal speed,
    // the same as DevTools F10, instead of running zero-dt ticks that change nothing.
    const bool Paused = TargetRuntime.IsSimulationPaused();
    if (Paused) {
        TargetRuntime.RequestSimulationStep(static_cast<u32>(Frames));
    }
    u64 Executed = TargetRuntime.StepFrames(Frames);
    if (Paused) {
        // A windowed runtime measures real time, so a frame can run no tick: keep stepping (bounded) until every
        // queued tick has run. Headless deterministic runs one tick per frame and never enters this loop.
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
    };
    if (Paused) {
        Response["paused_ticks_stepped"] = Frames - TargetRuntime.GetPendingSimulationSteps();
    }
    if (!ActionContexts.IsEmpty() || !AxisContexts.IsEmpty()) {
        // Which input context's binding each name resolved to (lets the agent spot a wrong-context guess).
        Response["resolved_inputs"] = {{"actions", std::move(ActionContexts)}, {"axes", std::move(AxisContexts)}};
    }
    if (Observe != nullptr) {
        Response["observe"] = BuildObservation(*Observe);
    }
    return Response;
}

core::Result<void> AgentDispatcher::ValidateObserveSpecification(const core::Json& Specification) {
    if (!Specification.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "'observe' must be an object");
    }
    for (const auto& Item : Specification.Members()) {
        const std::string& Key = Item.first;
        const core::Json& Value = Item.second;
        if (Key == "entities") {
            if (!Value.IsArray()) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    "'observe.entities' must be an array of names or {name|uuid} objects"
                );
            }
            for (const core::Json& Entry : Value.Elements()) {
                if (!Entry.IsString() && !Entry.IsObject()) {
                    return core::Fail(
                        core::ErrorCode::InvalidData,
                        "'observe.entities' entries must be a name string or an object"
                    );
                }
            }
        } else if (Key == "subsystems") {
            if (!Value.IsArray() || !std::ranges::all_of(Value.Elements(), [](const core::Json& V) {
                    return V.IsString();
                })) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    "'observe.subsystems' must be an array of subsystem names"
                );
            }
        } else if (Key == "game" || Key == "input") {
            if (!Value.IsBool()) {
                return core::Fail(core::ErrorCode::InvalidData, std::format("'observe.{}' must be a boolean", Key));
            }
        } else if (Key == "capture") {
            if (!Value.IsObject() && !Value.IsBool()) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    "'observe.capture' must be a boolean or a render_capture params object"
                );
            }
        } else {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("unknown 'observe.{}' (expected entities, subsystems, game, input, capture)", Key)
            );
        }
    }
    return {};
}

core::Json AgentDispatcher::BuildObservation(const core::Json& Specification) {
    // Errors here are reported per item instead of failing the call, because the frames already ran.
    core::Json Out = core::Json::MakeObject();
    if (Specification.Contains("entities")) {
        core::Json Entities = core::Json::MakeArray();
        for (const core::Json& Item : Specification["entities"].Elements()) {
            const core::Json Query = Item.IsString() ? core::Json{{"name", Item}} : Item;
            core::Result<core::Json> Inspected = HandleEntityInspect(Query);
            if (Inspected) {
                Entities.PushBack(std::move(Inspected).value());
            } else {
                Entities.PushBack({{"query", Item}, {"error", Inspected.error().Message}});
            }
        }
        Out["entities"] = std::move(Entities);
    }
    if (Specification.Contains("subsystems")) {
        core::Json Subsystems = core::Json::MakeObject();
        for (const core::Json& Name : Specification["subsystems"].Elements()) {
            core::Result<core::Json> Inspected = HandleSubsystemInspect({{"subsystem", Name}});
            if (Inspected) {
                Subsystems[*Name.AsString()] = std::move(Inspected).value();
            } else {
                Subsystems[*Name.AsString()] = {{"error", Inspected.error().Message}};
            }
        }
        Out["subsystems"] = std::move(Subsystems);
    }
    if (Specification["game"].AsBool().value_or(false)) {
        (void)TargetRuntime.InspectSubsystem("game", Out["game"]);
    }
    if (Specification["input"].AsBool().value_or(false)) {
        Out["input"] = TargetRuntime.GetInputActionMap().InspectLastResolved();
    }
    if (Specification.Contains("capture") &&
        !(Specification["capture"].IsBool() && !Specification["capture"].AsBool().value_or(false))) {
        const core::Json CaptureParams =
            Specification["capture"].IsObject() ? Specification["capture"] : core::Json::MakeObject();
        core::Result<core::Json> Captured = HandleRenderCapture(CaptureParams);
        if (Captured) {
            Out["capture"] = std::move(Captured).value();
        } else {
            Out["capture"] = {{"error", Captured.error().Message}};
        }
    }
    return Out;
}

core::Result<core::Json> AgentDispatcher::HandleSimSetSpeed(const core::Json& Params) {
    if (!Params.Contains("speed")) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "sim_set_speed needs speed ({} to {}; 1 = normal, 0.25 = quarter speed, 2 = double)",
                runtime::Runtime::MinPlaySpeed,
                runtime::Runtime::MaxPlaySpeed
            )
        );
    }
    AgentParamsReader Reader(Params);
    const f64 Speed = Reader.ReadF64("speed", 1.0);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (Speed < runtime::Runtime::MinPlaySpeed || Speed > runtime::Runtime::MaxPlaySpeed) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "speed must be between {} and {}",
                runtime::Runtime::MinPlaySpeed,
                runtime::Runtime::MaxPlaySpeed
            )
        );
    }
    const f64 Previous = TargetRuntime.GetPlaySpeed();
    TargetRuntime.SetPlaySpeed(Speed);
    return core::Json{
        {"speed", TargetRuntime.GetPlaySpeed()},
        {"previous_speed", Previous},
        {"paused", TargetRuntime.IsSimulationPaused()},
    };
}

core::Result<core::Json> AgentDispatcher::HandleTimelineInspect(const core::Json& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    // Target: uuid / name, or the first timeline in entity order.
    world::EntityId Entity{};
    const bool Explicit =
        (Params.Contains("uuid") && !Params["uuid"].IsNull()) || (Params.Contains("name") && !Params["name"].IsNull());
    if (Explicit) {
        const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params);
        if (!Resolved) {
            return core::Fail(Resolved.error());
        }
        Entity = *Resolved;
    } else {
        WorldRef.Each<world::TimelineComponent>([&](world::EntityId Candidate, world::TimelineComponent&) {
            if (!Entity.IsValid()) {
                Entity = Candidate;
            }
        });
    }
    const auto* Timeline = WorldRef.TryGet<world::TimelineComponent>(Entity);
    if (Timeline == nullptr) {
        return core::Fail(
            core::ErrorCode::NotFound,
            Explicit ? "target entity has no Timeline component" : "the world has no Timeline entity"
        );
    }

    const auto RefJson = [&WorldRef](const world::EntityRef& Ref) {
        const world::EntityId Resolved = WorldRef.Resolve(Ref);
        const auto* NameEntry = WorldRef.TryGet<world::NameComponent>(Resolved);
        return core::Json{
            {"uuid", Ref.IsSet() ? Ref.Id.ToString() : std::string{}},
            {"resolved", Resolved.IsValid()},
            {"name", NameEntry != nullptr ? NameEntry->Name : std::string{}},
        };
    };
    const auto* Clock = WorldRef.TryGetResource<world::AudioClock>();
    // Before the timeline's first tick there is no runtime state yet: report zero time, nothing loaded.
    const world::TimelineRuntimeComponent NotStepped{};
    const auto* TimelineRunPtr = WorldRef.TryGet<world::TimelineRuntimeComponent>(Entity);
    const world::TimelineRuntimeComponent& TimelineRun = (TimelineRunPtr != nullptr) ? *TimelineRunPtr : NotStepped;
    return core::Json{
        {"uuid", WorldRef.GetUuid(Entity).ToString()},
        {"playing", Timeline->Playing && !TimelineRun.AtEnd},
        {"time_sec", TimelineRun.TimeSec},
        {"duration_sec", TimelineRun.DurationSec},
        {"clip_path", Timeline->ClipPath},
        {"camera_clip_path", Timeline->CameraClipPath},
        {"audio_path", Timeline->AudioPath},
        {"clip_ready", TimelineRun.ClipReady},
        {"audio_ready", TimelineRun.AudioReady},
        {"cut_count", TimelineRun.CutCount},
        {"seek_count", TimelineRun.SeekCount},
        {"audio_clock",
         {
             {"frames", (Clock != nullptr) ? Clock->Frames : 0u},
             {"seconds", (Clock != nullptr) ? Clock->GetSec() : 0.0},
             {"sample_rate", (Clock != nullptr) ? Clock->SampleRate : 0u},
         }},
        {"bindings",
         {
             {"performer", RefJson(Timeline->Performer)},
             {"camera", RefJson(Timeline->Camera)},
             {"light", RefJson(Timeline->Light)},
         }},
    };
}

}  // namespace plana::agent
