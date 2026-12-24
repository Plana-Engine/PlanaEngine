#pragma once

#include <chrono>
#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

// SOCKET on Windows, a file descriptor elsewhere.
#if defined(_WIN32)
using NativeSocket = usize;
inline constexpr NativeSocket InvalidSocket = ~usize{0};
#else
using NativeSocket = i32;
inline constexpr NativeSocket InvalidSocket = -1;
#endif

struct ListeningSocket {
    NativeSocket Socket = InvalidSocket;
    u16 Port = 0;
};

// Port 0 takes any free port. Only programs on this machine can connect.
[[nodiscard]] core::Result<ListeningSocket> ListenOnLoopback(u16 Port);
[[nodiscard]] core::Result<NativeSocket> ConnectToHost(std::string_view Ipv4Host, u16 Port);

// Waits for a connection. InvalidSocket when StopListening was called or the connection was already gone.
[[nodiscard]] NativeSocket AcceptConnection(NativeSocket Listener);
// Makes a waiting AcceptConnection return.
void StopListening(NativeSocket& Listener) noexcept;
void CloseSocket(NativeSocket& Socket) noexcept;

void SetSendTimeout(NativeSocket Socket, std::chrono::milliseconds Timeout) noexcept;
void SetReceiveTimeout(NativeSocket Socket, std::chrono::milliseconds Timeout) noexcept;

enum class SocketWait : u8 {
    Readable,
    TimedOut,
    Failed,
};

[[nodiscard]] SocketWait WaitReadable(NativeSocket Socket, std::chrono::milliseconds Timeout) noexcept;

[[nodiscard]] bool SendAllBytes(NativeSocket Socket, std::string_view Bytes) noexcept;
// Appends what has arrived, waiting for the first byte. False when the connection has ended or timed out.
[[nodiscard]] bool ReceiveSomeBytes(NativeSocket Socket, std::string& Buffer);

}  // namespace plana::agent
