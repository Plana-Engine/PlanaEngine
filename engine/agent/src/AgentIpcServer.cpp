#include "plana/agent/AgentIpcServer.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <future>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "JsonRpcErrorCodes.h"
#include "SocketSubsystem.h"
#include "plana/agent/AgentAuth.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/JsonRpcFraming.h"
#include "plana/agent/McpServerBridge.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"

#if defined(_WIN32)
#include <WS2tcpip.h>
#include <WinSock2.h>
using NativeSocket = SOCKET;
constexpr NativeSocket InvalidNativeSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using NativeSocket = plana::i32;
constexpr NativeSocket InvalidNativeSocket = -1;
#endif

namespace plana::agent {

namespace {

void ShutdownAndCloseSocket(NativeSocket& Socket) noexcept {
    if (Socket == InvalidNativeSocket) {
        return;
    }
#if defined(_WIN32)
    (void)shutdown(Socket, SD_BOTH);
    (void)closesocket(Socket);
#else
    (void)shutdown(Socket, SHUT_RDWR);
    (void)close(Socket);
#endif
    Socket = InvalidNativeSocket;
}

bool SendAllBytes(NativeSocket Socket, const char* Data, usize TotalBytes) {
    usize SentTotal = 0;
    while (SentTotal < TotalBytes) {
        const usize Remaining = TotalBytes - SentTotal;
#if defined(_WIN32)
        const i32 Sent = send(Socket, Data + SentTotal, static_cast<i32>(Remaining), 0);
#else
        const ssize_t Sent = send(Socket, Data + SentTotal, Remaining, MSG_NOSIGNAL);
#endif
        if (Sent <= 0) {
            return false;
        }
        SentTotal += static_cast<usize>(Sent);
    }
    return true;
}

// Limits for connections that have not sent agent.auth yet, so a local program cannot tie up threads or memory
// without the token: the auth request is tiny, and a real client sends it right after connecting.
constexpr usize MaxClientConnections = 16;
constexpr usize MaxUnauthenticatedBufferBytes = 4096;
constexpr usize MaxAuthenticatedBufferBytes = 65ULL * 1024ULL * 1024ULL;
constexpr std::chrono::seconds AuthDeadline{5};

// How long a client thread waits for data before it checks again whether the server is stopping.
constexpr std::chrono::milliseconds ClientWaitSlice{100};

// How long one send() may make no progress before the connection is dropped, so a client that stopped reading its
// replies cannot keep Stop() waiting.
constexpr std::chrono::milliseconds SendTimeout{2000};

void SetSendTimeout(NativeSocket Socket, std::chrono::milliseconds Timeout) noexcept {
#if defined(_WIN32)
    const auto TimeoutMs = static_cast<DWORD>(Timeout.count());
    (void)setsockopt(Socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&TimeoutMs), sizeof(TimeoutMs));
#else
    timeval Value{};
    Value.tv_sec = static_cast<time_t>(Timeout.count() / 1000);
    Value.tv_usec = static_cast<suseconds_t>((Timeout.count() % 1000) * 1000);
    (void)setsockopt(Socket, SOL_SOCKET, SO_SNDTIMEO, &Value, sizeof(Value));
#endif
}

enum class SocketWait : u8 {
    Readable,  // Data, the peer closing or an error: the next recv() returns at once.
    TimedOut,
    Failed,
};

// Waits up to Timeout for something to read on a connected socket. Client threads wait here, never in a bare
// recv(): on Windows shutdown() does not wake a thread blocked in recv(), so an idle client would keep Stop() (and
// the engine's exit) waiting until that client disconnected.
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

constexpr i32 RpcAuthError = -32001;
constexpr i32 RpcEngineHeld = -32002;

std::string MakeAuthErrorResponse(const core::Json& Id, std::string_view Message) {
    return core::ToCompactJsonText({
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"error", {{"code", RpcAuthError}, {"message", Message}}},
    });
}

enum class AuthOutcome : u8 {
    Accepted,
    Rejected,
};

