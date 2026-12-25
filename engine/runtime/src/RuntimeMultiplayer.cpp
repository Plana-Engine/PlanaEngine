// The multiplayer game this machine hosts or has joined: opening and leaving it, and what a frame and a tick do for it.

#include <algorithm>
#include <format>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "PlayerJoin.h"
#include "RuntimeImpl.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/PathText.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Multiplayer.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/net/NetSession.h"
#include "plana/net/UdpTransport.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Replication.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

void SetOwner(world::World& TargetWorld, world::EntityId Entity, u32 OwnerPeer) {
    if (auto* const Shared = TargetWorld.TryGet<world::ReplicatedComponent>(Entity);
        Shared != nullptr && Shared->OwnerPeer != OwnerPeer) {
        Shared->OwnerPeer = OwnerPeer;
    }
}

// Whoever is in the game has a connected Player here, and nobody else has.
void SyncPlayers(
    world::World& TargetWorld,
    std::span<const net::NetPlayer> InGame,
    const LocalPersonList& LocalPersons
) {
    for (const net::NetPlayer& Playing : InGame) {
        JoiningPlayer Joining{.Person = Playing.Person};
        if (Playing.Peer == TargetWorld.GetLocalPeer()) {
            const auto Seat = std::ranges::find(LocalPersons, Playing.Person);
            Joining.Slot = static_cast<u32>(std::distance(LocalPersons.begin(), Seat));
        }
        SetOwner(TargetWorld, JoinPlayer(TargetWorld, Joining), Playing.Peer);
    }
    std::vector<core::PersonId> Gone;
    TargetWorld.Each<gameplay::PlayerComponent>([&](world::EntityId, const gameplay::PlayerComponent& Player) {
        if (Player.Connected && !std::ranges::contains(InGame, Player.Person, &net::NetPlayer::Person)) {
            Gone.push_back(Player.Person);
        }
    });
    for (const core::PersonId& Person : Gone) {
        DisconnectPlayer(TargetWorld, Person);
        SetOwner(TargetWorld, FindPlayer(TargetWorld, Person), world::HostPeer);
    }
}

// On the host: a player's machine steers what the player controls, for as long as they do.
void GiveControlledToPlayers(
    world::World& TargetWorld,
    std::span<const net::NetPlayer> InGame,
    std::set<core::Uuid>& SteeredByPlayers
) {
    std::set<core::Uuid> Steered;
    std::vector<std::pair<world::EntityId, u32>> Owners;
    TargetWorld.Each<gameplay::PlayerComponent, world::ReplicatedComponent>(
        [&](world::EntityId, const gameplay::PlayerComponent& Player, const world::ReplicatedComponent& Shared) {
            const world::EntityId Controlled = TargetWorld.Resolve(Player.Controlled);
            if (!Controlled.IsValid() || !Player.Connected) {
                return;
            }
            for (const world::EntityId Part : TargetWorld.CollectWithDescendants(Controlled)) {
                Owners.emplace_back(Part, Shared.OwnerPeer);
                Steered.insert(TargetWorld.GetUuid(Part));
            }
        }
    );
    TargetWorld.Each<world::ReplicatedComponent>([&](world::EntityId Entity, world::ReplicatedComponent& Shared) {
        const core::Uuid Id = TargetWorld.GetUuid(Entity);
        const bool WasLetGo = SteeredByPlayers.contains(Id) && !Steered.contains(Id);
        const bool OwnerLeft = !std::ranges::contains(InGame, Shared.OwnerPeer, &net::NetPlayer::Peer);
        if (Shared.OwnerPeer != world::HostPeer && (WasLetGo || OwnerLeft)) {
            Shared.OwnerPeer = world::HostPeer;
        }
    });
    for (const auto& [Entity, OwnerPeer] : Owners) {
        SetOwner(TargetWorld, Entity, OwnerPeer);
    }
    SteeredByPlayers = std::move(Steered);
}

