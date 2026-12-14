// Agent simulation tools: sim_step with its observation and sim_set_speed.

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
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::agent {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
core::Result<core::Json> AgentDispatcher::HandleSimStep(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const u64 Frames = Reader.ReadU64("frames", 1);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    // The tool schema has checked 'observe' before stepping: the step itself cannot be rolled back.
    const core::Json* Observe =
        (Params.Contains("observe") && !Params["observe"].IsNull()) ? &Params["observe"] : nullptr;

    const auto& Bindings = TargetRuntime.GetWorld().GetTuning<platform::InputBindingsParams>();
    core::Json ActionContexts = core::Json::MakeObject();
    core::Json AxisContexts = core::Json::MakeObject();

    std::vector<platform::InputFrame> StagedInputs;
    if (Params.Contains("inputs") && !Params["inputs"].IsNull()) {
        StagedInputs.reserve(Params["inputs"].Size());
        for (const core::Json& InObject : Params["inputs"].Elements()) {
            platform::InputFrame Frame{};
            if (InObject.Contains("move_axis") && !InObject["move_axis"].IsNull()) {
                core::Result<core::Vec2> Parsed = core::FieldCodec<core::Vec2>::FromJson(InObject["move_axis"]);
                if (!Parsed) {
                    return core::Fail(std::move(Parsed).error().WithContext("inputs.move_axis"));
                }
                Frame.MoveAxis = *Parsed;
            }
            if (InObject.Contains("look_delta") && !InObject["look_delta"].IsNull()) {
                core::Result<core::Vec2> Parsed = core::FieldCodec<core::Vec2>::FromJson(InObject["look_delta"]);
                if (!Parsed) {
                    return core::Fail(std::move(Parsed).error().WithContext("inputs.look_delta"));
                }
                Frame.LookDelta = *Parsed;
            }
            if (InObject.Contains("pointer") && !InObject["pointer"].IsNull()) {
                core::Result<core::Vec2> Parsed = core::FieldCodec<core::Vec2>::FromJson(InObject["pointer"]);
                if (!Parsed) {
                    return core::Fail(std::move(Parsed).error().WithContext("inputs.pointer"));
                }
                Frame.PointerPosition = *Parsed;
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
                core::Result<core::Vec2> Parsed = core::FieldCodec<core::Vec2>::FromJson(InObject["raw_left_stick"]);
                if (!Parsed) {
                    return core::Fail(std::move(Parsed).error().WithContext("inputs.raw_left_stick"));
                }
                Frame.RawLeftStick = *Parsed;
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("raw_right_stick") && !InObject["raw_right_stick"].IsNull()) {
                core::Result<core::Vec2> Parsed = core::FieldCodec<core::Vec2>::FromJson(InObject["raw_right_stick"]);
                if (!Parsed) {
                    return core::Fail(std::move(Parsed).error().WithContext("inputs.raw_right_stick"));
                }
                Frame.RawRightStick = *Parsed;
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("keys") && !InObject["keys"].IsNull()) {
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
                for (const auto& ActionName : InObject["actions"].Elements()) {
                    const auto& NameRef = *ActionName.AsString();
                    core::Result<core::StringId> Context = platform::InputActionMap::ApplyActionToFrame(
                        Bindings,
                        core::StringId::FromText(NameRef),
                        Frame
                    );
                    if (!Context) {
                        return core::Fail(
                            core::ErrorCode::NotFound,
                            std::format("inputs.actions: {}", Context.error().Message)
                        );
                    }
                    ActionContexts[NameRef] = Context->GetText();
                }
            }
            if (InObject.Contains("axes") && !InObject["axes"].IsNull()) {
                for (const auto& AxisItem : InObject["axes"].Members()) {
                    const std::string& AxisName = AxisItem.first;
                    const core::Json& AxisValue = AxisItem.second;
                    core::Result<core::StringId> Context = platform::InputActionMap::ApplyAxisToFrame(
                        Bindings,
                        core::StringId::FromText(AxisName),
                        AxisValue.AsF32().value_or(0.0f),
                        Frame
                    );
                    if (!Context) {
                        return core::Fail(
                            core::ErrorCode::NotFound,
                            std::format("inputs.axes: {}", Context.error().Message)
                        );
                    }
                    AxisContexts[AxisName] = Context->GetText();
                }
            }
            const u32 RepeatCount = InputReader.ReadU32("repeat", 1u);
            if (core::Result<void> Read = InputReader.Finish(); !Read) {
                return core::Fail(std::move(Read).error());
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
        {"game_paused", TargetRuntime.IsGamePaused()},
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

core::Json AgentDispatcher::BuildObservation(const core::Json& Specification) {
    // Errors here are reported per item instead of failing the call, because the frames already ran.
    core::Json Out = core::Json::MakeObject();
    if (Specification.Contains("entities")) {
        core::Json Entities = core::Json::MakeArray();
        for (const core::Json& Item : Specification["entities"].Elements()) {
            core::Result<core::Json> Inspected = HandleEntityInspect({{"uuid", Item}});
            if (Inspected) {
                Entities.PushBack(std::move(Inspected).value());
            } else {
                Entities.PushBack({{"query", Item}, {"error", Inspected.error().Message}});
            }
        }
        Out["entities"] = std::move(Entities);
    }
    if (Specification.Contains("engine_state")) {
        core::Json Parts = core::Json::MakeObject();
        for (const core::Json& Name : Specification["engine_state"].Elements()) {
            core::Result<core::Json> Inspected = HandleEngineState({{"subsystem", Name}});
            if (Inspected) {
                Parts[*Name.AsString()] = std::move(Inspected).value();
            } else {
                Parts[*Name.AsString()] = {{"error", Inspected.error().Message}};
            }
        }
        Out["engine_state"] = std::move(Parts);
    }
    if (Specification.Contains("query")) {
        // Through InvokeMethod, so the nested params meet world_query's schema like a direct call.
        core::Result<core::Json> Queried = InvokeMethod("world_query", Specification["query"], nullptr);
        Out["query"] = Queried ? std::move(Queried).value() : core::Json{{"error", Queried.error().Message}};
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
    // The tool schema requires speed and holds it to MinPlaySpeed..MaxPlaySpeed.
    AgentParamsReader Reader(Params);
    const f64 Speed = Reader.ReadF64("speed", 1.0);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    const f64 Previous = TargetRuntime.GetPlaySpeed();
    TargetRuntime.SetPlaySpeed(Speed);
    return core::Json{
        {"speed", TargetRuntime.GetPlaySpeed()},
        {"previous_speed", Previous},
        {"paused", TargetRuntime.IsSimulationPaused()},
    };
}

}  // namespace plana::agent
