#include "plana/net/NetSession.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

#include "NetWriteKey.h"
#include "plana/core/Assert.h"
#include "plana/core/BinaryCodec.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/net/ReplicatedTypes.h"

namespace plana::net {

namespace {

// Raise it when the messages below change.
constexpr u64 SessionVersion = 1;

constexpr u32 TicksPerState = 2;
constexpr f64 HelloTimeoutSec = 10.0;
constexpr usize MaxPeoplePerMachine = 4;
constexpr usize MaxPlayersInGame = 64;
constexpr usize UuidBits = 128;

[[nodiscard]] u64 MakeVersion(const world::World& Source) {
    return (ReplicatedTypes(Source).GetHash() * 31u) + SessionVersion;
}

void WriteUuids(core::BitWriter& Writer, std::span<const core::Uuid> Ids) {
    Writer.WriteUnsigned(Ids.size());
    for (const core::Uuid& Id : Ids) {
        core::BinaryCodec<core::Uuid>::Write(Writer, Id);
    }
}

[[nodiscard]] core::Uuid ReadUuid(core::BitReader& Reader) {
    core::Uuid Id;
    if (!core::BinaryCodec<core::Uuid>::Read(Reader, Id)) {
        Reader.Fail();
    }
    return Id;
}

[[nodiscard]] std::vector<core::Uuid> ReadUuids(core::BitReader& Reader) {
    const usize Count = Reader.ReadUnsigned(Reader.GetBitsLeft() / UuidBits);
    std::vector<core::Uuid> Ids;
    for (usize Index = 0; Index < Count && !Reader.HasFailed(); ++Index) {
        Ids.push_back(ReadUuid(Reader));
    }
    return Ids;
}

void WritePeople(core::BitWriter& Writer, std::span<const core::PersonId> People) {
    std::vector<core::Uuid> Ids;
    std::ranges::transform(People, std::back_inserter(Ids), &core::PersonId::Value);
    WriteUuids(Writer, Ids);
}

[[nodiscard]] std::vector<core::PersonId> ReadPeople(core::BitReader& Reader) {
    std::vector<core::PersonId> People;
    for (const core::Uuid& Id : ReadUuids(Reader)) {
        People.push_back(core::PersonId{Id});
    }
    return People;
}

[[nodiscard]] bool HasEveryoneOnce(std::vector<core::PersonId> People) {
    std::ranges::sort(People);
    return std::ranges::adjacent_find(People) == People.end() && std::ranges::all_of(People, &core::PersonId::IsValid);
}

}  // namespace

enum class NetSession::MessageKind : u8 {
    Hello,  // to the host: which game, and who plays
    Welcome,  // the guest's peer number
    Players,
    Scene,
    Ready,  // to the host: the scene is loaded, with these entities
    Missing,  // the ones of them that the host no longer has
};

namespace {

template <typename KindType>
[[nodiscard]] core::BitWriter BeginMessage(KindType Kind) {
    core::BitWriter Writer;
    Writer.WriteBits(static_cast<u64>(Kind), 8u);
    return Writer;
}

}  // namespace

std::unique_ptr<NetSession> NetSession::Host(
    std::unique_ptr<INetTransport> Transport,
    const NetSessionConfig& Config,
    std::vector<core::PersonId> PeopleHere
) {
    std::unique_ptr<NetSession> Session(new NetSession(std::move(Transport), Config, std::move(PeopleHere), true));
    Session->State = NetSessionState::Playing;
    Session->UpdatePlayers();
    return Session;
}

std::unique_ptr<NetSession> NetSession::Join(
    std::unique_ptr<INetTransport> Transport,
    const NetAddress& Address,
    const NetSessionConfig& Config,
    std::vector<core::PersonId> PeopleHere
) {
    std::unique_ptr<NetSession> Session(new NetSession(std::move(Transport), Config, std::move(PeopleHere), false));
    Session->HostConnection = Session->Connections.Connect(Address);
    return Session;
}

NetSession::NetSession(
    std::unique_ptr<INetTransport> InTransport,
    const NetSessionConfig& InConfig,
    std::vector<core::PersonId> InPeopleHere,
    bool IsHosting
)
    : Transport(std::move(InTransport))
    , Config(InConfig)
    // One more than can play, for someone who comes back before the host noticed that they were gone.
    , Connections(*Transport, NetConnectionsConfig{.MaxIncoming = IsHosting ? InConfig.MaxPlayers : 0u})
    , Hosting(IsHosting)
    , PeopleHere(std::move(InPeopleHere)) {
    PLANA_ASSERT(!PeopleHere.empty() && PeopleHere.size() <= MaxPeoplePerMachine && HasEveryoneOnce(PeopleHere));
}

NetSession::~NetSession() {
    Connections.CloseAll();
}

void NetSession::SetPeopleHere(std::span<const core::PersonId> People) {
    if (!std::ranges::equal(PeopleHere, People)) {
        PeopleHere.assign(People.begin(), People.end());
        UpdatePlayers();
    }
}

void NetSession::Close(NetCloseReason Reason) {
    if (State == NetSessionState::Closed) {
        return;
    }
    for (const NetConnectionId Connection : Connections.List()) {
        Connections.Close(Connection, Reason);
    }
    Connections.CloseAll();
    Guests.clear();
    Players.clear();
    Replication.reset();
    State = NetSessionState::Closed;
    CloseReason = Reason;
}

// What arrives

void NetSession::Receive(const world::World& Source, f64 NowSec) {
    if (State == NetSessionState::Closed) {
        return;
    }
    Connections.Receive(NowSec);
    TakeEvents(Source, NowSec);
    TakeMessages(Source);
    TakeStates();
    DropSilentGuests(NowSec);
}

void NetSession::TakeEvents(const world::World& Source, f64 NowSec) {
    for (const NetConnectionEvent& Event : Connections.TakeEvents()) {
        if (!Hosting) {
            if (Event.Closed) {
                Close(*Event.Closed);
                return;
            }
            SendHello(Source);
        } else if (Event.Closed) {
            ForgetGuest(Event.Connection);
        } else {
            Guests.emplace(Event.Connection, Guest{.OpenedSec = NowSec});
        }
    }
}

void NetSession::TakeMessages(const world::World& Source) {
    for (const NetConnectionId From : Connections.List()) {
        // Taking a message can close this connection or another one.
        for (NetConnection* Talk = Connections.Find(From); Talk != nullptr; Talk = Connections.Find(From)) {
            const std::optional<std::vector<u8>> Message = Talk->TakeMessage();
            if (!Message) {
                break;
            }
            if (!TakeMessage(Source, From, *Message)) {
                DropGuest(From, NetCloseReason::BrokenData);
            }
        }
    }
}

bool NetSession::TakeMessage(const world::World& Source, NetConnectionId From, std::span<const u8> Message) {
    core::BitReader Reader(Message);
    const u64 Kind = Reader.ReadBits(8u);
    if (Reader.HasFailed() || Kind > static_cast<u64>(MessageKind::Missing)) {
        return false;
    }
    switch (static_cast<MessageKind>(Kind)) {
        case MessageKind::Hello:
            return Hosting && TakeHello(Source, From, Reader);
        case MessageKind::Ready:
            return Hosting && TakeReady(Source, From, Reader);
        case MessageKind::Welcome:
            return !Hosting && TakeWelcome(Reader);
        case MessageKind::Players:
            return !Hosting && TakePlayers(Reader);
        case MessageKind::Scene:
            return !Hosting && TakeScene(Reader);
        case MessageKind::Missing:
            return !Hosting && TakeMissing(Reader);
    }
    return false;
}

bool NetSession::TakeHello(const world::World& Source, NetConnectionId From, core::BitReader& Reader) {
    const u64 Version = Reader.ReadBits(64u);
    const std::string GameName = Reader.ReadText(core::MaxBinaryTextLength);
    const u64 TickHz = Reader.ReadUnsigned();
    const std::vector<core::PersonId> People = ReadPeople(Reader);
    Guest& Joining = Guests.at(From);
    if (Reader.HasFailed() || Joining.Peer != 0u || People.empty() || People.size() > MaxPeoplePerMachine ||
        !HasEveryoneOnce(People)) {
        return false;
    }
    if (GameName != Config.GameName) {
        DropGuest(From, NetCloseReason::DifferentGame);
        return true;
    }
    if (Version != MakeVersion(Source) || TickHz != Config.TickHz) {
        DropGuest(From, NetCloseReason::DifferentVersion);
        return true;
    }
    const auto IsJoining = [&People](const core::PersonId& Person) {
        return std::ranges::contains(People, Person);
    };
    if (std::ranges::any_of(PeopleHere, IsJoining)) {
        DropGuest(From, NetCloseReason::SamePerson);
        return true;
    }
    // Someone who comes back before the host noticed that they were gone.
    std::vector<NetConnectionId> Outdated;
    for (const auto& [Connection, Known] : Guests) {
        if (std::ranges::any_of(Known.People, IsJoining)) {
            Outdated.push_back(Connection);
        }
    }
    for (const NetConnectionId Connection : Outdated) {
        DropGuest(Connection, NetCloseReason::SamePerson);
    }
    if (Players.size() + People.size() > Config.MaxPlayers) {
        DropGuest(From, NetCloseReason::Full);
        return true;
    }
    Joining.Peer = NextPeer++;
    Joining.People = People;
    core::BitWriter Welcome = BeginMessage(MessageKind::Welcome);
    Welcome.WriteUnsigned(Joining.Peer);
    SendMessage(From, Welcome);
    UpdatePlayers();
    if (SceneSerial != 0u) {
        SendScene(From);
    }
    PLANA_LOG_INFO("Peer {} joined with {} player(s)", Joining.Peer, People.size());
    return true;
}

bool NetSession::TakeReady(const world::World& Source, NetConnectionId From, core::BitReader& Reader) {
    const u64 Serial = Reader.ReadUnsigned();
    const std::vector<core::Uuid> Entities = ReadUuids(Reader);
    Guest& Known = Guests.at(From);
    if (Reader.HasFailed() || Known.Peer == 0u) {
        return false;
    }
    if (Serial != SceneSerial) {
        return Serial < SceneSerial;  // the next scene is already on its way to it
    }
    if (Known.InScene) {
        return false;
    }
    Known.InScene = true;
    Replication->AddPeer(Known.Peer);
    core::BitWriter Missing = BeginMessage(MessageKind::Missing);
    Missing.WriteUnsigned(Serial);
    WriteUuids(Missing, WorldReplication::FindMissing(Source, Entities));
    SendMessage(From, Missing);
    return true;
}

bool NetSession::TakeWelcome(core::BitReader& Reader) {
    const u64 Peer = Reader.ReadUnsigned(std::numeric_limits<u32>::max());
    if (Reader.HasFailed() || Peer == world::HostPeer || LocalPeer != 0u) {
        return false;
    }
    LocalPeer = static_cast<u32>(Peer);
    State = NetSessionState::Loading;
    return true;
}

bool NetSession::TakePlayers(core::BitReader& Reader) {
    const usize Count = Reader.ReadUnsigned(MaxPlayersInGame);
    std::vector<NetPlayer> Read;
    for (usize Index = 0; Index < Count && !Reader.HasFailed(); ++Index) {
        const core::PersonId Person{ReadUuid(Reader)};
        const auto Peer = static_cast<u32>(Reader.ReadUnsigned(std::numeric_limits<u32>::max()));
        Read.push_back({.Person = Person, .Peer = Peer});
    }
    std::vector<core::PersonId> People;
    std::ranges::transform(Read, std::back_inserter(People), &NetPlayer::Person);
    if (Reader.HasFailed() || !HasEveryoneOnce(People)) {
        return false;
    }
    Players = std::move(Read);
    return true;
}

bool NetSession::TakeScene(core::BitReader& Reader) {
    const auto Serial = static_cast<u32>(Reader.ReadUnsigned(std::numeric_limits<u32>::max()));
    std::string Path = Reader.ReadText(core::MaxBinaryTextLength);
    if (Reader.HasFailed() || LocalPeer == 0u || Serial <= SceneSerial) {
        return false;
    }
    SceneSerial = Serial;
    ScenePath = std::move(Path);
    SceneIsNew = true;
    Replication.reset();
    MissingAtHost.clear();
    State = NetSessionState::Loading;
    return true;
}

bool NetSession::TakeMissing(core::BitReader& Reader) {
    const u64 Serial = Reader.ReadUnsigned();
    std::vector<core::Uuid> Entities = ReadUuids(Reader);
    if (Reader.HasFailed()) {
        return false;
    }
    if (Serial == SceneSerial) {
        MissingAtHost = std::move(Entities);
    }
    return true;
}

void NetSession::TakeStates() {
    for (const NetConnectionId From : Connections.List()) {
        NetConnection* const Talk = Connections.Find(From);
        const std::vector<StateDelivery> Deliveries = Talk->TakeStateDeliveries();
        const std::vector<ReceivedState> States = Talk->TakeStates();
        if (Replication == nullptr) {
            continue;
        }
        const u32 Peer = Hosting ? Guests.at(From).Peer : world::HostPeer;
        for (const StateDelivery& Delivery : Deliveries) {
            Replication->NoteDelivery(Peer, Delivery);
        }
        const bool Understood = std::ranges::all_of(States, [&](const ReceivedState& Received) {
            return Replication->Receive(Peer, Received);
        });
        if (!Understood) {
            DropGuest(From, NetCloseReason::BrokenData);
        }
    }
}

void NetSession::DropSilentGuests(f64 NowSec) {
    std::vector<NetConnectionId> Silent;
    for (const auto& [Connection, Known] : Guests) {
        if (Known.Peer == 0u && NowSec - Known.OpenedSec > HelloTimeoutSec) {
            Silent.push_back(Connection);
        }
    }
    for (const NetConnectionId Connection : Silent) {
        DropGuest(Connection, NetCloseReason::TimedOut);
    }
}

void NetSession::DropGuest(NetConnectionId Connection, NetCloseReason Reason) {
    if (!Hosting) {
        Close(Reason);
        return;
    }
    Connections.Close(Connection, Reason);
    ForgetGuest(Connection);
}

void NetSession::ForgetGuest(NetConnectionId Connection) {
    const auto Found = Guests.find(Connection);
    if (Found == Guests.end()) {
        return;
    }
    const u32 Peer = Found->second.Peer;
    Guests.erase(Found);
    if (Peer == 0u) {
        return;
    }
    if (Replication != nullptr) {
        Replication->RemovePeer(Peer);
    }
    UpdatePlayers();
    PLANA_LOG_INFO("Peer {} left", Peer);
}

// What is sent

void NetSession::Send(f64 NowSec) {
    if (State != NetSessionState::Closed) {
        Connections.Send(NowSec);
    }
}

void NetSession::SendMessage(NetConnectionId To, const core::BitWriter& Message) {
    if (NetConnection* const Talk = Connections.Find(To); Talk != nullptr) {
        Talk->SendMessage(Message.GetBytes());
    }
}

void NetSession::SendHello(const world::World& Source) {
    core::BitWriter Hello = BeginMessage(MessageKind::Hello);
    Hello.WriteBits(MakeVersion(Source), 64u);
    Hello.WriteText(Config.GameName);
    Hello.WriteUnsigned(Config.TickHz);
    WritePeople(Hello, PeopleHere);
    SendMessage(HostConnection, Hello);
}

void NetSession::SendScene(NetConnectionId To) {
    core::BitWriter Scene = BeginMessage(MessageKind::Scene);
    Scene.WriteUnsigned(SceneSerial);
    Scene.WriteText(ScenePath);
    SendMessage(To, Scene);
}

void NetSession::UpdatePlayers() {
    Players.clear();
    for (const core::PersonId& Person : PeopleHere) {
        Players.push_back({.Person = Person, .Peer = world::HostPeer});
    }
    for (const auto& [Connection, Known] : Guests) {
        for (const core::PersonId& Person : Known.People) {
            Players.push_back({.Person = Person, .Peer = Known.Peer});
        }
    }
    SendPlayers();
}

void NetSession::SendPlayers() {
    core::BitWriter Message = BeginMessage(MessageKind::Players);
    Message.WriteUnsigned(Players.size());
    for (const NetPlayer& Player : Players) {
        core::BinaryCodec<core::Uuid>::Write(Message, Player.Person.Value);
        Message.WriteUnsigned(Player.Peer);
    }
    for (const auto& [Connection, Known] : Guests) {
        if (Known.Peer != 0u) {
            SendMessage(Connection, Message);
        }
    }
}

// The scene and its ticks

std::optional<std::string> NetSession::TakeSceneToLoad() noexcept {
    return std::exchange(SceneIsNew, false) ? std::optional(ScenePath) : std::nullopt;
}

void NetSession::EnterScene(world::World& Source, const std::string& Path) {
    if (State == NetSessionState::Closed) {
        return;
    }
    Source.ShareAllWithPeers(NetWriteKey{});
    if (Hosting) {
        ++SceneSerial;
        ScenePath = Path;
        Replication = std::make_unique<WorldReplication>(Source, SceneSerial);
        for (auto& [Connection, Known] : Guests) {
            Known.InScene = false;
            if (Known.Peer != 0u) {
                SendScene(Connection);
            }
        }
        return;
    }
    Replication = std::make_unique<WorldReplication>(Source, SceneSerial);
    Replication->AddPeer(world::HostPeer);
    core::BitWriter Ready = BeginMessage(MessageKind::Ready);
    Ready.WriteUnsigned(SceneSerial);
    WriteUuids(Ready, WorldReplication::ListReplicated(Source));
    SendMessage(HostConnection, Ready);
    State = NetSessionState::Playing;
}

void NetSession::BeginTick(world::World& Target) {
    for (const core::Uuid& Id : std::exchange(MissingAtHost, {})) {
        if (const world::EntityId Entity = Target.FindEntityByUuid(Id); Entity.IsValid()) {
            Target.Despawn(Entity);
        }
    }
    if (Replication != nullptr) {
        Replication->ApplyReceived(Target);
    }
}

void NetSession::EndTick(world::World& Source) {
    ++TickCount;
    if (Replication == nullptr) {
        return;
    }
    Replication->RestoreDecisions(Source);
    if (TickCount % TicksPerState != 0u) {
        return;
    }
    if (Hosting) {
        Source.ShareAllWithPeers(NetWriteKey{});
    }
    Replication->Collect(Source);
    if (!Hosting) {
        if (NetConnection* const Talk = Connections.Find(HostConnection); Talk != nullptr) {
            Replication->SendTo(world::HostPeer, TickCount, *Talk);
        }
        return;
    }
    for (const auto& [Connection, Known] : Guests) {
        if (Known.InScene) {
            Replication->SendTo(Known.Peer, TickCount, *Connections.Find(Connection));
        }
    }
}

core::Json NetSession::Describe() const {
    core::Json Everyone = core::Json::MakeArray();
    for (const NetPlayer& Player : Players) {
        Everyone.PushBack({{"person", Player.Person.ToString()}, {"peer", Player.Peer}});
    }
    core::Json Links = core::Json::MakeArray();
    for (const NetConnectionId Connection : Connections.List()) {
        const NetConnectionStats& Stats = Connections.Find(Connection)->GetStats();
        const auto Known = Guests.find(Connection);
        Links.PushBack({
            {"peer", Known != Guests.end() ? Known->second.Peer : world::HostPeer},
            {"address", Transport->DescribeAddress(*Connections.FindAddress(Connection))},
            {"round_trip_sec", Stats.RoundTripSec},
            {"sent_bytes", Stats.SentBytes},
            {"received_bytes", Stats.ReceivedBytes},
            {"lost_packets", Stats.LostPackets},
        });
    }
    core::Json Described{
        {"role", Hosting ? "Host" : "Client"},
        {"state", core::EnumName(State)},
        {"local_peer", LocalPeer},
        {"scene", ScenePath},
        {"players", std::move(Everyone)},
        {"connections", std::move(Links)},
    };
    if (State == NetSessionState::Closed) {
        Described["close_reason"] = core::EnumName(CloseReason);
    }
    return Described;
}

}  // namespace plana::net