void WarnAboutUnsharedCharacters(const world::World& TargetWorld, std::set<core::Uuid>& Warned) {
    TargetWorld.Each<gameplay::PlayerComponent>([&](world::EntityId, const gameplay::PlayerComponent& Player) {
        const world::EntityId Controlled = TargetWorld.Resolve(Player.Controlled);
        if (Controlled.IsValid() && !TargetWorld.Has<world::ReplicatedComponent>(Controlled) &&
            Warned.insert(TargetWorld.GetUuid(Controlled)).second) {
            PLANA_LOG_WARN(
                "'{}' ({}) is controlled by a player but has no Replicated component, so the other machines do not see "
                "it",
                TargetWorld.Get<world::NameComponent>(Controlled).Name,
                TargetWorld.GetUuid(Controlled).ToString()
            );
        }
    });
}

}  // namespace

net::NetSessionConfig Runtime::MakeNetSessionConfig(u32 MaxPlayers) const {
    return net::NetSessionConfig{
        .GameName = Self->GameModule != nullptr ? std::string(Self->GameModule->GetName()) : std::string{},
        .TickHz = Self->Config.Project.FixedTickHz,
        .MaxPlayers = MaxPlayers,
    };
}

std::vector<core::PersonId> Runtime::ListPeopleHere() const {
    return {Self->LocalPersons.begin(), Self->LocalPersons.begin() + Self->LocalPlayers};
}

core::Result<void> Runtime::CheckMultiplayerCanStart() const {
    if (Self->Replay.IsRunning()) {
        return core::Fail(core::ErrorCode::Refused, "a replay is playing; stop it first");
    }
    if (Self->Multiplayer.Session != nullptr) {
        return core::Fail(core::ErrorCode::Refused, "already in a multiplayer game; leave it first");
    }
    return {};
}

core::Result<u16> Runtime::HostGame(u16 Port, std::optional<u32> MaxPlayers) {
    const u32 PlayerLimit = MaxPlayers.value_or(gameplay::HostGameRequest{}.MaxPlayers);
    core::Result<std::unique_ptr<net::UdpTransport>> Transport = net::UdpTransport::Open(Port);
    if (!Transport) {
        return core::Fail(std::move(Transport).error());
    }
    const u16 OpenedPort = (*Transport)->GetPort();
    if (core::Result<void> Hosted = HostGameOver(*std::move(Transport), PlayerLimit); !Hosted) {
        return core::Fail(std::move(Hosted).error());
    }
    Self->Multiplayer.RunsInRealTime = true;
    PLANA_LOG_INFO("Hosting a game for {} players on UDP port {}", PlayerLimit, OpenedPort);
    return OpenedPort;
}

core::Result<void> Runtime::HostGameOver(std::unique_ptr<net::INetTransport> Transport, u32 MaxPlayers) {
    if (core::Result<void> Free = CheckMultiplayerCanStart(); !Free) {
        return Free;
    }
    Self->Multiplayer.Session =
        net::NetSession::Host(std::move(Transport), MakeNetSessionConfig(MaxPlayers), ListPeopleHere());
    if (const std::string Scene = GetLoadedScenePath(); !Scene.empty()) {
        Self->Multiplayer.Session->EnterScene(Self->ActiveWorld, Scene);
    }
    PublishMultiplayerState({});
    return {};
}

core::Result<void> Runtime::JoinGame(std::string_view Address) {
    const core::Result<net::NetAddress> Host = net::UdpTransport::ParseAddress(Address);
    if (!Host) {
        return core::Fail(Host.error());
    }
    core::Result<std::unique_ptr<net::UdpTransport>> Transport = net::UdpTransport::Open(0);
    if (!Transport) {
        return core::Fail(std::move(Transport).error());
    }
    if (core::Result<void> Joining = JoinGameOver(*std::move(Transport), *Host); !Joining) {
        return Joining;
    }
    Self->Multiplayer.RunsInRealTime = true;
    return {};
}

core::Result<void> Runtime::JoinGameOver(std::unique_ptr<net::INetTransport> Transport, const net::NetAddress& Host) {
    if (core::Result<void> Free = CheckMultiplayerCanStart(); !Free) {
        return Free;
    }
    Self->Multiplayer.Session =
        net::NetSession::Join(std::move(Transport), Host, MakeNetSessionConfig(0u), ListPeopleHere());
    PublishMultiplayerState({});
    return {};
}

