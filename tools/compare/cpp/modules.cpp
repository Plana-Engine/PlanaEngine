// The C++ net and particles modules as a program that tools/compare/src/modules.rs can be compared with: one command a
// line in, one line of results out. tools/compare/build_cpp.py --modules compiles it.
#include <algorithm>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/PathText.h"
#include "plana/core/PersonId.h"
#include "plana/core/Reflection.h"
#include "plana/net/LoopbackTransport.h"
#include "plana/net/NetSession.h"
#include "plana/particles/ParticleEffect.h"
#include "plana/particles/ParticleEffectPatch.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/Replication.h"
#include "plana/world/World.h"

using namespace plana;
using core::Json;

// In place of the engine's own, which asks the system for random numbers.
static u64 RandomCount = 0;
plana::core::Uuid plana::core::Uuid::NewRandom() { return FromSeed(0x5EED, RandomCount++); }

static Json Error(const core::Error& E) { return {{"code", std::string(core::EnumName(E.Code))}, {"error", E.Message}}; }
static f32 F32(const Json& J) { return static_cast<f32>(J.AsF64().value_or(0.0)); }

// ---- net

struct LifeComponent {
    f32 Points = 100.0f;
    f32 Fatigue = 0.0f;
    std::string Mood = "calm";
    i32 OnlyHere = 0;
    static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor D =
            core::TypeBuilder<LifeComponent>()
                .Field("Points", &LifeComponent::Points, core::Replicated{}).Range(0.0, 100.0)
                .Field("Fatigue", &LifeComponent::Fatigue, core::Replicated{.DecidedBy = core::FieldDecider::Owner})
                .Field("Mood", &LifeComponent::Mood, core::Replicated{})
                .Field("OnlyHere", &LifeComponent::OnlyHere).Build();
        return D;
    }
};
struct BurningComponent {
    world::EntityRef LitBy{};
    static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor D =
            core::TypeBuilder<BurningComponent>().Field("LitBy", &BurningComponent::LitBy, core::Replicated{}).Build();
        return D;
    }
};
struct ScoreResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    u32 Wave = 0;
    static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor D =
            core::TypeBuilder<ScoreResource>().Field("Wave", &ScoreResource::Wave, core::Replicated{}).Build();
        return D;
    }
};

struct Machine {
    world::World World{1};
    std::unique_ptr<net::NetSession> Session;
    std::string Scene;
    bool Crashed = false;

