#include "plana/net/NetConnections.h"

#include <algorithm>
#include <charconv>
#include <string>
#include <utility>

#include "plana/core/Assert.h"
#include "plana/core/ByteIo.h"
#include "plana/core/EnumNames.h"
#include "plana/platform/Sha256.h"

namespace plana::net {

// Opening: Request (salt) -> Challenge (ticket) -> Ticket (salt, ticket) -> Data. The ticket is a hash that only the
// accepting machine can make, so it keeps nothing in memory for whoever has not answered yet.
enum class NetConnections::PacketKind : u8 {
    Request,
    Challenge,
    Ticket,
    Refusal,
    Data,
    Close,
};

namespace {

constexpr u32 KindBits = 8;
constexpr u32 ProtocolMark = 0x504E4131u;  // changes with the layout of these packets
constexpr f64 OpeningResendSec = 0.2;
constexpr f64 LongestStepSec = 0.25;
constexpr u32 CloseCopies = 3;  // nobody answers a Close, so one is likely to arrive

[[nodiscard]] core::BitWriter BeginPacket(u8 Kind) {
    core::BitWriter Writer;
    Writer.WriteBits(Kind, KindBits);
    return Writer;
}

[[nodiscard]] std::optional<NetCloseReason> ReadReason(core::BitReader& Reader) {
    const u64 Value = Reader.ReadBits(8u);
    if (Reader.HasFailed() || Value >= core::EnumValues<NetCloseReason>.size()) {
        return std::nullopt;
    }
    return static_cast<NetCloseReason>(Value);
}

}  // namespace

NetConnections::NetConnections(INetTransport& InTransport, const NetConnectionsConfig& InConfig)
    : Transport(InTransport)
    , Config(InConfig)
    , Secret(core::Uuid::NewRandom()) {}

NetConnectionId NetConnections::Connect(const NetAddress& Address) {
    const NetConnectionId Id{NextId++};
    Openings.emplace(Id, Opening{.Address = Address, .Salt = core::Uuid::NewRandom().Low, .StartedSec = ClockSec});
    return Id;
}

void NetConnections::Close(NetConnectionId Connection, NetCloseReason Reason) {
    if (const auto Found = Links.find(Connection); Found != Links.end()) {
        SendClose(Found->second, Reason);
        Links.erase(Found);
    }
    Openings.erase(Connection);
}

void NetConnections::CloseAll() {
    for (const NetConnectionId Connection : List()) {
        Close(Connection, NetCloseReason::Left);
    }
    Openings.clear();
}

void NetConnections::AdvanceClock(f64 RealNowSec) noexcept {
    if (LastRealSec) {
        ClockSec += std::clamp(RealNowSec - *LastRealSec, 0.0, LongestStepSec);
    }
    LastRealSec = RealNowSec;
}

void NetConnections::Receive(f64 NowSec) {
    AdvanceClock(NowSec);
    while (const std::optional<NetPacket> Packet = Transport.Receive()) {
        ReceivePacket(*Packet);
    }
}

void NetConnections::Send(f64 NowSec) {
    AdvanceClock(NowSec);
    std::vector<NetConnectionId> Silent;
    for (auto& [Id, Open] : Openings) {
        if (ClockSec - Open.StartedSec > Config.ConnectTimeoutSec) {
            Silent.push_back(Id);
        } else if (Open.LastSentSec < 0.0 || ClockSec - Open.LastSentSec >= OpeningResendSec) {
            SendOpening(Open);
        }
    }
    for (const NetConnectionId Id : Silent) {
        Openings.erase(Id);
        Events.push_back({.Connection = Id, .Closed = NetCloseReason::NoAnswer});
    }
    std::vector<NetConnectionId> Gone;
    for (auto& [Id, Each] : Links) {
        Each.Talk.Advance(ClockSec);
        if (Each.Talk.GetSilenceSec() > Config.TimeoutSec) {
            Gone.push_back(Id);
            continue;
        }
        for (const std::vector<u8>& Bytes : Each.Talk.TakePackets()) {
            core::BitWriter Writer = BeginPacket(static_cast<u8>(PacketKind::Data));
            Writer.WriteBits(Each.Token, 64u);
            Writer.WriteBytes(Bytes);
            Transport.Send(Each.Address, Writer.GetBytes());
        }
    }
    for (const NetConnectionId Id : Gone) {
        Drop(Id, NetCloseReason::TimedOut);
    }
}

std::vector<NetConnectionEvent> NetConnections::TakeEvents() noexcept {
    return std::exchange(Events, {});
}

NetConnection* NetConnections::Find(NetConnectionId Connection) noexcept {
    const auto Found = Links.find(Connection);
    return Found != Links.end() ? &Found->second.Talk : nullptr;
}

const NetConnection* NetConnections::Find(NetConnectionId Connection) const noexcept {
    const auto Found = Links.find(Connection);
    return Found != Links.end() ? &Found->second.Talk : nullptr;
}

std::vector<NetConnectionId> NetConnections::List() const {
    std::vector<NetConnectionId> Ids;
    Ids.reserve(Links.size());
    for (const auto& [Id, Each] : Links) {
        Ids.push_back(Id);
    }
    return Ids;
}

const NetAddress* NetConnections::FindAddress(NetConnectionId Connection) const noexcept {
    const auto Found = Links.find(Connection);
    return Found != Links.end() ? &Found->second.Address : nullptr;
}

void NetConnections::ReceivePacket(const NetPacket& Packet) {
    core::BitReader Reader(Packet.Bytes);
    const u64 Kind = Reader.ReadBits(KindBits);
    if (Reader.HasFailed() || Kind > static_cast<u64>(PacketKind::Close)) {
        return;
    }
    switch (static_cast<PacketKind>(Kind)) {
        case PacketKind::Request:
            ReceiveRequest(Packet.From, Reader);
            break;
        case PacketKind::Challenge:
            ReceiveChallenge(Packet.From, Reader);
            break;
        case PacketKind::Ticket:
            ReceiveTicket(Packet.From, Reader);
            break;
        case PacketKind::Refusal:
            ReceiveRefusal(Packet.From, Reader);
            break;
        case PacketKind::Data:
            ReceiveData(Packet.From, Reader, Packet.Bytes.size());
            break;
        case PacketKind::Close:
            ReceiveClose(Packet.From, Reader);
            break;
    }
}

void NetConnections::ReceiveRequest(const NetAddress& From, core::BitReader& Reader) {
    const u64 Mark = Reader.ReadBits(32u);
    const u64 Salt = Reader.ReadBits(64u);
    if (Reader.HasFailed() || Config.MaxIncoming == 0u) {
        return;
    }
    if (Mark != ProtocolMark) {
        core::BitWriter Refusal = BeginPacket(static_cast<u8>(PacketKind::Refusal));
        Refusal.WriteBits(Salt, 64u);
        Refusal.WriteBits(static_cast<u64>(NetCloseReason::DifferentVersion), 8u);
        Transport.Send(From, Refusal.GetBytes());
        return;
    }
    core::BitWriter Challenge = BeginPacket(static_cast<u8>(PacketKind::Challenge));
    Challenge.WriteBits(Salt, 64u);
    Challenge.WriteBits(MakeTicket(From, Salt), 64u);
    Transport.Send(From, Challenge.GetBytes());
}

void NetConnections::ReceiveChallenge(const NetAddress& From, core::BitReader& Reader) {
    const u64 Salt = Reader.ReadBits(64u);
    const u64 Ticket = Reader.ReadBits(64u);
    for (auto& [Id, Open] : Openings) {
        if (!Reader.HasFailed() && Open.Address == From && Open.Salt == Salt && !Open.Ticket) {
            Open.Ticket = Ticket;
            SendOpening(Open);
        }
    }
}

void NetConnections::ReceiveTicket(const NetAddress& From, core::BitReader& Reader) {
    const u64 Salt = Reader.ReadBits(64u);
    const u64 Ticket = Reader.ReadBits(64u);
    if (Reader.HasFailed() || Config.MaxIncoming == 0u || Ticket != MakeTicket(From, Salt)) {
        return;
    }
    const u64 Token = Salt ^ Ticket;
    if (FindLink(From, Token)) {
        return;  // the same Ticket again, because our first packet has not arrived yet
    }
    // The program at that address started again before the old connection timed out.
    std::vector<NetConnectionId> Replaced;
    for (const auto& [Id, Each] : Links) {
        if (Each.Address == From) {
            Replaced.push_back(Id);
        }
    }
    for (const NetConnectionId Id : Replaced) {
        Drop(Id, NetCloseReason::Left);
    }
    if (Links.size() >= Config.MaxIncoming) {
        core::BitWriter Refusal = BeginPacket(static_cast<u8>(PacketKind::Refusal));
        Refusal.WriteBits(Salt, 64u);
        Refusal.WriteBits(static_cast<u64>(NetCloseReason::Full), 8u);
        Transport.Send(From, Refusal.GetBytes());
        return;
    }
    const NetConnectionId Id{NextId++};
    Links.emplace(Id, Link{.Address = From, .Token = Token, .Talk = NetConnection(ClockSec)});
    Events.push_back({.Connection = Id, .Closed = std::nullopt});
}

void NetConnections::ReceiveRefusal(const NetAddress& From, core::BitReader& Reader) {
    const u64 Salt = Reader.ReadBits(64u);
    const std::optional<NetCloseReason> Reason = ReadReason(Reader);
    const auto Refused = std::ranges::find_if(Openings, [&](const auto& Each) {
        return Each.second.Address == From && Each.second.Salt == Salt;
    });
    if (Reason && Refused != Openings.end()) {
        Events.push_back({.Connection = Refused->first, .Closed = Reason});
        Openings.erase(Refused);
    }
}

void NetConnections::ReceiveClose(const NetAddress& From, core::BitReader& Reader) {
    const u64 Token = Reader.ReadBits(64u);
    const std::optional<NetCloseReason> Reason = ReadReason(Reader);
    const std::optional<NetConnectionId> Closed = FindLink(From, Token);
    if (Reason && Closed) {
        Links.erase(*Closed);
        Events.push_back({.Connection = *Closed, .Closed = Reason});
    }
}

void NetConnections::ReceiveData(const NetAddress& From, core::BitReader& Reader, usize PacketBytes) {
    const u64 Token = Reader.ReadBits(64u);
    if (Reader.HasFailed()) {
        return;
    }
    std::optional<NetConnectionId> Id = FindLink(From, Token);
    if (!Id) {
        const auto Opened = std::ranges::find_if(Openings, [&](const auto& Each) {
            const Opening& Open = Each.second;
            return Open.Address == From && Open.Ticket && (Open.Salt ^ *Open.Ticket) == Token;
        });
        if (Opened == Openings.end()) {
            return;
        }
        Id = Opened->first;
        Openings.erase(Opened);
        Links.emplace(*Id, Link{.Address = From, .Token = Token, .Talk = NetConnection(ClockSec)});
        Events.push_back({.Connection = *Id, .Closed = std::nullopt});
    }
    if (!Links.at(*Id).Talk.ReceivePacket(Reader, PacketBytes)) {
        Drop(*Id, NetCloseReason::BrokenData);
    }
}

void NetConnections::SendOpening(Opening& Open) {
    core::BitWriter Writer = BeginPacket(static_cast<u8>(Open.Ticket ? PacketKind::Ticket : PacketKind::Request));
    if (Open.Ticket) {
        Writer.WriteBits(Open.Salt, 64u);
        Writer.WriteBits(*Open.Ticket, 64u);
    } else {
        Writer.WriteBits(ProtocolMark, 32u);
        Writer.WriteBits(Open.Salt, 64u);
        // No answer is longer than its question, so nobody can use this machine to flood another one.
        Writer.WriteBits(0u, 32u);
    }
    Transport.Send(Open.Address, Writer.GetBytes());
    Open.LastSentSec = ClockSec;
}

void NetConnections::SendClose(const Link& Closed, NetCloseReason Reason) {
    core::BitWriter Writer = BeginPacket(static_cast<u8>(PacketKind::Close));
    Writer.WriteBits(Closed.Token, 64u);
    Writer.WriteBits(static_cast<u64>(Reason), 8u);
    for (u32 Copy = 0; Copy < CloseCopies; ++Copy) {
        Transport.Send(Closed.Address, Writer.GetBytes());
    }
}

void NetConnections::Drop(NetConnectionId Connection, NetCloseReason Reason) {
    Close(Connection, Reason);
    Events.push_back({.Connection = Connection, .Closed = Reason});
}

u64 NetConnections::MakeTicket(const NetAddress& Address, u64 Salt) const {
    core::BitWriter Writer;
    Writer.WriteBits(Secret.High, 64u);
    Writer.WriteBits(Secret.Low, 64u);
    Writer.WriteBits(Salt, 64u);
    Writer.WriteBytes(std::span(Address.Bytes).first(Address.Size));
    const std::string Hash = platform::Sha256Hex(Writer.GetBytes());
    u64 Ticket = 0;
    std::from_chars(Hash.data(), Hash.data() + 16, Ticket, 16);
    return Ticket;
}

std::optional<NetConnectionId> NetConnections::FindLink(const NetAddress& Address, u64 Token) const noexcept {
    const auto Found = std::ranges::find_if(Links, [&](const auto& Each) {
        return Each.second.Address == Address && Each.second.Token == Token;
    });
    return Found != Links.end() ? std::optional(Found->first) : std::nullopt;
}

}  // namespace plana::net
