#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/net/LoopbackTransport.h"
#include "plana/net/NetConnections.h"
#include "plana/net/WorldReplication.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/Replication.h"
#include "plana/world/World.h"

namespace plana {
namespace {

struct LifeComponent {
    f32 Points = 100.0f;
    f32 Fatigue = 0.0f;
    std::string Mood = "calm";
    i32 OnlyHere = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Description =
            core::TypeBuilder<LifeComponent>()
                .Field("Points", &LifeComponent::Points, core::Replicated{})
                .Range(0.0, 100.0)
                .Field("Fatigue", &LifeComponent::Fatigue, core::Replicated{.DecidedBy = core::FieldDecider::Owner})
                .Field("Mood", &LifeComponent::Mood, core::Replicated{})
                .Field("OnlyHere", &LifeComponent::OnlyHere)
                .Build();
        return Description;
    }
};

struct BurningComponent {
    world::EntityRef LitBy{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Description =
            core::TypeBuilder<BurningComponent>().Field("LitBy", &BurningComponent::LitBy, core::Replicated{}).Build();
        return Description;
    }
};

struct ScoreResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    u32 Wave = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Description =
            core::TypeBuilder<ScoreResource>().Field("Wave", &ScoreResource::Wave, core::Replicated{}).Build();
        return Description;
    }
};

constexpr f64 TickSec = 1.0 / 60.0;

struct GameFiles {
    test::ScopedTemporaryDirectory Folder{"plana_replication"};
    platform::VirtualFileSystem Files;

    GameFiles() {
        const core::Json Prefab{
            {"schema_version", 5},
            {"entities",
             {
                 {{"uuid", "11111111-1111-4111-8111-111111111111"},
                  {"name", "Crate"},
                  {"components",
                   {{"Transform", core::Json::MakeObject()},
                    {"Life", {{"points", 50.0}}},
                    {"Replicated", core::Json::MakeObject()}}}},
                 {{"uuid", "22222222-2222-4222-8222-222222222222"},
                  {"name", "Lid"},
                  {"components",
                   {{"Transform", core::Json::MakeObject()},
                    {"ChildOf", {{"parent", "11111111-1111-4111-8111-111111111111"}}},
                    {"Replicated", core::Json::MakeObject()}}}},
             }},
        };
        std::filesystem::create_directories(Folder.Path / "prefabs");
        std::ofstream(Folder.Path / "prefabs" / "crate.prefab.json") << core::ToCompactJsonText(Prefab);
        Files.Initialize(platform::VfsConfig{.GameContentRoot = Folder.Path.string()});
    }
};

struct Machine {
    Machine(const GameFiles& Content, net::LoopbackNetwork& Network, u32 Peer)
        : Transport(Network.MakeTransport())
        , Connections(*Transport, {.MaxIncoming = Peer == world::HostPeer ? 8u : 0u}) {
        World.SetLocalPeer(Peer);
        World.RegisterComponent<LifeComponent>();
        World.RegisterComponent<BurningComponent>();
        World.RegisterGameResource<ScoreResource>();
        World.GetPrefabs().SetFileSystem(&Content.Files);
        Replication = std::make_unique<net::WorldReplication>(World, 1u);
    }

    [[nodiscard]] world::EntityId SpawnShared(const core::Uuid& Id, f64 X = 0.0) {
        const world::EntityId Entity = World.SpawnWithUuid("Shared", Id);
        World.AddOrReplace<world::TransformComponent>(
            Entity,
            world::TransformComponent{.Position = core::WorldPosition64{X, 0.0, 0.0}}
        );
        World.AddOrReplace<LifeComponent>(Entity);
        World.AddOrReplace<world::ReplicatedComponent>(Entity);
        return Entity;
    }

    [[nodiscard]] world::EntityRef SpawnCrate(world::PrefabSpawnOptions Options = {}) {
        const world::EntityRef Crate =
            World.GetCommands().SpawnPrefab(core::PrefabPath::InGame("prefabs/crate.prefab.json"), std::move(Options));
        World.ApplyCommands();
        return Crate;
    }