    void Load(const std::string& Path, u32 Entities) {
        Scene = Path;
        World.Clear();
        World.SetLocalPeer(Session->GetLocalPeer());
        for (u32 I = 0; I < Entities; ++I) Spawn(Path + "/" + std::to_string(I), I);
        Session->EnterScene(World, Path);
    }
    void Spawn(const std::string& Name, u32 I) {
        const world::EntityId E = World.SpawnWithUuid(Name, core::Uuid::FromName(Name));
        if (!E.IsValid()) return;
        World.AddOrReplace<world::TransformComponent>(E, world::TransformComponent{.Position = {static_cast<f64>(I), 0.0, 0.0}});
        World.AddOrReplace<LifeComponent>(E);
        World.AddOrReplace<world::ReplicatedComponent>(E);
    }
    world::EntityId At(const Json& N) const {
        const auto All = World.GetAliveEntitiesSorted();
        return All.empty() ? world::EntityId{} : All[N.AsU64().value_or(0) % All.size()];
    }
    void Do(const Json& Op, u32 Entities) {
        const std::string Kind = *Op.Element(0)->AsString();
        const auto Arg = [&](usize I) -> const Json& { return *Op.Element(I); };
        if (Kind == "load") { if (Session->IsHost()) Load(*Arg(1).AsString(), Entities); return; }
        if (Kind == "wave") { World.TryGetResource<ScoreResource>()->Wave = static_cast<u32>(*Arg(1).AsU64()); return; }
        if (Kind == "spawn") { Spawn("spawned/" + std::to_string(*Arg(1).AsU64()), 1); return; }
        if (Kind == "crate") {
            (void)World.GetCommands().SpawnPrefab(core::PrefabPath::InGame("prefabs/crate.prefab.json"), {});
            World.ApplyCommands();
            return;
        }
        if (Kind == "close") { Session->Close(net::NetCloseReason::Left); return; }
        if (Kind == "crash") { Crashed = true; return; }
        const world::EntityId E = At(Arg(1));
        if (!E.IsValid()) return;
        auto* const Life = World.TryGet<LifeComponent>(E);
        if (Kind == "move" && World.Has<world::TransformComponent>(E)) {
            world::TransformComponent T = World.Get<world::TransformComponent>(E);
            T.Position = {*Arg(2).AsF64(), *Arg(3).AsF64(), *Arg(4).AsF64()};
            World.Set(E, T);
        } else if (Kind == "points" && Life) { Life->Points = F32(Arg(2)); }
        else if (Kind == "fatigue" && Life) { Life->Fatigue = F32(Arg(2)); }
        else if (Kind == "mood" && Life) { Life->Mood = *Arg(2).AsString(); }
        else if (Kind == "only_here" && Life) { Life->OnlyHere = static_cast<i32>(*Arg(2).AsI64()); }
        else if (Kind == "give" && World.Has<world::ReplicatedComponent>(E)) {
            World.Get<world::ReplicatedComponent>(E).OwnerPeer = static_cast<u32>(*Arg(2).AsU64());
        } else if (Kind == "despawn") { World.Despawn(E); }
        else if (Kind == "burn") { World.AddOrReplace<BurningComponent>(E, BurningComponent{.LitBy = World.MakeRef(At(Arg(2)))}); }
        else if (Kind == "stop_burning") { World.Remove<BurningComponent>(E); }
        else if (Kind == "no_life") { World.Remove<LifeComponent>(E); }
    }
    Json Show() const {
        Json R{{"state", std::string(core::EnumName(Session->GetState()))}, {"peer", Session->GetLocalPeer()}, {"scene", Scene}};
        if (Session->GetState() == net::NetSessionState::Closed) R["closed"] = std::string(core::EnumName(Session->GetCloseReason()));
        Json P = Json::MakeArray();
        for (const auto& Each : Session->GetPlayers()) P.PushBack(Each.Person.Value.ToString() + ":" + std::to_string(Each.Peer));
        R["players"] = P;
        R["resources"] = World.SerializeGameResources(core::FieldFilter::All);
        Json All = Json::MakeObject();
        for (const world::EntityId E : World.GetAliveEntitiesSorted()) All[World.GetUuid(E).ToString()] = World.SerializeEntity(E, core::FieldFilter::All);
        R["entities"] = All;
        return R;
    }
};

static Json RunNet(const Json& Case, const platform::VirtualFileSystem& Files) {
    constexpr f64 TickSec = 1.0 / 60.0;
    RandomCount = 0;
    const Json& Line = Case["line"];
    net::LoopbackNetwork Network({.LatencySec = *Line["latency"].AsF64(), .JitterSec = *Line["jitter"].AsF64(),
        .LossRate = F32(Line["loss"]), .DuplicateRate = F32(Line["duplicates"]), .Seed = *Line["seed"].AsU64()});
    std::vector<std::unique_ptr<Machine>> Machines;
    net::NetAddress HostAddress;
    const u32 Entities = static_cast<u32>(*Case["entities"].AsU64());
    const net::NetSessionConfig Config{.GameName = "compare"};
    const auto Person = [](usize I) { return core::PersonId{core::Uuid::FromName("person/" + std::to_string(I))}; };
    const auto Add = [&](u64 Who) {
        Machine& M = *Machines.emplace_back(std::make_unique<Machine>());
        M.World.RegisterComponent<LifeComponent>();
        M.World.RegisterComponent<BurningComponent>();
        M.World.RegisterGameResource<ScoreResource>();
        M.World.GetPrefabs().SetFileSystem(&Files);
        auto Transport = Network.MakeTransport();
        if (Machines.size() == 1u) {
            HostAddress = Transport->GetAddress();
            M.Session = net::NetSession::Host(std::move(Transport), Config, {Person(Who)});
            M.Load("town", Entities);
        } else {
            M.Session = net::NetSession::Join(std::move(Transport), HostAddress, Config, {Person(Who)});
        }
    };
    Add(0);
    Json Ticks = Json::MakeArray();
    for (const Json& Tick : Case["ticks"].Elements()) {
        for (const Json& Op : Tick.Elements()) {
            if (*Op.Element(0)->AsString() == "join") Add(*Op.Element(1)->AsU64());
        }
        Network.AdvanceTime(TickSec);
        for (usize I = 0; I < Machines.size(); ++I) {
            Machine& M = *Machines[I];
            if (M.Crashed) continue;
            M.Session->Receive(M.World, Network.GetNowSec());
            if (const auto Scene = M.Session->TakeSceneToLoad()) M.Load(*Scene, Entities);
            M.Session->BeginTick(M.World);
            for (const Json& Op : Tick.Elements()) {
                if (*Op.Element(0)->AsString() == "do" && *Op.Element(1)->AsU64() == I) M.Do(*Op.Element(2), Entities);
            }
            M.Session->EndTick(M.World);
            M.Session->Send(Network.GetNowSec());
        }
        Json Shown = Json::MakeArray();
        for (const auto& M : Machines) Shown.PushBack(M->Show());
        Ticks.PushBack({{"packets", Network.GetSentPackets()}, {"bytes", Network.GetSentBytes()}, {"machines", Shown}});
    }
    return Ticks;
}

