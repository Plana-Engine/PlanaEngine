// Plays a scene in the C++ engine and writes the state of its World before and after systems, one JSON object a line.
// Read by examples/ticks.rs; see README.md.
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/gameplay/Multiplayer.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;
using core::Json;

namespace {

using State = std::map<std::string, Json>;

u64 NumberOr(const Json& Object, std::string_view Key, u64 Default) {
    return Object[Key].AsU64().value_or(Default);
}

std::unique_ptr<gameplay::IGameModule> MakeGame(const std::string& Name) {
    if (Name == "third_person_sample") return std::make_unique<games::third_person_sample::ThirdPersonSampleModule>();
    if (Name == "first_person_sample") return std::make_unique<games::first_person_sample::FirstPersonSampleModule>();
    if (Name == "horror_sample") return std::make_unique<games::horror_sample::HorrorSampleModule>();
    return nullptr;
}

template <typename Type>
void AddReflected(State& Out, const world::World& World, const char* Name) {
    if (const Type* const Value = World.TryGetResource<Type>()) {
        Out[std::string("engine/") + Name] = Type::DescribeType().ToJson(Value, core::FieldFilter::All);
    }
}

void AddEngineResources(State& Out, const world::World& World) {
    if (const auto* const Time = World.TryGetResource<world::FixedTime>()) {
        Out["engine/FixedTime"] = Json{
            {"Tick", Time->Tick},
            {"StepSec", Time->StepSec},
            {"DeltaSec", Time->DeltaSec},
            {"Speed", Time->Speed},
            {"RealTime", Time->RealTime},
            {"Deterministic", Time->Deterministic},
            {"Pause", std::string(core::EnumName(Time->Pause))},
            {"SceneStarted", Time->SceneStarted},
        };
    }
    if (const auto* const Clock = World.TryGetResource<world::AudioClock>()) {
        Out["engine/AudioClock"] = Json{{"Frames", Clock->Frames}, {"CarriedFraction", Clock->CarriedFraction}};
    }
    if (const auto* const Camera = World.TryGetResource<world::ActiveCamera>()) {
        Out["engine/ActiveCamera"] = World.GetUuid(Camera->Entity).ToString();
    }
    if (const auto* const Multiplayer = World.TryGetResource<gameplay::MultiplayerResource>()) {
        Out["engine/Multiplayer"] = Json{
            {"State", std::string(core::EnumName(Multiplayer->State))},
            {"EndReason", std::string(Multiplayer->EndReason.GetText())},
        };
    }
    if (const auto* const Saves = World.TryGetResource<gameplay::SaveSlotsResource>()) {
        Json Slots = Json::MakeArray();
        for (const auto& Slot : Saves->Slots) {
            Slots.PushBack(gameplay::SaveSlotItem::DescribeType().ToJson(&Slot, core::FieldFilter::All));
        }
        Out["engine/SaveSlots"] = Slots;
    }
    if (const auto* const Inputs = World.TryGetResource<gameplay::PlayerInputs>()) {
        for (usize Slot = 0; Slot < Inputs->Slots.size(); ++Slot) {
            runtime::InputTickLog Log;
            (void)Log.Append(Inputs->Slots[Slot], 1.0);
            Out["engine/PlayerInputs" + std::to_string(Slot)] = Log.ToJson(1.0);
        }
    }
    AddReflected<gameplay::GameStateResource>(Out, World, "GameState");
    AddReflected<world::SoundSettingsResource>(Out, World, "SoundSettings");
    AddReflected<world::GraphicsSettingsResource>(Out, World, "GraphicsSettings");
}

State ReadState(const world::World& World) {
    State Out;
    Out["seed"] = World.GetRandomSeed();
    Out["uuid_counter"] = World.GetUuidCounter();
    // Which slot the next entity takes, and with which generation, depends on those that are free.
    Json FreeSlots = Json::MakeObject();
    for (usize Index = 0; Index < World.Slots.size(); ++Index) {
        if (!World.Slots[Index].Alive) FreeSlots[std::to_string(Index)] = World.Slots[Index].Generation;
    }
    Out["free_slots"] = FreeSlots;
    for (const world::EntityId Entity : World.GetAliveEntitiesSorted()) {
        Out["entity/" + World.GetUuid(Entity).ToString()] = Json{{"Index", Entity.Index}, {"Generation", Entity.Generation}};
    }
    for (const auto& Pool : World.Pools) {
        for (const world::EntityId Entity : Pool->GetDenseEntities()) {
            if (auto Values = Pool->SerializeEntityJson(Entity, core::FieldFilter::All)) {
                Out[std::string("component/") + std::string(Pool->GetTypeDescriptor().Name) + "/" +
                    World.GetUuid(Entity).ToString()] = *std::move(Values);
            }
        }
    }
    const Json Resources = World.SerializeGameResources(core::FieldFilter::All);
    for (const auto& [Name, Values] : Resources.Members()) Out["resource/" + std::string(Name)] = Values;
    for (const auto& Tuning : World.GetTunings()) {
        Out["tuning/" + std::string(Tuning.Name)] = World.TuningToJson(Tuning.Name, core::FieldFilter::All);
    }
    const Json Requests = World.WaitingRequestsToJson();
    for (const Json& Request : Requests.Elements()) {
        Json& List = Out["request/" + Request.StringOr("Request")];
        if (!List.IsArray()) List = Json::MakeArray();
        List.PushBack(Request["Fields"]);
    }
    for (const core::TypeDescriptor* const Type : World.GetMessageTypes()) {
        const auto Entries = World.ReadMessagesJson(Type->Name);
        if (Entries && Entries->Size() > 0) Out["message/" + std::string(Type->Name)] = *Entries;
    }
    AddEngineResources(Out, World);
    return Out;
}

Json ToObject(const State& Whole) {
    Json Out = Json::MakeObject();
    for (const auto& [Key, Value] : Whole) Out[Key] = Value;
    return Out;
}

// What is new or different; null for what is gone.
Json FindChanges(const State& Before, const State& After) {
    Json Out = Json::MakeObject();
    for (const auto& [Key, Value] : After) {
        const auto Old = Before.find(Key);
        if (Old == Before.end() || !(Old->second == Value)) Out[Key] = Value;
    }
    for (const auto& [Key, Value] : Before) {
        if (!After.contains(Key)) Out[Key] = Json{};
    }
    return Out;
}

// "@Name" stands for the entity of that name.
void SendRequest(world::World& World, const Json& Request) {
    Json Fields = Json::MakeObject();
    for (const auto& [Key, Value] : Request["Fields"].Members()) {
        const std::string* const Text = Value.AsString();
        const bool NamesEntity = Text != nullptr && Text->starts_with('@');
        Fields[Key] = NamesEntity ? Json(World.GetUuid(World.FindEntityByName(Text->substr(1))).ToString()) : Value;
    }
    if (const auto Sent = World.SendRequestJson(Request.StringOr("Request"), Fields); !Sent) {
        std::cerr << Request.StringOr("Request") << ": " << Sent.error().Message << '\n';
    }
}

class Recorder {
public:
    Recorder(runtime::Runtime::Impl& InEngine, const Json& Plan, std::ofstream& InOut)
        : Engine(InEngine)
        , First(NumberOr(Plan, "FirstTick", 1))
        , Every(NumberOr(Plan, "EveryTicks", 1))
        , Count(NumberOr(Plan, "TickCount", 10))
        , PerSystem(NumberOr(Plan, "PerSystem", 1) != 0)
        , Out(InOut) {}

