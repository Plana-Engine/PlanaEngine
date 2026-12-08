#include "plana/agent/AgentIpcClient.h"

#include <cstdio>
#include <filesystem>
#include <format>
#include <vector>

#include "SocketSubsystem.h"
#include "plana/agent/AgentAuth.h"
#include "plana/core/CanonicalJson.h"

#if defined(_WIN32)
#include <WS2tcpip.h>
#include <WinSock2.h>
using NativeClientSocket = SOCKET;
constexpr NativeClientSocket InvalidClientSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using NativeClientSocket = plana::i32;
constexpr NativeClientSocket InvalidClientSocket = -1;
#endif

namespace plana::agent {

namespace {

void CloseClientSocket(NativeClientSocket& Socket) noexcept {
    if (Socket == InvalidClientSocket) {
        return;
    }
#if defined(_WIN32)
    (void)shutdown(Socket, SD_BOTH);
    (void)closesocket(Socket);
#else
    (void)shutdown(Socket, SHUT_RDWR);
    (void)close(Socket);
#endif
    Socket = InvalidClientSocket;
}

}  // namespace

struct AgentIpcClient::ImplState {
    NativeClientSocket Socket = InvalidClientSocket;
    std::string ReceiveBuffer;
    u64 NextRequestId = 1;
    bool SocketSubsystemAcquired = false;
    std::string ExplicitToken;
    std::string TokenDirectory;
    std::string LastError;
};

AgentIpcClient::AgentIpcClient()
    : Impl(std::make_unique<ImplState>()) {}

AgentIpcClient::~AgentIpcClient() {
    try {
        Disconnect();
    } catch (...) {
        std::fputs("[ERROR][AgentIpcClient] Exception during destructor Disconnect\n", stderr);
    }
}

void AgentIpcClient::SetAuthToken(std::string Token) {
    Impl->ExplicitToken = std::move(Token);
}

void AgentIpcClient::SetTokenDirectory(std::string Directory) {
    Impl->TokenDirectory = std::move(Directory);
}

const std::string& AgentIpcClient::GetLastError() const noexcept {
    return Impl->LastError;
}

bool AgentIpcClient::Connect(u16 Port, std::string_view Host) {
    if (!ConnectUnauthenticated(Port, Host)) {
        return false;
    }
    const std::string Token = ResolveClientAgentToken(Impl->ExplicitToken, Impl->TokenDirectory, Port);
    if (Token.empty()) {
        Disconnect();
        Impl->LastError = std::format(
            "no agent token for port {}: pass --agent-token, set {}, or run on the machine and account that "
            "started the engine (token file in {})",
            Port,
            AgentTokenEnvironmentVar,
            (Impl->TokenDirectory.empty() ? GetDefaultAgentTokenDirectory()
                                          : std::filesystem::path(Impl->TokenDirectory))
                .string()
        );
        return false;
    }
    core::Json Response;
    std::string Error;
    const bool Sent = Call(AgentAuthMethod, core::Json{{"token", Token}}, Response, Error);
    const bool Accepted = Sent && Response.IsObject() && Response.Contains("result") &&
        Response["result"].IsObject() && Response["result"]["authenticated"].AsBool().value_or(false);
    if (!Accepted) {
        Disconnect();
        Impl->LastError = Sent && Response.Contains("error")
            ? std::format("agent authentication rejected: {}", core::ToCompactJsonText(Response["error"]))
            : std::format("agent authentication failed: {}", Error);
        return false;
    }
    return true;
}

bool AgentIpcClient::ConnectUnauthenticated(u16 Port, std::string_view Host) {
    Disconnect();
    Impl->LastError.clear();
    if (Port == 0) {
        Impl->LastError = "port 0 is not a valid agent port";
        return false;
    }

    if (!AcquireSocketSubsystem()) {
        return false;
    }
    Impl->SocketSubsystemAcquired = true;

    Impl->Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Impl->Socket == InvalidClientSocket) {
        Disconnect();
        return false;
    }

    sockaddr_in ServerAddress{};
    ServerAddress.sin_family = AF_INET;
    ServerAddress.sin_port = htons(Port);
    const std::string HostString(Host);
    if (inet_pton(AF_INET, HostString.c_str(), &ServerAddress.sin_addr) != 1) {
        Disconnect();
        return false;
    }

    if (connect(Impl->Socket, reinterpret_cast<const sockaddr*>(&ServerAddress), sizeof(ServerAddress)) != 0) {
        Disconnect();
        Impl->LastError = std::format("could not connect to {}:{}", Host, Port);
        return false;
    }

#if defined(_WIN32)
    const DWORD ReceiveTimeoutMs = 30000;
    (void)setsockopt(
        Impl->Socket,
        SOL_SOCKET,
        SO_RCVTIMEO,
        reinterpret_cast<const char*>(&ReceiveTimeoutMs),
        sizeof(ReceiveTimeoutMs)
    );
#else
    timeval ReceiveTimeout{};
    ReceiveTimeout.tv_sec = 30;
    ReceiveTimeout.tv_usec = 0;
    (void)setsockopt(Impl->Socket, SOL_SOCKET, SO_RCVTIMEO, &ReceiveTimeout, sizeof(ReceiveTimeout));
#endif