// ---- particles

static Json ShowEffect(const particles::ParticleEffectDescription& Effect) {
    Json Emitters = Json::MakeArray();
    for (particles::ParticleEmitterDescription Emitter : Effect.Emitters) {
        Json Sections = Json::MakeObject();
        for (const particles::ParticleSection& Section : particles::ListParticleSections()) {
            if (!Section.AppliesTo(Emitter.Render.Type)) continue;
            Json Values = Json::MakeObject();
            for (const core::FieldDescriptor& Field : Section.Fields.Fields) Values[Field.Name] = Section.ReadField(Field, Emitter);
            Sections[std::string(core::EnumName(Section.Kind)) + "." + Section.Name] = Values;
        }
        Emitters.PushBack({{"Name", Emitter.Name}, {"Sections", Sections}});
    }
    return {{"MaxInstances", Effect.MaxInstances}, {"CullDistanceM", Effect.CullDistanceM},
        {"GivesLight", particles::GivesLight(Effect)}, {"Emitters", Emitters}};
}

static Json Play(const Json& Case, const platform::VirtualFileSystem& Files) {
    particles::ParticleSimulation Simulation;
    Simulation.GetEffects().SetFileSystem(&Files);
    particles::ParticleInstances Instances;
    std::vector<particles::ParticleSourceState> Sources;
    const auto Playback = [](const Json& Name) { return *core::EnumFromName<core::ParticlePlayback>(*Name.AsString()); };
    const auto Path = [](const Json& Text) { return core::ParticleEffectPath(core::PathText{std::string(*Text.AsString())}); };
    u64 Added = 0;
    Json Steps = Json::MakeArray();
    for (const Json& Step : Case["steps"].Elements()) {
        Json Results = Json::MakeArray();
        for (const Json& Op : Step["ops"].Elements()) {
            const std::string Kind = *Op.Element(0)->AsString();
            const auto Arg = [&](usize I) -> const Json& { return *Op.Element(I); };
            const auto Result = [&](const core::Result<void>& R) { Results.PushBack(R ? Json("ok") : Error(R.error())); };
            if (Kind == "add") {
                Sources.push_back({.Id = core::Uuid::FromSeed(7, Added++), .EffectPath = Path(Arg(1)),
                    .Origin = {*Arg(3).AsF64(), 0.0, 0.0}, .Playback = Playback(Arg(2))});
                continue;
            }
            if (Kind == "load") { Result(Simulation.GetEffects().FromJson(*Arg(1).AsString(), Arg(2))); continue; }
            if (Kind == "edit") { Result(Simulation.EditEffect(Instances, *Arg(1).AsString(), Arg(2))); continue; }
            if (Kind == "drop") { Simulation.DropDrawnParticles(Instances); continue; }
            if (Kind == "clear") { particles::ParticleSimulation::Clear(Instances); continue; }
            if (Kind == "counts") {
                std::vector<particles::ParticleLiveCount> Counts;
                for (u32 Key = 1; Key < 60; Key += 2) Counts.push_back({.RenderKey = Key, .LiveParticles = Key * 3});
                particles::ParticleSimulation::SetLiveParticleCounts(Instances, Counts);
                continue;
            }
            if (Sources.empty()) continue;
            const usize At = *Arg(1).AsU64() % Sources.size();
            particles::ParticleSourceState& Source = Sources[At];
            if (Kind == "remove") Sources.erase(Sources.begin() + static_cast<std::ptrdiff_t>(At));
            else if (Kind == "emitting") Source.Emitting = *Arg(2).AsBool();
            else if (Kind == "burst") Source.RequestedBursts = static_cast<u32>(*Arg(2).AsU64());
            else if (Kind == "path") Source.EffectPath = Path(Arg(2));
            else if (Kind == "playback") Source.Playback = Playback(Arg(2));
        }
        const f32 Delta = F32(Step["delta"]);
        Simulation.Step(Instances, Sources, Delta, Delta == 0.0f);
        Json Seen = Json::MakeArray();
        for (auto& Source : Sources) {
            Seen.PushBack(Json::MakeArray({Source.Despawn ? 0.0f : Source.PlayedSec, Source.Despawn}));
            Source.RequestedBursts = 0;
        }
        std::erase_if(Sources, [](const auto& Source) { return Source.Despawn; });
        particles::ParticleSimulation::AdvanceFrame(Instances, Delta, *Step["frame"].AsU64());
        Json Spawns = Json::MakeArray();
        for (const auto& Each : Instances.FrameSteps) {
            Json Batches = Json::MakeArray();
            for (const auto& Spawn : Each.Spawns) {
                Batches.PushBack(Json::MakeArray({Spawn.RenderKey, Spawn.Count, Spawn.Seed, Spawn.Origin.X, Spawn.Axis.z}));
            }
            Spawns.PushBack({{"delta", Each.DeltaSec}, {"spawns", Batches}});
        }
        Json Since = Json::MakeArray();
        for (const auto& [Id, Instance] : Instances.EntityInstances) {
            for (const auto& State : Instance.States) Since.PushBack(State.SinceSpawnSec);
        }
        Steps.PushBack({{"results", Results}, {"sources", Seen}, {"steps", Spawns}, {"since", Since},
            {"longest", Instances.GetLongestLifetimeSec()}, {"inspect", Simulation.Inspect(Instances)}});
    }
    return Steps;
}

