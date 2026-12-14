// Agent playtest_run: plays a .playtest.json scenario through the agent tools and reports whether it reached its goal
// (ARCHITECTURE 3.6, AI Playtest).

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Angle.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

constexpr std::string_view PlaytestFileSuffix = ".playtest.json";
constexpr u32 PlaytestSchemaVersion = 1;
// How often the steps that hold an input until something happens look again (and turn the view again).
constexpr f64 ResteerIntervalSec = 0.1;

enum class PlaytestAction : u8 {
    Step,  // Hold Input (and Press) for DurationSec.
    MoveTo,  // Turn the view toward Position (or Entity) and hold Input until the character is within WithinM.
    LookAt,  // Turn the view to look at Position (or Entity).
    Use,  // Look at AimAt (or Entity), check the interactor focuses Entity, press Action, wait AfterSec.
    WaitUntil,  // Hold Input until Check is true.
    Check,  // Fail unless Check is true now.
    Call,  // Run one agent tool (Tool, Params): a request, a tuning patch, a capture.
};

enum class CheckCompare : u8 {
    Equals,
    NotEquals,
    AtLeast,
    AtMost,
};

// One value read with an agent tool and compared: {"tool", "params", "path" (a JSON Pointer into the tool's result),
// and one of "equals" / "not_equals" / "at_least" / "at_most"}. at_least and at_most compare numbers, and the length
// of an array or object.
struct PlaytestCheck {
    std::string Tool;
    core::Json Params = core::Json::MakeObject();
    std::string Path;
    CheckCompare Compare = CheckCompare::Equals;
    core::Json Value;
};

struct PlaytestStep {
    PlaytestAction Do = PlaytestAction::Step;
    std::string Label;
    f64 DurationSec = 0.0;
    // One sim_step inputs[] entry (keys, actions, axes, ...), held every frame of the step.
    core::Json Input = core::Json::MakeObject();
    // Actions pressed again every ResteerIntervalSec while the step holds Input (a held action is only one press).
    std::vector<std::string> Press;
    std::optional<core::Vec3> Position;
    std::string Entity;
    std::optional<core::Vec3> AimAt;
    f32 WithinM = 0.3f;
    f64 MaxSec = 30.0;
    std::string Action = "interact";
    f64 AfterSec = 1.0;
    PlaytestCheck Condition;  // WaitUntil and Check.
    std::string Tool;
    core::Json Params = core::Json::MakeObject();
};

struct PlaytestScenario {
    std::string Title;
    // Loaded before the first step when set; otherwise the scenario plays the scene already running.
    std::string Scene;
    // Checked after every step and while a step holds its input: the run fails as soon as one is true.
    std::vector<PlaytestCheck> FailIf;
    std::vector<PlaytestStep> Steps;
    // All true at the end = passed.
    std::vector<PlaytestCheck> Goal;
};

// Checks read with query tools only: a check that stepped, edited or ran a scenario would change what it checks.
void ReadCheck(core::JsonObjectReader& Reader, PlaytestCheck& Out, const std::vector<AgentToolSpecification>& Tools) {
    Reader.ReadRequired("tool", Out.Tool);
    if (!Out.Tool.empty()) {
        const auto Tool = std::ranges::find(Tools, std::string_view(Out.Tool), &AgentToolSpecification::Name);
        if (Tool == Tools.end()) {
            Reader.Fail("tool", std::format("'{}' is no agent tool", Out.Tool));
        } else if (Tool->Kind != AgentToolKind::Query) {
            Reader.Fail(
                "tool",
                std::format(
                    "'{}' is a {} tool; a check reads with a query tool",
                    Out.Tool,
                    AgentToolKindToString(Tool->Kind)
                )
            );
        }
    }
    if (const core::Json* Params = Reader.Find("params")) {
        if (!Params->IsObject()) {
            Reader.Fail("params", "must be an object");
            return;
        }
        Out.Params = *Params;
    }
    Reader.Read("path", Out.Path);
    if (!Out.Path.empty() && Out.Path.front() != '/') {
        Reader.Fail("path", R"(must be a JSON Pointer starting with '/' ("/game_state", "/entities/0/name"))");
        return;
    }
    constexpr std::array<std::pair<std::string_view, CheckCompare>, 4> Compares = {{
        {"equals", CheckCompare::Equals},
        {"not_equals", CheckCompare::NotEquals},
        {"at_least", CheckCompare::AtLeast},
        {"at_most", CheckCompare::AtMost},
    }};
    i32 Found = 0;
    for (const auto& [Key, Compare] : Compares) {
        if (Reader.Has(Key)) {
            ++Found;
            Out.Compare = Compare;
            Reader.ReadRaw(Key, Out.Value);
        }
    }
    if (Found != 1) {
        Reader.Fail("equals", "a check needs exactly one of equals, not_equals, at_least, at_most");
    }
    if ((Out.Compare == CheckCompare::AtLeast || Out.Compare == CheckCompare::AtMost) && !Out.Value.IsNumber()) {
        Reader.Fail("at_least", "at_least and at_most take a number");
    }
}

