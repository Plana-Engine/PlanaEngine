#pragma once

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "plana/core/Types.h"

namespace plana::net {

// Where a packet goes to or came from. Only the transport that made it knows what the bytes mean, so an IP address and
// the user id of an online service both fit.
struct NetAddress {
    std::array<u8, 32> Bytes{};
    u8 Size = 0;

    auto operator<=>(const NetAddress&) const = default;
};

struct NetPacket {
    NetAddress From;
    std::vector<u8> Bytes;
};

// Moves single small packets between machines and promises nothing: a packet may be lost, come twice or come late.
// Order, resending and splitting are written once, in NetConnection.
class INetTransport {
public:
    INetTransport() = default;
    virtual ~INetTransport() = default;
    INetTransport(const INetTransport&) = delete;
    INetTransport& operator=(const INetTransport&) = delete;

    virtual void Send(const NetAddress& To, std::span<const u8> Bytes) = 0;
    // The next packet that has arrived, without waiting for one.
    [[nodiscard]] virtual std::optional<NetPacket> Receive() = 0;

    [[nodiscard]] virtual std::string DescribeAddress(const NetAddress& Address) const = 0;
};

// The largest packet any transport has to carry. EOS relays take 1170 bytes and an internet path 1200 or more.
inline constexpr usize MaxPacketBytes = 1160;

}  // namespace plana::net