    [[nodiscard]] LifeComponent& Life(const core::Uuid& Id) {
        return World.Get<LifeComponent>(World.FindEntityByUuid(Id));
    }
    [[nodiscard]] world::TransformComponent Place(const core::Uuid& Id) const {
        return World.Get<world::TransformComponent>(World.FindEntityByUuid(Id));
    }
    void MoveTo(const core::Uuid& Id, f64 X) {
        world::TransformComponent Moved = Place(Id);
        Moved.Position.X = X;
        World.Set(World.FindEntityByUuid(Id), Moved);
    }
    [[nodiscard]] bool Has(const core::Uuid& Id) const {
        return World.FindEntityByUuid(Id).IsValid();
    }

    world::World World;
    std::unique_ptr<net::LoopbackTransport> Transport;
    net::NetConnections Connections;
    std::unique_ptr<net::WorldReplication> Replication;
    std::map<net::NetConnectionId, u32> PeerOf;
    std::function<void()> EachTick;
};

// A host and the machines that joined it, all in the same scene.
struct Session {
    explicit Session(const net::LoopbackOptions& Line = {})
        : Network(Line)
        , Host(Content, Network, world::HostPeer) {}

    Machine& Join() {
        const u32 Peer = static_cast<u32>(Clients.size()) + 1u;
        Machine& Client = *Clients.emplace_back(std::make_unique<Machine>(Content, Network, Peer));
        Client.PeerOf.emplace(Client.Connections.Connect(Host.Transport->GetAddress()), world::HostPeer);
        return Client;
    }

    void Tick(u32 Count = 1) {
        for (u32 Done = 0; Done < Count; ++Done) {
            Network.AdvanceTime(TickSec);
            ++TickNumber;
            TickMachine(Host);
            for (const std::unique_ptr<Machine>& Client : Clients) {
                TickMachine(*Client);
            }
        }
    }

    void TickMachine(Machine& One) {
        One.Connections.Receive(Network.GetNowSec());
        for (const net::NetConnectionEvent& Event : One.Connections.TakeEvents()) {
            if (Event.Closed) {
                FAIL("a connection closed");
            }
            if (&One == &Host) {
                One.PeerOf.emplace(Event.Connection, static_cast<u32>(One.PeerOf.size()) + 1u);
            }
            One.Replication->AddPeer(One.PeerOf.at(Event.Connection));
        }
        for (const net::NetConnectionId Id : One.Connections.List()) {
            for (const net::StateDelivery& Delivery : One.Connections.Find(Id)->TakeStateDeliveries()) {
                One.Replication->NoteDelivery(One.PeerOf.at(Id), Delivery);
            }
            for (const net::ReceivedState& State : One.Connections.Find(Id)->TakeStates()) {
                REQUIRE(One.Replication->Receive(One.PeerOf.at(Id), State));
            }
        }
        One.Replication->ApplyReceived(One.World);
        if (One.EachTick) {
            One.EachTick();
        }
        One.World.ApplyCommands();
        One.Replication->RestoreDecisions(One.World);
        if (TickNumber % 2u == 0u) {
            One.Replication->Collect(One.World);
            for (const net::NetConnectionId Id : One.Connections.List()) {
                One.Replication->SendTo(One.PeerOf.at(Id), TickNumber, *One.Connections.Find(Id));
            }
        }
        One.Connections.Send(Network.GetNowSec());
    }

    GameFiles Content;
    net::LoopbackNetwork Network;
    Machine Host;
    std::vector<std::unique_ptr<Machine>> Clients;
    u64 TickNumber = 0;
};

[[nodiscard]] net::LoopbackOptions BadLine(u64 Seed) {
    return {.LatencySec = 0.05, .JitterSec = 0.04, .LossRate = 0.15f, .DuplicateRate = 0.05f, .Seed = Seed};
}

constexpr core::Uuid SceneCrate{1u, 1u};
constexpr core::Uuid Character{1u, 2u};

}  // namespace

