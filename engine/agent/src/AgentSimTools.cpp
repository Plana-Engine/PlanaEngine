// Agent simulation tools: sim_step with its observation, sim_set_speed and timeline_play/pause/seek/inspect.

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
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
bool AgentDispatcher::HandleSimStep(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    u64 Frames = 1;
    if (!ReadOptionalU64(Params, "frames", 1, Frames, OutError)) {
        return false;
    }
    if (Frames > 100000ULL) {
        OutError = "'frames' exceeds single-call safety cap (100000)";
        return false;
    }

    // Validate 'observe' before stepping: the step itself cannot be rolled back.
    const core::Json* Observe = nullptr;
    if (Params.Contains("observe") && !Params["observe"].IsNull()) {
        if (!ValidateObserveSpecification(Params["observe"], OutError)) {
            return false;
        }
        Observe = &Params["observe"];
    }

    const platform::InputActionMap& Actions = TargetRuntime.GetInputActionMap();
    core::Json ActionContexts = core::Json::MakeObject();
    core::Json AxisContexts = core::Json::MakeObject();

    std::vector<platform::InputFrame> StagedInputs;
    if (Params.Contains("inputs") && !Params["inputs"].IsNull()) {
        if (!Params["inputs"].IsArray()) {
            OutError = "'inputs' must be an array of InputFrame objects";
            return false;
        }
        StagedInputs.reserve(Params["inputs"].Size());
        for (const core::Json& InObject : Params["inputs"].Elements()) {
            if (!InObject.IsObject()) {
                OutError = "each entry in 'inputs' must be an object";
                return false;
            }
            platform::InputFrame Frame{};
            if (InObject.Contains("move_axis") && !InObject["move_axis"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["move_axis"], Frame.MoveAxis, Error)) {
                    OutError = std::format("inputs.move_axis: {}", Error);
                    return false;
                }
            }
            if (InObject.Contains("look_delta") && !InObject["look_delta"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["look_delta"], Frame.LookDelta, Error)) {
                    OutError = std::format("inputs.look_delta: {}", Error);
                    return false;
                }
            }
            if (!ReadOptionalF32(InObject, "left_trigger", 0.0f, Frame.LeftTrigger, OutError) ||
                !ReadOptionalF32(InObject, "right_trigger", 0.0f, Frame.RightTrigger, OutError) ||
                !ReadOptionalF32(InObject, "raw_left_trigger", 0.0f, Frame.RawLeftTrigger, OutError) ||
                !ReadOptionalF32(InObject, "raw_right_trigger", 0.0f, Frame.RawRightTrigger, OutError) ||
                !ReadOptionalBool(InObject, "has_gamepad_analog", false, Frame.HasGamepadAnalog, OutError)) {
                return false;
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
                    OutError = std::format("inputs.raw_left_stick: {}", Error);
                    return false;
                }
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("raw_right_stick") && !InObject["raw_right_stick"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["raw_right_stick"], Frame.RawRightStick, Error)) {
                    OutError = std::format("inputs.raw_right_stick: {}", Error);
                    return false;
                }
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("keys") && !InObject["keys"].IsNull()) {
                if (!InObject["keys"].IsArray()) {
                    OutError = "'inputs.keys' must be an array of KeyCode names";
                    return false;
                }
                for (const auto& KeyName : InObject["keys"].Elements()) {
                    // The tool schema already refuses non-string entries.
                    const std::optional<platform::KeyCode> Key =
                        core::EnumFromName<platform::KeyCode>(*KeyName.AsString());
                    if (!Key) {
                        OutError = "unknown KeyCode name in 'inputs.keys'";
                        return false;
                    }
                    Frame.SetKeyDown(*Key, true);
                }
            }
            if (InObject.Contains("actions") && !InObject["actions"].IsNull()) {
                if (!InObject["actions"].IsArray()) {
                    OutError = "'inputs.actions' must be an array of input action names";
                    return false;
                }
                for (const auto& ActionName : InObject["actions"].Elements()) {
                    if (!ActionName.IsString()) {
                        OutError = "'inputs.actions' entries must be strings";
                        return false;
                    }
                    const auto& NameRef = *ActionName.AsString();
                    std::string Context;
                    if (!Actions.ApplyActionToFrame(NameRef, Frame, Context, OutError)) {
                        OutError = std::format("inputs.actions: {}", OutError);
                        return false;
                    }
                    ActionContexts[NameRef] = Context;
                }
            }
            if (InObject.Contains("axes") && !InObject["axes"].IsNull()) {
                if (!InObject["axes"].IsObject()) {
                    OutError = "'inputs.axes' must be an object of axis name -> number";
                    return false;
                }
                for (const auto& AxisItem : InObject["axes"].Members()) {
                    const std::string& AxisName = AxisItem.first;
                    const core::Json& AxisValue = AxisItem.second;
                    if (!AxisValue.IsNumber()) {
                        OutError = std::format("inputs.axes.{} must be a number", AxisName);
                        return false;
                    }
                    std::string Context;
                    if (!Actions
                             .ApplyAxisToFrame(AxisName, AxisValue.AsF32().value_or(0.0f), Frame, Context, OutError)) {
                        OutError = std::format("inputs.axes: {}", OutError);
                        return false;
                    }
                    AxisContexts[AxisName] = Context;
                }
            }
            u32 RepeatCount = 1u;
            if (!ReadOptionalU32(InObject, "repeat", 1u, RepeatCount, OutError)) {
                return false;
            }
            if (RepeatCount == 0u || RepeatCount > 10000u) {
                OutError = "'inputs.repeat' must be in 1..10000";
                return false;
            }
            if (StagedInputs.size() + RepeatCount > 100000u) {
                OutError = "total expanded 'inputs' count exceeds safety cap (100000)";
                return false;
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
    OutResult = core::Json{
        {"frames_requested", Frames},
        {"frames_executed", Executed},
        {"total_frames", RStats.FramesExecuted},
        {"sim_ticks", RStats.SimTicksExecuted},
        {"simulation_paused", Paused},
    };
    if (Paused) {
        OutResult["paused_ticks_stepped"] = Frames - TargetRuntime.GetPendingSimulationSteps();
    }
    if (!ActionContexts.IsEmpty() || !AxisContexts.IsEmpty()) {
        // Which input context's binding each name resolved to (lets the agent spot a wrong-context guess).
        OutResult["resolved_inputs"] = {{"actions", std::move(ActionContexts)}, {"axes", std::move(AxisContexts)}};
    }
    if (Observe != nullptr) {
        OutResult["observe"] = BuildObservation(*Observe);
    }
    return true;
}

