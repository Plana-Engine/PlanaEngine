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

#include "CommandTargets.h"
#include "EditorCommandGroups.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/ContentCheck.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr u32 PlaytestSchemaVersion = 1;
constexpr f64 ResteerIntervalSec = 0.1;

enum class PlaytestAction : u8 {
    Step,
    MoveTo,
    LookAt,
    WaitUntil,
    Check,
    Call,
};

enum class CheckCompare : u8 {
    Equals,
    NotEquals,
    AtLeast,
    AtMost,
};

constexpr std::array<std::pair<std::string_view, CheckCompare>, 4> CompareKeys = {{
    {"Equals", CheckCompare::Equals},
    {"NotEquals", CheckCompare::NotEquals},
    {"AtLeast", CheckCompare::AtLeast},
    {"AtMost", CheckCompare::AtMost},
}};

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
    core::Json Input = core::Json::MakeObject();
    std::vector<std::string> PressRepeatedly;
    std::optional<core::Vec3> Position;
    std::string Entity;
    f32 WithinM = 0.3f;
    f64 MaxSec = 30.0;
    PlaytestCheck Condition;
    std::string Tool;
    core::Json Params = core::Json::MakeObject();
};

struct PlaytestScenario {
    std::string Title;
    std::string Scene;
    std::vector<PlaytestCheck> FailIf;
    std::vector<PlaytestStep> Steps;
    std::vector<PlaytestCheck> Goal;
};

void ReadCheck(core::JsonObjectReader& Reader, PlaytestCheck& Out, const std::vector<EditorCommand>& Tools) {
    Reader.ReadRequired("Tool", Out.Tool);
    if (!Out.Tool.empty()) {
        const auto Tool = std::ranges::find(Tools, std::string_view(Out.Tool), &EditorCommand::Name);
        if (Tool == Tools.end()) {
            Reader.Fail("Tool", std::format("'{}' is no agent tool", Out.Tool));
        } else if (Tool->Kind != EditorCommandKind::Query) {
            Reader.Fail(
                "Tool",
                std::format(
                    "'{}' is a {} tool; a check reads with a query tool",
                    Out.Tool,
                    EditorCommandKindToString(Tool->Kind)
                )
            );
        }
    }
    if (const core::Json* Params = Reader.Find("Params")) {
        if (!Params->IsObject()) {
            Reader.Fail("Params", "must be an object");
            return;
        }
        Out.Params = *Params;
    }
    Reader.Read("Path", Out.Path);
    if (!Out.Path.empty() && Out.Path.front() != '/') {
        Reader.Fail("Path", R"(must be a JSON Pointer starting with '/' ("/GameState", "/Entities/0/Name"))");
        return;
    }
    i32 Found = 0;
    for (const auto& [Key, Compare] : CompareKeys) {
        if (Reader.Has(Key)) {
            ++Found;
            Out.Compare = Compare;
            Reader.Read(Key, Out.Value);
        }
    }
    if (Found != 1) {
        Reader.Fail("Equals", "a check needs exactly one of equals, NotEquals, AtLeast, AtMost");
    }
    if ((Out.Compare == CheckCompare::AtLeast || Out.Compare == CheckCompare::AtMost) && !Out.Value.IsNumber()) {
        Reader.Fail("AtLeast", "AtLeast and AtMost take a number");
    }
}

void ReadHeldInput(core::JsonObjectReader& Reader, PlaytestStep& Out) {
    if (const core::Json* Input = Reader.Find("Input")) {
        if (!Input->IsObject() || Input->Contains("Repeat")) {
            Reader.Fail("Input", "must be one sim_step Inputs[] object without 'Repeat' (the step sets it)");
            return;
        }
        Out.Input = *Input;
    }
    Reader.Read("PressRepeatedly", Out.PressRepeatedly);
}

void ReadTarget(core::JsonObjectReader& Reader, PlaytestStep& Out) {
    Reader.Read("Position", Out.Position);
    Reader.Read("Entity", Out.Entity);
    if (Out.Position.has_value() == !Out.Entity.empty()) {
        Reader.Fail("Position", "give either Position [x, y, z] or Entity (a Name)");
    }
}

