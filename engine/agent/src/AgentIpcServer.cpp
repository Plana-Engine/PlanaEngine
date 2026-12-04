#include "plana/agent/AgentIpcServer.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <future>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "plana/agent/AgentAuth.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"

#if defined(_WIN32)
#include <WS2tcpip.h>
#include <WinSock2.h>
using NativeSocket = SOCKET;
constexpr NativeSocket InvalidNativeSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using NativeSocket = int;
constexpr NativeSocket InvalidNativeSocket = -1;
#endif

namespace plana::agent {

namespace {

#if defined(_WIN32)
std::mutex WsaInitMutex;
u32 WsaRefCount = 0;

bool AcquireSocketSubsystem() {
    std::scoped_lock Lock(WsaInitMutex);
    if (WsaRefCount == 0) {
        WSADATA WsaData{};
        if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0) {
            return false;
        }
    }
    ++WsaRefCount;
    return true;
}

void ReleaseSocketSubsystem() {
    std::scoped_lock Lock(WsaInitMutex);
    if (WsaRefCount > 0) {
        --WsaRefCount;
        if (WsaRefCount == 0) {
            (void)WSACleanup();
        }
    }
}
#else
bool AcquireSocketSubsystem() {
    return true;
}
void ReleaseSocketSubsystem() {}
#endif

void ShutdownAndCloseSocket(NativeSocket& Sock) noexcept {
    if (Sock == InvalidNativeSocket) {
        return;
    }
#if defined(_WIN32)
    (void)shutdown(Sock, SD_BOTH);
    (void)closesocket(Sock);
#else
    (void)shutdown(Sock, SHUT_RDWR);
    (void)close(Sock);
#endif
    Sock = InvalidNativeSocket;
}

bool SendAllBytes(NativeSocket Sock, const char* Data, usize TotalBytes) {
    usize SentTotal = 0;
    while (SentTotal < TotalBytes) {
        const usize Remaining = TotalBytes - SentTotal;
#if defined(_WIN32)
        const int Sent = send(Sock, Data + SentTotal, static_cast<int>(Remaining), 0);
#else
        const ssize_t Sent = send(Sock, Data + SentTotal, Remaining, MSG_NOSIGNAL);
#endif
        if (Sent <= 0) {
            return false;
        }
        SentTotal += static_cast<usize>(Sent);
    }
    return true;
}

// Reads either a Content-Length framed message OR a newline-delimited JSON message from Buffer.
bool ExtractNextFramedMessage(std::string& Buffer, std::string& OutPayload, bool& OutUsedHeaders) {
    // Strip leading CR/LF keep-alive whitespace before message start.
    while (!Buffer.empty() && (Buffer.front() == '\r' || Buffer.front() == '\n')) {
        Buffer.erase(Buffer.begin());
    }
    if (Buffer.empty()) {
        return false;
    }

    if (Buffer.starts_with("Content-Length:") || Buffer.starts_with("content-length:") ||
        Buffer.starts_with("Content-Type:") || Buffer.starts_with("content-type:")) {
        const usize HeaderEnd = Buffer.find("\r\n\r\n");
        if (HeaderEnd == std::string::npos) {
            return false;
        }
        const std::string_view HeaderBlock(Buffer.data(), HeaderEnd);
        usize LenKeyPos = HeaderBlock.find("Content-Length:");
        if (LenKeyPos == std::string_view::npos) {
            LenKeyPos = HeaderBlock.find("content-length:");
        }
        if (LenKeyPos == std::string_view::npos) {
            Buffer.erase(0, HeaderEnd + 4);
            return false;
        }
        const usize ColonPos = HeaderBlock.find(':', LenKeyPos);
        std::string_view LenText = HeaderBlock.substr(ColonPos + 1);
        while (!LenText.empty() && (LenText.front() == ' ' || LenText.front() == '\t')) {
            LenText.remove_prefix(1);
        }
        const usize CrPos = LenText.find_first_of("\r\n");
        if (CrPos != std::string_view::npos) {
            LenText = LenText.substr(0, CrPos);
        }

        constexpr usize MaxFrameBytes = 64ULL * 1024ULL * 1024ULL;
        usize ContentLen = 0;
        const auto [Ptr, Ec] = std::from_chars(LenText.data(), LenText.data() + LenText.size(), ContentLen);
        if (Ec != std::errc{} || ContentLen > MaxFrameBytes) {
            Buffer.erase(0, HeaderEnd + 4);
            return false;
        }

        const usize TotalFrameLen = HeaderEnd + 4 + ContentLen;
        if (Buffer.size() < TotalFrameLen) {
            return false;
        }

        OutPayload = Buffer.substr(HeaderEnd + 4, ContentLen);
        OutUsedHeaders = true;
        Buffer.erase(0, TotalFrameLen);
        return true;
    }

    const usize NewlinePos = Buffer.find('\n');
    if (NewlinePos == std::string::npos) {
        return false;
    }

    OutPayload = Buffer.substr(0, NewlinePos);
    if (!OutPayload.empty() && OutPayload.back() == '\r') {
        OutPayload.pop_back();
    }
    OutUsedHeaders = false;
    Buffer.erase(0, NewlinePos + 1);
    return !OutPayload.empty();
}

constexpr int RpcAuthError = -32001;

std::string MakeAuthErrorResponse(const nlohmann::json& Id, std::string_view Message) {
    return nlohmann::json{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"error", {{"code", RpcAuthError}, {"message", Message}}},
    }
        .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

enum class AuthOutcome : u8 {
    Accepted,
    Rejected,
};

// Checks the first message of a connection: it must be a JSON-RPC `agent.auth` request carrying the token.
// Fills OutResponse with the reply to send (also on rejection, when the request was valid JSON-RPC).
AuthOutcome CheckAuthRequest(std::string_view Payload, std::string_view ExpectedToken, std::string& OutResponse) {
    const nlohmann::json Request = nlohmann::json::parse(Payload, nullptr, false);
    if (Request.is_discarded() || !Request.is_object()) {
        OutResponse.clear();
        return AuthOutcome::Rejected;
    }
    const nlohmann::json Id = Request.contains("id") ? Request["id"] : nlohmann::json(nullptr);
    const bool IsAuthCall = Request.contains("method") && Request["method"].is_string() &&
        Request["method"].get_ref<const std::string&>() == AgentAuthMethod;
    if (!IsAuthCall) {
        OutResponse = MakeAuthErrorResponse(Id, "authentication required: send agent.auth with the token first");
        return AuthOutcome::Rejected;
    }
    const nlohmann::json* Params = Request.contains("params") ? &Request["params"] : nullptr;
    if (Params == nullptr || !Params->is_object() || !Params->contains("token") || !(*Params)["token"].is_string() ||
        !AgentTokensEqual(ExpectedToken, (*Params)["token"].get_ref<const std::string&>())) {
        OutResponse = MakeAuthErrorResponse(Id, "invalid agent token");
        return AuthOutcome::Rejected;
    }
    OutResponse =
        nlohmann::json{
            {"jsonrpc", "2.0"},
            {"id", Id},
            {"result", {{"authenticated", true}}},
        }
            .dump();
    return AuthOutcome::Accepted;
}

std::string FrameResponse(std::string_view Body, bool UsedHeaders) {
    if (UsedHeaders) {
        return "Content-Length: " + std::to_string(Body.size()) + "\r\n\r\n" + std::string(Body);
    }
    return std::string(Body) + "\n";
}

struct QueuedRpcItem {
    std::string RequestText;
    std::promise<std::string> ResponsePromise;
};

}  // namespace