    void Observe(const world::SystemDescription& System, bool Finished) {
        if (!world::IsFixedTickStage(System.Stage)) {
            return;
        }
        world::World& World = Engine.ActiveWorld;
        const u64 Tick = std::as_const(World).TryGetResource<world::FixedTime>()->Tick;
        if (!Finished && Tick != LastTick) {
            Finish();
            LastTick = Tick;
            if (Written < Count && Tick >= First && (Tick - First) % Every == 0) {
                Recording = true;
                ++Written;
                Latest = Read();
                Write({{"Tick", Tick}, {"State", ToObject(Latest)}});
            }
        }
        if (!Finished || !Recording || (!PerSystem && System.Stage != world::SystemStage::StateTransition)) {
            return;
        }
        // Stages apply them at their end; done after each system, what it queued is seen as its own work.
        World.ApplyCommands();
        State Now = Read();
        if (PerSystem) {
            Write({
                {"System", System.Name},
                {"Stage", std::string(core::EnumName(System.Stage))},
                {"Changes", FindChanges(Latest, Now)},
            });
            Latest = std::move(Now);
        } else {
            AfterTick = std::move(Now);
        }
    }

    void Finish() {
        if (Recording && !PerSystem) Write({{"Changes", FindChanges(Latest, AfterTick)}});
        Recording = false;
    }

private:
    State Read() const {
        State Out = ReadState(Engine.ActiveWorld);
        const auto& Navigation = *std::as_const(Engine.ActiveWorld).TryGetResource<navigation::NavigationState>();
        Out["engine/Navigation"] = Json{{"MeshVersion", Navigation.GetMeshVersion()}, {"IsBuilt", Navigation.IsBuilt()}};
        return Out;
    }
    void Write(const Json& Line) {
        Out << core::ToCompactJsonText(Line) << '\n';
    }