void ReadStep(core::JsonObjectReader& Reader, PlaytestStep& Out, const std::vector<AgentToolSpecification>& Tools) {
    Reader.ReadRequired("do", Out.Do);
    Reader.Read("label", Out.Label);
    const auto ReadInput = [&Reader, &Out] {
        if (const core::Json* Input = Reader.Find("input")) {
            if (!Input->IsObject() || Input->Contains("repeat")) {
                Reader.Fail("input", "must be one sim_step inputs[] object without 'repeat' (the step sets it)");
                return;
            }
            Out.Input = *Input;
        }
        Reader.Read("press", Out.Press);
    };
    const auto ReadTarget = [&Reader, &Out](bool EntityRequired) {
        Reader.Read("position", Out.Position);
        Reader.Read("entity", Out.Entity);
        if (EntityRequired ? Out.Entity.empty() : (Out.Position.has_value() == !Out.Entity.empty())) {
            Reader.Fail(
                EntityRequired ? "entity" : "position",
                EntityRequired ? "is required" : "give either position [x, y, z] or entity (a Name)"
            );
        }
    };
    switch (Out.Do) {
        case PlaytestAction::Step:
            Reader.ReadRequired("duration_sec", Out.DurationSec);
            ReadInput();
            break;
        case PlaytestAction::MoveTo:
            ReadTarget(false);
            ReadInput();
            Reader.Read("within_m", Out.WithinM);
            Reader.Read("max_sec", Out.MaxSec);
            break;
        case PlaytestAction::LookAt:
            ReadTarget(false);
            break;
        case PlaytestAction::Use:
            ReadTarget(true);
            Reader.Read("aim_at", Out.AimAt);
            Reader.Read("action", Out.Action);
            Reader.Read("after_sec", Out.AfterSec);
            break;
        case PlaytestAction::WaitUntil:
        case PlaytestAction::Check:
            if (!Reader.Has("check")) {
                Reader.Fail("check", "is required");
            }
            Reader.ReadObject("check", [&Out, &Tools](core::JsonObjectReader& Check) {
                ReadCheck(Check, Out.Condition, Tools);
            });
            if (Out.Do == PlaytestAction::WaitUntil) {
                ReadInput();
                Reader.Read("max_sec", Out.MaxSec);
            }
            break;
        case PlaytestAction::Call:
            Reader.ReadRequired("tool", Out.Tool);
            if (const core::Json* Params = Reader.Find("params")) {
                Out.Params = *Params;
            }
            if (Out.Tool == "playtest_run") {
                Reader.Fail("tool", "a scenario cannot run another scenario");
            }
            break;
    }
    if (Out.DurationSec < 0.0 || Out.MaxSec <= 0.0 || Out.AfterSec < 0.0 || Out.WithinM <= 0.0f) {
        Reader.Fail("duration_sec", "times and distances must be positive");
    }
}

