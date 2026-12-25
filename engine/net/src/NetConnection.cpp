#include "plana/net/NetConnection.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "plana/core/Assert.h"
#include "plana/core/ByteIo.h"

namespace plana::net {

namespace {

constexpr usize MinPartBytes = 32;  // a smaller rest of a packet stays empty
constexpr usize PartHeaderBytes = 16;
constexpr usize MaxStreamBytesInFlight = usize{256} * 1024u;
constexpr usize MaxMessageBytes = usize{64} * 1024u * 1024u;
constexpr f64 FirstSendWindowBytes = 16.0 * 1024.0;
constexpr f64 SmallestSendWindowBytes = 4.0 * 1024.0;

constexpr f64 KeepAliveSec = 0.25;
constexpr f64 FirstRoundTripSec = 0.2;
constexpr f64 SmallestLossDelaySec = 0.05;
constexpr f64 AckDelaySec = 0.05;  // the other side answers once a frame
constexpr u32 PacketsLaterUntilLost = 3;

constexpr u32 AckWordBits = 64;
using AckWords = std::bitset<256>;

void WriteAcks(core::BitWriter& Writer, u32 Largest, AckWords Earlier) {
    Writer.WriteBits(Largest, 32u);
    while (Earlier.any()) {
        Writer.WriteBool(true);
        Writer.WriteBits((Earlier & AckWords(~u64{0})).to_ullong(), AckWordBits);
        Earlier >>= AckWordBits;
    }
    Writer.WriteBool(false);
}

[[nodiscard]] AckWords ReadAckWords(core::BitReader& Reader) {
    AckWords Earlier;
    for (usize Shift = 0; Reader.ReadBool(); Shift += AckWordBits) {
        if (Shift >= Earlier.size()) {
            Reader.Fail();
            break;
        }
        Earlier |= AckWords(Reader.ReadBits(AckWordBits)) << Shift;
    }
    return Earlier;
}

}  // namespace

NetConnection::NetConnection(f64 InNowSec) noexcept
    : NowSec(InNowSec)
    , LastReceivedSec(InNowSec)
    , LastSentSec(InNowSec - KeepAliveSec)  // the first packet goes at once: it opens the other end
    , SendWindowBytes(FirstSendWindowBytes)
    , SlowGrowthFromBytes(static_cast<f64>(MaxStreamBytesInFlight)) {}

void NetConnection::SendMessage(std::span<const u8> Message) {
    PLANA_VERIFY(Message.size() <= MaxMessageBytes, "a message of {} bytes is too large", Message.size());
    const auto Size = static_cast<u32>(Message.size());
    const std::span<const u8> SizeBytes = core::BytesOf(Size);
    Outgoing.insert(Outgoing.end(), SizeBytes.begin(), SizeBytes.end());
    Outgoing.insert(Outgoing.end(), Message.begin(), Message.end());
}

std::optional<std::vector<u8>> NetConnection::TakeMessage() {
    if (Messages.empty()) {
        return std::nullopt;
    }
    std::vector<u8> First = std::move(Messages.front());
    Messages.pop_front();
    return First;
}

u32 NetConnection::SendState(std::span<const u8> State) {
    PLANA_VERIFY(State.size() <= MaxStateBytes, "a state of {} bytes does not fit a packet", State.size());
    return WritePacket(State, true, true);
}

std::vector<StateDelivery> NetConnection::TakeStateDeliveries() noexcept {
    return std::exchange(Deliveries, {});
}

std::vector<ReceivedState> NetConnection::TakeStates() noexcept {
    return std::exchange(States, {});
}

std::vector<std::vector<u8>> NetConnection::TakePackets() {
    return std::exchange(Packets, {});
}

u32 NetConnection::WritePacket(std::span<const u8> State, bool HasState, bool ElicitsAck) {
    const u32 PacketNumber = NextPacketNumber++;
    core::BitWriter Writer;
    Writer.WriteBits(PacketNumber, 32u);
    WriteAcks(Writer, LargestReceived, ReceivedBefore);
    Writer.WriteBool(ElicitsAck);
    Writer.WriteBool(HasState);
    if (HasState) {
        Writer.WriteUnsigned(State.size());
        Writer.WriteBytes(State);
    }
    const usize Room = MaxPacketBytes - ConnectionEnvelopeBytes - Writer.GetByteCount();
    const std::optional<StreamPart> Part = ElicitsAck ? NextPartToSend(Room) : std::nullopt;
    Writer.WriteBool(Part.has_value());
    if (Part) {
        Writer.WriteUnsigned(Part->Offset);
        Writer.WriteUnsigned(Part->Size);
        Writer.WriteBytes(std::span(Outgoing).subspan(static_cast<usize>(Part->Offset - OutgoingBase), Part->Size));
        BytesInFlight += Part->Size;
    }
    if (ElicitsAck) {
        InFlight.emplace(PacketNumber, PacketInFlight{.SentAtSec = NowSec, .Part = Part, .HasState = HasState});
    }
    OwesAck = false;
    LastSentSec = NowSec;
    ++Stats.SentPackets;
    Stats.SentBytes += Writer.GetByteCount();
    Packets.push_back(Writer.TakeBytes());
    return PacketNumber;
}

std::optional<NetConnection::StreamPart> NetConnection::NextPartToSend(usize Room) {
    if (Room < PartHeaderBytes + MinPartBytes || static_cast<f64>(BytesInFlight) >= SendWindowBytes) {
        return std::nullopt;
    }
    const usize Largest = Room - PartHeaderBytes;
    if (!PartsToResend.empty()) {
        StreamPart& Lost = PartsToResend.front();
        const StreamPart Part{.Offset = Lost.Offset, .Size = std::min(Lost.Size, Largest)};
        Lost.Offset += Part.Size;
        Lost.Size -= Part.Size;
        if (Lost.Size == 0u) {
            PartsToResend.pop_front();
        }
        return Part;
    }
    const u64 FirstNotArrived = OutgoingBase + OutgoingAcked;
    const u64 End = std::min(OutgoingBase + Outgoing.size(), FirstNotArrived + MaxStreamBytesInFlight);
    if (NextOffsetToSend >= End) {
        return std::nullopt;
    }
    const StreamPart Part{
        .Offset = NextOffsetToSend,
        .Size = std::min(static_cast<usize>(End - NextOffsetToSend), Largest),
    };
    NextOffsetToSend += Part.Size;
    return Part;
}

void NetConnection::Advance(f64 InNowSec) {
    NowSec = InNowSec;
    const f64 LostBeforeSec = NowSec - GetLossDelaySec();
    for (auto Each = InFlight.begin(); Each != InFlight.end() && Each->second.SentAtSec < LostBeforeSec;) {
        const auto [PacketNumber, Packet] = *Each;
        Each = InFlight.erase(Each);
        PacketLost(PacketNumber, Packet);
    }
    const auto HasPartToSend = [this] {
        return static_cast<f64>(BytesInFlight) < SendWindowBytes &&
            (!PartsToResend.empty() ||
             NextOffsetToSend <
                 std::min(OutgoingBase + Outgoing.size(), OutgoingBase + OutgoingAcked + MaxStreamBytesInFlight));
    };
    while (HasPartToSend()) {
        WritePacket({}, false, true);
    }
    if (OwesAck || NowSec - LastSentSec >= KeepAliveSec) {
        WritePacket({}, false, false);
    }
}

bool NetConnection::ReceivePacket(core::BitReader& Packet, usize PacketBytes) {
    const auto PacketNumber = static_cast<u32>(Packet.ReadBits(32u));
    const auto LargestAcked = static_cast<u32>(Packet.ReadBits(32u));
    const AckWords EarlierAcked = ReadAckWords(Packet);
    const bool ElicitsAck = Packet.ReadBool();
    const bool HasState = Packet.ReadBool();
    std::vector<u8> State;
    if (HasState) {
        State = Packet.ReadBytes(Packet.ReadUnsigned(MaxStateBytes));
    }
    const bool HasPart = Packet.ReadBool();
    const u64 PartOffset = HasPart ? Packet.ReadUnsigned() : 0u;
    std::vector<u8> Part;
    if (HasPart) {
        Part = Packet.ReadBytes(Packet.ReadUnsigned(MaxPacketBytes));
    }
    if (Packet.HasFailed() || PacketNumber == 0u || LargestAcked >= NextPacketNumber) {
        return false;
    }
    LastReceivedSec = NowSec;
    ++Stats.ReceivedPackets;
    Stats.ReceivedBytes += PacketBytes;
    ReadAcks(LargestAcked, EarlierAcked);
    if (WasReceived(PacketNumber)) {
        return true;
    }
    NoteReceived(PacketNumber);
    OwesAck = OwesAck || ElicitsAck;
    if (HasState) {
        States.push_back(ReceivedState{.PacketNumber = PacketNumber, .Bytes = std::move(State)});
    }
    return !HasPart || ReceivePart(PartOffset, std::move(Part));
}

// True as well for a packet too old to tell: its sender took it for lost long ago.
bool NetConnection::WasReceived(u32 PacketNumber) const noexcept {
    if (PacketNumber > LargestReceived) {
        return false;
    }
    const u32 Before = LargestReceived - PacketNumber;
    return Before == 0u || Before > AckWindow || ReceivedBefore.test(Before - 1u);
}

void NetConnection::NoteReceived(u32 PacketNumber) {
    if (PacketNumber < LargestReceived) {
        ReceivedBefore.set(LargestReceived - PacketNumber - 1u);
        return;
    }
    const u32 Newer = PacketNumber - LargestReceived;
    if (Newer > AckWindow) {
        ReceivedBefore.reset();
    } else {
        ReceivedBefore <<= Newer;
        if (LargestReceived != 0u) {
            ReceivedBefore.set(Newer - 1u);
        }
    }
    LargestReceived = PacketNumber;
}

void NetConnection::ReadAcks(u32 Largest, const std::bitset<AckWindow>& Earlier) {
    for (auto Each = InFlight.begin(); Each != InFlight.end() && Each->first <= Largest;) {
        const auto [PacketNumber, Packet] = *Each;
        const u32 Before = Largest - PacketNumber;
        if (Before == 0u || (Before <= AckWindow && Earlier.test(Before - 1u))) {
            Each = InFlight.erase(Each);
            PacketArrived(PacketNumber, Packet);
        } else if (Before >= PacketsLaterUntilLost) {
            Each = InFlight.erase(Each);
            PacketLost(PacketNumber, Packet);
        } else {
            ++Each;
        }
    }
}

void NetConnection::PacketArrived(u32 PacketNumber, const PacketInFlight& Packet) {
    MeasureRoundTrip(NowSec - Packet.SentAtSec);
    if (Packet.HasState) {
        Deliveries.push_back(StateDelivery{.PacketNumber = PacketNumber, .Arrived = true});
    }
    if (Packet.Part) {
        const auto Size = static_cast<f64>(Packet.Part->Size);
        BytesInFlight -= Packet.Part->Size;
        SendWindowBytes +=
            SendWindowBytes < SlowGrowthFromBytes ? Size : Size * static_cast<f64>(MaxPacketBytes) / SendWindowBytes;
        SendWindowBytes = std::min(SendWindowBytes, static_cast<f64>(MaxStreamBytesInFlight));
        MarkPartArrived(*Packet.Part);
    }
}

void NetConnection::PacketLost(u32 PacketNumber, const PacketInFlight& Packet) {
    ++Stats.LostPackets;
    if (Packet.HasState) {
        Deliveries.push_back(StateDelivery{.PacketNumber = PacketNumber, .Arrived = false});
    }
    if (Packet.Part) {
        BytesInFlight -= Packet.Part->Size;
        PartsToResend.push_back(*Packet.Part);
        // The packets lost together count as one sign of a full line.
        if (Packet.SentAtSec > WindowCutAtSec) {
            WindowCutAtSec = NowSec;
            SendWindowBytes = std::max(SendWindowBytes * 0.5, SmallestSendWindowBytes);
            SlowGrowthFromBytes = SendWindowBytes;
        }
    }
}

void NetConnection::MeasureRoundTrip(f64 SampleSec) noexcept {
    if (SmoothedRoundTripSec <= 0.0) {
        SmoothedRoundTripSec = SampleSec;
        RoundTripVarianceSec = SampleSec * 0.5;
    } else {
        RoundTripVarianceSec += (std::abs(SampleSec - SmoothedRoundTripSec) - RoundTripVarianceSec) * 0.25;
        SmoothedRoundTripSec += (SampleSec - SmoothedRoundTripSec) * 0.125;
    }
    Stats.RoundTripSec = SmoothedRoundTripSec;
}

f64 NetConnection::GetLossDelaySec() const noexcept {
    if (SmoothedRoundTripSec <= 0.0) {
        return FirstRoundTripSec * 2.0;
    }
    return std::max(SmoothedRoundTripSec + (4.0 * RoundTripVarianceSec), SmallestLossDelaySec) + AckDelaySec;
}

void NetConnection::MarkPartArrived(const StreamPart& Part) {
    usize& Known = ArrivedParts[Part.Offset];
    Known = std::max(Known, Part.Size);
    for (auto First = ArrivedParts.begin(); First != ArrivedParts.end() && First->first <= OutgoingBase + OutgoingAcked;
         First = ArrivedParts.erase(First)) {
        OutgoingAcked = std::max(OutgoingAcked, static_cast<usize>(First->first + First->second - OutgoingBase));
    }
    // Moving the rest to the front only once half of it is gone keeps a large message from being copied over and over.
    if (OutgoingAcked * 2u >= Outgoing.size()) {
        Outgoing.erase(Outgoing.begin(), Outgoing.begin() + static_cast<std::ptrdiff_t>(OutgoingAcked));
        OutgoingBase += std::exchange(OutgoingAcked, 0u);
    }
}

bool NetConnection::ReceivePart(u64 Offset, std::vector<u8> Bytes) {
    if (Offset + Bytes.size() <= NextOffsetToReceive) {
        return true;
    }
    if (Offset > NextOffsetToReceive + MaxStreamBytesInFlight) {
        return false;
    }
    std::vector<u8>& Kept = EarlyParts[Offset];
    if (Kept.size() < Bytes.size()) {
        Kept = std::move(Bytes);
    }
    for (auto First = EarlyParts.begin(); First != EarlyParts.end() && First->first <= NextOffsetToReceive;
         First = EarlyParts.erase(First)) {
        const auto Known = static_cast<usize>(NextOffsetToReceive - First->first);
        if (Known < First->second.size()) {
            const std::span<const u8> Fresh = std::span<const u8>(First->second).subspan(Known);
            Incoming.insert(Incoming.end(), Fresh.begin(), Fresh.end());
            NextOffsetToReceive += Fresh.size();
        }
    }
    return SplitMessages();
}

bool NetConnection::SplitMessages() {
    usize Position = 0;
    while (const std::optional<u32> Size = core::ReadPod<u32>(Incoming, Position)) {
        if (*Size > MaxMessageBytes) {
            return false;
        }
        const usize Begin = Position + sizeof(u32);
        if (Incoming.size() - Begin < *Size) {
            break;
        }
        const std::span<const u8> Message = std::span<const u8>(Incoming).subspan(Begin, *Size);
        Messages.emplace_back(Message.begin(), Message.end());
        Position = Begin + *Size;
    }
    Incoming.erase(Incoming.begin(), Incoming.begin() + static_cast<std::ptrdiff_t>(Position));
    return true;
}

}  // namespace plana::net