static Json Run(const Json& Op, const platform::VirtualFileSystem& Files) {
    const std::string Kind = Op.StringOr("op");
    if (Kind == "net") return RunNet(Op, Files);
    if (Kind == "play") return Play(Op, Files);
    if (Kind == "schema") return particles::BuildParticleEffectSchema();
    if (Kind == "parse") {
        const auto Parsed = particles::ParseParticleEffect(Op["effect"], "effect");
        return Parsed ? ShowEffect(*Parsed) : Error(Parsed.error());
    }
    if (Kind == "keyed") return particles::ToKeyedParticleEffect(Op["effect"]);
    if (Kind == "patch") {
        const auto Patched = particles::PatchParticleEffect(Op["effect"], Op["patch"]);
        return Patched ? *Patched : Error(Patched.error());
    }
    if (Kind == "revert") return particles::RevertParticleEffectEdit(Op["before"], Op["after"], Op["now"]);
    return "unknown command";
}

int main(int Argc, char** Argv) {
    if (Argc != 4) return 2;
    platform::VirtualFileSystem Files;
    platform::VfsConfig Config{};
    Config.GameContentRoot = Argv[1];
    Files.Initialize(Config);
    std::ifstream In(Argv[2]);
    std::ofstream Out(Argv[3]);
    std::string Line;
    while (std::getline(In, Line)) {
        Out << core::ToCompactJsonText(Run(*Json::Parse(Line), Files)) << '\n' << std::flush;
    }
    return 0;
}