bool AgentDispatcher::ValidateObserveSpecification(const core::Json& Specification, std::string& OutError) {
    if (!Specification.IsObject()) {
        OutError = "'observe' must be an object";
        return false;
    }
    for (const auto& Item : Specification.Members()) {
        const std::string& Key = Item.first;
        const core::Json& Value = Item.second;
        if (Key == "entities") {
            if (!Value.IsArray()) {
                OutError = "'observe.entities' must be an array of names or {name|uuid} objects";
                return false;
            }
            for (const core::Json& Entry : Value.Elements()) {
                if (!Entry.IsString() && !Entry.IsObject()) {
                    OutError = "'observe.entities' entries must be a name string or an object";
                    return false;
                }
            }
        } else if (Key == "subsystems") {
            if (!Value.IsArray() || !std::ranges::all_of(Value.Elements(), [](const core::Json& V) {
                    return V.IsString();
                })) {
                OutError = "'observe.subsystems' must be an array of subsystem names";
                return false;
            }
        } else if (Key == "game" || Key == "input") {
            if (!Value.IsBool()) {
                OutError = std::format("'observe.{}' must be a boolean", Key);
                return false;
            }
        } else if (Key == "capture") {
            if (!Value.IsObject() && !Value.IsBool()) {
                OutError = "'observe.capture' must be a boolean or a render_capture params object";
                return false;
            }
        } else {
            OutError = std::format("unknown 'observe.{}' (expected entities, subsystems, game, input, capture)", Key);
            return false;
        }
    }
    return true;
}

