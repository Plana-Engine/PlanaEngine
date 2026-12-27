#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/PersonId.h"
#include "plana/net/LoopbackTransport.h"
#include "plana/net/NetSession.h"
#include "plana/world/Components.h"
#include "plana/world/Replication.h"
#include "plana/world/World.h"

namespace plana {
namespace {

constexpr f64 TickSec = 1.0 / 60.0;

[[nodiscard]] constexpr u32 TicksIn(f64 Sec) {
    return static_cast<u32>(Sec / TickSec);
}

const core::PersonId Ann{core::Uuid::FromName("plana://test/person/ann")};
const core::PersonId Ben{core::Uuid::FromName("plana://test/person/ben")};
const core::PersonId Cho{core::Uuid::FromName("plana://test/person/cho")};

[[nodiscard]] core::Uuid EntityOf(const std::string& Scene, const char* Name) {
    return core::Uuid::FromName(Scene + "/" + Name);
}

// A machine that runs the ticks and scene loads that Runtime runs around a session.
struct Player {
    world::World World;
    net::NetAddress Address;
    std::unique_ptr<net::NetSession> Session;
    std::vector<std::string> LoadedScenes;
    bool Crashed = false;

    void Load(const std::string& Scene) {
        World.Clear();
        World.SetLocalPeer(Session->GetLocalPeer());
        for (const char* const Name : {"Door", "Lamp"}) {
            const world::EntityId Entity = World.SpawnWithUuid(Name, EntityOf(Scene, Name));
            World.AddOrReplace<world::TransformComponent>(Entity);
            World.AddOrReplace<world::ReplicatedComponent>(Entity);
        }
        LoadedScenes.push_back(Scene);
        Session->EnterScene(World, Scene);
    }

    void RunFrame(f64 NowSec) {
        if (Crashed) {
            return;
        }
        Session->Receive(World, NowSec);
        if (const std::optional<std::string> Scene = Session->TakeSceneToLoad()) {
            Load(*Scene);
        }
        Session->BeginTick(World);
        Session->EndTick(World);
        Session->Send(NowSec);
    }

    [[nodiscard]] bool Has(const std::string& Scene, const char* Name) const {
        return World.FindEntityByUuid(EntityOf(Scene, Name)).IsValid();
    }
    [[nodiscard]] f64 PlaceOf(const std::string& Scene, const char* Name) const {
        return World.Get<world::TransformComponent>(World.FindEntityByUuid(EntityOf(Scene, Name))).Position.X;
    }
    void Move(const std::string& Scene, const char* Name, f64 X) {
        const world::EntityId Entity = World.FindEntityByUuid(EntityOf(Scene, Name));
        world::TransformComponent Moved = World.Get<world::TransformComponent>(Entity);
        Moved.Position.X = X;
        World.Set(Entity, Moved);
    }
    [[nodiscard]] net::NetSessionState State() const {
        return Session->GetState();
    }
};

struct Room {
    net::LoopbackNetwork Network{{.LatencySec = 0.03, .JitterSec = 0.02, .LossRate = 0.05f}};
    std::vector<std::unique_ptr<Player>> Players;

    Player& Open(const net::NetSessionConfig& Config, const core::PersonId& Person) {
        Player& Host = *Players.emplace_back(std::make_unique<Player>());
        std::unique_ptr<net::LoopbackTransport> Transport = Network.MakeTransport();
        Host.Address = Transport->GetAddress();
        Host.Session = net::NetSession::Host(std::move(Transport), Config, {Person});
        return Host;
    }

    Player& Join(const net::NetSessionConfig& Config, std::vector<core::PersonId> People) {
        Player& Guest = *Players.emplace_back(std::make_unique<Player>());
        Guest.Session =
            net::NetSession::Join(Network.MakeTransport(), Players.front()->Address, Config, std::move(People));
        return Guest;
    }