    Impl->ReceiveBuffer.clear();
    return true;
}

void AgentIpcClient::Disconnect() {
    if (!Impl) {
        return;
    }
    CloseClientSocket(Impl->Socket);
    Impl->ReceiveBuffer.clear();
    if (Impl->SocketSubsystemAcquired) {
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
    }
}

bool AgentIpcClient::IsConnected() const noexcept {
    return Impl && Impl->Socket != InvalidClientSocket;
}

bool AgentIpcClient::SendRawRequest(
    std::string_view RequestJsonLine,
    std::string& OutResponseJson,
    std::string& OutError
) {
    OutResponseJson.clear();
    if (!IsConnected()) {
        OutError = "AgentIpcClient is not connected";
        return false;
    }

    std::string WirePayload(RequestJsonLine);
    while (!WirePayload.empty() && (WirePayload.back() == '\r' || WirePayload.back() == '\n')) {
        WirePayload.pop_back();
    }
    WirePayload.push_back('\n');

    // Per JSON-RPC 2.0, valid Notifications (object without "id", or non-empty batch of
    // notifications) produce no response line from the server.
    bool ExpectResponse = true;
    {
        const std::optional<core::Json> MaybeParsed = core::Json::Parse(RequestJsonLine);
        if (MaybeParsed) {
            const core::Json& OutParsed = *MaybeParsed;
            if (OutParsed.IsObject() && OutParsed.Contains("method") && OutParsed["method"].IsString() &&
                !OutParsed.Contains("id")) {
                ExpectResponse = false;
            } else if (OutParsed.IsArray() && !OutParsed.IsEmpty()) {
                bool AllNotifications = true;
                for (const core::Json& Element : OutParsed.Elements()) {
                    if (!Element.IsObject() || !Element.Contains("method") || !Element["method"].IsString() ||
                        Element.Contains("id")) {
                        AllNotifications = false;
                        break;
                    }
                }
                if (AllNotifications) {
                    ExpectResponse = false;
                }
            }
        }
    }

    usize TotalSent = 0;
    while (TotalSent < WirePayload.size()) {
        const usize Remaining = WirePayload.size() - TotalSent;
#if defined(_WIN32)
        const i32 Sent = send(Impl->Socket, WirePayload.data() + TotalSent, static_cast<i32>(Remaining), 0);
#else
        const ssize_t Sent = send(Impl->Socket, WirePayload.data() + TotalSent, Remaining, MSG_NOSIGNAL);
#endif
        if (Sent <= 0) {
            OutError = "socket send failed";
            Disconnect();
            return false;
        }
        TotalSent += static_cast<usize>(Sent);
    }

    if (!ExpectResponse) {
        return true;
    }

    std::vector<char> Chunk(4096);
    while (true) {
        const usize NewlinePosition = Impl->ReceiveBuffer.find('\n');
        if (NewlinePosition != std::string::npos) {
            OutResponseJson = Impl->ReceiveBuffer.substr(0, NewlinePosition);
            if (!OutResponseJson.empty() && OutResponseJson.back() == '\r') {
                OutResponseJson.pop_back();
            }
            Impl->ReceiveBuffer.erase(0, NewlinePosition + 1);
            return true;
        }

#if defined(_WIN32)
        const i32 BytesRead = recv(Impl->Socket, Chunk.data(), static_cast<i32>(Chunk.size()), 0);
#else
        const ssize_t BytesRead = recv(Impl->Socket, Chunk.data(), Chunk.size(), 0);
#endif
        if (BytesRead <= 0) {
            OutError = "connection closed while waiting for JSON-RPC response";
            Disconnect();
            return false;
        }
        Impl->ReceiveBuffer.append(Chunk.data(), static_cast<usize>(BytesRead));
    }
}

bool AgentIpcClient::Call(
    std::string_view Method,
    const core::Json& Params,
    core::Json& OutResponse,
    std::string& OutError
) {
    const u64 Id = Impl->NextRequestId++;
    const core::Json Request{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"method", std::string(Method)},
        {"params", Params},
    };

    std::string RawResponse;
    if (!SendRawRequest(core::ToCompactJsonText(Request), RawResponse, OutError)) {
        return false;
    }

    std::optional<core::Json> ParsedResponse = core::Json::Parse(RawResponse);
    if (!ParsedResponse) {
        OutError = std::format("received malformed JSON from IPC server: {}", RawResponse);
        return false;
    }
    OutResponse = std::move(*ParsedResponse);
    return true;
}

}  // namespace plana::agent