TEST_CASE("What the host decides shows on every machine", "[net][replication]") {
    Session Game;
    const world::EntityId AtHost = Game.Host.SpawnShared(SceneCrate, 3.0);
    Machine& First = Game.Join();
    Machine& Second = Game.Join();
    for (Machine* const Client : {&First, &Second}) {
        REQUIRE(Client->SpawnShared(SceneCrate).IsValid());
    }
    Game.Tick(30);

    LifeComponent& Life = Game.Host.Life(SceneCrate);
    Life.Points = 12.5f;
    Life.Mood = "angry";
    Life.OnlyHere = 5;
    Game.Host.World.TryGetResource<ScoreResource>()->Wave = 7u;
    Game.Host.World.AddOrReplace<BurningComponent>(AtHost, BurningComponent{.LitBy = Game.Host.World.MakeRef(AtHost)});
    Game.Tick(30);

    for (Machine* const Client : {&First, &Second}) {
        CHECK(Client->Place(SceneCrate).Position.X == Catch::Approx(3.0));
        CHECK(Client->Life(SceneCrate).Points == 12.5f);
        CHECK(Client->Life(SceneCrate).Mood == "angry");
        CHECK(Client->Life(SceneCrate).OnlyHere == 0);
        CHECK(Client->World.TryGetResource<ScoreResource>()->Wave == 7u);
        const world::EntityId Entity = Client->World.FindEntityByUuid(SceneCrate);
        REQUIRE(Client->World.Has<BurningComponent>(Entity));
        CHECK(Client->World.Resolve(Client->World.Get<BurningComponent>(Entity).LitBy) == Entity);
    }

    Game.Host.World.Remove<BurningComponent>(AtHost);
    Game.Tick(30);
    CHECK_FALSE(First.World.Has<BurningComponent>(First.World.FindEntityByUuid(SceneCrate)));
}

TEST_CASE("A prefab the host spawns and despawns comes and goes everywhere", "[net][replication]") {
    Session Game;
    Machine& Client = Game.Join();
    Game.Tick(10);
    world::PrefabSpawnOptions Options{.Position = core::WorldPosition64{4.0, 5.0, 6.0}};
    const core::Uuid Crate = Game.Host.SpawnCrate(Options.SetRootField(&LifeComponent::Mood, "new")).Id;
    Game.Tick(20);

    REQUIRE(Client.Has(Crate));
    CHECK(Client.World.GetAliveEntityCount() == 2u);
    CHECK(Client.Place(Crate).Position.Y == Catch::Approx(5.0));
    CHECK(Client.Life(Crate).Points == 50.0f);
    CHECK(Client.Life(Crate).Mood == "new");

    Game.Host.World.Despawn(Game.Host.World.FindEntityByUuid(Crate));
    Game.Tick(20);
    CHECK(Client.World.GetAliveEntityCount() == 0u);
}

TEST_CASE("The machine that steers an entity decides where it is", "[net][replication]") {
    Session Game;
    Machine& Steering = Game.Join();
    Machine& Watching = Game.Join();
    Game.Tick(10);
    const world::EntityId AtHost = Game.Host.SpawnShared(Character, 2.0);
    REQUIRE(Steering.SpawnShared(Character).IsValid());
    REQUIRE(Watching.SpawnShared(Character).IsValid());
    Game.Host.World.Get<world::ReplicatedComponent>(AtHost).OwnerPeer = 1u;
    Game.Tick(20);
    CHECK(Steering.Place(Character).Position.X == Catch::Approx(2.0));
    CHECK(Watching.Place(Character).Position.X == Catch::Approx(2.0));

    Steering.EachTick = [&Steering]() {
        Steering.MoveTo(Character, Steering.Place(Character).Position.X + 0.05);
        Steering.Life(Character).Fatigue = 1.5f;
        Steering.Life(Character).Points = 99.0f;  // not its to decide
    };
    Game.Tick(60);
    Steering.EachTick = nullptr;
    Game.Tick(30);
    CHECK(Steering.Place(Character).Position.X == Catch::Approx(5.0));
    CHECK(Game.Host.Place(Character).Position.X == Catch::Approx(5.0));
    CHECK(Watching.Place(Character).Position.X == Catch::Approx(5.0));
    CHECK(Watching.Life(Character).Fatigue == 1.5f);
    CHECK(Game.Host.Life(Character).Points == 100.0f);
}

