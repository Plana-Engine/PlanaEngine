#include "Socket.h"

#include <array>
#include <format>

#include "plana/core/Log.h"

#if defined(_WIN32)
#include <WS2tcpip.h>
#include <WinSock2.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace plana::agent {

namespace {

constexpr i32 WaitingConnections = 16;

#if defined(_WIN32)
using AddressLength = i32;

// Windows ends its socket use by itself when the process ends.
[[nodiscard]] core::Result<void> InitializeSockets() {
    static const i32 StartError = [] {
        WSADATA Data{};
        return WSAStartup(MAKEWORD(2, 2), &Data);
    }();
    if (StartError != 0) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("WSAStartup failed with error {}", StartError));
    }
    return {};
}
#else
using AddressLength = socklen_t;

[[nodiscard]] core::Result<void> InitializeSockets() {
    return {};
}
#endif

// A program this engine starts (another Editor, a rebuild) would otherwise hold the port and the connections after this
// engine ends. Windows passes on only the handles a start names.
void DisableHandleInheritance([[maybe_unused]] NativeSocket Socket) {
#if !defined(_WIN32)
    if (fcntl(Socket, F_SETFD, FD_CLOEXEC) == -1) {
        PLANA_LOG_WARN("Programs started by this engine will keep its agent connection open: FD_CLOEXEC was refused");
    }
#endif
}

void SetTimeoutOption(NativeSocket Socket, i32 Option, std::chrono::milliseconds Timeout) noexcept {
#if defined(_WIN32)
    const auto Value = static_cast<DWORD>(Timeout.count());
    setsockopt(Socket, SOL_SOCKET, Option, reinterpret_cast<const char*>(&Value), sizeof(Value));
#else
    const timeval Value{
        .tv_sec = static_cast<time_t>(Timeout.count() / 1000),
        .tv_usec = static_cast<suseconds_t>((Timeout.count() % 1000) * 1000),
    };
    setsockopt(Socket, SOL_SOCKET, Option, &Value, sizeof(Value));
#endif
}

}  // namespace

core::Result<ListeningSocket> ListenOnLoopback(u16 Port) {
    if (core::Result<void> Started = InitializeSockets(); !Started) {
        return core::Fail(std::move(Started).error());
    }
    NativeSocket Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Socket == InvalidSocket) {
        return core::Fail(core::ErrorCode::IoFailed, "the listening socket could not be created");
    }
    DisableHandleInheritance(Socket);

#if !defined(_WIN32)
    if (Port != 0) {
        const i32 ReuseOption = 1;
        setsockopt(Socket, SOL_SOCKET, SO_REUSEADDR, &ReuseOption, sizeof(ReuseOption));
    }
#endif

    sockaddr_in Address{};
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Address.sin_port = htons(Port);
    if (bind(Socket, reinterpret_cast<const sockaddr*>(&Address), sizeof(Address)) != 0) {
        CloseSocket(Socket);
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("127.0.0.1:{} cannot be bound (another process may hold it)", Port)
        );
    }

    AddressLength Length = sizeof(Address);
    if (getsockname(Socket, reinterpret_cast<sockaddr*>(&Address), &Length) != 0 ||
        listen(Socket, WaitingConnections) != 0) {
        CloseSocket(Socket);
        return core::Fail(core::ErrorCode::IoFailed, std::format("127.0.0.1:{} cannot listen", Port));
    }
    return ListeningSocket{.Socket = Socket, .Port = ntohs(Address.sin_port)};
}

core::Result<NativeSocket> ConnectToHost(std::string_view Ipv4Host, u16 Port) {
    if (Port == 0) {
        return core::Fail(core::ErrorCode::InvalidData, "port 0 is not a valid agent port");
    }
    sockaddr_in Address{};
    Address.sin_family = AF_INET;
    Address.sin_port = htons(Port);
    if (inet_pton(AF_INET, std::string(Ipv4Host).c_str(), &Address.sin_addr) != 1) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not an IPv4 address", Ipv4Host));
    }
    if (core::Result<void> Started = InitializeSockets(); !Started) {
        return core::Fail(std::move(Started).error());
    }

    NativeSocket Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Socket == InvalidSocket || connect(Socket, reinterpret_cast<const sockaddr*>(&Address), sizeof(Address)) != 0) {
        CloseSocket(Socket);
        return core::Fail(core::ErrorCode::IoFailed, std::format("could not connect to {}:{}", Ipv4Host, Port));
    }
    return Socket;
}

NativeSocket AcceptConnection(NativeSocket Listener) {
    const NativeSocket Accepted = accept(Listener, nullptr, nullptr);
    if (Accepted != InvalidSocket) {
        DisableHandleInheritance(Accepted);
    }
    return Accepted;
}

void StopListening(NativeSocket& Listener) noexcept {
#if defined(_WIN32)
    CloseSocket(Listener);
#else
    shutdown(Listener, SHUT_RDWR);
#endif
}

void CloseSocket(NativeSocket& Socket) noexcept {
    if (Socket == InvalidSocket) {
        return;
    }
#if defined(_WIN32)
    shutdown(Socket, SD_BOTH);
    closesocket(Socket);
#else
    shutdown(Socket, SHUT_RDWR);
    close(Socket);
#endif
    Socket = InvalidSocket;
}

void SetSendTimeout(NativeSocket Socket, std::chrono::milliseconds Timeout) noexcept {
    SetTimeoutOption(Socket, SO_SNDTIMEO, Timeout);
}

void SetReceiveTimeout(NativeSocket Socket, std::chrono::milliseconds Timeout) noexcept {
    SetTimeoutOption(Socket, SO_RCVTIMEO, Timeout);
}

SocketWait WaitReadable(NativeSocket Socket, std::chrono::milliseconds Timeout) noexcept {
#if defined(_WIN32)
    WSAPOLLFD Entry{.fd = Socket, .events = POLLRDNORM, .revents = 0};
    const i32 Ready = WSAPoll(&Entry, 1, static_cast<INT>(Timeout.count()));
#else
    pollfd Entry{.fd = Socket, .events = POLLIN, .revents = 0};
    const i32 Ready = poll(&Entry, 1, static_cast<i32>(Timeout.count()));
#endif
    if (Ready < 0) {
        return SocketWait::Failed;
    }
    return Ready == 0 ? SocketWait::TimedOut : SocketWait::Readable;
}

bool SendAllBytes(NativeSocket Socket, std::string_view Bytes) noexcept {
    while (!Bytes.empty()) {
#if defined(_WIN32)
        const i32 Sent = send(Socket, Bytes.data(), static_cast<i32>(Bytes.size()), 0);
#else
        const ssize_t Sent = send(Socket, Bytes.data(), Bytes.size(), MSG_NOSIGNAL);
#endif
        if (Sent <= 0) {
            return false;
        }
        Bytes.remove_prefix(static_cast<usize>(Sent));
    }
    return true;
}

bool ReceiveSomeBytes(NativeSocket Socket, std::string& Buffer) {
    std::array<char, 4096> Chunk{};
#if defined(_WIN32)
    const i32 Received = recv(Socket, Chunk.data(), static_cast<i32>(Chunk.size()), 0);
#else
    const ssize_t Received = recv(Socket, Chunk.data(), Chunk.size(), 0);
#endif
    if (Received <= 0) {
        return false;
    }
    Buffer.append(Chunk.data(), static_cast<usize>(Received));
    return true;
}

}  // namespace plana::agent