struct AgentIpcServer::ImplState {
    runtime::Runtime& OwnerRuntime;
    AgentDispatcher Dispatcher;
    AgentIpcServerConfig Config{};

    std::atomic<bool> Running{false};
    u16 BoundPort = 0;
    std::string AuthToken;
    std::filesystem::path TokenFilePath;
    bool SocketSubsystemAcquired = false;
    u64 FrameHookId = 0;

    NativeSocket ListenSocket = InvalidNativeSocket;
    std::thread AcceptThread;

    struct ClientWorkerEntry {
        std::thread Worker;
        std::shared_ptr<std::atomic<bool>> Finished;
    };

    std::mutex ClientsMutex;
    std::vector<NativeSocket> ClientSockets;
    std::vector<ClientWorkerEntry> ClientThreads;

    mutable std::mutex QueueMutex;
    std::condition_variable QueueCv;
    std::deque<std::shared_ptr<QueuedRpcItem>> PendingQueue;
    std::atomic<u64> TotalConnectionsAccepted{0};
    std::atomic<u64> RejectedConnections{0};

    explicit ImplState(runtime::Runtime& InRuntime)
        : OwnerRuntime(InRuntime)
        , Dispatcher(InRuntime) {}

    void HandleClientConnection(NativeSocket ClientSock) {
        std::string RecvBuffer;
        RecvBuffer.reserve(4096);
        std::vector<char> Chunk(4096);
        bool Authenticated = false;

        while (Running.load(std::memory_order_acquire)) {
#if defined(_WIN32)
            const int BytesRead = recv(ClientSock, Chunk.data(), static_cast<int>(Chunk.size()), 0);
#else
            const ssize_t BytesRead = recv(ClientSock, Chunk.data(), Chunk.size(), 0);
#endif
            if (BytesRead <= 0) {
                break;
            }
            constexpr usize MaxRecvBufferBytes = 65ULL * 1024ULL * 1024ULL;
            if (RecvBuffer.size() + static_cast<usize>(BytesRead) > MaxRecvBufferBytes) {
                break;
            }
            RecvBuffer.append(Chunk.data(), static_cast<usize>(BytesRead));

            // A web page can POST to 127.0.0.1; drop HTTP before any line of it reaches the parser.
            if (!Authenticated && LooksLikeHttpRequest(RecvBuffer)) {
                RejectedConnections.fetch_add(1, std::memory_order_relaxed);
                break;
            }

            std::string Payload;
            bool UsedHeaders = false;
            bool CloseConnection = false;
            while (ExtractNextFramedMessage(RecvBuffer, Payload, UsedHeaders)) {
                if (!Authenticated) {
                    std::string AuthResponse;
                    const AuthOutcome Outcome = CheckAuthRequest(Payload, AuthToken, AuthResponse);
                    if (!AuthResponse.empty()) {
                        const std::string WireFrame = FrameResponse(AuthResponse, UsedHeaders);
                        if (!SendAllBytes(ClientSock, WireFrame.data(), WireFrame.size())) {
                            CloseConnection = true;
                            break;
                        }
                    }
                    if (Outcome != AuthOutcome::Accepted) {
                        RejectedConnections.fetch_add(1, std::memory_order_relaxed);
                        CloseConnection = true;
                        break;
                    }
                    Authenticated = true;
                    continue;
                }

                auto Item = std::make_shared<QueuedRpcItem>();
                Item->RequestText = std::move(Payload);
                std::future<std::string> RespFuture = Item->ResponsePromise.get_future();

                {
                    std::scoped_lock Lock(QueueMutex);
                    if (!Running.load(std::memory_order_acquire)) {
                        break;
                    }
                    PendingQueue.push_back(Item);
                }
                QueueCv.notify_all();

                const std::string ResponseBody = RespFuture.get();
                if (!ResponseBody.empty()) {
                    const std::string WireFrame = FrameResponse(ResponseBody, UsedHeaders);
                    if (!SendAllBytes(ClientSock, WireFrame.data(), WireFrame.size())) {
                        CloseConnection = true;
                        break;
                    }
                }
            }
            if (CloseConnection) {
                break;
            }
        }

        {
            std::scoped_lock Lock(ClientsMutex);
            auto Found = std::ranges::find(ClientSockets, ClientSock);
            if (Found != ClientSockets.end()) {
                *Found = InvalidNativeSocket;
            }
        }
        ShutdownAndCloseSocket(ClientSock);
    }

