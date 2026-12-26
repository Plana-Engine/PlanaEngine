#pragma once

#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "plana/core/BitStream.h"
#include "plana/core/Json.h"
#include "plana/core/PersonId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/net/NetConnections.h"
#include "plana/net/NetTransport.h"
#include "plana/net/WorldReplication.h"
#include "plana/world/World.h"

namespace plana::net {

// Someone who is in the game now. Peer is the machine they play on.
struct NetPlayer {
    core::PersonId Person;
    u32 Peer = 0;

    auto operator<=>(const NetPlayer&) const = default;
};

struct NetSessionConfig {
    // Both machines must run the same game with the same rate.
    std::string GameName;
    u32 TickHz = 60;
    // Everyone, the people at the host included.
    u32 MaxPlayers = 4;
};

enum class NetSessionState : u8 {
    Connecting,
    // The host's scene is not loaded here yet.
    Loading,
    Playing,
    Closed,
};

// One multiplayer game as one machine sees it: who is in it, which scene everyone plays and what the machines tell
// each other every tick. The host makes a peer number for each machine that joins; one that comes back gets a new one,
// but its people keep their ids.
//
// Each frame: Receive, then the ticks, then Send. Around each tick: BeginTick and EndTick. It runs on in frames without
// a tick, so a machine that loads a level stays connected.
class NetSession {
public:
    // PeopleHere are the persons at this machine.
    [[nodiscard]] static std::unique_ptr<NetSession> Host(
        std::unique_ptr<INetTransport> Transport,
        const NetSessionConfig& Config,
        std::vector<core::PersonId> PeopleHere
    );
    [[nodiscard]] static std::unique_ptr<NetSession> Join(
        std::unique_ptr<INetTransport> Transport,
        const NetAddress& Address,
        const NetSessionConfig& Config,
        std::vector<core::PersonId> PeopleHere
    );
    ~NetSession();
    NetSession(const NetSession&) = delete;
    NetSession& operator=(const NetSession&) = delete;

    [[nodiscard]] bool IsHost() const noexcept {
        return Hosting;
    }
    [[nodiscard]] NetSessionState GetState() const noexcept {
        return State;
    }
    // Why it closed.
    [[nodiscard]] NetCloseReason GetCloseReason() const noexcept {
        return CloseReason;
    }
    // On a machine that joined: known once the host has let it in.
    [[nodiscard]] u32 GetLocalPeer() const noexcept {
        return LocalPeer;
    }
    [[nodiscard]] std::span<const NetPlayer> GetPlayers() const noexcept {
        return Players;
    }

    // Only on the host.
    void SetPeopleHere(std::span<const core::PersonId> People);

    void Receive(const world::World& Source, f64 NowSec);
    void Send(f64 NowSec);

    // On a machine that joined: the scene that the host plays, once for each time it has to be loaded. Load it with
    // World::SetLocalPeer(GetLocalPeer()), then call EnterScene.
    [[nodiscard]] std::optional<std::string> TakeSceneToLoad() noexcept;
    // Everything in the World was replaced, by this scene. The host's call makes the others load it.
    void EnterScene(const world::World& Source, const std::string& Path);

    void BeginTick(world::World& Target);
    void EndTick(const world::World& Source);

    void Close(NetCloseReason Reason);

    [[nodiscard]] core::Json Describe() const;

private:
    enum class MessageKind : u8;

    // Another machine, as the host knows it. Peer is 0 until the machine has said who plays there.
    struct Guest {
        u32 Peer = 0;
        std::vector<core::PersonId> People;
        f64 OpenedSec = 0.0;
        bool InScene = false;
    };

    NetSession(
        std::unique_ptr<INetTransport> InTransport,
        const NetSessionConfig& InConfig,
        std::vector<core::PersonId> InPeopleHere,
        bool IsHosting
    );

    void TakeEvents(const world::World& Source, f64 NowSec);
    void TakeMessages(const world::World& Source);
    [[nodiscard]] bool TakeMessage(const world::World& Source, NetConnectionId From, std::span<const u8> Message);
    [[nodiscard]] bool TakeHello(const world::World& Source, NetConnectionId From, core::BitReader& Reader);
    [[nodiscard]] bool TakeReady(const world::World& Source, NetConnectionId From, core::BitReader& Reader);
    [[nodiscard]] bool TakeWelcome(core::BitReader& Reader);
    [[nodiscard]] bool TakePlayers(core::BitReader& Reader);
    [[nodiscard]] bool TakeScene(core::BitReader& Reader);
    [[nodiscard]] bool TakeMissing(core::BitReader& Reader);
    void TakeStates();
    void DropSilentGuests(f64 NowSec);
    void DropGuest(NetConnectionId Connection, NetCloseReason Reason);
    void ForgetGuest(NetConnectionId Connection);

    void SendHello(const world::World& Source);
    void SendScene(NetConnectionId To);
    void SendPlayers();
    void UpdatePlayers();
    void SendMessage(NetConnectionId To, const core::BitWriter& Message);

    std::unique_ptr<INetTransport> Transport;
    NetSessionConfig Config;
    NetConnections Connections;
    bool Hosting = false;
    NetSessionState State = NetSessionState::Connecting;
    NetCloseReason CloseReason = NetCloseReason::Left;

    std::vector<core::PersonId> PeopleHere;
    std::vector<NetPlayer> Players;

    u32 SceneSerial = 0;
    std::string ScenePath;
    std::unique_ptr<WorldReplication> Replication;
    u64 TickCount = 0;

    // On the host.
    std::map<NetConnectionId, Guest> Guests;
    u32 NextPeer = 1;

    // On a machine that joined.
    NetConnectionId HostConnection;
    u32 LocalPeer = 0;
    bool SceneIsNew = false;
    std::vector<core::Uuid> MissingAtHost;
};

}  // namespace plana::net