TEST_CASE("The host can still move and take back an entity that another machine steers", "[net][replication]") {
    Session Game(BadLine(11u));
    Machine& Steering = Game.Join();
    const world::EntityId AtHost = Game.Host.SpawnShared(Character);
    REQUIRE(Steering.SpawnShared(Character).IsValid());
    Game.Host.World.Get<world::ReplicatedComponent>(AtHost).OwnerPeer = 1u;
    Game.Tick(60);
    Steering.EachTick = [&Steering]() {
        Steering.MoveTo(Character, Steering.Place(Character).Position.X + 0.01);
    };
    Game.Tick(60);

    world::TransformComponent Respawned = Game.Host.Place(Character);
    Respawned.Position.X = 100.0;
    Respawned.MarkTeleported();
    Game.Host.World.Set(AtHost, Respawned);
    Game.Tick(120);
    CHECK(Steering.Place(Character).Position.X > 100.0);
    CHECK(Game.Host.Place(Character).Position.X > 100.0);

    Game.Host.World.Get<world::ReplicatedComponent>(AtHost).OwnerPeer = world::HostPeer;
    Game.Host.MoveTo(Character, -5.0);
    Steering.EachTick = nullptr;
    Game.Tick(120);
    CHECK(Game.Host.Place(Character).Position.X == Catch::Approx(-5.0));
    CHECK(Steering.Place(Character).Position.X == Catch::Approx(-5.0));
}

TEST_CASE("The rules of the game run on a joined machine too, and there they decide nothing", "[net][replication]") {
    Session Game;
    const world::EntityId AtHost = Game.Host.SpawnShared(SceneCrate, 3.0);
    Machine& Guest = Game.Join();
    REQUIRE(Guest.SpawnShared(SceneCrate).IsValid());
    Game.Host.World.AddOrReplace<BurningComponent>(AtHost);
    const core::Uuid Crate = Game.Host.SpawnCrate().Id;
    Game.Tick(30);
    REQUIRE(Guest.Has(Crate));
    const u64 EntitiesBefore = Guest.World.GetAliveEntityCount();

    Guest.EachTick = [&Guest]() {
        world::World& World = Guest.World;
        const world::EntityId Shared = World.FindEntityByUuid(SceneCrate);
        Guest.Life(SceneCrate).Points -= 10.0f;
        Guest.Life(SceneCrate).Fatigue = 3.0f;
        Guest.Life(SceneCrate).OnlyHere = 7;
        Guest.MoveTo(SceneCrate, 50.0);
        World.TryGetResource<ScoreResource>()->Wave = 9u;
        World.GetCommands().Remove<BurningComponent>(Shared);
        World.GetCommands().Insert(World.FindEntityByName("Lid"), BurningComponent{});
        World.GetCommands().Despawn(Shared);
        World.GetCommands().SpawnPrefab(core::PrefabPath::InGame("prefabs/crate.prefab.json"));
    };
    for (u32 Tick = 0; Tick < 30; ++Tick) {
        Game.Tick();
        REQUIRE(Guest.Has(SceneCrate));
        CHECK(Guest.Life(SceneCrate).Points == 100.0f);
        CHECK(Guest.Life(SceneCrate).Fatigue == 0.0f);
        CHECK(Guest.Place(SceneCrate).Position.X == Catch::Approx(3.0));
        CHECK(Guest.World.TryGetResource<ScoreResource>()->Wave == 0u);
    }
    CHECK(Guest.World.GetAliveEntityCount() == EntitiesBefore);
    CHECK(Guest.World.Has<BurningComponent>(Guest.World.FindEntityByUuid(SceneCrate)));
    CHECK_FALSE(Guest.World.Has<BurningComponent>(Guest.World.FindEntityByName("Lid")));
    CHECK(Guest.Life(SceneCrate).OnlyHere == 7);
    CHECK(Game.Host.World.GetAliveEntityCount() == EntitiesBefore);
    CHECK(Game.Host.Life(SceneCrate).Points == 100.0f);
}