    void AcceptLoop() {
        while (Running.load(std::memory_order_acquire)) {
            sockaddr_in ClientAddr{};
#if defined(_WIN32)
            int AddrLen = sizeof(ClientAddr);
#else
            socklen_t AddrLen = sizeof(ClientAddr);
#endif
            const NativeSocket Accepted = accept(ListenSocket, reinterpret_cast<sockaddr*>(&ClientAddr), &AddrLen);
            if (Accepted == InvalidNativeSocket) {
                if (!Running.load(std::memory_order_acquire)) {
                    break;
                }
                continue;
            }

            {
                std::scoped_lock Lock(ClientsMutex);
                if (!Running.load(std::memory_order_acquire)) {
                    NativeSocket ToClose = Accepted;
                    ShutdownAndCloseSocket(ToClose);
                    break;
                }
                TotalConnectionsAccepted.fetch_add(1, std::memory_order_relaxed);
                std::erase_if(ClientThreads, [](ClientWorkerEntry& Entry) {
                    if (Entry.Finished->load(std::memory_order_acquire)) {
                        if (Entry.Worker.joinable()) {
                            Entry.Worker.join();
                        }
                        return true;
                    }
                    return false;
                });
                std::erase(ClientSockets, InvalidNativeSocket);

                auto DoneFlag = std::make_shared<std::atomic<bool>>(false);
                ClientSockets.push_back(Accepted);
                ClientThreads.push_back(
                    ClientWorkerEntry{
                        .Worker = std::thread([this, Accepted, DoneFlag]() {
                            HandleClientConnection(Accepted);
                            DoneFlag->store(true, std::memory_order_release);
                        }),
                        .Finished = DoneFlag,
                    }
                );
            }
        }
    }
};

