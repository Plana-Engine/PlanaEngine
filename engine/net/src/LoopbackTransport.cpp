#include "plana/net/LoopbackTransport.h"

#include <algorithm>
#include <format>
#include <utility>

#include "plana/core/Assert.h"

namespace plana::net {

std::unique_ptr<LoopbackTransport> LoopbackNetwork::MakeTransport() {
    PLANA_VERIFY(Transports < 255u, "a loopback network has room for 255 transports");
    ++Transports;
    NetAddress Address{.Size = 1};
    Address.Bytes[0] = Transports;
    return std::make_unique<LoopbackTransport>(*this, Address);
}

void LoopbackNetwork::Send(const NetAddress& From, const NetAddress& To, std::span<const u8> Bytes) {
    PLANA_ASSERT(Bytes.size() <= MaxPacketBytes);
    ++SentPackets;
    SentBytes += Bytes.size();
    if (Chances.NextFloat01() < Options.LossRate) {
        return;
    }
    SendCopy(From, To, Bytes);
    if (Chances.NextFloat01() < Options.DuplicateRate) {
        SendCopy(From, To, Bytes);
    }
}

void LoopbackNetwork::SendCopy(const NetAddress& From, const NetAddress& To, std::span<const u8> Bytes) {
    OnTheWay.push_back(
        PacketOnTheWay{
            .To = To,
            .Packet = {.From = From, .Bytes = std::vector<u8>(Bytes.begin(), Bytes.end())},
            .ArrivesAtSec = NowSec + Options.LatencySec + (Options.JitterSec * static_cast<f64>(Chances.NextFloat01())),
            .Order = NextOrder++,
        }
    );
}

std::optional<NetPacket> LoopbackNetwork::Receive(const NetAddress& At) {
    auto Next = OnTheWay.end();
    for (auto Each = OnTheWay.begin(); Each != OnTheWay.end(); ++Each) {
        if (Each->To == At && Each->ArrivesAtSec <= NowSec &&
            (Next == OnTheWay.end() ||
             std::pair(Each->ArrivesAtSec, Each->Order) < std::pair(Next->ArrivesAtSec, Next->Order))) {
            Next = Each;
        }
    }
    if (Next == OnTheWay.end()) {
        return std::nullopt;
    }
    NetPacket Packet = std::move(Next->Packet);
    OnTheWay.erase(Next);
    return Packet;
}

std::string LoopbackTransport::DescribeAddress(const NetAddress& Described) const {
    return std::format("loopback:{}", Described.Bytes[0]);
}

}  // namespace plana::net