void ReadStep(core::JsonObjectReader& Reader, PlaytestStep& Out, const std::vector<EditorCommand>& Tools) {
    Reader.ReadRequired("Do", Out.Do);
    Reader.Read("Label", Out.Label);
    const auto ReadCondition = [&] {
        Reader.ReadRequiredObject("Check", [&](core::JsonObjectReader& Check) {
            ReadCheck(Check, Out.Condition, Tools);
        });
    };
    switch (Out.Do) {
        case PlaytestAction::Step:
            Reader.ReadRequired("DurationSec", Out.DurationSec);
            ReadHeldInput(Reader, Out);
            break;
        case PlaytestAction::MoveTo:
            ReadTarget(Reader, Out);
            ReadHeldInput(Reader, Out);
            Reader.Read("WithinM", Out.WithinM);
            Reader.Read("MaxSec", Out.MaxSec);
            break;
        case PlaytestAction::LookAt:
            ReadTarget(Reader, Out);
            break;
        case PlaytestAction::WaitUntil:
            ReadCondition();
            ReadHeldInput(Reader, Out);
            Reader.Read("MaxSec", Out.MaxSec);
            break;
        case PlaytestAction::Check:
            ReadCondition();
            break;
        case PlaytestAction::Call:
            Reader.ReadRequired("Tool", Out.Tool);
            if (const core::Json* Params = Reader.Find("Params")) {
                Out.Params = *Params;
            }
            if (Out.Tool == "playtest_run") {
                Reader.Fail("Tool", "a scenario cannot run another scenario");
            }
            break;
    }
    if (Out.DurationSec < 0.0 || Out.MaxSec <= 0.0 || Out.WithinM <= 0.0f) {
        Reader.Fail("DurationSec", "times and distances must be positive");
    }
}

[[nodiscard]] core::Result<PlaytestScenario> ParseScenario(
    const core::Json& Root,
    std::string_view Path,
    const std::vector<EditorCommand>& Tools
) {
    PlaytestScenario Scenario;
    core::JsonObjectReader Reader(Root, std::string(Path));
    u32 SchemaVersion = 0;
    const auto ReadCheckWithTools = [&Tools](core::JsonObjectReader& Check, PlaytestCheck& Out) {
        ReadCheck(Check, Out, Tools);
    };
    Reader.ReadRequired("SchemaVersion", SchemaVersion);
    Reader.ReadRequired("Title", Scenario.Title);
    Reader.Read("Scene", Scenario.Scene);
    Reader.ReadArray("FailIf", Scenario.FailIf, ReadCheckWithTools);
    Reader.ReadArray("Steps", Scenario.Steps, [&Tools](core::JsonObjectReader& Step, PlaytestStep& Out) {
        ReadStep(Step, Out, Tools);
    });
    Reader.ReadArray("Goal", Scenario.Goal, ReadCheckWithTools);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (SchemaVersion != PlaytestSchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{}: SchemaVersion {} is not {}", Path, SchemaVersion, PlaytestSchemaVersion)
        );
    }
    if (Scenario.Steps.empty() || Scenario.Goal.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}: needs steps and a goal", Path));
    }
    return Scenario;
}