core::Json AgentDispatcher::BuildObservation(const core::Json& Specification) {
    // Errors here are reported per item instead of failing the call, because the frames already ran.
    core::Json Out = core::Json::MakeObject();
    if (Specification.Contains("entities")) {
        core::Json Entities = core::Json::MakeArray();
        for (const core::Json& Item : Specification["entities"].Elements()) {
            const core::Json Query = Item.IsString() ? core::Json{{"name", Item}} : Item;
            core::Json Result;
            std::string Error;
            if (HandleEntityInspect(Query, Result, Error)) {
                Entities.PushBack(std::move(Result));
            } else {
                Entities.PushBack({{"query", Item}, {"error", Error}});
            }
        }
        Out["entities"] = std::move(Entities);
    }
    if (Specification.Contains("subsystems")) {
        core::Json Subsystems = core::Json::MakeObject();
        for (const core::Json& Name : Specification["subsystems"].Elements()) {
            core::Json Result;
            std::string Error;
            if (HandleSubsystemInspect({{"subsystem", Name}}, Result, Error)) {
                Subsystems[*Name.AsString()] = std::move(Result);
            } else {
                Subsystems[*Name.AsString()] = {{"error", Error}};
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
        core::Json Result;
        std::string Error;
        if (HandleRenderCapture(CaptureParams, Result, Error)) {
            Out["capture"] = std::move(Result);
        } else {
            Out["capture"] = {{"error", Error}};
        }
    }
    return Out;
}

bool AgentDispatcher::HandleSimSetSpeed(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    if (!Params.Contains("speed")) {
        OutError = std::format(
            "sim_set_speed needs speed ({} to {}; 1 = normal, 0.25 = quarter speed, 2 = double)",
            runtime::Runtime::MinPlaySpeed,
            runtime::Runtime::MaxPlaySpeed
        );
        return false;
    }
    f64 Speed = 1.0;
    if (!ReadOptionalF64(Params, "speed", 1.0, Speed, OutError)) {
        return false;
    }
    if (Speed < runtime::Runtime::MinPlaySpeed || Speed > runtime::Runtime::MaxPlaySpeed) {
        OutError = std::format(
            "speed must be between {} and {}",
            runtime::Runtime::MinPlaySpeed,
            runtime::Runtime::MaxPlaySpeed
        );
        return false;
    }
    const f64 Previous = TargetRuntime.GetPlaySpeed();
    TargetRuntime.SetPlaySpeed(Speed);
    OutResult = core::Json{
        {"speed", TargetRuntime.GetPlaySpeed()},
        {"previous_speed", Previous},
        {"paused", TargetRuntime.IsSimulationPaused()},
    };
    return true;
}

bool AgentDispatcher::HandleTimeline(
    std::string_view Action,
    const core::Json& Params,
    core::Json& OutResult,
    std::string& OutError
) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    // Target: uuid / name, or the first timeline in entity order.
    world::EntityId Entity{};
    const bool Explicit =
        (Params.Contains("uuid") && !Params["uuid"].IsNull()) || (Params.Contains("name") && !Params["name"].IsNull());
    if (Explicit) {
        if (!ResolveTargetEntity(WorldRef, Params, Entity, OutError)) {
            return false;
        }
    } else {
        WorldRef.Each<world::TimelineComponent>([&](world::EntityId Candidate, world::TimelineComponent&) {
            if (!Entity.IsValid()) {
                Entity = Candidate;
            }
        });
    }
    auto* Timeline = WorldRef.TryGet<world::TimelineComponent>(Entity);
    if (Timeline == nullptr) {
        OutError = Explicit ? "target entity has no Timeline component" : "the world has no Timeline entity";
        return false;
    }

    if (Action == "seek") {
        f64 Sec = 0.0;
        if (!Params.Contains("time_sec")) {
            OutError = "timeline_seek requires 'time_sec'";
            return false;
        }
        if (!ReadOptionalF64(Params, "time_sec", 0.0, Sec, OutError)) {
            return false;
        }
        if (Sec < 0.0 || Sec > 86400.0) {
            OutError = "'time_sec' must be within [0, 86400]";
            return false;
        }
        bool Play = Timeline->Playing;
        if (Params.Contains("play") && !Params["play"].IsNull()) {
            if (!Params["play"].IsBool()) {
                OutError = "'play' must be a boolean";
                return false;
            }
            Play = Params["play"].AsBool().value_or(false);
        }
        WorldRef.SendRequest(
            world::TimelineSeekRequest{.Target = WorldRef.MakeRef(Entity), .TimeSec = static_cast<f32>(Sec)}
        );
        Timeline->Playing = Play;
    } else if (Action == "play") {
        Timeline->Playing = true;
    } else if (Action == "pause") {
        Timeline->Playing = false;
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
    OutResult = core::Json{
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
    return true;
}

}  // namespace plana::agent
