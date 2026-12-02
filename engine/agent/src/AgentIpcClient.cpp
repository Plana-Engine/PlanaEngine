#include "plana/agent/AgentIpcClient.h"

#include <cstdio>
#include <filesystem>
#include <format>
#include <mutex>
#include <vector>

#include "plana/agent/AgentAuth.h"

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
using NativeClientSocket = int;
constexpr NativeClientSocket InvalidClientSocket = -1;
#endif

namespace plana::agent {

namespace {

#if defined(_WIN32)
std::mutex ClientWsaMutex;
u32 ClientWsaRefs = 0;

bool AcquireClientWsa() {
    std::scoped_lock Lock(ClientWsaMutex);
    if (ClientWsaRefs == 0) {
        WSADATA WsaData{};
        if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0) {
            return false;
        }
    }
    ++ClientWsaRefs;
    return true;
}

void ReleaseClientWsa() {
    std::scoped_lock Lock(ClientWsaMutex);
    if (ClientWsaRefs > 0) {
        --ClientWsaRefs;
        if (ClientWsaRefs == 0) {
            (void)WSACleanup();
        }
    }
}
#else
bool AcquireClientWsa() {
    return true;
}
void ReleaseClientWsa() {}
#endif

void CloseClientSocket(NativeClientSocket& Sock) noexcept {
    if (Sock == InvalidClientSocket) {
        return;
    }
#if defined(_WIN32)
    (void)shutdown(Sock, SD_BOTH);
    (void)closesocket(Sock);
#else
    (void)shutdown(Sock, SHUT_RDWR);
    (void)close(Sock);
#endif
    Sock = InvalidClientSocket;
}

}  // namespace

struct AgentIpcClient::ImplState {
    NativeClientSocket Sock = InvalidClientSocket;
    std::string RecvBuffer;
    u64 NextRequestId = 1;
    bool WsaAcquired = false;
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
            AgentTokenEnvVar,
            (Impl->TokenDirectory.empty() ? GetDefaultAgentTokenDirectory()
                                          : std::filesystem::path(Impl->TokenDirectory))
                .string()
        );
        return false;
    }
    nlohmann::json Response;
    std::string Error;
    const bool Sent = Call(AgentAuthMethod, nlohmann::json{{"token", Token}}, Response, Error);
    const bool Accepted = Sent && Response.is_object() && Response.contains("result") &&
        Response["result"].is_object() && Response["result"].value("authenticated", false);
    if (!Accepted) {
        Disconnect();
        Impl->LastError = Sent && Response.contains("error")
            ? std::format("agent authentication rejected: {}", Response["error"].dump())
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

    if (!AcquireClientWsa()) {
        return false;
    }
    Impl->WsaAcquired = true;

    Impl->Sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Impl->Sock == InvalidClientSocket) {
        Disconnect();
        return false;
    }

    sockaddr_in ServerAddr{};
    ServerAddr.sin_family = AF_INET;
    ServerAddr.sin_port = htons(Port);
    const std::string HostStr(Host);
    if (inet_pton(AF_INET, HostStr.c_str(), &ServerAddr.sin_addr) != 1) {
        Disconnect();
        return false;
    }

    if (connect(Impl->Sock, reinterpret_cast<const sockaddr*>(&ServerAddr), sizeof(ServerAddr)) != 0) {
        Disconnect();
        Impl->LastError = std::format("could not connect to {}:{}", Host, Port);
        return false;
    }

#if defined(_WIN32)
    const DWORD RecvTimeoutMs = 30000;
    (void)setsockopt(
        Impl->Sock,
        SOL_SOCKET,
        SO_RCVTIMEO,
        reinterpret_cast<const char*>(&RecvTimeoutMs),
        sizeof(RecvTimeoutMs)
    );
#else
    timeval RecvTimeout{};
    RecvTimeout.tv_sec = 30;
    RecvTimeout.tv_usec = 0;
    (void)setsockopt(Impl->Sock, SOL_SOCKET, SO_RCVTIMEO, &RecvTimeout, sizeof(RecvTimeout));
#endif

    Impl->RecvBuffer.clear();
    return true;
}

void AgentIpcClient::Disconnect() {
    if (!Impl) {
        return;
    }
    CloseClientSocket(Impl->Sock);
    Impl->RecvBuffer.clear();
    if (Impl->WsaAcquired) {
        ReleaseClientWsa();
        Impl->WsaAcquired = false;
    }
}

bool AgentIpcClient::IsConnected() const noexcept {
    return Impl && Impl->Sock != InvalidClientSocket;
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
        const nlohmann::json OutParsed = nlohmann::json::parse(RequestJsonLine, nullptr, false);
        if (!OutParsed.is_discarded()) {
            if (OutParsed.is_object() && OutParsed.contains("method") && OutParsed["method"].is_string() &&
                !OutParsed.contains("id")) {
                ExpectResponse = false;
            } else if (OutParsed.is_array() && !OutParsed.empty()) {
                bool AllNotifications = true;
                for (const nlohmann::json& Elem : OutParsed) {
                    if (!Elem.is_object() || !Elem.contains("method") || !Elem["method"].is_string() ||
                        Elem.contains("id")) {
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
        const usize Rem = WirePayload.size() - TotalSent;
#if defined(_WIN32)
        const int Sent = send(Impl->Sock, WirePayload.data() + TotalSent, static_cast<int>(Rem), 0);
#else
        const ssize_t Sent = send(Impl->Sock, WirePayload.data() + TotalSent, Rem, MSG_NOSIGNAL);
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
        const usize NewlinePos = Impl->RecvBuffer.find('\n');
        if (NewlinePos != std::string::npos) {
            OutResponseJson = Impl->RecvBuffer.substr(0, NewlinePos);
            if (!OutResponseJson.empty() && OutResponseJson.back() == '\r') {
                OutResponseJson.pop_back();
            }
            Impl->RecvBuffer.erase(0, NewlinePos + 1);
            return true;
        }

#if defined(_WIN32)
        const int BytesRead = recv(Impl->Sock, Chunk.data(), static_cast<int>(Chunk.size()), 0);
#else
        const ssize_t BytesRead = recv(Impl->Sock, Chunk.data(), Chunk.size(), 0);
#endif
        if (BytesRead <= 0) {
            OutError = "connection closed while waiting for JSON-RPC response";
            Disconnect();
            return false;
        }
        Impl->RecvBuffer.append(Chunk.data(), static_cast<usize>(BytesRead));
    }
}

bool AgentIpcClient::Call(
    std::string_view Method,
    const nlohmann::json& Params,
    nlohmann::json& OutResponse,
    std::string& OutError
) {
    const u64 Id = Impl->NextRequestId++;
    const nlohmann::json Req{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"method", std::string(Method)},
        {"params", Params},
    };

    std::string RawResp;
    if (!SendRawRequest(Req.dump(), RawResp, OutError)) {
        return false;
    }

    OutResponse = nlohmann::json::parse(RawResp, nullptr, false);
    if (OutResponse.is_discarded()) {
        OutError = std::format("received malformed JSON from IPC server: {}", RawResp);
        return false;
    }
    return true;
}

}  // namespace plana::agent
