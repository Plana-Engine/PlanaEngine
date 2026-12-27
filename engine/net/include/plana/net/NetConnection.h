#pragma once

#include <bitset>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "plana/core/BitStream.h"
#include "plana/core/Types.h"
#include "plana/net/NetTransport.h"

namespace plana::net {

inline constexpr usize ConnectionEnvelopeBytes = 9;
inline constexpr usize MaxConnectionHeaderBytes = 64;
// The most one SendState takes.
inline constexpr usize MaxStateBytes = MaxPacketBytes - ConnectionEnvelopeBytes - MaxConnectionHeaderBytes;

// What became of a state packet: exactly one of these comes for each SendState.
struct StateDelivery {
    u32 PacketNumber = 0;
    bool Arrived = false;
};

struct ReceivedState {
    u32 PacketNumber = 0;
    std::vector<u8> Bytes;
};

struct NetConnectionStats {
    f64 RoundTripSec = 0.0;
    u64 SentPackets = 0;
    u64 SentBytes = 0;
    u64 ReceivedPackets = 0;
    u64 ReceivedBytes = 0;
    u64 LostPackets = 0;
};

// One end of a conversation between two machines, over packets that may be lost, doubled or reordered. It carries
// messages (any size, all of them, in order) and states (one packet each, never resent: the sender hears which ones
// were lost and sends the newest values instead). It knows no transport and no clock; NetConnections feeds it.
class NetConnection {
public:
    explicit NetConnection(f64 InNowSec) noexcept;

    void SendMessage(std::span<const u8> Message);
    [[nodiscard]] std::optional<std::vector<u8>> TakeMessage();

    // Returns the number of the packet that carries it.
    u32 SendState(std::span<const u8> State);
    [[nodiscard]] std::vector<StateDelivery> TakeStateDeliveries() noexcept;
    [[nodiscard]] std::vector<ReceivedState> TakeStates() noexcept;

    [[nodiscard]] bool HasSentEverything() const noexcept {
        return Outgoing.size() == OutgoingAcked;
    }
    [[nodiscard]] const NetConnectionStats& GetStats() const noexcept {
        return Stats;
    }

    // For NetConnections. False means the bytes cannot come from the same protocol.
    [[nodiscard]] bool ReceivePacket(core::BitReader& Packet, usize PacketBytes);
    void Advance(f64 InNowSec);
    [[nodiscard]] std::vector<std::vector<u8>> TakePackets();
    [[nodiscard]] f64 GetSilenceSec() const noexcept {
        return NowSec - LastReceivedSec;
    }

private:
    static constexpr usize AckWindow = 256;

    // A part of the endless stream of bytes that the messages make up.
    struct StreamPart {
        u64 Offset = 0;
        usize Size = 0;
    };

    struct PacketInFlight {
        f64 SentAtSec = 0.0;
        std::optional<StreamPart> Part;
        bool HasState = false;
    };

    u32 WritePacket(std::span<const u8> State, bool HasState, bool ElicitsAck);
    [[nodiscard]] std::optional<StreamPart> NextPartToSend(usize Room);
    void NoteReceived(u32 PacketNumber);
    [[nodiscard]] bool WasReceived(u32 PacketNumber) const noexcept;
    void ReadAcks(u32 Largest, const std::bitset<AckWindow>& Earlier);
    void PacketArrived(u32 PacketNumber, const PacketInFlight& Packet);
    void PacketLost(u32 PacketNumber, const PacketInFlight& Packet);
    void MeasureRoundTrip(f64 SampleSec) noexcept;
    [[nodiscard]] f64 GetLossDelaySec() const noexcept;
    void MarkPartArrived(const StreamPart& Part);
    [[nodiscard]] bool ReceivePart(u64 Offset, std::vector<u8> Bytes);
    [[nodiscard]] bool SplitMessages();

    f64 NowSec = 0.0;
    f64 LastReceivedSec = 0.0;
    f64 LastSentSec = 0.0;
    NetConnectionStats Stats;
    std::vector<std::vector<u8>> Packets;

    u32 NextPacketNumber = 1;
    std::map<u32, PacketInFlight> InFlight;
    std::vector<StateDelivery> Deliveries;

    u32 LargestReceived = 0;
    std::bitset<AckWindow> ReceivedBefore;  // bit 0 is the packet before LargestReceived
    bool OwesAck = false;
    std::vector<ReceivedState> States;

    f64 SmoothedRoundTripSec = 0.0;
    f64 RoundTripVarianceSec = 0.0;

    // The stream to send. OutgoingBase is the stream offset of Outgoing[0]; the first OutgoingAcked bytes have arrived.
    std::vector<u8> Outgoing;
    u64 OutgoingBase = 0;
    usize OutgoingAcked = 0;
    u64 NextOffsetToSend = 0;
    std::map<u64, usize> ArrivedParts;
    std::deque<StreamPart> PartsToResend;
    usize BytesInFlight = 0;

    // How much may be under way at once: grows while packets arrive, halves when one is lost.
    f64 SendWindowBytes = 0.0;
    f64 SlowGrowthFromBytes = 0.0;
    f64 WindowCutAtSec = -1.0;

    u64 NextOffsetToReceive = 0;
    std::map<u64, std::vector<u8>> EarlyParts;
    std::vector<u8> Incoming;
    std::deque<std::vector<u8>> Messages;
};

}  // namespace plana::net