AuthOutcome CheckAuthRequest(
    std::string_view Payload,
    std::string_view ExpectedToken,
    AgentSessionClaim& Claim,
    u64 ConnectionId,
    std::string& OutResponse
) {
    std::optional<core::Json> ParsedRequest = core::Json::Parse(Payload);
    if (!ParsedRequest.has_value() || !ParsedRequest->IsObject()) {
        OutResponse.clear();
        return AuthOutcome::Rejected;
    }
    const core::Json& Request = *ParsedRequest;
    const core::Json Id = Request.Contains("id") ? Request["id"] : core::Json(nullptr);
    const bool IsAuthCall =
        Request.Contains("method") && Request["method"].IsString() && *Request["method"].AsString() == AgentAuthMethod;
    if (!IsAuthCall) {
        OutResponse = MakeAuthErrorResponse(Id, "authentication required: send agent.auth with the token first");
        return AuthOutcome::Rejected;
    }
    const core::Json* Params = Request.Contains("params") ? &Request["params"] : nullptr;
    if (Params == nullptr || !Params->IsObject() || !Params->Contains("token") || !(*Params)["token"].IsString() ||
        !AgentTokensEqual(ExpectedToken, *(*Params)["token"].AsString())) {
        OutResponse = MakeAuthErrorResponse(Id, "invalid agent token");
        return AuthOutcome::Rejected;
    }
    if (Params->Contains("claim") && (*Params)["claim"] == true) {
        if (!Claim.TryTake(ConnectionId)) {
            OutResponse = core::ToCompactJsonText({
                {"jsonrpc", "2.0"},
                {"id", Id},
                {"error", {{"code", RpcEngineHeld}, {"message", "another agent session holds this engine"}}},
            });
            return AuthOutcome::Rejected;
        }
    }
    OutResponse = core::ToCompactJsonText({
        {"jsonrpc", "2.0"},
        {"id", Id},
        // A relay uses only an engine built in its own checkout.
        {"result", {{"authenticated", true}, {"executable", platform::GetCurrentExecutablePath()}}},
    });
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
    McpServerBridge Mcp{Dispatcher};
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
    std::vector<ClientWorkerEntry> ClientThreads;

    mutable std::mutex QueueMutex;
    std::condition_variable QueueCondition;
    std::deque<std::shared_ptr<QueuedRpcItem>> PendingQueue;
    std::atomic<u64> TotalConnectionsAccepted{0};
    std::atomic<u64> RejectedConnections{0};

    ImplState(EditorCommandRegistry& InCommands, std::string SessionId)
        : OwnerRuntime(InCommands.GetRuntime())
        , Dispatcher(InCommands, std::move(SessionId)) {}

    void HandleClientConnection(NativeSocket ClientSocket) {
        std::string ReceiveBuffer;
        ReceiveBuffer.reserve(4096);
        std::vector<char> Chunk(4096);
        bool Authenticated = false;
        AgentSessionClaim& Claim = Dispatcher.GetCommands().GetAgentSessionClaim();
        const u64 ConnectionId = Claim.MakeConnectionId();
        const auto AuthExpiry = std::chrono::steady_clock::now() + AuthDeadline;
        SetSendTimeout(ClientSocket, SendTimeout);

        while (Running.load(std::memory_order_acquire)) {
            if (!Authenticated && std::chrono::steady_clock::now() > AuthExpiry) {
                RejectedConnections.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            const SocketWait Waited = WaitReadable(ClientSocket, ClientWaitSlice);
            if (Waited == SocketWait::Failed) {
                break;
            }
            if (Waited == SocketWait::TimedOut) {
                continue;
            }
#if defined(_WIN32)
            const i32 BytesRead = recv(ClientSocket, Chunk.data(), static_cast<i32>(Chunk.size()), 0);
#else
            const ssize_t BytesRead = recv(ClientSocket, Chunk.data(), Chunk.size(), 0);
#endif
            if (BytesRead <= 0) {
                break;
            }
            const usize MaxBufferBytes = Authenticated ? MaxAuthenticatedBufferBytes : MaxUnauthenticatedBufferBytes;
            if (ReceiveBuffer.size() + static_cast<usize>(BytesRead) > MaxBufferBytes) {
                RejectedConnections.fetch_add(Authenticated ? 0u : 1u, std::memory_order_relaxed);
                break;
            }
            ReceiveBuffer.append(Chunk.data(), static_cast<usize>(BytesRead));

            if (!Authenticated && LooksLikeHttpRequest(ReceiveBuffer)) {
                RejectedConnections.fetch_add(1, std::memory_order_relaxed);
                break;
            }

            std::string Payload;
            bool UsedHeaders = false;
            bool CloseConnection = false;
            while (ExtractJsonRpcMessage(ReceiveBuffer, Payload, UsedHeaders)) {
                if (!Authenticated) {
                    std::string AuthResponse;
                    const AuthOutcome Outcome = CheckAuthRequest(Payload, AuthToken, Claim, ConnectionId, AuthResponse);
                    if (!AuthResponse.empty()) {
                        const std::string WireFrame = FrameResponse(AuthResponse, UsedHeaders);
                        if (!SendAllBytes(ClientSocket, WireFrame.data(), WireFrame.size())) {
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
                std::future<std::string> ResponseFuture = Item->ResponsePromise.get_future();

                {
                    std::scoped_lock Lock(QueueMutex);
                    if (!Running.load(std::memory_order_acquire)) {
                        break;
                    }
                    PendingQueue.push_back(Item);
                }
                QueueCondition.notify_all();

                const std::string ResponseBody = ResponseFuture.get();
                if (!ResponseBody.empty()) {
                    const std::string WireFrame = FrameResponse(ResponseBody, UsedHeaders);
                    if (!SendAllBytes(ClientSocket, WireFrame.data(), WireFrame.size())) {
                        CloseConnection = true;
                        break;
                    }
                }
            }
            if (CloseConnection) {
                break;
            }
        }

        Claim.Release(ConnectionId);
        ShutdownAndCloseSocket(ClientSocket);
    }

    void AcceptLoop() {
        // On Windows Stop() closes ListenSocket and resets the member while this thread may be in accept(); read
        // the handle once here (it is set before the thread starts) so the two threads never touch the same
        // variable.
        const NativeSocket Listener = ListenSocket;
        while (Running.load(std::memory_order_acquire)) {
            sockaddr_in ClientAddress{};
#if defined(_WIN32)
            i32 AddressLength = sizeof(ClientAddress);
#else
            socklen_t AddressLength = sizeof(ClientAddress);
#endif
            const NativeSocket Accepted = accept(Listener, reinterpret_cast<sockaddr*>(&ClientAddress), &AddressLength);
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
                if (ClientThreads.size() >= MaxClientConnections) {
                    RejectedConnections.fetch_add(1, std::memory_order_relaxed);
                    NativeSocket ToClose = Accepted;
                    ShutdownAndCloseSocket(ToClose);
                    continue;
                }

                auto DoneFlag = std::make_shared<std::atomic<bool>>(false);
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

AgentIpcServer::AgentIpcServer(EditorCommandRegistry& InCommands, std::string SessionId)
    : Impl(std::make_unique<ImplState>(InCommands, std::move(SessionId))) {}

AgentIpcServer::~AgentIpcServer() {
    Stop();
}

core::Result<void> AgentIpcServer::Start(const AgentIpcServerConfig& Config) {
    if (Impl->Running.load(std::memory_order_acquire)) {
        return {};
    }

    if (!AcquireSocketSubsystem()) {
        return core::Fail(core::ErrorCode::IoFailed, "the OS socket subsystem did not start");
    }
    Impl->SocketSubsystemAcquired = true;
    Impl->Config = Config;

    const u16 RequestedPort = Config.Port;
    const auto FailStart = [this](core::ErrorCode Code, std::string Message) {
        ShutdownAndCloseSocket(Impl->ListenSocket);
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
        return core::Fail(Code, std::move(Message));
    };

    Impl->ListenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Impl->ListenSocket == InvalidNativeSocket) {
        return FailStart(core::ErrorCode::IoFailed, "the listening socket could not be created");
    }

#if !defined(_WIN32)
    if (RequestedPort != 0) {
        const i32 ReuseOption = 1;
        (void)setsockopt(Impl->ListenSocket, SOL_SOCKET, SO_REUSEADDR, &ReuseOption, sizeof(ReuseOption));
    }
#endif

    sockaddr_in BindAddress{};
    BindAddress.sin_family = AF_INET;
    BindAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    BindAddress.sin_port = htons(RequestedPort);

    if (bind(Impl->ListenSocket, reinterpret_cast<const sockaddr*>(&BindAddress), sizeof(BindAddress)) != 0) {
        return FailStart(
            core::ErrorCode::Refused,
            std::format("127.0.0.1:{} cannot be bound (another process may hold it)", RequestedPort)
        );
    }

    sockaddr_in ActualAddress{};
#if defined(_WIN32)
    i32 ActualLength = sizeof(ActualAddress);
#else
    socklen_t ActualLength = sizeof(ActualAddress);
#endif
    if (getsockname(Impl->ListenSocket, reinterpret_cast<sockaddr*>(&ActualAddress), &ActualLength) != 0 ||
        listen(Impl->ListenSocket, 16) != 0) {
        return FailStart(core::ErrorCode::IoFailed, std::format("127.0.0.1:{} cannot listen", RequestedPort));
    }
    Impl->BoundPort = ntohs(ActualAddress.sin_port);

    Impl->AuthToken = Config.AuthToken.empty() ? GenerateAgentAuthToken() : Config.AuthToken;
    Impl->TokenFilePath.clear();
    if (Config.WriteTokenFile) {
        const std::filesystem::path TokenDirectory = Config.TokenDirectory.empty()
            ? GetDefaultAgentTokenDirectory()
            : std::filesystem::path(Config.TokenDirectory);
        const std::filesystem::path TokenPath = GetAgentTokenFilePath(TokenDirectory, Impl->BoundPort);
        if (!WriteAgentTokenFile(TokenPath, Impl->AuthToken)) {
            return FailStart(
                core::ErrorCode::IoFailed,
                std::format("the agent token file '{}' cannot be written", TokenPath.string())
            );
        }
        Impl->TokenFilePath = TokenPath;
        const std::string Catalog = core::ToCanonicalJsonText(Impl->Mcp.DescribeServer());
        if (const core::Result<void> Written =
                platform::WriteFileAtomic(GetAgentToolCatalogFilePath(TokenDirectory), core::TextBytes(Catalog));
            !Written) {
            PLANA_LOG_WARN("Could not write the agent tool catalog: {}", Written.error().Message);
        }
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
        "Listening on 127.0.0.1:{} (instance='{}')",
        Impl->BoundPort,
        Impl->OwnerRuntime.GetConfig().InstanceName
    );
    return {};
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

#if defined(_WIN32)
    ShutdownAndCloseSocket(Impl->ListenSocket);
#else
    // shutdown() wakes the accept thread; the socket is closed below, once that thread has left accept().
    (void)shutdown(Impl->ListenSocket, SHUT_RDWR);
#endif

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
    Impl->QueueCondition.notify_all();

    if (Impl->AcceptThread.joinable()) {
        Impl->AcceptThread.join();
    }
    ShutdownAndCloseSocket(Impl->ListenSocket);

    // Each client thread sends the reply it still owes (the one to engine_quit), sees Running cleared within one
    // ClientWaitSlice and closes its own socket.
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
        Item->ResponsePromise.set_value(Impl->Mcp.HandleMessageText(Item->RequestText));
        ++Processed;
    }
    return Processed;
}

u32 AgentIpcServer::WaitAndProcessRequests(u32 TimeoutMs) {
    {
        std::unique_lock Lock(Impl->QueueMutex);
        Impl->QueueCondition.wait_for(Lock, std::chrono::milliseconds(TimeoutMs), [this]() {
            return !Impl->PendingQueue.empty() || !Impl->Running.load(std::memory_order_acquire) ||
                Impl->Dispatcher.GetCommands().IsQuitRequested() || Impl->OwnerRuntime.GetPlatform().ShouldQuit();
        });
    }
    return ProcessPendingRequests();
}

void AgentIpcServer::ServeUntilShutdown() {
    while (IsRunning() && !Impl->Dispatcher.GetCommands().IsQuitRequested() &&
           !Impl->OwnerRuntime.GetPlatform().ShouldQuit()) {
        (void)WaitAndProcessRequests(50);
    }
}

core::Json AgentIpcServer::Inspect() const {
    usize PendingCount = 0;
    {
        std::scoped_lock Lock(Impl->QueueMutex);
        PendingCount = Impl->PendingQueue.size();
    }
    return core::Json{
        {"subsystem", "plana::agent::AgentIpcServer"},
        {"running", IsRunning()},
        {"bound_port", Impl->BoundPort},
        {"pending_requests", PendingCount},
        {"total_connections_accepted", Impl->TotalConnectionsAccepted.load(std::memory_order_relaxed)},
        {"rejected_connections", Impl->RejectedConnections.load(std::memory_order_relaxed)},
        {"auth_required", true},
        {"token_file", GetTokenFilePath()},
    };
}

}  // namespace plana::agent
