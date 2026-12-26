#include "plana/net/UdpTransport.h"

#include <array>
#include <charconv>
#include <format>
#include <utility>

#include "plana/core/Assert.h"
#include "plana/core/Log.h"

#if defined(_WIN32)
#include <WS2tcpip.h>
#include <WinSock2.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace plana::net {

namespace {

constexpr u8 Ipv4AddressBytes = 6;  // four of the address and two of the port, in network order
constexpr i32 SocketBufferBytes = 1024 * 1024;

#if defined(_WIN32)
using SocketHandle = SOCKET;
using SocketLength = i32;
constexpr SocketHandle NoSocket = INVALID_SOCKET;

[[nodiscard]] i32 LastSocketError() noexcept {
    return WSAGetLastError();
}
#else
using SocketHandle = i32;
using SocketLength = socklen_t;
constexpr SocketHandle NoSocket = -1;

[[nodiscard]] i32 LastSocketError() noexcept {
    return errno;
}
#endif

[[nodiscard]] core::Unexpected SocketFailure(std::string_view What) {
    return core::Fail(core::ErrorCode::IoFailed, std::format("{} failed (error {})", What, LastSocketError()));
}

[[nodiscard]] NetAddress MakeAddress(const std::array<u8, 4>& Ip, u16 Port) noexcept {
    NetAddress Address{.Size = Ipv4AddressBytes};
    Address.Bytes[0] = Ip[0];
    Address.Bytes[1] = Ip[1];
    Address.Bytes[2] = Ip[2];
    Address.Bytes[3] = Ip[3];
    Address.Bytes[4] = static_cast<u8>(Port >> 8u);
    Address.Bytes[5] = static_cast<u8>(Port & 0xFFu);
    return Address;
}

[[nodiscard]] u16 PortOf(const NetAddress& Address) noexcept {
    return static_cast<u16>((static_cast<u32>(Address.Bytes[4]) << 8u) | Address.Bytes[5]);
}

[[nodiscard]] sockaddr_in ToSocketAddress(const NetAddress& Address) noexcept {
    sockaddr_in Native{};
    Native.sin_family = AF_INET;
    Native.sin_port = htons(PortOf(Address));
    const u32 Ip = (static_cast<u32>(Address.Bytes[0]) << 24u) | (static_cast<u32>(Address.Bytes[1]) << 16u) |
        (static_cast<u32>(Address.Bytes[2]) << 8u) | static_cast<u32>(Address.Bytes[3]);
    Native.sin_addr.s_addr = htonl(Ip);
    return Native;
}

[[nodiscard]] NetAddress FromSocketAddress(const sockaddr_in& Native) noexcept {
    const u32 Ip = ntohl(Native.sin_addr.s_addr);
    return MakeAddress(
        {static_cast<u8>(Ip >> 24u),
         static_cast<u8>((Ip >> 16u) & 0xFFu),
         static_cast<u8>((Ip >> 8u) & 0xFFu),
         static_cast<u8>(Ip & 0xFFu)},
        ntohs(Native.sin_port)
    );
}

template <typename NumberType>
[[nodiscard]] std::optional<NumberType> ParseNumber(std::string_view Text) noexcept {
    NumberType Value = 0;
    const char* const Begin = Text.data();
    const char* const End = Begin + Text.size();
    const auto [Stopped, Error] = std::from_chars(Begin, End, Value);
    return Error == std::errc{} && Stopped == End ? std::optional(Value) : std::nullopt;
}

[[nodiscard]] std::optional<std::array<u8, 4>> ParseIp(std::string_view Text) noexcept {
    if (Text == "localhost") {
        return std::array<u8, 4>{127, 0, 0, 1};
    }
    std::array<u8, 4> Ip{};
    for (usize Index = 0; Index < Ip.size(); ++Index) {
        const usize Dot = Text.find('.');
        if ((Dot == std::string_view::npos) != (Index + 1u == Ip.size())) {
            return std::nullopt;
        }
        const std::optional<u8> Part = ParseNumber<u8>(Text.substr(0, Dot));
        if (!Part) {
            return std::nullopt;
        }
        Ip[Index] = *Part;
        Text.remove_prefix(Dot == std::string_view::npos ? Text.size() : Dot + 1u);
    }
    return Ip;
}

}  // namespace