[[nodiscard]] const core::Json* FindAtPointer(const core::Json& Root, std::string_view Pointer) {
    const core::Json* At = &Root;
    while (!Pointer.empty()) {
        Pointer.remove_prefix(1);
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

[[nodiscard]] std::string CompareName(CheckCompare Compare) {
    return std::string(
        std::ranges::find(CompareKeys, Compare, &std::pair<std::string_view, CheckCompare>::second)->first
    );
}

[[nodiscard]] core::Json BuildFrameBudgetJson(const core::Json& Performance, f64 FrameSec) {
    const core::Json* const Wall = Performance.Find("FrameWallTimeMs");
    const core::Json* const Ticks = Performance.Find("Ticks");
    const auto ReadNumber = [](const core::Json* Object, std::string_view Key) {
        const core::Json* const Found = Object != nullptr ? Object->Find(Key) : nullptr;
        return Found != nullptr ? Found->AsF64().value_or(0.0) : 0.0;
    };
    const auto ReadCount = [](const core::Json* Object, std::string_view Key) {
        const core::Json* const Found = Object != nullptr ? Object->Find(Key) : nullptr;
        return Found != nullptr ? Found->AsU64().value_or(0u) : 0u;
    };
    return core::Json{
        {"TargetFrameMs", FrameSec * 1000.0},
        {"LongFrameThresholdMs", ReadNumber(Wall, "LongFrameThresholdMs")},
        {"TimedFrames", ReadCount(Wall, "TimedFrames")},
        {"LongFrames", ReadCount(Wall, "LongFrames")},
        {"AverageFrameMs", ReadNumber(Wall, "AvgMs")},
        {"P95FrameMs", ReadNumber(Wall, "RecentP95Ms")},
        {"P99FrameMs", ReadNumber(Wall, "RecentP99Ms")},
        {"MaxFrameMs", ReadNumber(Wall, "MaxMs")},
        {"TickBudgetMs", ReadNumber(Ticks, "TickBudgetMs")},
        {"AverageTickMs", ReadNumber(Ticks, "AvgTickMs")},
        {"MaxTickMs", ReadNumber(Ticks, "MaxTickMs")},
        {"DroppedSimTimeSec", ReadNumber(Ticks, "DroppedSimTimeSec")},
    };
}

class PlaytestRun final {
public:
    PlaytestRun(EditorCommandRegistry& InCommands, const EditSource& InSource)
        : Commands(InCommands)
        , Source(InSource)
        , Engine(InCommands.GetRuntime())
        , TickSec(Engine.GetConfig().GetFixedTimestepSec()) {}

    [[nodiscard]] core::Json PlayOnce(const PlaytestScenario& Scenario, std::string_view ReloadScene) {
        FramesRun = 0;
        TicksRun = 0;
        const auto WallStart = std::chrono::steady_clock::now();
        FailIf = Scenario.FailIf;
        core::Json Steps = core::Json::MakeArray();
        core::Json Failure;
        if (const core::Result<void> Prepared = PrepareScene(Scenario, ReloadScene); !Prepared) {
            Failure = core::Json{{"Step", 0u}, {"Reason", Prepared.error().Message}};
        }
        for (usize Index = 0; Index < Scenario.Steps.size() && Failure.IsNull(); ++Index) {
            core::Json Entry = RunAndReportStep(Index, Scenario.Steps[Index]);
            if (const core::Json* const Reason = Entry.Find("Reason")) {
                Failure = core::Json{{"Step", Index}, {"Reason", *Reason}};
            }
            Steps.PushBack(std::move(Entry));
        }
        bool GoalMet = true;
        core::Json Goal = CheckGoal(Scenario.Goal, GoalMet);
        if (Failure.IsNull() && !GoalMet) {
            Failure = core::Json{{"Reason", "the steps ran but the goal was not reached"}};
        }

        core::Json Report{
            {"Title", Scenario.Title},
            {"Passed", Failure.IsNull()},
            {"Frames", FramesRun},
            {"SimSec", static_cast<f64>(TicksRun) * TickSec},
            {"WallSec", std::chrono::duration<f64>(std::chrono::steady_clock::now() - WallStart).count()},
            {"AliveEntities", Engine.GetWorld().GetAliveEntityCount()},
            {"Steps", std::move(Steps)},
            {"Goal", std::move(Goal)},
        };
        if (!Failure.IsNull()) {
            Report["Failure"] = std::move(Failure);
        }
        if (core::Result<core::Json> Performance = Call("perf_inspect", core::Json::MakeObject())) {
            Report["FrameBudget"] = BuildFrameBudgetJson(*Performance, Engine.GetConfig().GetDeterministicFrameSec());
            Report["Performance"] = std::move(*Performance);
        }
        return Report;
    }

    [[nodiscard]] core::Json Play(const PlaytestScenario& Scenario, u32 RequestedRuns) {
        if (RequestedRuns <= 1u) {
            return PlayOnce(Scenario, {});
        }
        const std::string StartScene = !Scenario.Scene.empty() ? Scenario.Scene : Engine.GetLoadedScenePath();
        const auto SoakStart = std::chrono::steady_clock::now();
        core::Json RunsArray = core::Json::MakeArray();
        core::Json LastReport = core::Json::MakeObject();
        u64 TotalFrames = 0;
        u64 TotalTicks = 0;
        u32 PassedRuns = 0;
        std::optional<usize> BaselineEntities;
        usize FinalEntities = 0;
        bool EntityCountStable = true;

        for (u32 RunIndex = 0; RunIndex < RequestedRuns; ++RunIndex) {
            LastReport = PlayOnce(Scenario, StartScene);
            const bool RunPassed = LastReport["Passed"].AsBool().value_or(false);
            const u64 RunFrames = LastReport["Frames"].AsU64().value_or(0u);
            const f64 RunSimSec = LastReport["SimSec"].AsF64().value_or(0.0);
            const f64 RunWallSec = LastReport["WallSec"].AsF64().value_or(0.0);
            FinalEntities = Engine.GetWorld().GetAliveEntityCount();
            TotalFrames += RunFrames;
            TotalTicks += TicksRun;
            if (!BaselineEntities.has_value()) {
                BaselineEntities = FinalEntities;
            } else if (FinalEntities != *BaselineEntities) {
                EntityCountStable = false;
            }
            core::Json Summary{
                {"Run", RunIndex + 1u},
                {"Passed", RunPassed},
                {"Frames", RunFrames},
                {"SimSec", RunSimSec},
                {"WallSec", RunWallSec},
                {"AliveEntities", FinalEntities},
            };
            if (const core::Json* const Failure = LastReport.Find("Failure")) {
                Summary["Failure"] = *Failure;
            }
            RunsArray.PushBack(std::move(Summary));
            if (!RunPassed) {
                break;
            }
            ++PassedRuns;
        }

        const bool AllPassed = PassedRuns == RequestedRuns && EntityCountStable;
        LastReport["Passed"] = AllPassed;
        LastReport["Frames"] = TotalFrames;
        LastReport["SimSec"] = static_cast<f64>(TotalTicks) * TickSec;
        LastReport["WallSec"] = std::chrono::duration<f64>(std::chrono::steady_clock::now() - SoakStart).count();
        if (!EntityCountStable && !LastReport.Contains("Failure")) {
            LastReport["Failure"] = core::Json{
                {"Reason",
                 std::format(
                     "soak AliveEntities drifted from {} after run 1 to {}",
                     BaselineEntities.value_or(0u),
                     FinalEntities
                 )},
            };
        }
        LastReport["Soak"] = core::Json{
            {"RunsRequested", RequestedRuns},
            {"RunsCompleted", RunsArray.Size()},
            {"RunsPassed", PassedRuns},
            {"EntityCountStable", EntityCountStable},
            {"BaselineAliveEntities", BaselineEntities.value_or(0u)},
            {"FinalAliveEntities", FinalEntities},
            {"Runs", std::move(RunsArray)},
        };
        return LastReport;
    }

private:
    // Loads ReloadScene (a repeated run) or the scenario's own scene; with neither, the scene that is open is played.
    [[nodiscard]] core::Result<void> PrepareScene(const PlaytestScenario& Scenario, std::string_view ReloadScene) {
        const std::string Scene(!ReloadScene.empty() ? ReloadScene : std::string_view(Scenario.Scene));
        if (Scene.empty()) {
            return {};
        }
        if (core::Result<core::Json> Loaded = Call("scene_load", {{"Path", Scene}}); !Loaded) {
            return core::Fail(std::move(Loaded).error());
        }
        return ReloadScene.empty() ? core::Result<void>{} : ReturnToInitialGameState();
    }

    // A scene load keeps the game state the last run ended in.
    [[nodiscard]] core::Result<void> ReturnToInitialGameState() {
        const core::Result<core::Json> Game = Call("engine_state", {{"Subsystem", "game"}});
        if (!Game) {
            return {};
        }
        const std::string Initial = Game->StringOr("InitialGameState");
        const std::string Current = Game->StringOr("GameState");
        if (Initial.empty() || Current.empty() || Current == Initial) {
            return {};
        }
        const core::Json Request{{"Type", "GameStateChangeRequest"}, {"Fields", {{"Next", Initial}}}};
        if (core::Result<core::Json> Sent = Call("world_send_request", Request); !Sent) {
            return core::Fail(std::move(Sent).error().WithContext("GameStateChangeRequest"));
        }
        return {};
    }

    // The report holds "Reason" only when the step failed.
    [[nodiscard]] core::Json RunAndReportStep(usize Index, const PlaytestStep& Step) {
        const u64 TicksBefore = TicksRun;
        core::Result<void> Done = RunStep(Step);
        if (Done) {
            Done = CheckFailIf();
        }
        core::Json Entry{
            {"Step", Index},
            {"Do", std::string(core::EnumName(Step.Do))},
            {"Ok", Done.has_value()},
            {"SimSec", static_cast<f64>(TicksRun - TicksBefore) * TickSec},
        };
        if (!Step.Label.empty()) {
            Entry["Label"] = Step.Label;
        }
        if (!Done) {
            Entry["Reason"] = Done.error().Message;
        }
        return Entry;
    }

    [[nodiscard]] core::Json CheckGoal(const std::vector<PlaytestCheck>& Checks, bool& OutAllMet) {
        core::Json Goal = core::Json::MakeArray();
        OutAllMet = true;
        for (const PlaytestCheck& Check : Checks) {
            core::Json Actual;
            const core::Result<bool> Met = Evaluate(Check, Actual);
            const bool Ok = Met.value_or(false);
            OutAllMet = OutAllMet && Ok;
            core::Json Entry{
                {"Tool", Check.Tool},
                {"Path", Check.Path},
                {CompareName(Check.Compare), Check.Value},
                {"Actual", std::move(Actual)},
                {"Ok", Ok},
            };
            if (!Met) {
                Entry["Reason"] = Met.error().Message;
            }
            Goal.PushBack(std::move(Entry));
        }
        return Goal;
    }

    [[nodiscard]] core::Result<core::Json> Call(std::string_view Tool, const core::Json& Params) {
        core::Result<core::Json> Result = Commands.Invoke(Tool, Params, Source);
        if (!Result) {
            return core::Fail(std::move(Result).error().WithContext(std::string(Tool)));
        }
        return Result;
    }

    [[nodiscard]] u64 TicksFor(f64 DurationSec) const noexcept {
        return std::max<u64>(1u, static_cast<u64>(std::ceil(DurationSec / TickSec - 1e-9)));
    }

    // Counts ticks, because how many a frame runs depends on the clock and on whether the simulation is paused.
    [[nodiscard]] core::Result<void> Advance(u64 Ticks, const core::Json& First, const core::Json& Rest) {
        const u64 EndTick = TicksRun + Ticks;
        for (const core::Json* Input = &First; TicksRun < EndTick; Input = &Rest) {
            const core::Result<core::Json> Stepped =
                Call("sim_step", {{"Frames", 1}, {"Inputs", core::Json::MakeArray({*Input})}});
            if (!Stepped) {
                return core::Fail(Stepped.error());
            }
            if ((*Stepped)["FramesExecuted"] == 0u) {
                return core::Fail(core::ErrorCode::Refused, "the engine is closing");
            }
            ++FramesRun;
            TicksRun += Engine.GetStats().LastFrameTicks;
        }
        return {};
    }

    [[nodiscard]] static core::Json PressFrame(const PlaytestStep& Step) {
        core::Json Frame = Step.Input;
        for (const std::string& Action : Step.PressRepeatedly) {
            Frame["Actions"].PushBack(Action);
        }
        return Frame;
    }

    template <typename ProbeFunction>
    [[nodiscard]] core::Result<bool> HoldUntil(const PlaytestStep& Step, f64 LimitSec, ProbeFunction&& Probe) {
        const u64 Interval = TicksFor(ResteerIntervalSec);
        const u64 EndTick = TicksRun + TicksFor(LimitSec);
        while (true) {
            core::Json FirstFrame = PressFrame(Step);
            core::Result<bool> Done = Probe(FirstFrame);
            if (!Done || *Done || TicksRun >= EndTick) {
                return Done;
            }
            const u64 Ticks = std::min(Interval, EndTick - TicksRun);
            if (core::Result<void> Held = Advance(Ticks, FirstFrame, Step.Input); !Held) {
                return core::Fail(std::move(Held).error());
            }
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
                return OutActual != Check.Value;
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
        for (usize Index = 0; Index < FailIf.size(); ++Index) {
            const PlaytestCheck& Check = FailIf[Index];
            core::Json Actual;
            core::Result<bool> Met = Evaluate(Check, Actual);
            if (!Met) {
                return core::Fail(std::move(Met).error());
            }
            if (*Met) {
                return core::Fail(
                    core::ErrorCode::Refused,
                    std::format(
                        "FailIf[{}] is true ({} {} is {})",
                        Index,
                        Check.Tool,
                        Check.Path,
                        core::ToCompactJsonText(Actual)
                    )
                );
            }
        }
        return {};
    }

    [[nodiscard]] core::Result<core::Json> QueryOne(const core::Json& Params, std::string_view What) {
        core::Result<core::Json> Found = Call("world_query", Params);
        if (!Found) {
            return core::Fail(std::move(Found).error());
        }
        const core::Json& Entities = (*Found)["Entities"];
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

    struct PlayerView {
        std::string CharacterUuid;
        core::Vec3 Feet{0.0f};
        core::Vec3 Eye{0.0f};
        core::Vec3 Forward = core::Axis::Forward;
        f32 SensitivityDegPerUnit = 0.0f;
    };

    [[nodiscard]] core::Result<PlayerView> ReadPlayerView() {
        core::Result<core::Json> Player = QueryOne({{"WithComponents", {"Player"}}}, "the player");
        if (!Player) {
            return core::Fail(std::move(Player).error());
        }
        PlayerView View;
        View.CharacterUuid = (*Player)["Components"]["Player"]["Controlled"].StringOr("Uuid");
        if (View.CharacterUuid.empty()) {
            return core::Fail(core::ErrorCode::NotFound, "the player controls no character");
        }
        core::Result<core::Json> Character = QueryOne({{"Uuid", View.CharacterUuid}}, "the player's character");
        if (!Character) {
            return core::Fail(std::move(Character).error());
        }
        const std::optional<core::Vec3> Feet = ReadVec3((*Character)["Components"]["Transform"]["Position"]);
        if (!Feet) {
            return core::Fail(core::ErrorCode::NotFound, "the player's character has no Transform position");
        }
        View.Feet = *Feet;
        for (const char* Rig : {"FirstPersonCamera", "ThirdPersonCamera"}) {
            core::Result<core::Json> Rigs = Call("world_query", {{"WithComponents", {Rig, "GlobalTransform"}}});
            if (!Rigs) {
                return core::Fail(std::move(Rigs).error());
            }
            for (const core::Json& Camera : (*Rigs)["Entities"].Elements()) {
                const core::Json& Fields = Camera["Components"][Rig];
                const core::Json& Followed = Camera["Components"][std::string(Rig) + "Runtime"];
                if (Followed["Followed"].StringOr("Uuid") != View.CharacterUuid ||
                    Fields["Enabled"].AsBool() == false) {
                    continue;
                }
                const core::Json& Global = Camera["Components"]["GlobalTransform"];
                const std::optional<core::Vec3> Eye = ReadVec3(Global["Position"]);
                const core::Result<core::Quat> Turn = core::FieldCodec<core::Quat>::FromJson(Global["Rotation"]);
                if (!Eye || !Turn) {
                    return core::Fail(core::ErrorCode::NotFound, "the player camera has no GlobalTransform");
                }
                View.Eye = *Eye;
                View.Forward = *Turn * core::Axis::Forward;
                View.SensitivityDegPerUnit = Fields["LookSensitivityDegPerUnit"].AsF32().value_or(0.0f);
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

    [[nodiscard]] core::Result<core::Vec3> ResolveTarget(const PlaytestStep& Step) {
        if (Step.Position.has_value()) {
            return *Step.Position;
        }
        core::Result<core::Json> Entity = QueryOne({{"Name", Step.Entity}}, Step.Entity);
        if (!Entity) {
            return core::Fail(std::move(Entity).error());
        }
        const core::Json& Components = (*Entity)["Components"];
        const std::optional<core::Vec3> At = ReadVec3(
            Components.Contains("GlobalTransform") ? Components["GlobalTransform"]["Position"]
                                                   : Components["Transform"]["Position"]
        );
        if (!At) {
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}' has no position", Step.Entity));
        }
        return *At;
    }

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
        return Advance(1u, {{"LookDelta", LookToward(*View, Point - View->Eye, false)}}, core::Json::MakeObject());
    }

    [[nodiscard]] core::Result<void> MoveTo(const PlaytestStep& Step) {
        f32 LastDistanceM = 0.0f;
        core::Vec3 LastFeet{0.0f};
        const core::Result<bool> Arrived =
            HoldUntil(Step, Step.MaxSec, [&](core::Json& InOutFirstFrame) -> core::Result<bool> {
                core::Result<core::Vec3> Target = ResolveTarget(Step);
                core::Result<PlayerView> View = ReadPlayerView();
                if (!Target || !View) {
                    return core::Fail(!Target ? std::move(Target).error() : std::move(View).error());
                }
                const core::Vec3 Toward{Target->x - View->Feet.x, 0.0f, Target->z - View->Feet.z};
                LastDistanceM = glm::length(Toward);
                LastFeet = View->Feet;
                InOutFirstFrame["LookDelta"] = LookToward(*View, Toward, true);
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

    [[nodiscard]] core::Result<void> WaitUntil(const PlaytestStep& Step) {
        core::Json Actual;
        const core::Result<bool> Met = HoldUntil(Step, Step.MaxSec, [&](core::Json&) {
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
            case PlaytestAction::Step: {
                const core::Result<bool> Held = HoldUntil(Step, Step.DurationSec, [](core::Json&) {
                    return core::Result<bool>(false);
                });
                return Held ? core::Result<void>{} : core::Fail(Held.error());
            }
            case PlaytestAction::MoveTo:
                return MoveTo(Step);
            case PlaytestAction::LookAt: {
                core::Result<core::Vec3> Point = ResolveTarget(Step);
                return Point ? Look(*Point) : core::Fail(std::move(Point).error());
            }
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

    EditorCommandRegistry& Commands;
    const EditSource& Source;
    const runtime::Runtime& Engine;
    const f64 TickSec;
    u64 FramesRun = 0;
    u64 TicksRun = 0;
    std::vector<PlaytestCheck> FailIf;
};

struct PlaytestRunParams {
    std::string Path;
    u32 Runs = 1;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<PlaytestRunParams>()
                .Field("Path", &PlaytestRunParams::Path)
                .Describe("Logical path to a .playtest.json scenario, such as game://playtests/escape.playtest.json")
                .Required()
                .Field("Runs", &PlaytestRunParams::Runs)
                .Describe("Consecutive runs in the same process for soak testing (reloads the scene on each run)")
                .Range(1.0, 10000.0)
                .Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandlePlaytestRun(EditorCommandRegistry& Commands, const PlaytestRunParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const std::string& Path = Params.Path;
    if (!Path.ends_with(core::PlaytestFileSuffix)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'Path' must end in {} (got '{}')", core::PlaytestFileSuffix, Path)
        );
    }
    core::Result<std::string> Physical = ResolveAgentReadPath(TargetRuntime, Path);
    if (!Physical) {
        return core::Fail(std::move(Physical).error());
    }
    const core::Result<core::Json> Root = TargetRuntime.GetVfs().ReadJson(*Physical);
    if (!Root) {
        return core::Fail(Root.error().WithContext("playtest"));
    }
    core::Result<PlaytestScenario> Scenario = ParseScenario(*Root, Path, Commands.ListCommands());
    if (!Scenario) {
        return core::Fail(std::move(Scenario).error());
    }
    if (Params.Runs > 1u && Scenario->Scene.empty() && TargetRuntime.GetLoadedScenePath().empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "playtest_run with Runs > 1 needs a loaded scene or a scenario 'Scene' to reload between runs"
        );
    }
    core::Json Report = PlaytestRun(Commands, Commands.GetRunningSource()).Play(*Scenario, Params.Runs);
    Report["Scenario"] = Path;
    return Report;
}

}  // namespace

runtime::ContentCheck EditorCommandRegistry::CheckContent() {
    runtime::ContentCheck Check = TargetRuntime.CheckContent();
    const platform::VirtualFileSystem& Vfs = TargetRuntime.GetVfs();
    for (const std::string_view Root : {"engine://", "game://"}) {
        for (const std::string& Path : Vfs.ListFiles(Root, core::PlaytestFileSuffix, true)) {
            ++Check.CheckedFiles;
            const core::Result<core::Json> Json = Vfs.ReadJson(Path);
            if (!Json) {
                Check.Problems.push_back({.Path = Path, .Message = Json.error().Message});
                continue;
            }
            if (const core::Result<PlaytestScenario> Read = ParseScenario(*Json, Path, ListCommands()); !Read) {
                Check.Problems.push_back({.Path = Path, .Message = Read.error().Message});
            }
        }
    }
    return Check;
}

std::vector<EditorCommand> ListPlaytestCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandlePlaytestRun>(
            "playtest_run",
            "Play a .playtest.json scenario inside this call and return its report: the steps "
            "(Step, MoveTo, LookAt, WaitUntil, Check, Call) play through sim_step input and the "
            "other agent tools as an agent would, FailIf checks end the run early, and 'Passed' says "
            "whether every goal check held at the end. The report also has each step's result, the "
            "simulated and wall seconds (SimSec, WallSec), FrameBudget and perf_inspect. Pass 'Runs' > 1 to "
            "soak-test consecutive runs in one process (reloads the scene on each run and checks AliveEntities "
            "stability). 'Path' is a logical path such as 'game://playtests/<name>.playtest.json'"
        ),
    };
}

}  // namespace plana::agent