    void Step() {
        Network.AdvanceTime(TickSec);
        for (const std::unique_ptr<Player>& Each : Players) {
            Each->RunFrame(Network.GetNowSec());
        }
    }
    [[nodiscard]] bool RunUntil(const std::function<bool()>& Reached, f64 LimitSec = 10.0) {
        for (u32 Tick = 0; Tick < TicksIn(LimitSec); ++Tick) {
            Step();
            if (Reached()) {
                return true;
            }
        }
        return false;
    }
    void Run(f64 Sec) {
        for (u32 Tick = 0; Tick < TicksIn(Sec); ++Tick) {
            Step();
        }
    }
};

[[nodiscard]] net::NetSessionConfig TestGame() {
    return {.GameName = "test_game"};
}

[[nodiscard]] u32 PeerOf(const Player& Seen, const core::PersonId& Person) {
    const auto Players = Seen.Session->GetPlayers();
    const auto Found = std::ranges::find(Players, Person, &net::NetPlayer::Person);
    REQUIRE(Found != Players.end());
    return Found->Peer;
}

}  // namespace

TEST_CASE("A machine joins, loads the host's scene and sees what already changed", "[net][session]") {
    Room Table;
    Player& Host = Table.Open(TestGame(), Ann);
    Host.Load("town");
    Host.World.Despawn(Host.World.FindEntityByUuid(EntityOf("town", "Lamp")));
    Host.Move("town", "Door", 4.0);

    const Player& Guest = Table.Join(TestGame(), {Ben, Cho});
    REQUIRE(Table.RunUntil([&] {
        return Guest.State() == net::NetSessionState::Playing;
    }));
    CHECK(Guest.LoadedScenes == std::vector<std::string>{"town"});
    CHECK(Guest.World.GetLocalPeer() == Guest.Session->GetLocalPeer());
    CHECK(Guest.World.GetLocalPeer() != world::HostPeer);
    REQUIRE(Table.RunUntil([&] {
        return !Guest.Has("town", "Lamp") && Guest.PlaceOf("town", "Door") == 4.0;
    }));

    CHECK(PeerOf(Guest, Ann) == world::HostPeer);
    CHECK(PeerOf(Guest, Ben) == Guest.World.GetLocalPeer());
    CHECK(PeerOf(Host, Cho) == Guest.World.GetLocalPeer());
}

TEST_CASE("Everyone follows the host into the next scene", "[net][session]") {
    Room Table;
    Player& Host = Table.Open(TestGame(), Ann);
    Host.Load("town");
    const Player& Guest = Table.Join(TestGame(), {Ben});
    REQUIRE(Table.RunUntil([&] {
        return Guest.State() == net::NetSessionState::Playing;
    }));

    Host.Load("cave");
    Host.Load("castle");
    Host.Move("castle", "Door", 7.0);
    REQUIRE(Table.RunUntil([&] {
        return Guest.Has("castle", "Door") && Guest.PlaceOf("castle", "Door") == 7.0;
    }));
    CHECK(Guest.LoadedScenes.back() == "castle");

    Host.Load("castle");
    Table.Run(1.0);
    CHECK(std::ranges::count(Guest.LoadedScenes, "castle") == 2);
    CHECK(Guest.State() == net::NetSessionState::Playing);
}

TEST_CASE("Someone who lost the connection comes back as the same person", "[net][session]") {
    Room Table;
    Player& Host = Table.Open(TestGame(), Ann);
    Host.Load("town");
    Player& Guest = Table.Join(TestGame(), {Ben});
    REQUIRE(Table.RunUntil([&] {
        return Guest.State() == net::NetSessionState::Playing;
    }));
    const u32 FirstPeer = PeerOf(Host, Ben);

    const bool LeavesCleanly = GENERATE(true, false);
    if (LeavesCleanly) {
        Guest.Session->Close(net::NetCloseReason::Left);
        REQUIRE(Table.RunUntil([&] {
            return Host.Session->GetPlayers().size() == 1u;
        }));
    } else {
        // Its machine crashed: the host still counts it as connected when it comes back.
        Guest.Crashed = true;
        Table.Run(1.0);
        CHECK(Host.Session->GetPlayers().size() == 2u);
    }

    const Player& Again = Table.Join(TestGame(), {Ben});
    REQUIRE(Table.RunUntil([&] {
        return Again.State() == net::NetSessionState::Playing;
    }));
    Table.Run(0.5);
    CHECK(Host.Session->GetPlayers().size() == 2u);
    CHECK(PeerOf(Host, Ben) != FirstPeer);
    CHECK(PeerOf(Host, Ben) == Again.Session->GetLocalPeer());
}

TEST_CASE("The host turns away who cannot play", "[net][session]") {
    Room Table;
    net::NetSessionConfig Small = TestGame();
    Small.MaxPlayers = 2;
    Player& Host = Table.Open(Small, Ann);
    Host.Load("town");
    const auto ReasonFor = [&](const net::NetSessionConfig& Config, std::vector<core::PersonId> People) {
        const Player& Guest = Table.Join(Config, std::move(People));
        REQUIRE(Table.RunUntil(
            [&] {
                return Guest.State() == net::NetSessionState::Closed;
            },
            20.0
        ));
        return Guest.Session->GetCloseReason();
    };

    CHECK(ReasonFor({.GameName = "other_game"}, {Ben}) == net::NetCloseReason::DifferentGame);
    CHECK(ReasonFor({.GameName = TestGame().GameName, .TickHz = 30}, {Ben}) == net::NetCloseReason::DifferentVersion);
    CHECK(ReasonFor(TestGame(), {Ann}) == net::NetCloseReason::SamePerson);
    CHECK(ReasonFor(TestGame(), {Ben, Cho}) == net::NetCloseReason::Full);
    CHECK(Host.Session->GetPlayers().size() == 1u);

    Host.Session->Close(net::NetCloseReason::Left);
    CHECK(ReasonFor(TestGame(), {Ben}) == net::NetCloseReason::NoAnswer);
}

TEST_CASE("A guest hears that the host is gone", "[net][session]") {
    Room Table;
    Player& Host = Table.Open(TestGame(), Ann);
    Host.Load("town");
    const Player& Guest = Table.Join(TestGame(), {Ben});
    REQUIRE(Table.RunUntil([&] {
        return Guest.State() == net::NetSessionState::Playing;
    }));
    Host.Session->Close(net::NetCloseReason::Left);
    REQUIRE(Table.RunUntil([&] {
        return Guest.State() == net::NetSessionState::Closed;
    }));
    CHECK(Guest.Session->GetCloseReason() == net::NetCloseReason::Left);
    CHECK(Guest.Session->GetPlayers().empty());
}

}  // namespace plana