    runtime::Runtime::Impl& Engine;
    u64 First;
    u64 Every;
    u64 Count;
    bool PerSystem;
    std::ofstream& Out;
    u64 LastTick = ~0ull;
    u64 Written = 0;
    bool Recording = false;
    State Latest;
    State AfterTick;
};

}  // namespace

// ticks <engine content> <plan.json> <out.jsonl>
i32 main(i32 Argc, char** Argv) {
    if (Argc != 4) {
        std::cerr << "usage: ticks <engine content> <plan.json> <out.jsonl>\n";
        return 2;
    }
    std::ifstream PlanFile(Argv[2]);
    const std::string PlanText((std::istreambuf_iterator<char>(PlanFile)), {});
    const auto Plan = Json::Parse(PlanText);
    if (!Plan) {
        std::cerr << Plan.error().Message << '\n';
        return 1;
    }
    const auto Game = MakeGame(Plan->StringOr("Game"));
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "ticks";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = Argv[1];
    Config.GameContentRootDirectory = Plan->StringOr("GameContent");
    Config.InitialScenePath = Plan->StringOr("Scene");
    Config.EnableHotReload = false;
    Config.WorkerThreads = 2;
    runtime::Runtime Engine;
    if (const auto Started = Engine.Initialize(Config, Game.get()); !Started) {
        std::cerr << Started.error().Message << '\n';
        return 1;
    }
    std::ofstream Out(Argv[3]);
    Recorder Record(*Engine.Self, *Plan, Out);
    Engine.Self->Systems.SetRunObserver([&](const world::SystemDescription& System, bool Finished) {
        Record.Observe(System, Finished);
    });
    bool Passed = true;
    if (Plan->Contains("Playtest")) {
        (void)Engine.StepFrame();
        agent::EditorCommandRegistry Commands(Engine);
        agent::AgentDispatcher Dispatcher(Commands, "ticks");
        const Json Answer = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "playtest_run"},
            {"params", {{"Path", Plan->StringOr("Playtest")}}},
        });
        std::cerr << core::ToCompactJsonText(Answer).substr(0, 600) << '\n';
        Passed = !Answer.Contains("error");
    } else {
        for (u64 Frame = 0; Passed && Frame < NumberOr(*Plan, "Frames", 60); ++Frame) {
            for (const Json& Request : (*Plan)["Requests"].Elements()) {
                if (NumberOr(Request, "Frame", 0) == Frame) SendRequest(Engine.Self->ActiveWorld, Request);
            }
            Passed = Engine.StepFrame().has_value();
        }
    }
    Record.Finish();
    Engine.Self->Systems.SetRunObserver({});
    Engine.Shutdown();
    return Passed ? 0 : 1;
}
