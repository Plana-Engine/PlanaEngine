#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "plana/core/Random.h"
#include "plana/core/Types.h"
#include "plana/net/NetTransport.h"

namespace plana::net {

struct LoopbackOptions {
    f64 LatencySec = 0.0;
    // Added to the latency, drawn anew for each packet, so packets overtake each other.
    f64 JitterSec = 0.0;
    f32 LossRate = 0.0f;
    f32 DuplicateRate = 0.0f;
    u64 Seed = 1;
};

class LoopbackTransport;

// A network inside one process with the delay and loss a test asks for. Time moves only through AdvanceTime and the
// chances come from the seed, so a run repeats exactly. It outlives its transports.
class LoopbackNetwork {
public:
    explicit LoopbackNetwork(const LoopbackOptions& InOptions = {}) noexcept
        : Options(InOptions)
        , Chances(InOptions.Seed) {}

    [[nodiscard]] std::unique_ptr<LoopbackTransport> MakeTransport();

    void AdvanceTime(f64 DeltaSec) noexcept {
        NowSec += DeltaSec;
    }
    [[nodiscard]] f64 GetNowSec() const noexcept {
        return NowSec;
    }
    void SetOptions(const LoopbackOptions& InOptions) noexcept {
        Options = InOptions;
    }

    [[nodiscard]] u64 GetSentPackets() const noexcept {
        return SentPackets;
    }
    [[nodiscard]] u64 GetSentBytes() const noexcept {
        return SentBytes;
    }

private:
    friend class LoopbackTransport;

    struct PacketOnTheWay {
        NetAddress To;
        NetPacket Packet;
        f64 ArrivesAtSec = 0.0;
        u64 Order = 0;
    };

    void Send(const NetAddress& From, const NetAddress& To, std::span<const u8> Bytes);
    void SendCopy(const NetAddress& From, const NetAddress& To, std::span<const u8> Bytes);
    [[nodiscard]] std::optional<NetPacket> Receive(const NetAddress& At);

    LoopbackOptions Options;
    core::RandomStream Chances;
    std::vector<PacketOnTheWay> OnTheWay;
    f64 NowSec = 0.0;
    u64 SentPackets = 0;
    u64 SentBytes = 0;
    u64 NextOrder = 0;
    u8 Transports = 0;
};

class LoopbackTransport final : public INetTransport {
public:
    LoopbackTransport(LoopbackNetwork& InNetwork, const NetAddress& InAddress) noexcept
        : Network(InNetwork)
        , Address(InAddress) {}

    void Send(const NetAddress& To, std::span<const u8> Bytes) override {
        Network.Send(Address, To, Bytes);
    }
    [[nodiscard]] std::optional<NetPacket> Receive() override {
        return Network.Receive(Address);
    }
    [[nodiscard]] std::string DescribeAddress(const NetAddress& Described) const override;

    [[nodiscard]] const NetAddress& GetAddress() const noexcept {
        return Address;
    }

private:
    LoopbackNetwork& Network;
    NetAddress Address;
};

}  // namespace plana::net