TEST_CASE("Machines agree in the end however bad the line is", "[net][replication]") {
    for (const u64 Seed : {1u, 2u, 3u}) {
        CAPTURE(Seed);
        Session Game(BadLine(Seed));
        Machine& First = Game.Join();
        std::vector<core::Uuid> Crates;
        core::RandomStream Random(Seed);
        Game.Host.EachTick = [&]() {
            if (Crates.size() < 80u) {
                Crates.push_back(Game.Host.SpawnCrate().Id);
            }
            for (const core::Uuid& Crate : Crates) {
                if (Game.Host.Has(Crate) && Random.NextFloat01() < 0.2f) {
                    Game.Host.MoveTo(Crate, static_cast<f64>(Random.NextFloatInRange(-50.0f, 50.0f)));
                    Game.Host.Life(Crate).Points = std::floor(Random.NextFloatInRange(0.0f, 100.0f));
                }
            }
            const i32 Last = static_cast<i32>(Crates.size()) - 1;
            const core::Uuid& Victim = Crates[static_cast<usize>(Random.NextIntInRange(0, Last))];
            if (Game.Host.Has(Victim) && Random.NextFloat01() < 0.2f) {
                Game.Host.World.Despawn(Game.Host.World.FindEntityByUuid(Victim));
            }
        };
        Game.Tick(60);
        Machine& Late = Game.Join();
        Game.Tick(120);
        Game.Host.EachTick = nullptr;
        Game.Tick(120);
        for (Machine* const Client : {&First, &Late}) {
            CHECK(Client->World.GetAliveEntityCount() == Game.Host.World.GetAliveEntityCount());
            for (const core::Uuid& Crate : Crates) {
                REQUIRE(Client->Has(Crate) == Game.Host.Has(Crate));
                if (Client->Has(Crate)) {
                    CHECK(Client->Life(Crate).Points == Game.Host.Life(Crate).Points);
                    CHECK(
                        Client->Place(Crate).Position.X ==
                        Catch::Approx(Game.Host.Place(Crate).Position.X).margin(0.002)
                    );
                }
            }
        }
    }
}

TEST_CASE("Uneven packets still show an even motion", "[net][replication]") {
    Session Game({.LatencySec = 0.05, .JitterSec = 0.03, .LossRate = 0.05f, .Seed = 9u});
    REQUIRE(Game.Host.SpawnShared(Character).IsValid());
    Machine& Client = Game.Join();
    REQUIRE(Client.SpawnShared(Character).IsValid());
    constexpr f64 StepM = 0.1;
    Game.Host.EachTick = [&Game]() {
        Game.Host.MoveTo(Character, Game.Host.Place(Character).Position.X + StepM);
    };
    Game.Tick(120);
    f64 SmallestStepM = 1.0;
    f64 LargestStepM = 0.0;
    f64 LastX = Client.Place(Character).Position.X;
    for (u32 Tick = 0; Tick < 300; ++Tick) {
        Game.Tick();
        const f64 X = Client.Place(Character).Position.X;
        SmallestStepM = std::min(SmallestStepM, X - LastX);
        LargestStepM = std::max(LargestStepM, X - LastX);
        LastX = X;
    }
    CHECK(SmallestStepM > StepM * 0.8);
    CHECK(LargestStepM < StepM * 1.2);
    CHECK(Game.Host.Place(Character).Position.X - LastX < StepM * 15.0);
}

TEST_CASE("Values that do not fit are refused and nothing sent at rest repeats", "[net][replication]") {
    Session Game;
    REQUIRE(Game.Host.SpawnShared(SceneCrate).IsValid());
    Machine& Client = Game.Join();
    REQUIRE(Client.SpawnShared(SceneCrate).IsValid());
    Game.Tick(30);

    Game.Host.Life(SceneCrate).Points = 500.0f;
    Game.Tick(10);
    CHECK(Client.Life(SceneCrate).Points == 100.0f);

    net::ReceivedState Garbage{.PacketNumber = 100000u, .Bytes = std::vector<u8>(64, 0xFFu)};
    CHECK_FALSE(Client.Replication->Receive(world::HostPeer, Garbage));

    Game.Tick(30);
    const u64 BytesBefore = Game.Network.GetSentBytes();
    Game.Tick(60);
    CHECK(Game.Network.GetSentBytes() - BytesBefore < u64{60} * 2u * 32u);
}

TEST_CASE("Machines with other types notice it", "[net][replication]") {
    world::World First;
    world::World Second;
    First.RegisterComponent<LifeComponent>();
    CHECK(net::ReplicatedTypes(First).GetHash() != net::ReplicatedTypes(Second).GetHash());
    Second.RegisterComponent<LifeComponent>();
    CHECK(net::ReplicatedTypes(First).GetHash() == net::ReplicatedTypes(Second).GetHash());
}

}  // namespace plana