struct UdpTransport::Socket {
    Socket() {
#if defined(_WIN32)
        // Counted by Windows, so every socket starts and ends it on its own.
        WSADATA Data{};
        Started = WSAStartup(MAKEWORD(2, 2), &Data) == 0;
#endif
    }
    ~Socket() {
#if defined(_WIN32)
        if (Native != NoSocket) {
            closesocket(Native);
        }
        if (Started) {
            WSACleanup();
        }
#else
        if (Native != NoSocket) {
            close(Native);
        }
#endif
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    [[nodiscard]] bool MakeNonBlocking() const noexcept {
#if defined(_WIN32)
        u_long Enabled = 1;
        // Without this, a packet to a machine that closed its port makes every later receive fail.
        BOOL ReportsClosedPorts = FALSE;
        DWORD Returned = 0;
        constexpr DWORD ReportClosedPortsOption = _WSAIOW(IOC_VENDOR, 12);
        WSAIoctl(
            Native,
            ReportClosedPortsOption,
            &ReportsClosedPorts,
            sizeof(ReportsClosedPorts),
            nullptr,
            0,
            &Returned,
            nullptr,
            nullptr
        );
        return ioctlsocket(Native, static_cast<LONG>(FIONBIO), &Enabled) == 0;
#else
        const i32 Flags = fcntl(Native, F_GETFL, 0);
        return Flags >= 0 && fcntl(Native, F_SETFL, Flags | O_NONBLOCK) == 0;
#endif
    }

    SocketHandle Native = NoSocket;
#if defined(_WIN32)
    bool Started = false;
#endif
};

UdpTransport::UdpTransport(std::unique_ptr<Socket> InHandle, u16 InPort) noexcept
    : Handle(std::move(InHandle))
    , Port(InPort) {}

UdpTransport::~UdpTransport() = default;

core::Result<std::unique_ptr<UdpTransport>> UdpTransport::Open(u16 Port) {
    auto Opened = std::make_unique<Socket>();
    Opened->Native = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (Opened->Native == NoSocket) {
        return SocketFailure("opening a UDP socket");
    }
    for (const i32 Option : {SO_RCVBUF, SO_SNDBUF}) {
        // The system may give less; a smaller buffer only loses packets sooner.
        setsockopt(
            Opened->Native,
            SOL_SOCKET,
            Option,
            reinterpret_cast<const char*>(&SocketBufferBytes),
            sizeof(SocketBufferBytes)
        );
    }
    const sockaddr_in Local = ToSocketAddress(MakeAddress({0, 0, 0, 0}, Port));
    if (bind(Opened->Native, reinterpret_cast<const sockaddr*>(&Local), sizeof(Local)) != 0) {
        return SocketFailure(std::format("taking UDP port {}", Port));
    }
    if (!Opened->MakeNonBlocking()) {
        return SocketFailure("setting up a UDP socket");
    }
    sockaddr_in Bound{};
    SocketLength BoundSize = sizeof(Bound);
    if (getsockname(Opened->Native, reinterpret_cast<sockaddr*>(&Bound), &BoundSize) != 0) {
        return SocketFailure("reading the UDP port");
    }
    return std::unique_ptr<UdpTransport>(new UdpTransport(std::move(Opened), ntohs(Bound.sin_port)));
}

void UdpTransport::Send(const NetAddress& To, std::span<const u8> Bytes) {
    PLANA_VERIFY(To.Size == Ipv4AddressBytes, "the address was not made by a UdpTransport");
    PLANA_ASSERT(Bytes.size() <= MaxPacketBytes);
    const sockaddr_in Target = ToSocketAddress(To);
    // A packet the system does not take is a lost packet, which the connection above handles anyway.
    const i64 Sent = sendto(
        Handle->Native,
        reinterpret_cast<const char*>(Bytes.data()),
#if defined(_WIN32)
        static_cast<i32>(Bytes.size()),
#else
        Bytes.size(),
#endif
        0,
        reinterpret_cast<const sockaddr*>(&Target),
        sizeof(Target)
    );
    if (Sent < 0) {
        PLANA_LOG_DEBUG("A packet to {} was not taken by the system", DescribeAddress(To));
    }
}

std::optional<NetPacket> UdpTransport::Receive() {
    std::array<u8, 2048> Buffer{};
    sockaddr_in From{};
    SocketLength FromSize = sizeof(From);
    const i64 Received = recvfrom(
        Handle->Native,
        reinterpret_cast<char*>(Buffer.data()),
#if defined(_WIN32)
        static_cast<i32>(Buffer.size()),
#else
        Buffer.size(),
#endif
        0,
        reinterpret_cast<sockaddr*>(&From),
        &FromSize
    );
    if (Received < 0) {
        return std::nullopt;
    }
    return NetPacket{
        .From = FromSocketAddress(From),
        .Bytes = std::vector<u8>(Buffer.begin(), Buffer.begin() + Received),
    };
}

std::string UdpTransport::DescribeAddress(const NetAddress& Address) const {
    return std::format(
        "{}.{}.{}.{}:{}",
        Address.Bytes[0],
        Address.Bytes[1],
        Address.Bytes[2],
        Address.Bytes[3],
        PortOf(Address)
    );
}

core::Result<NetAddress> UdpTransport::ParseAddress(std::string_view Text) {
    const usize Colon = Text.find(':');
    const std::optional<std::array<u8, 4>> Ip = ParseIp(Text.substr(0, Colon));
    const std::optional<u16> Port =
        Colon == std::string_view::npos ? DefaultNetPort : ParseNumber<u16>(Text.substr(Colon + 1u));
    if (!Ip || !Port || *Port == 0u) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' is not an address such as 192.168.0.5 or 192.168.0.5:{}", Text, DefaultNetPort)
        );
    }
    return MakeAddress(*Ip, *Port);
}

}  // namespace plana::net
