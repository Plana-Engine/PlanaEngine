#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/net/NetTransport.h"

namespace plana::net {

inline constexpr u16 DefaultNetPort = 7777;

// IPv4 packets straight between two machines: the same local network, or a port opened by hand.
class UdpTransport final : public INetTransport {
public:
    // Port 0 lets the system choose a free one.
    [[nodiscard]] static core::Result<std::unique_ptr<UdpTransport>> Open(u16 Port);
    ~UdpTransport() override;

    void Send(const NetAddress& To, std::span<const u8> Bytes) override;
    [[nodiscard]] std::optional<NetPacket> Receive() override;
    [[nodiscard]] std::string DescribeAddress(const NetAddress& Address) const override;

    [[nodiscard]] u16 GetPort() const noexcept {
        return Port;
    }

    // "192.168.0.5", "192.168.0.5:7777" or "localhost". A host name is refused: looking it up would stop the game.
    [[nodiscard]] static core::Result<NetAddress> ParseAddress(std::string_view Text);

private:
    struct Socket;
    UdpTransport(std::unique_ptr<Socket> InHandle, u16 InPort) noexcept;

    std::unique_ptr<Socket> Handle;
    u16 Port = 0;
};

}  // namespace plana::net