AgentIpcServer::AgentIpcServer(runtime::Runtime& InRuntime)
    : Impl(std::make_unique<ImplState>(InRuntime)) {}

AgentIpcServer::~AgentIpcServer() {
    try {
        Stop();
    } catch (...) {
        std::fputs("[ERROR][AgentIpcServer] Exception during destructor Stop\n", stderr);
    }
}

bool AgentIpcServer::Start(const AgentIpcServerConfig& Config) {
    if (Impl->Running.load(std::memory_order_acquire)) {
        return true;
    }

    if (!AcquireSocketSubsystem()) {
        PLANA_LOG_ERROR("AgentIPC", "Failed to initialize OS socket subsystem");
        return false;
    }
    Impl->SocketSubsystemAcquired = true;
    Impl->Config = Config;

    const u16 RequestedPort = (Config.Port != 0) ? Config.Port : Impl->OwnerRuntime.GetConfig().AgentIpcPort;

    Impl->ListenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Impl->ListenSocket == InvalidNativeSocket) {
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
        PLANA_LOG_ERROR("AgentIPC", "socket() creation failed");
        return false;
    }

#if !defined(_WIN32)
    if (RequestedPort != 0) {
        const int ReuseOpt = 1;
        (void)setsockopt(Impl->ListenSocket, SOL_SOCKET, SO_REUSEADDR, &ReuseOpt, sizeof(ReuseOpt));
    }
#endif

    sockaddr_in BindAddr{};
    BindAddr.sin_family = AF_INET;
    BindAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    BindAddr.sin_port = htons(RequestedPort);

    if (bind(Impl->ListenSocket, reinterpret_cast<const sockaddr*>(&BindAddr), sizeof(BindAddr)) != 0) {
        ShutdownAndCloseSocket(Impl->ListenSocket);
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
        PLANA_LOG_ERROR("AgentIPC", "Failed to bind 127.0.0.1:{}", RequestedPort);
        return false;
    }

    sockaddr_in ActualAddr{};
#if defined(_WIN32)
    int ActualLen = sizeof(ActualAddr);
#else
    socklen_t ActualLen = sizeof(ActualAddr);