// Tools: the dispatcher's tool catalog, which says what each tool a check names may change.
[[nodiscard]] core::Result<PlaytestScenario> ParseScenario(
    const core::Json& Root,
    std::string_view Path,
    const std::vector<AgentToolSpecification>& Tools
) {
    PlaytestScenario Scenario;
    core::JsonObjectReader Reader(Root, std::string(Path));
    u32 SchemaVersion = 0;
    const auto ReadCheckWithTools = [&Tools](core::JsonObjectReader& Check, PlaytestCheck& Out) {
        ReadCheck(Check, Out, Tools);
    };
    Reader.ReadRequired("schema_version", SchemaVersion);
    Reader.ReadRequired("title", Scenario.Title);
    Reader.Read("scene", Scenario.Scene);
    Reader.ReadArray("fail_if", Scenario.FailIf, ReadCheckWithTools);
    Reader.ReadArray("steps", Scenario.Steps, [&Tools](core::JsonObjectReader& Step, PlaytestStep& Out) {
        ReadStep(Step, Out, Tools);
    });
    Reader.ReadArray("goal", Scenario.Goal, ReadCheckWithTools);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (SchemaVersion != PlaytestSchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{}: schema_version {} is not {}", Path, SchemaVersion, PlaytestSchemaVersion)
        );
    }
    if (Scenario.Steps.empty() || Scenario.Goal.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}: needs steps and a goal", Path));
    }
    return Scenario;
}

// The value at a JSON Pointer ("" = the whole value), or null when the path names nothing.
[[nodiscard]] const core::Json* FindAtPointer(const core::Json& Root, std::string_view Pointer) {
    const core::Json* At = &Root;
    while (!Pointer.empty()) {
        Pointer.remove_prefix(1);  // The '/'.
        const usize End = std::min(Pointer.find('/'), Pointer.size());
        std::string Token;
        for (usize Index = 0; Index < End; ++Index) {
            const bool Escape = Pointer[Index] == '~' && Index + 1 < End;
            Token += Escape ? (Pointer[Index + 1] == '1' ? '/' : '~') : Pointer[Index];
            Index += Escape ? 1u : 0u;
        }
        Pointer.remove_prefix(End);
        if (At->IsArray()) {
            usize Element = 0;
            const auto [Parsed, Error] = std::from_chars(Token.data(), Token.data() + Token.size(), Element);
            At = (!Token.empty() && Error == std::errc{} && Parsed == Token.data() + Token.size())
                ? At->Element(Element)
                : nullptr;
        } else {
            At = At->Find(Token);
        }
        if (At == nullptr) {
            return nullptr;
        }
    }
    return At;
}

[[nodiscard]] std::string_view CompareName(CheckCompare Compare) noexcept {
    switch (Compare) {
        case CheckCompare::Equals:
            return "equals";
        case CheckCompare::NotEquals:
            return "not_equals";
        case CheckCompare::AtLeast:
            return "at_least";
        case CheckCompare::AtMost:
            return "at_most";
    }
    return "equals";
}

// Plays one scenario on a dispatcher; every step goes through the agent tools, as an AI playing over MCP would.
class PlaytestRun final {
public:
    PlaytestRun(AgentDispatcher& InDispatcher, const runtime::Runtime& Engine)
        : Dispatcher(InDispatcher)
        , FrameSec(Engine.GetConfig().GetDeterministicFrameSec()) {}

