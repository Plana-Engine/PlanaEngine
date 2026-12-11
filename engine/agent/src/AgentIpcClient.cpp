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
    return Authenticate(Token);
}

bool AgentIpcClient::ConnectToRunningEngine() {
    const std::filesystem::path Directory =
        Impl->TokenDirectory.empty() ? GetDefaultAgentTokenDirectory() : std::filesystem::path(Impl->TokenDirectory);
    // Each engine's own token file, never --agent-token or PLANA_AGENT_TOKEN: those name one engine, not every one.
    for (const u16 Port : ListAnnouncedAgentPorts(Directory)) {
        const std::filesystem::path TokenPath = GetAgentTokenFilePath(Directory, Port);
        const std::string Token = ReadAgentTokenFile(TokenPath);
        if (Token.empty()) {
            continue;
        }
        if (!ConnectUnauthenticated(Port)) {
            // Nothing listens: a crashed engine left the file (a server writes it only once it listens). Removing it
            // spares the next search the refused connection, which takes about a second on Windows.
            std::error_code RemoveError;
            std::filesystem::remove(TokenPath, RemoveError);
            continue;
        }
        if (Authenticate(Token)) {
            return true;
        }
    }
    Impl->LastError = std::format(
        "no running PlanaEngine: open the engine or a game in a window (plana --window, --devtools or the launcher), "
        "then call again (running engines announce themselves in {})",
        Directory.string()
    );
    return false;
}

bool AgentIpcClient::Authenticate(std::string_view Token) {
    const core::Result<core::Json> Answer = Call(AgentAuthMethod, core::Json{{"token", Token}});
    const bool Sent = Answer.has_value();
    const core::Json Response = Sent ? *Answer : core::Json();
    const bool Accepted = Sent && Response.IsObject() && Response.Contains("result") && Response["result"].IsObject() &&
        Response["result"]["authenticated"].AsBool().value_or(false);
    if (!Accepted) {
        Disconnect();
        Impl->LastError = Sent && Response.Contains("error")
            ? std::format("agent authentication rejected: {}", core::ToCompactJsonText(Response["error"]))
            : std::format("agent authentication failed: {}", Answer.error().Message);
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

core::Result<std::string> AgentIpcClient::SendRawRequest(std::string_view RequestJsonLine) {
    if (!IsConnected()) {
        return core::Fail(core::ErrorCode::Refused, "AgentIpcClient is not connected");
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
            Disconnect();
            return core::Fail(core::ErrorCode::IoFailed, "socket send failed");
        }
        TotalSent += static_cast<usize>(Sent);
    }

    if (!ExpectResponse) {
        return std::string();
    }

    std::vector<char> Chunk(4096);
    while (true) {
        const usize NewlinePosition = Impl->ReceiveBuffer.find('\n');
        if (NewlinePosition != std::string::npos) {
            std::string ResponseLine = Impl->ReceiveBuffer.substr(0, NewlinePosition);
            if (!ResponseLine.empty() && ResponseLine.back() == '\r') {
                ResponseLine.pop_back();
            }
            Impl->ReceiveBuffer.erase(0, NewlinePosition + 1);
            return ResponseLine;
        }

#if defined(_WIN32)
        const i32 BytesRead = recv(Impl->Socket, Chunk.data(), static_cast<i32>(Chunk.size()), 0);
#else
        const ssize_t BytesRead = recv(Impl->Socket, Chunk.data(), Chunk.size(), 0);
#endif
        if (BytesRead <= 0) {
            Disconnect();
            return core::Fail(core::ErrorCode::IoFailed, "connection closed while waiting for JSON-RPC response");
        }
        Impl->ReceiveBuffer.append(Chunk.data(), static_cast<usize>(BytesRead));
    }
}

core::Result<core::Json> AgentIpcClient::Call(std::string_view Method, const core::Json& Params) {
    const u64 Id = Impl->NextRequestId++;
    const core::Json Request{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"method", std::string(Method)},
        {"params", Params},
    };

    core::Result<std::string> RawResponse = SendRawRequest(core::ToCompactJsonText(Request));
    if (!RawResponse) {
        return core::Fail(std::move(RawResponse).error());
    }

    std::optional<core::Json> ParsedResponse = core::Json::Parse(*RawResponse);
    if (!ParsedResponse) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("received malformed JSON from IPC server: {}", *RawResponse)
        );
    }
    return *std::move(ParsedResponse);
}

}  // namespace plana::agent