#endif
    if (getsockname(Impl->ListenSocket, reinterpret_cast<sockaddr*>(&ActualAddr), &ActualLen) != 0) {
        ShutdownAndCloseSocket(Impl->ListenSocket);
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
        return false;
    }
    Impl->BoundPort = ntohs(ActualAddr.sin_port);

    Impl->AuthToken = Config.AuthToken.empty() ? GenerateAgentAuthToken() : Config.AuthToken;
    Impl->TokenFilePath.clear();
    if (Config.WriteTokenFile) {
        const std::filesystem::path TokenDirectory = Config.TokenDirectory.empty()
            ? GetDefaultAgentTokenDirectory()
            : std::filesystem::path(Config.TokenDirectory);
        const std::filesystem::path TokenPath = GetAgentTokenFilePath(TokenDirectory, Impl->BoundPort);
        if (!WriteAgentTokenFile(TokenPath, Impl->AuthToken)) {
            ShutdownAndCloseSocket(Impl->ListenSocket);
            ReleaseSocketSubsystem();
            Impl->SocketSubsystemAcquired = false;
            PLANA_LOG_ERROR("AgentIPC", "Failed to write agent token file '{}'", TokenPath.string());
            return false;
        }
        Impl->TokenFilePath = TokenPath;
    }

    if (listen(Impl->ListenSocket, 16) != 0) {
        ShutdownAndCloseSocket(Impl->ListenSocket);
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
        PLANA_LOG_ERROR("AgentIPC", "listen() failed on 127.0.0.1:{}", Impl->BoundPort);
        return false;
    }

    Impl->Running.store(true, std::memory_order_release);
    if (Config.AutoAttachFrameHook && Impl->FrameHookId == 0ULL) {
        Impl->FrameHookId = Impl->OwnerRuntime.RegisterFrameBoundaryHook([this]() {
            (void)ProcessPendingRequests();
        });
    }

    Impl->AcceptThread = std::thread([this]() {
        Impl->AcceptLoop();
    });
    PLANA_LOG_INFO(
        "AgentIPC",
        "Listening on 127.0.0.1:{} (instance='{}')",
        Impl->BoundPort,
        Impl->OwnerRuntime.GetConfig().InstanceName
    );
    return true;
}

void AgentIpcServer::Stop() {
    if (!Impl) {
        return;
    }

    const bool WasRunning = Impl->Running.exchange(false, std::memory_order_acq_rel);
    if (!WasRunning && !Impl->SocketSubsystemAcquired) {
        return;
    }

    if (Impl->FrameHookId != 0ULL) {
        Impl->OwnerRuntime.UnregisterFrameBoundaryHook(Impl->FrameHookId);
        Impl->FrameHookId = 0ULL;
    }

    ShutdownAndCloseSocket(Impl->ListenSocket);

    {
        std::scoped_lock Lock(Impl->ClientsMutex);
        for (NativeSocket& ClientSock : Impl->ClientSockets) {
            ShutdownAndCloseSocket(ClientSock);
        }
        Impl->ClientSockets.clear();
    }

    {
        std::scoped_lock Lock(Impl->QueueMutex);
        while (!Impl->PendingQueue.empty()) {
            auto Item = Impl->PendingQueue.front();
            Impl->PendingQueue.pop_front();
            Item->ResponsePromise.set_value(
                R"({"jsonrpc":"2.0","id":null,"error":{"code":-32000,"message":"Server shutting down"}})"
            );
        }
    }
    Impl->QueueCv.notify_all();

    if (Impl->AcceptThread.joinable()) {
        Impl->AcceptThread.join();
    }

    std::vector<ImplState::ClientWorkerEntry> ThreadsToJoin;
    {
        std::scoped_lock Lock(Impl->ClientsMutex);
        ThreadsToJoin = std::move(Impl->ClientThreads);
    }
    for (ImplState::ClientWorkerEntry& Entry : ThreadsToJoin) {
        if (Entry.Worker.joinable()) {
            Entry.Worker.join();
        }
    }

    if (!Impl->TokenFilePath.empty()) {
        // Only remove the file if it still holds this server's token (another instance may own the port now).
        if (ReadAgentTokenFile(Impl->TokenFilePath) == Impl->AuthToken) {
            std::error_code Ec;
            std::filesystem::remove(Impl->TokenFilePath, Ec);
        }
        Impl->TokenFilePath.clear();
    }
    Impl->BoundPort = 0;
    if (Impl->SocketSubsystemAcquired) {
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
    }
}