    [[nodiscard]] core::Json Play(const PlaytestScenario& Scenario) {
        const auto WallStart = std::chrono::steady_clock::now();
        core::Json Steps = core::Json::MakeArray();
        std::optional<std::string> Failure;
        usize FailedStep = 0;
        if (!Scenario.Scene.empty()) {
            if (core::Result<core::Json> Loaded = Call("scene_load", {{"path", Scenario.Scene}}); !Loaded) {
                Failure = std::format("scene_load: {}", Loaded.error().Message);
            }
        }
        FailIf = &Scenario.FailIf;
        for (usize Index = 0; Index < Scenario.Steps.size() && !Failure.has_value(); ++Index) {
            const PlaytestStep& Step = Scenario.Steps[Index];
            const u64 FramesBefore = FramesRun;
            core::Result<void> Done = RunStep(Step);
            if (Done) {
                Done = CheckFailIf();
            }
            core::Json Entry{
                {"step", Index},
                {"do", std::string(core::EnumName(Step.Do))},
                {"ok", Done.has_value()},
                {"sim_sec", static_cast<f64>(FramesRun - FramesBefore) * FrameSec},
            };
            if (!Step.Label.empty()) {
                Entry["label"] = Step.Label;
            }
            if (!Done) {
                Failure = Done.error().Message;
                FailedStep = Index;
                Entry["reason"] = *Failure;
            }
            Steps.PushBack(std::move(Entry));
        }

        core::Json Goal = core::Json::MakeArray();
        bool GoalMet = !Failure.has_value();
        for (const PlaytestCheck& Check : Scenario.Goal) {
            core::Json Actual;
            const core::Result<bool> Met = Evaluate(Check, Actual);
            const bool Ok = Met.has_value() && *Met;
            GoalMet = GoalMet && Ok;
            core::Json Entry{
                {"tool", Check.Tool},
                {"path", Check.Path},
                {std::string(CompareName(Check.Compare)), Check.Value},
                {"actual", std::move(Actual)},
                {"ok", Ok},
            };
            if (!Met) {
                Entry["reason"] = Met.error().Message;
            }
            Goal.PushBack(std::move(Entry));
        }

        core::Json Report{
            {"title", Scenario.Title},
            {"passed", GoalMet},
            {"frames", FramesRun},
            {"sim_sec", static_cast<f64>(FramesRun) * FrameSec},
            {"wall_sec", std::chrono::duration<f64>(std::chrono::steady_clock::now() - WallStart).count()},
            {"steps", std::move(Steps)},
            {"goal", std::move(Goal)},
        };
        if (Failure.has_value()) {
            Report["failure"] = core::Json{{"step", FailedStep}, {"reason", *Failure}};
        } else if (!GoalMet) {
            Report["failure"] = core::Json{{"reason", "the steps ran but the goal was not reached"}};
        }
        if (core::Result<core::Json> Performance = Call("perf_inspect", {{"gpu", false}})) {
            Report["performance"] = std::move(*Performance);
        }
        return Report;
    }

private:
    [[nodiscard]] core::Result<core::Json> Call(std::string_view Tool, const core::Json& Params) {
        core::Result<core::Json> Result = Dispatcher.InvokeMethod(Tool, Params);
        if (!Result) {
            return core::Fail(Result.error().Code, std::format("{}: {}", Tool, Result.error().Message));
        }
        return Result;
    }

    [[nodiscard]] u64 FramesFor(f64 DurationSec) const noexcept {
        return std::max<u64>(1u, static_cast<u64>(std::ceil(DurationSec / FrameSec - 1e-9)));
    }

    // Runs Frames frames, the first with First and the rest with Rest (null = no input).
    [[nodiscard]] core::Result<void> Advance(u64 Frames, const core::Json& First, const core::Json& Rest) {
        core::Json Inputs = core::Json::MakeArray();
        core::Json Head = First;
        Head["repeat"] = 1;
        Inputs.PushBack(std::move(Head));
        if (Frames > 1u) {
            core::Json Tail = Rest;
            Tail["repeat"] = Frames - 1u;
            Inputs.PushBack(std::move(Tail));
        }
        if (core::Result<core::Json> Stepped = Call("sim_step", {{"frames", Frames}, {"inputs", std::move(Inputs)}});
            !Stepped) {
            return core::Fail(std::move(Stepped).error());
        }
        FramesRun += Frames;
        return {};
    }

    [[nodiscard]] core::Result<void> Hold(u64 Frames, const core::Json& Input) {
        return Advance(Frames, Input, Input);
    }

    // The first frame of each interval a step holds its input: Input with the step's Press actions added.
    [[nodiscard]] static core::Json PressFrame(const PlaytestStep& Step) {
        core::Json Frame = Step.Input;
        for (const std::string& Action : Step.Press) {
            Frame["actions"].PushBack(Action);
        }
        return Frame;
    }

    // Holds the step's input for Frames frames, pressing its Press actions again every interval and checking fail_if
    // after each interval.
    [[nodiscard]] core::Result<void> HoldStep(const PlaytestStep& Step, u64 Frames) {
        const u64 Interval = FramesFor(ResteerIntervalSec);
        for (u64 Spent = 0; Spent < Frames; Spent += Interval) {
            if (core::Result<void> Held = Advance(std::min(Interval, Frames - Spent), PressFrame(Step), Step.Input);
                !Held) {
                return Held;
            }
            if (core::Result<void> Alive = CheckFailIf(); !Alive) {
                return Alive;
            }
        }
        return {};
    }