void Runtime::LeaveGame() {
    if (Self->Multiplayer.Session != nullptr) {
        Self->Multiplayer.Session->Close(net::NetCloseReason::Left);
        EndMultiplayer();
    }
}

bool Runtime::IsInMultiplayerGame() const noexcept {
    return Self->Multiplayer.Session != nullptr;
}

// What was shared goes on as a game of this machine alone.
void Runtime::EndMultiplayer() {
    const net::NetCloseReason Reason = Self->Multiplayer.Session->GetCloseReason();
    Self->Multiplayer = {};
    world::World& Active = Self->ActiveWorld;
    Active.SetLocalPeer(world::HostPeer);
    Active.Each<world::ReplicatedComponent>([](world::EntityId, world::ReplicatedComponent& Shared) {
        Shared.OwnerPeer = world::HostPeer;
    });
    std::vector<net::NetPlayer> OnlyHere;
    for (const core::PersonId& Person : ListPeopleHere()) {
        OnlyHere.push_back({.Person = Person, .Peer = world::HostPeer});
    }
    SyncPlayers(Active, OnlyHere, Self->LocalPersons);
    PublishMultiplayerState(core::StringId::FromText(core::EnumName(Reason)));
    PLANA_LOG_INFO("The multiplayer game ended: {}", core::EnumName(Reason));
}

void Runtime::PublishMultiplayerState(core::StringId EndReason) {
    using enum gameplay::MultiplayerState;
    gameplay::MultiplayerResource Shown{.EndReason = EndReason};
    if (const auto* const Session = Self->Multiplayer.Session.get(); Session != nullptr) {
        switch (Session->GetState()) {
            case net::NetSessionState::Connecting:
                Shown.State = Connecting;
                break;
            case net::NetSessionState::Loading:
                Shown.State = Loading;
                break;
            case net::NetSessionState::Playing:
                Shown.State = Session->IsHost() ? Hosting : Joined;
                break;
            case net::NetSessionState::Closed:
                break;
        }
    }
    Self->ActiveWorld.SetResource(Shown);
}

void Runtime::ReceiveMultiplayer(f64 FrameDeltaSec) {
    Impl::MultiplayerGame& Game = Self->Multiplayer;
    if (Game.Session == nullptr) {
        return;
    }
    Game.ClockSec += FrameDeltaSec;
    Game.Session->Receive(Self->ActiveWorld, Game.ClockSec);
    if (Game.Session->GetState() == net::NetSessionState::Closed) {
        EndMultiplayer();
        return;
    }
    if (std::optional<std::string> Scene = Game.Session->TakeSceneToLoad()) {
        if (const core::Result<void> Form = core::CheckAssetPathForm(core::AssetPathKind::Scene, *Scene); !Form) {
            PLANA_LOG_ERROR("The host plays a scene that cannot be loaded: {}", Form.error().Message);
            RefuseHostScene();
            return;
        }
        Self->ActiveWorld.SetLocalPeer(Game.Session->GetLocalPeer());
        Game.SceneOnTheWay = true;
        Self->SceneLoad.Request = gameplay::SceneLoadRequest{.Path = core::ScenePath(core::PathText{*Scene})};
    }
    PublishMultiplayerState({});
}

void Runtime::SendMultiplayer() {
    if (Self->Multiplayer.Session != nullptr) {
        Self->Multiplayer.Session->Send(Self->Multiplayer.ClockSec);
    }
}

void Runtime::BeginMultiplayerTick() {
    Impl::MultiplayerGame& Game = Self->Multiplayer;
    if (Game.Session == nullptr || Game.Session->GetState() != net::NetSessionState::Playing) {
        return;
    }
    if (Game.Session->IsHost()) {
        Game.Session->SetPeopleHere(ListPeopleHere());
    }
    Game.Session->BeginTick(Self->ActiveWorld);
    SyncPlayers(Self->ActiveWorld, Game.Session->GetPlayers(), Self->LocalPersons);
}

