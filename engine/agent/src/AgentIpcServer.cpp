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

#include "JsonRpcErrorCodes.h"
#include "SocketSubsystem.h"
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
using NativeSocket = plana::i32;
constexpr NativeSocket InvalidNativeSocket = -1;
#endif

namespace plana::agent {

namespace {

// Ends both directions of a connected socket, which wakes a thread blocked in recv() on it, but leaves the handle
// open: only the thread that owns the socket closes it, so no thread ever uses a closed (and maybe reused) handle.
void ShutdownSocket(NativeSocket Socket) noexcept {
#if defined(_WIN32)
    (void)shutdown(Socket, SD_BOTH);
#else
    (void)shutdown(Socket, SHUT_RDWR);
#endif
}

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
        usize LengthKeyPosition = HeaderBlock.find("Content-Length:");
        if (LengthKeyPosition == std::string_view::npos) {
            LengthKeyPosition = HeaderBlock.find("content-length:");
        }
        if (LengthKeyPosition == std::string_view::npos) {
            Buffer.erase(0, HeaderEnd + 4);
            return false;
        }
        const usize ColonPosition = HeaderBlock.find(':', LengthKeyPosition);
        std::string_view LengthText = HeaderBlock.substr(ColonPosition + 1);
        while (!LengthText.empty() && (LengthText.front() == ' ' || LengthText.front() == '\t')) {
            LengthText.remove_prefix(1);
        }
        const usize CrPosition = LengthText.find_first_of("\r\n");
        if (CrPosition != std::string_view::npos) {
            LengthText = LengthText.substr(0, CrPosition);
        }

        constexpr usize MaxFrameBytes = 64ULL * 1024ULL * 1024ULL;
        usize ContentLength = 0;
        const auto [Ptr, Ec] = std::from_chars(LengthText.data(), LengthText.data() + LengthText.size(), ContentLength);
        if (Ec != std::errc{} || ContentLength > MaxFrameBytes) {
            Buffer.erase(0, HeaderEnd + 4);
            return false;
        }

        const usize TotalFrameLength = HeaderEnd + 4 + ContentLength;
        if (Buffer.size() < TotalFrameLength) {
            return false;
        }

        OutPayload = Buffer.substr(HeaderEnd + 4, ContentLength);
        OutUsedHeaders = true;
        Buffer.erase(0, TotalFrameLength);
        return true;
    }

    const usize NewlinePosition = Buffer.find('\n');
    if (NewlinePosition == std::string::npos) {
        return false;
    }

    OutPayload = Buffer.substr(0, NewlinePosition);
    if (!OutPayload.empty() && OutPayload.back() == '\r') {
        OutPayload.pop_back();
    }
    OutUsedHeaders = false;
    Buffer.erase(0, NewlinePosition + 1);
    return !OutPayload.empty();
}

constexpr i32 RpcAuthError = -32001;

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
    std::condition_variable QueueCondition;
    std::deque<std::shared_ptr<QueuedRpcItem>> PendingQueue;
    std::atomic<u64> TotalConnectionsAccepted{0};
    std::atomic<u64> RejectedConnections{0};

    explicit ImplState(runtime::Runtime& InRuntime)
        : OwnerRuntime(InRuntime)
        , Dispatcher(InRuntime) {}

    void HandleClientConnection(NativeSocket ClientSocket) {
        std::string ReceiveBuffer;
        ReceiveBuffer.reserve(4096);
        std::vector<char> Chunk(4096);
        bool Authenticated = false;

        while (Running.load(std::memory_order_acquire)) {
#if defined(_WIN32)
            const i32 BytesRead = recv(ClientSocket, Chunk.data(), static_cast<i32>(Chunk.size()), 0);
#else
            const ssize_t BytesRead = recv(ClientSocket, Chunk.data(), Chunk.size(), 0);
#endif
            if (BytesRead <= 0) {
                break;
            }
            constexpr usize MaxReceiveBufferBytes = 65ULL * 1024ULL * 1024ULL;
            if (ReceiveBuffer.size() + static_cast<usize>(BytesRead) > MaxReceiveBufferBytes) {
                break;
            }
            ReceiveBuffer.append(Chunk.data(), static_cast<usize>(BytesRead));

            // A web page can POST to 127.0.0.1; drop HTTP before any line of it reaches the parser.
            if (!Authenticated && LooksLikeHttpRequest(ReceiveBuffer)) {
                RejectedConnections.fetch_add(1, std::memory_order_relaxed);
                break;
            }

            std::string Payload;
            bool UsedHeaders = false;
            bool CloseConnection = false;
            while (ExtractNextFramedMessage(ReceiveBuffer, Payload, UsedHeaders)) {
                if (!Authenticated) {
                    std::string AuthResponse;
                    const AuthOutcome Outcome = CheckAuthRequest(Payload, AuthToken, AuthResponse);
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

        {
            std::scoped_lock Lock(ClientsMutex);
            auto Found = std::ranges::find(ClientSockets, ClientSocket);
            if (Found != ClientSockets.end()) {
                *Found = InvalidNativeSocket;
            }
        }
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

    const u16 RequestedPort = Config.Port;

    Impl->ListenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Impl->ListenSocket == InvalidNativeSocket) {
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
        PLANA_LOG_ERROR("AgentIPC", "socket() creation failed");
        return false;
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
        ShutdownAndCloseSocket(Impl->ListenSocket);
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
        PLANA_LOG_ERROR("AgentIPC", "Failed to bind 127.0.0.1:{}", RequestedPort);
        return false;
    }

    sockaddr_in ActualAddress{};
#if defined(_WIN32)
    i32 ActualLength = sizeof(ActualAddress);
#else
    socklen_t ActualLength = sizeof(ActualAddress);
#endif
    if (getsockname(Impl->ListenSocket, reinterpret_cast<sockaddr*>(&ActualAddress), &ActualLength) != 0) {
        ShutdownAndCloseSocket(Impl->ListenSocket);
        ReleaseSocketSubsystem();
        Impl->SocketSubsystemAcquired = false;
        return false;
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

#if defined(_WIN32)
    // Winsock wakes a blocked accept() only when the socket is closed.
    ShutdownAndCloseSocket(Impl->ListenSocket);
#else
    // shutdown() wakes the accept thread; the socket is closed below, once that thread has left accept().
    ShutdownSocket(Impl->ListenSocket);
#endif

    {
        // Each client thread closes its own socket on the way out; here they are only woken.
        std::scoped_lock Lock(Impl->ClientsMutex);
        for (const NativeSocket ClientSocket : Impl->ClientSockets) {
            if (ClientSocket != InvalidNativeSocket) {
                ShutdownSocket(ClientSocket);
            }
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
    Impl->QueueCondition.notify_all();

    if (Impl->AcceptThread.joinable()) {
        Impl->AcceptThread.join();
    }
    ShutdownAndCloseSocket(Impl->ListenSocket);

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
                    {"error", {{"code", RpcInternalError}, {"message", Ex.what()}}},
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
        Impl->QueueCondition.wait_for(Lock, std::chrono::milliseconds(TimeoutMs), [this]() {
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
