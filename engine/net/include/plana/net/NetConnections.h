#pragma once

#include <map>
#include <optional>
#include <span>
#include <vector>

#include "plana/core/BitStream.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/net/NetConnection.h"
#include "plana/net/NetTransport.h"

namespace plana::net {

enum class NetCloseReason : u8 {
    Left,  // the other side closed it
    TimedOut,  // nothing came for too long
    NoAnswer,  // nobody answered Connect
    Full,
    BrokenData,
    DifferentGame,
    DifferentVersion,
    // Someone who joins already plays at the host, or came back from another machine.
    SamePerson,
};

struct NetConnectionId {
    u32 Value = 0;

    auto operator<=>(const NetConnectionId&) const = default;
};

struct NetConnectionEvent {
    NetConnectionId Connection;
    // Empty: the connection opened.
    std::optional<NetCloseReason> Closed;
};

struct NetConnectionsConfig {
    // How many other machines may connect; 0 takes nobody, as on a client.
    u32 MaxIncoming = 0;
    f64 TimeoutSec = 15.0;
    f64 ConnectTimeoutSec = 5.0;
};

// Every connection this machine has through one transport: opening them, telling them apart, noticing that one is gone.
// A machine that only claims an address cannot open one, because the opening needs an answer from that address.
class NetConnections {
public:
    NetConnections(INetTransport& InTransport, const NetConnectionsConfig& InConfig);

    // Opens or fails with an event.
    NetConnectionId Connect(const NetAddress& Address);
    // No event comes for it. Messages sent just before may be lost.
    void Close(NetConnectionId Connection, NetCloseReason Reason);
    void CloseAll();

    // Call Receive before and Send after the work of a frame, each with the time since any fixed moment.
    void Receive(f64 NowSec);
    void Send(f64 NowSec);

    [[nodiscard]] std::vector<NetConnectionEvent> TakeEvents() noexcept;
    // Null until it has opened and once it is closed.
    [[nodiscard]] NetConnection* Find(NetConnectionId Connection) noexcept;
    [[nodiscard]] const NetConnection* Find(NetConnectionId Connection) const noexcept;
    [[nodiscard]] std::vector<NetConnectionId> List() const;
    [[nodiscard]] const NetAddress* FindAddress(NetConnectionId Connection) const noexcept;

private:
    struct Link {
        NetAddress Address;
        u64 Token = 0;
        NetConnection Talk;
    };

    struct Opening {
        NetAddress Address;
        u64 Salt = 0;
        std::optional<u64> Ticket;
        f64 StartedSec = 0.0;
        f64 LastSentSec = -1.0;
    };

    enum class PacketKind : u8;

    void AdvanceClock(f64 RealNowSec) noexcept;
    void ReceivePacket(const NetPacket& Packet);
    void ReceiveRequest(const NetAddress& From, core::BitReader& Reader);
    void ReceiveChallenge(const NetAddress& From, core::BitReader& Reader);
    void ReceiveTicket(const NetAddress& From, core::BitReader& Reader);
    void ReceiveRefusal(const NetAddress& From, core::BitReader& Reader);
    void ReceiveClose(const NetAddress& From, core::BitReader& Reader);
    void ReceiveData(const NetAddress& From, core::BitReader& Reader, usize PacketBytes);
    void SendOpening(Opening& Open);
    void SendClose(const Link& Closed, NetCloseReason Reason);
    void Drop(NetConnectionId Connection, NetCloseReason Reason);
    [[nodiscard]] u64 MakeTicket(const NetAddress& Address, u64 Salt) const;
    [[nodiscard]] std::optional<NetConnectionId> FindLink(const NetAddress& Address, u64 Token) const noexcept;

    INetTransport& Transport;
    NetConnectionsConfig Config;
    core::Uuid Secret;
    // Runs like the real clock but skips this machine's own pauses, which say nothing about the others.
    f64 ClockSec = 0.0;
    std::optional<f64> LastRealSec;
    u32 NextId = 1;
    std::map<NetConnectionId, Link> Links;
    std::map<NetConnectionId, Opening> Openings;
    std::vector<NetConnectionEvent> Events;
};

}  // namespace plana::net