void Runtime::EndMultiplayerTick() {
    Impl::MultiplayerGame& Game = Self->Multiplayer;
    if (Game.Session == nullptr || Game.Session->GetState() != net::NetSessionState::Playing) {
        return;
    }
    if (Game.Session->IsHost()) {
        GiveControlledToPlayers(Self->ActiveWorld, Game.Session->GetPlayers(), Game.SteeredByPlayers);
        if (Game.Session->GetPlayers().size() > 1u) {
            WarnAboutUnsharedCharacters(Self->ActiveWorld, Game.WarnedNotReplicated);
        }
    }
    Game.Session->EndTick(Self->ActiveWorld);
}

void Runtime::EnterMultiplayerScene(std::string_view LogicalPath) {
    Impl::MultiplayerGame& Game = Self->Multiplayer;
    if (Game.Session == nullptr) {
        return;
    }
    if (Game.Session->IsHost() || std::exchange(Game.SceneOnTheWay, false)) {
        Game.SteeredByPlayers.clear();
        Game.Session->EnterScene(Self->ActiveWorld, std::string(LogicalPath));
    } else if (Game.Session->GetState() == net::NetSessionState::Playing) {
        PLANA_LOG_WARN("Another scene than the host's was opened, so this machine leaves the multiplayer game");
        LeaveGame();
    }
}

void Runtime::RefuseHostScene() {
    Self->Multiplayer.Session->Close(net::NetCloseReason::DifferentVersion);
    EndMultiplayer();
}

void Runtime::TakeMultiplayerRequests() {
    world::World& Source = Self->ActiveWorld;
    const auto Leave = Source.TakeLastRequest<gameplay::LeaveGameRequest>();
    const auto Host = Source.TakeLastRequest<gameplay::HostGameRequest>();
    const auto Join = Source.TakeLastRequest<gameplay::JoinGameRequest>();
    if (Self->Replay.IsRunning()) {
        return;
    }
    if (Leave) {
        LeaveGame();
    }
    if (Host) {
        const core::Result<u16> Hosted = Host->Port <= std::numeric_limits<u16>::max()
            ? HostGame(static_cast<u16>(Host->Port), Host->MaxPlayers)
            : core::Fail(core::ErrorCode::InvalidData, std::format("there is no UDP port {}", Host->Port));
        if (!Hosted) {
            PLANA_LOG_ERROR("HostGameRequest failed: {}", Hosted.error().Message);
        }
    }
    if (Join) {
        if (const core::Result<void> Joined = JoinGame(Join->Address); !Joined) {
            PLANA_LOG_ERROR("JoinGameRequest failed: {}", Joined.error().Message);
        }
    }
}

// The host's decision: what a rule that runs on every machine asks for here is dropped.
void Runtime::DropRequestsOnlyTheHostMayMake() {
    world::World& Source = Self->ActiveWorld;
    if (Source.IsHost()) {
        return;
    }
    const usize Dropped = Source.TakeRequests<gameplay::SceneLoadRequest>().size() +
        Source.TakeRequests<gameplay::SaveGameRequest>().size() +
        Source.TakeRequests<gameplay::LoadGameRequest>().size() +
        Source.TakeRequests<gameplay::LocalPlayersRequest>().size();
    if (Dropped > 0u) {
        PLANA_LOG_DEBUG("{} request(s) that only the host may make were dropped", Dropped);
    }
}

core::Json Runtime::Impl::InspectMultiplayer() const {
    core::Json Described = Multiplayer.Session != nullptr ? Multiplayer.Session->Describe() : core::Json::MakeObject();
    const auto* const Shown = ActiveWorld.TryGetResource<gameplay::MultiplayerResource>();
    Described["game_state"] = core::EnumName(Shown != nullptr ? Shown->State : gameplay::MultiplayerState::Offline);
    if (Shown != nullptr && !Shown->EndReason.IsEmpty()) {
        Described["end_reason"] = std::string(Shown->EndReason.GetText());
    }
    return Described;
}

}  // namespace plana::runtime