bool AgentIpcServer::IsRunning() const noexcept {
    return Impl && Impl->Running.load(std::memory_order_acquire);
}

u16 AgentIpcServer::GetBoundPort() const noexcept {
    return Impl ? Impl->BoundPort : 0;
}

const std::string& AgentIpcServer::GetAuthToken() const noexcept {
    return Impl->AuthToken;
}

std::string AgentIpcServer::GetTokenFilePath() const {
    return Impl->TokenFilePath.empty() ? std::string{} : Impl->TokenFilePath.string();
}

u32 AgentIpcServer::ProcessPendingRequests() {
    std::deque<std::shared_ptr<QueuedRpcItem>> Batch;
    {
        std::scoped_lock Lock(Impl->QueueMutex);
        if (Impl->PendingQueue.empty()) {
            return 0;
        }
        Batch.swap(Impl->PendingQueue);
    }

    u32 Processed = 0;
    for (const auto& Item : Batch) {
        try {
            std::string Response = Impl->Dispatcher.ExecuteRequestText(Item->RequestText);
            Item->ResponsePromise.set_value(std::move(Response));
        } catch (const std::exception& Ex) {
            Item->ResponsePromise.set_value(
                nlohmann::json{
                    {"jsonrpc", "2.0"},
                    {"id", nullptr},
                    {"error", {{"code", -32603}, {"message", Ex.what()}}},
                }
                    .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace)
            );
        } catch (...) {
            Item->ResponsePromise.set_value(
                R"({"jsonrpc":"2.0","id":null,"error":{"code":-32603,"message":"Unhandled server exception"}})"
            );
        }
        ++Processed;
    }
    return Processed;
}

u32 AgentIpcServer::WaitAndProcessRequests(u32 TimeoutMs) {
    {
        std::unique_lock Lock(Impl->QueueMutex);
        Impl->QueueCv.wait_for(Lock, std::chrono::milliseconds(TimeoutMs), [this]() {
            return !Impl->PendingQueue.empty() || !Impl->Running.load(std::memory_order_acquire) ||
                Impl->Dispatcher.IsQuitRequested() || Impl->OwnerRuntime.GetPlatform().ShouldQuit();
        });
    }
    return ProcessPendingRequests();
}

void AgentIpcServer::ServeUntilShutdown() {
    while (IsRunning() && !Impl->Dispatcher.IsQuitRequested() && !Impl->OwnerRuntime.GetPlatform().ShouldQuit()) {
        (void)WaitAndProcessRequests(50);
    }
}

AgentDispatcher& AgentIpcServer::GetDispatcher() noexcept {
    return Impl->Dispatcher;
}

const AgentDispatcher& AgentIpcServer::GetDispatcher() const noexcept {
    return Impl->Dispatcher;
}

nlohmann::json AgentIpcServer::Inspect() const {
    usize PendingCount = 0;
    {
        std::scoped_lock Lock(Impl->QueueMutex);
        PendingCount = Impl->PendingQueue.size();
    }
    return nlohmann::json{
        {"subsystem", "plana::agent::AgentIpcServer"},
        {"running", IsRunning()},
        {"bound_port", Impl->BoundPort},
        {"pending_requests", PendingCount},
        {"total_connections_accepted", Impl->TotalConnectionsAccepted.load(std::memory_order_relaxed)},
        {"rejected_connections", Impl->RejectedConnections.load(std::memory_order_relaxed)},
        {"auth_required", true},
        {"token_file", GetTokenFilePath()},
        {"dispatcher", Impl->Dispatcher.Inspect()},
    };
}

}  // namespace plana::agent