    // Holds the step's input in intervals of at most ResteerIntervalSec for at most MaxSec, checking fail_if after each
    // interval. Before each interval, and once more after the last frame MaxSec allows, Probe(InOutFirstFrame) says
    // whether the step is done; it may add to the interval's first frame (PressFrame(Step)). True = done in time.
    template <typename ProbeFunction>
    [[nodiscard]] core::Result<bool> HoldUntil(const PlaytestStep& Step, ProbeFunction&& Probe) {
        const u64 Interval = FramesFor(ResteerIntervalSec);
        const u64 Limit = FramesFor(Step.MaxSec);
        for (u64 Spent = 0;;) {
            core::Json FirstFrame = PressFrame(Step);
            core::Result<bool> Done = Probe(FirstFrame);
            if (!Done || *Done || Spent >= Limit) {
                return Done;
            }
            const u64 Frames = std::min(Interval, Limit - Spent);
            if (core::Result<void> Held = Advance(Frames, FirstFrame, Step.Input); !Held) {
                return core::Fail(std::move(Held).error());
            }
            Spent += Frames;
            if (core::Result<void> Alive = CheckFailIf(); !Alive) {
                return core::Fail(std::move(Alive).error());
            }
        }
    }

    [[nodiscard]] core::Result<bool> Evaluate(const PlaytestCheck& Check, core::Json& OutActual) {
        core::Result<core::Json> Read = Call(Check.Tool, Check.Params);
        if (!Read) {
            return core::Fail(std::move(Read).error());
        }
        const core::Json* At = FindAtPointer(*Read, Check.Path);
        if (At == nullptr) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("{} {}: the path names nothing in the result", Check.Tool, Check.Path)
            );
        }
        OutActual = *At;
        switch (Check.Compare) {
            case CheckCompare::Equals:
                return OutActual == Check.Value;
            case CheckCompare::NotEquals:
                return !(OutActual == Check.Value);
            case CheckCompare::AtLeast:
            case CheckCompare::AtMost: {
                std::optional<f64> Number = OutActual.AsF64();
                if (OutActual.IsArray() || OutActual.IsObject()) {
                    Number = static_cast<f64>(OutActual.Size());
                }
                const f64 Limit = Check.Value.AsF64().value_or(0.0);
                return Number.has_value() &&
                    (Check.Compare == CheckCompare::AtLeast ? *Number >= Limit : *Number <= Limit);
            }
        }
        return false;
    }

    [[nodiscard]] core::Result<void> CheckFailIf() {
        for (usize Index = 0; FailIf != nullptr && Index < FailIf->size(); ++Index) {
            core::Json Actual;
            core::Result<bool> Met = Evaluate((*FailIf)[Index], Actual);
            if (!Met) {
                return core::Fail(std::move(Met).error());
            }
            if (*Met) {
                return core::Fail(
                    core::ErrorCode::Refused,
                    std::format(
                        "fail_if[{}] is true ({} {} is {})",
                        Index,
                        (*FailIf)[Index].Tool,
                        (*FailIf)[Index].Path,
                        core::ToCompactJsonText(Actual)
                    )
                );
            }
        }
        return {};
    }

    // The one entity world_query finds for Params, as {uuid, name, components}.
    [[nodiscard]] core::Result<core::Json> QueryOne(const core::Json& Params, std::string_view What) {
        core::Result<core::Json> Found = Call("world_query", Params);
        if (!Found) {
            return core::Fail(std::move(Found).error());
        }
        const core::Json& Entities = (*Found)["entities"];
        if (Entities.Size() != 1u) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("{}: world_query found {} entities, not one", What, Entities.Size())
            );
        }
        return Entities[0];
    }

    [[nodiscard]] static std::optional<core::Vec3> ReadVec3(const core::Json& Value) {
        if (!Value.IsArray() || Value.Size() != 3u) {
            return std::nullopt;
        }
        const std::optional<f64> X = Value[0].AsF64();
        const std::optional<f64> Y = Value[1].AsF64();
        const std::optional<f64> Z = Value[2].AsF64();
        if (!X || !Y || !Z) {
            return std::nullopt;
        }
        return core::Vec3{static_cast<f32>(*X), static_cast<f32>(*Y), static_cast<f32>(*Z)};
    }

    // Where the player's character stands and where its camera looks, read as an agent reads them: the Player's
    // Controlled character, and the FirstPersonCamera or ThirdPersonCamera rig whose Target it is.
    struct PlayerView {
        std::string CharacterUuid;
        core::Vec3 Feet{0.0f};
        core::Vec3 Eye{0.0f};
        core::Vec3 Forward{0.0f, 0.0f, -1.0f};
        f32 SensitivityDegPerUnit = 0.0f;
    };

    [[nodiscard]] core::Result<PlayerView> ReadPlayerView() {
        core::Result<core::Json> Player = QueryOne({{"with_components", {"Player"}}}, "the player");
        if (!Player) {
            return core::Fail(std::move(Player).error());
        }
        PlayerView View;
        View.CharacterUuid = (*Player)["components"]["Player"].StringOr("controlled");
        if (View.CharacterUuid.empty()) {
            return core::Fail(core::ErrorCode::NotFound, "the player controls no character");
        }
        core::Result<core::Json> Character = QueryOne({{"uuid", View.CharacterUuid}}, "the player's character");
        if (!Character) {
            return core::Fail(std::move(Character).error());
        }
        const std::optional<core::Vec3> Feet = ReadVec3((*Character)["components"]["Transform"]["position"]);
        if (!Feet) {
            return core::Fail(core::ErrorCode::NotFound, "the player's character has no Transform position");
        }
        View.Feet = *Feet;
        for (const char* Rig : {"FirstPersonCamera", "ThirdPersonCamera"}) {
            core::Result<core::Json> Rigs = Call("world_query", {{"with_components", {Rig, "GlobalTransform"}}});
            if (!Rigs) {
                return core::Fail(std::move(Rigs).error());
            }
            for (const core::Json& Camera : (*Rigs)["entities"].Elements()) {
                const core::Json& Fields = Camera["components"][Rig];
                if (Fields.StringOr("target") != View.CharacterUuid || Fields["enabled"].AsBool() == false) {
                    continue;
                }
                const core::Json& Global = Camera["components"]["GlobalTransform"];
                const std::optional<core::Vec3> Eye = ReadVec3(Global["position"]);
                const core::Json& Rotation = Global["rotation"];
                if (!Eye || Rotation.Size() != 4u) {
                    return core::Fail(core::ErrorCode::NotFound, "the player camera has no GlobalTransform");
                }
                // Quaternions are written [w, x, y, z] (core::FieldCodec<Quat>).
                const core::Quat Turn{
                    Rotation[0].AsF32().value_or(1.0f),
                    Rotation[1].AsF32().value_or(0.0f),
                    Rotation[2].AsF32().value_or(0.0f),
                    Rotation[3].AsF32().value_or(0.0f),
                };
                View.Eye = *Eye;
                View.Forward = Turn * core::Vec3{0.0f, 0.0f, -1.0f};
                View.SensitivityDegPerUnit = Fields["look_sensitivity_deg_per_unit"].AsF32().value_or(0.0f);
                if (View.SensitivityDegPerUnit <= 0.0f) {
                    return core::Fail(core::ErrorCode::InvalidData, "the player camera rig turns by 0 per look unit");
                }
                return View;
            }
        }
        return core::Fail(
            core::ErrorCode::NotFound,
            "no enabled FirstPersonCamera or ThirdPersonCamera follows the player's character"
        );
    }

    // The point a step aims at: its Position, or its Entity's GlobalTransform position.
    [[nodiscard]] core::Result<core::Vec3> ResolveTarget(const PlaytestStep& Step, bool PreferAim) {
        if (PreferAim && Step.AimAt.has_value()) {
            return *Step.AimAt;
        }
        if (Step.Position.has_value()) {
            return *Step.Position;
        }
        core::Result<core::Json> Entity = QueryOne({{"name", Step.Entity}}, Step.Entity);
        if (!Entity) {
            return core::Fail(std::move(Entity).error());
        }
        const core::Json& Components = (*Entity)["components"];
        const std::optional<core::Vec3> At = ReadVec3(
            Components.Contains("GlobalTransform") ? Components["GlobalTransform"]["position"]
                                                   : Components["Transform"]["position"]
        );
        if (!At) {
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}' has no position", Step.Entity));
        }
        return *At;
    }

    // The look_delta that turns View to look along Direction (Level: turn only, keep the pitch), as a mouse would: a
    // positive x turns right, a positive y looks down.
    [[nodiscard]] static core::Json LookToward(const PlayerView& View, const core::Vec3& Direction, bool Level) {
        const core::Vec3 Wanted = core::SafeNormalize(Direction, View.Forward);
        const f32 TurnDeg =
            core::ToDegrees(core::WrapSigned(core::Radians{core::YawOf(Wanted) - core::YawOf(View.Forward)})).Value;
        const auto PitchDownOf = [](const core::Vec3& Unit) {
            return std::asin(std::clamp(-Unit.y, -1.0f, 1.0f));
        };
        const f32 DownDeg =
            Level ? 0.0f : core::ToDegrees(core::Radians{PitchDownOf(Wanted) - PitchDownOf(View.Forward)}).Value;
        return core::Json{
            -TurnDeg / View.SensitivityDegPerUnit,
            DownDeg / View.SensitivityDegPerUnit,
        };
    }

    [[nodiscard]] core::Result<void> Look(const core::Vec3& Point) {
        core::Result<PlayerView> View = ReadPlayerView();
        if (!View) {
            return core::Fail(std::move(View).error());
        }
        return Advance(1u, {{"look_delta", LookToward(*View, Point - View->Eye, false)}}, core::Json::MakeObject());
    }

    [[nodiscard]] core::Result<void> MoveTo(const PlaytestStep& Step) {
        f32 LastDistanceM = 0.0f;
        core::Vec3 LastFeet{0.0f};
        const core::Result<bool> Arrived = HoldUntil(Step, [&](core::Json& InOutFirstFrame) -> core::Result<bool> {
            core::Result<core::Vec3> Target = ResolveTarget(Step, false);
            core::Result<PlayerView> View = ReadPlayerView();
            if (!Target || !View) {
                return core::Fail(!Target ? std::move(Target).error() : std::move(View).error());
            }
            const core::Vec3 Toward{Target->x - View->Feet.x, 0.0f, Target->z - View->Feet.z};
            LastDistanceM = glm::length(Toward);
            LastFeet = View->Feet;
            InOutFirstFrame["look_delta"] = LookToward(*View, Toward, true);
            return LastDistanceM <= Step.WithinM;
        });
        if (!Arrived) {
            return core::Fail(Arrived.error());
        }
        if (*Arrived) {
            return {};
        }
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "did not get within {} m in {} s: still {:.2f} m away, at [{:.2f}, {:.2f}, {:.2f}]",
                Step.WithinM,
                Step.MaxSec,
                LastDistanceM,
                LastFeet.x,
                LastFeet.y,
                LastFeet.z
            )
        );
    }

    [[nodiscard]] core::Result<void> Use(const PlaytestStep& Step) {
        core::Result<core::Vec3> Point = ResolveTarget(Step, true);
        if (!Point) {
            return core::Fail(std::move(Point).error());
        }
        if (core::Result<void> Looked = Look(*Point); !Looked) {
            return Looked;
        }
        // One more frame, so the interactor's look probe sees the new view.
        if (core::Result<void> Settled = Hold(1u, core::Json::MakeObject()); !Settled) {
            return Settled;
        }
        core::Result<PlayerView> View = ReadPlayerView();
        core::Result<core::Json> Wanted = QueryOne({{"name", Step.Entity}}, Step.Entity);
        if (!View || !Wanted) {
            return core::Fail(!View ? std::move(View).error() : std::move(Wanted).error());
        }
        core::Result<core::Json> Character = QueryOne({{"uuid", View->CharacterUuid}}, "the player's character");
        if (!Character) {
            return core::Fail(std::move(Character).error());
        }
        const std::string Focused = (*Character)["components"]["InteractorRuntime"].StringOr("focused");
        if (Focused != Wanted->StringOr("uuid")) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "the interactor focuses '{}', not '{}'",
                    Focused.empty() ? std::string("nothing") : Focused,
                    Step.Entity
                )
            );
        }
        if (core::Result<void> Pressed =
                Advance(1u, {{"actions", core::Json::MakeArray({Step.Action})}}, core::Json::MakeObject());
            !Pressed) {
            return Pressed;
        }
        return Step.AfterSec > 0.0 ? Hold(FramesFor(Step.AfterSec), core::Json::MakeObject()) : core::Result<void>{};
    }

    [[nodiscard]] core::Result<void> WaitUntil(const PlaytestStep& Step) {
        core::Json Actual;
        const core::Result<bool> Met = HoldUntil(Step, [&](core::Json&) {
            return Evaluate(Step.Condition, Actual);
        });
        if (!Met) {
            return core::Fail(Met.error());
        }
        if (*Met) {
            return {};
        }
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "{} {} stayed {} for {} s",
                Step.Condition.Tool,
                Step.Condition.Path,
                core::ToCompactJsonText(Actual),
                Step.MaxSec
            )
        );
    }

    [[nodiscard]] core::Result<void> RunStep(const PlaytestStep& Step) {
        switch (Step.Do) {
            case PlaytestAction::Step:
                return HoldStep(Step, FramesFor(Step.DurationSec));
            case PlaytestAction::MoveTo:
                return MoveTo(Step);
            case PlaytestAction::LookAt: {
                core::Result<core::Vec3> Point = ResolveTarget(Step, false);
                return Point ? Look(*Point) : core::Fail(std::move(Point).error());
            }
            case PlaytestAction::Use:
                return Use(Step);
            case PlaytestAction::WaitUntil:
                return WaitUntil(Step);
            case PlaytestAction::Check: {
                core::Json Actual;
                core::Result<bool> Met = Evaluate(Step.Condition, Actual);
                if (!Met) {
                    return core::Fail(std::move(Met).error());
                }
                if (!*Met) {
                    return core::Fail(
                        core::ErrorCode::Refused,
                        std::format(
                            "{} {} is {}, wanted {} {}",
                            Step.Condition.Tool,
                            Step.Condition.Path,
                            core::ToCompactJsonText(Actual),
                            CompareName(Step.Condition.Compare),
                            core::ToCompactJsonText(Step.Condition.Value)
                        )
                    );
                }
                return {};
            }
            case PlaytestAction::Call: {
                core::Result<core::Json> Called = Call(Step.Tool, Step.Params);
                return Called ? core::Result<void>{} : core::Fail(std::move(Called).error());
            }
        }
        return {};
    }

    AgentDispatcher& Dispatcher;
    const f64 FrameSec;
    u64 FramesRun = 0;
    const std::vector<PlaytestCheck>* FailIf = nullptr;
};

}  // namespace

core::Result<core::Json> AgentDispatcher::HandlePlaytestRun(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const std::string Path = Reader.ReadString("path");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (!Path.ends_with(PlaytestFileSuffix)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'path' must end in {} (got '{}')", PlaytestFileSuffix, Path)
        );
    }
    core::Result<std::string> Physical = ResolveAgentReadPath(TargetRuntime, Path);
    if (!Physical) {
        return core::Fail(std::move(Physical).error());
    }
    std::string Text;
    if (!TargetRuntime.GetVfs().ReadText(*Physical, Text)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("could not read '{}'", Path));
    }
    std::string ParseError;
    const std::optional<core::Json> Root = core::Json::Parse(Text, &ParseError);
    if (!Root.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}: {}", Path, ParseError));
    }
    core::Result<PlaytestScenario> Scenario = ParseScenario(*Root, Path, BuildToolCatalog());
    if (!Scenario) {
        return core::Fail(std::move(Scenario).error());
    }
    core::Json Report = PlaytestRun(*this, TargetRuntime).Play(*Scenario);
    Report["scenario"] = Path;
    return Report;
}

}  // namespace plana::agent
