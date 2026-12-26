#include "plana/agent/AgentIpcServer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "JsonRpcErrorCodes.h"
#include "McpHttp.h"
#include "Socket.h"
#include "plana/agent/AgentAuth.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/JsonRpcFraming.h"
#include "plana/agent/McpServerBridge.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Thread.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

constexpr usize MaxClientConnections = 16;
constexpr usize MaxUnauthenticatedBufferBytes = 4096;
constexpr usize MaxAuthenticatedBufferBytes = 65ULL * 1024ULL * 1024ULL;
constexpr std::chrono::seconds AuthDeadline{5};

constexpr std::chrono::milliseconds ClientWaitSlice{100};

constexpr std::chrono::milliseconds SendTimeout{2000};

constexpr i32 RpcAuthError = -32001;
constexpr i32 RpcEngineHeld = -32002;

struct AuthAnswer {
    bool Accepted = false;
    std::string Response;
};

[[nodiscard]] AuthAnswer RefuseAuth(const core::Json& Id, i32 Code, std::string_view Message) {
    return AuthAnswer{
        .Accepted = false,
        .Response = core::ToCompactJsonText({
            {"jsonrpc", "2.0"},
            {"id", Id},
            {"error", {{"code", Code}, {"message", Message}}},
        }),
    };
}

[[nodiscard]] AuthAnswer CheckAuthRequest(
    std::string_view RequestText,
    std::string_view ExpectedToken,
    AgentSessionClaim& Claim,
    u64 ConnectionId
) {
    const core::Result<core::Json> Request = core::Json::Parse(RequestText);
    if (!Request || !Request->IsObject()) {
        return AuthAnswer{};
    }
    const core::Json* const RequestId = Request->Find("id");
    const core::Json Id = RequestId != nullptr ? *RequestId : core::Json(nullptr);

    const core::Json* const Method = Request->Find("method");
    if (Method == nullptr || *Method != AgentAuthMethod) {
        return RefuseAuth(Id, RpcAuthError, "authentication required: send agent.auth with the token first");
    }
    const core::Json* const Params = Request->Find("params");
    const core::Json* const Token = Params != nullptr ? Params->Find("token") : nullptr;
    if (Token == nullptr || !Token->IsString() || !AgentTokensEqual(ExpectedToken, *Token->AsString())) {
        return RefuseAuth(Id, RpcAuthError, "invalid agent token");
    }
    const core::Json* const WantsClaim = Params->Find("claim");
    if (WantsClaim != nullptr && *WantsClaim == true && !Claim.TryTake(ConnectionId)) {
        return RefuseAuth(Id, RpcEngineHeld, "another agent session holds this engine");
    }
    return AuthAnswer{
        .Accepted = true,
        .Response = core::ToCompactJsonText({
            {"jsonrpc", "2.0"},
            {"id", Id},
            {"result", {{"authenticated", true}, {"executable", platform::GetCurrentExecutablePath()}}},
        }),
    };
}

struct QueuedRequest {
    std::string Text;
    std::promise<std::string> Answer;
};

struct ClientConnection {
    NativeSocket Socket = InvalidSocket;
    u64 Id = 0;
    std::chrono::steady_clock::time_point AuthExpiry;
    bool Authenticated = false;
    // Decided by its first bytes, for good.
    bool SpeaksHttp = false;
    // Set while its body arrives.
    std::optional<McpHttpHead> HttpHead;
    std::string ReceiveBuffer;
};

enum class ConnectionNext : u8 {
    KeepOpen,
    Close,
    // Closed before it proved who it is; counted in rejected_connections.
    Reject,
};

[[nodiscard]] ConnectionNext ReceiveBytes(ClientConnection& Client) {
    if (!Client.Authenticated && std::chrono::steady_clock::now() > Client.AuthExpiry) {
        return ConnectionNext::Reject;
    }
    switch (WaitReadable(Client.Socket, ClientWaitSlice)) {
        case SocketWait::TimedOut:
            return ConnectionNext::KeepOpen;
        case SocketWait::Failed:
            return ConnectionNext::Close;
        case SocketWait::Readable:
            break;
    }
    if (!ReceiveSomeBytes(Client.Socket, Client.ReceiveBuffer)) {
        return ConnectionNext::Close;
    }
    if (Client.Authenticated) {
        return Client.ReceiveBuffer.size() > MaxAuthenticatedBufferBytes ? ConnectionNext::Close
                                                                         : ConnectionNext::KeepOpen;
    }
    Client.SpeaksHttp = LooksLikeHttpRequest(Client.ReceiveBuffer);
    // A first request comes with its body, and its token is only checked after this.
    const usize UnprovenBytes = Client.SpeaksHttp ? Client.ReceiveBuffer.find("\r\n\r\n") : Client.ReceiveBuffer.size();
    return std::min(UnprovenBytes, Client.ReceiveBuffer.size()) > MaxUnauthenticatedBufferBytes
        ? ConnectionNext::Reject
        : ConnectionNext::KeepOpen;
}

// Every request carries the token, and one from a web page never runs.
[[nodiscard]] bool IsHttpSenderTrusted(const McpHttpHead& Head, std::string_view ExpectedToken) {
    return !Head.HasOrigin && AgentTokensEqual(ExpectedToken, Head.BearerToken);
}

// Removes the file only when it is still this server's: a newer engine on the same port writes its own token there.
void RemoveTokenFile(const std::filesystem::path& TokenFile, std::string_view Token) {
    if (ReadAgentTokenFile(TokenFile) != Token) {
        return;
    }
    std::error_code Error;
    std::filesystem::remove(TokenFile, Error);
    if (Error) {
        PLANA_LOG_WARN("Could not remove the agent token file '{}': {}", TokenFile.string(), Error.message());
    }
}

}  // namespace

struct AgentIpcServer::ImplState {
    runtime::Runtime& OwnerRuntime;
    AgentDispatcher Dispatcher;
    McpServerBridge Mcp{Dispatcher};

    std::atomic<bool> Running{false};
    u16 BoundPort = 0;
    std::string AuthToken;
    std::filesystem::path TokenFilePath;
    u64 FrameHookId = 0;

    NativeSocket ListenSocket = InvalidSocket;
    std::jthread AcceptThread;

    struct ClientWorker {
        std::jthread Thread;
        std::shared_ptr<std::atomic<bool>> Finished;
    };

    std::mutex ClientsMutex;
    std::vector<ClientWorker> ClientWorkers;

    mutable std::mutex QueueMutex;
    std::condition_variable QueueCondition;
    std::vector<QueuedRequest> PendingRequests;
    std::atomic<u64> TotalConnectionsAccepted{0};
    std::atomic<u64> RejectedConnections{0};

    ImplState(EditorCommandRegistry& InCommands, std::string SessionId)
        : OwnerRuntime(InCommands.GetRuntime())
        , Dispatcher(InCommands, std::move(SessionId)) {}

    [[nodiscard]] core::Result<void> WriteTokenFiles(const std::string& ConfiguredDirectory) {
        const std::filesystem::path Directory =
            ConfiguredDirectory.empty() ? GetDefaultAgentTokenDirectory() : std::filesystem::path(ConfiguredDirectory);
        const std::filesystem::path TokenFile = GetAgentTokenFilePath(Directory, BoundPort);
        if (const core::Result<void> Written = WriteAgentTokenFile(TokenFile, AuthToken); !Written) {
            return core::Fail(
                Written.error().Code,
                std::format("{}: the agent token file cannot be written", Written.error().Message)
            );
        }
        TokenFilePath = TokenFile;

        const std::string Catalog = core::ToCanonicalJsonText(Mcp.DescribeServer());
        if (const core::Result<void> Written =
                platform::WriteFileAtomic(GetAgentToolCatalogFilePath(Directory), core::TextBytes(Catalog));
            !Written) {
            PLANA_LOG_WARN("Could not write the agent tool catalog: {}", Written.error().Message);
        }
        return {};
    }

    // Commands touch the World, so they run where ProcessPendingRequests is called. Empty when there is nothing to send
    // back or the server is stopping.
    [[nodiscard]] std::string RunOnEngineThread(std::string RequestText) {
        std::future<std::string> Answer;
        {
            const std::scoped_lock Lock(QueueMutex);
            if (!Running.load(std::memory_order_acquire)) {
                return {};
            }
            Answer = PendingRequests.emplace_back(std::move(RequestText)).Answer.get_future();
        }
        QueueCondition.notify_all();
        return Answer.get();
    }

    [[nodiscard]] std::string AnswerHttpRequest(const McpHttpHead& Head, std::string Body) {
        if (Head.Path != McpHttpPath) {
            return MakeMcpHttpResponse(McpHttpStatus::NotFound);
        }
        if (Head.Method != "POST") {
            return MakeMcpHttpResponse(McpHttpStatus::MethodNotAllowed);
        }
        const std::string Answer = RunOnEngineThread(std::move(Body));
        return MakeMcpHttpResponse(Answer.empty() ? McpHttpStatus::Accepted : McpHttpStatus::Ok, Answer);
    }

    [[nodiscard]] ConnectionNext AnswerHttpRequests(ClientConnection& Client) {
        while (true) {
            if (!Client.HttpHead.has_value()) {
                McpHttpHead Head;
                const McpHttpRead Read = ExtractMcpHttpHead(Client.ReceiveBuffer, Head);
                if (Read == McpHttpRead::Incomplete) {
                    return ConnectionNext::KeepOpen;
                }
                Client.Authenticated = Read == McpHttpRead::Complete && IsHttpSenderTrusted(Head, AuthToken);
                if (!Client.Authenticated) {
                    return ConnectionNext::Reject;
                }
                Client.HttpHead = std::move(Head);
            }
            const McpHttpHead& Head = *Client.HttpHead;
            if (Client.ReceiveBuffer.size() < Head.BodyBytes) {
                return ConnectionNext::KeepOpen;
            }
            std::string Body = Client.ReceiveBuffer.substr(0, Head.BodyBytes);
            Client.ReceiveBuffer.erase(0, Head.BodyBytes);
            if (!SendAllBytes(Client.Socket, AnswerHttpRequest(Head, std::move(Body)))) {
                return ConnectionNext::Close;
            }
            Client.HttpHead.reset();
        }
    }

    [[nodiscard]] ConnectionNext AnswerReceivedMessages(ClientConnection& Client) {
        if (Client.SpeaksHttp) {
            return AnswerHttpRequests(Client);
        }
        std::string Message;
        bool UsedHeaders = false;
        while (ExtractJsonRpcMessage(Client.ReceiveBuffer, Message, UsedHeaders)) {
            std::string Response;
            if (Client.Authenticated) {
                Response = RunOnEngineThread(std::move(Message));
            } else {
                AuthAnswer Auth = CheckAuthRequest(Message, AuthToken, GetClaim(), Client.Id);
                Client.Authenticated = Auth.Accepted;
                Response = std::move(Auth.Response);
            }
            if (!Response.empty() && !SendAllBytes(Client.Socket, FrameJsonRpcMessage(Response, UsedHeaders))) {
                return ConnectionNext::Close;
            }
            if (!Client.Authenticated) {
                return ConnectionNext::Reject;
            }
        }
        return ConnectionNext::KeepOpen;
    }

    void ServeClient(NativeSocket Socket) {
        ClientConnection Client{
            .Socket = Socket,
            .Id = GetClaim().MakeConnectionId(),
            .AuthExpiry = std::chrono::steady_clock::now() + AuthDeadline,
        };
        SetSendTimeout(Socket, SendTimeout);

        ConnectionNext Next = ConnectionNext::KeepOpen;
        while (Next == ConnectionNext::KeepOpen && Running.load(std::memory_order_acquire)) {
            Next = ReceiveBytes(Client);
            if (Next == ConnectionNext::KeepOpen) {
                Next = AnswerReceivedMessages(Client);
            }
        }
        if (Next == ConnectionNext::Reject) {
            RejectedConnections.fetch_add(1, std::memory_order_relaxed);
        }
        GetClaim().Release(Client.Id);
        CloseSocket(Client.Socket);
    }

    void AcceptConnections(NativeSocket Listener) {
        while (Running.load(std::memory_order_acquire)) {
            NativeSocket Accepted = AcceptConnection(Listener);
            if (Accepted == InvalidSocket) {
                continue;
            }
            const std::scoped_lock Lock(ClientsMutex);
            if (!Running.load(std::memory_order_acquire)) {
                CloseSocket(Accepted);
                return;
            }
            TotalConnectionsAccepted.fetch_add(1, std::memory_order_relaxed);
            JoinFinishedWorkers();
            if (ClientWorkers.size() >= MaxClientConnections) {
                RejectedConnections.fetch_add(1, std::memory_order_relaxed);
                CloseSocket(Accepted);
                continue;
            }
            auto Finished = std::make_shared<std::atomic<bool>>(false);
            std::jthread Thread = core::StartThread([this, Accepted, Finished] {
                ServeClient(Accepted);
                Finished->store(true, std::memory_order_release);
            });
            ClientWorkers.push_back(ClientWorker{.Thread = std::move(Thread), .Finished = std::move(Finished)});
        }
    }

private:
    [[nodiscard]] AgentSessionClaim& GetClaim() {
        return Dispatcher.GetCommands().GetAgentSessionClaim();
    }

    void JoinFinishedWorkers() {
        std::erase_if(ClientWorkers, [](ClientWorker& Worker) {
            const bool Finished = Worker.Finished->load(std::memory_order_acquire);
            if (Finished) {
                Worker.Thread.join();
            }
            return Finished;
        });
    }
};

AgentIpcServer::AgentIpcServer(EditorCommandRegistry& InCommands, std::string SessionId)
    : Impl(std::make_unique<ImplState>(InCommands, std::move(SessionId))) {}

AgentIpcServer::~AgentIpcServer() {
    Stop();
}

core::Result<void> AgentIpcServer::Start(const AgentIpcServerConfig& Config) {
    if (IsRunning()) {
        return {};
    }

    const core::Result<ListeningSocket> Listening = ListenOnLoopback(Config.Port);
    if (!Listening) {
        return core::Fail(Listening.error());
    }
    Impl->ListenSocket = Listening->Socket;
    Impl->BoundPort = Listening->Port;
    Impl->AuthToken = Config.AuthToken.empty() ? GenerateAgentAuthToken() : Config.AuthToken;
    if (Config.WriteTokenFile) {
        if (core::Result<void> Written = Impl->WriteTokenFiles(Config.TokenDirectory); !Written) {
            CloseSocket(Impl->ListenSocket);
            Impl->BoundPort = 0;
            return Written;
        }
    }

    Impl->Running.store(true, std::memory_order_release);
    if (Config.AutoAttachFrameHook) {
        Impl->FrameHookId = Impl->OwnerRuntime.RegisterFrameBoundaryHook([this] {
            ProcessPendingRequests();
        });
    }
    Impl->AcceptThread = core::StartThread([State = Impl.get(), Listener = NativeSocket{Impl->ListenSocket}] {
        State->AcceptConnections(Listener);
    });
    PLANA_LOG_INFO(
        "Listening on 127.0.0.1:{} (instance='{}')",
        Impl->BoundPort,
        Impl->OwnerRuntime.GetConfig().InstanceName
    );
    return {};
}

void AgentIpcServer::Stop() {
    const bool WasRunning = Impl->Running.exchange(false, std::memory_order_acq_rel);
    if (!WasRunning) {
        return;
    }
    if (Impl->FrameHookId != 0) {
        Impl->OwnerRuntime.UnregisterFrameBoundaryHook(std::exchange(Impl->FrameHookId, 0));
    }

    std::vector<QueuedRequest> Unanswered;
    {
        const std::scoped_lock Lock(Impl->QueueMutex);
        Unanswered.swap(Impl->PendingRequests);
    }
    for (QueuedRequest& Request : Unanswered) {
        Request.Answer.set_value(
            R"({"jsonrpc":"2.0","id":null,"error":{"code":-32000,"message":"Server shutting down"}})"
        );
    }
    Impl->QueueCondition.notify_all();

    StopListening(Impl->ListenSocket);
    Impl->AcceptThread.join();
    CloseSocket(Impl->ListenSocket);

    std::vector<ImplState::ClientWorker> Workers;
    {
        const std::scoped_lock Lock(Impl->ClientsMutex);
        Workers.swap(Impl->ClientWorkers);
    }
    for (ImplState::ClientWorker& Worker : Workers) {
        Worker.Thread.join();
    }

    if (!Impl->TokenFilePath.empty()) {
        RemoveTokenFile(std::exchange(Impl->TokenFilePath, {}), Impl->AuthToken);
    }
    Impl->BoundPort = 0;
}

bool AgentIpcServer::IsRunning() const noexcept {
    return Impl->Running.load(std::memory_order_acquire);
}

u16 AgentIpcServer::GetBoundPort() const noexcept {
    return Impl->BoundPort;
}

const std::string& AgentIpcServer::GetAuthToken() const noexcept {
    return Impl->AuthToken;
}

std::string AgentIpcServer::GetTokenFilePath() const {
    return Impl->TokenFilePath.string();
}

u32 AgentIpcServer::ProcessPendingRequests() {
    std::vector<QueuedRequest> Requests;
    {
        const std::scoped_lock Lock(Impl->QueueMutex);
        Requests.swap(Impl->PendingRequests);
    }
    for (QueuedRequest& Request : Requests) {
        Request.Answer.set_value(Impl->Mcp.HandleMessageText(Request.Text));
    }
    return static_cast<u32>(Requests.size());
}

u32 AgentIpcServer::WaitAndProcessRequests(u32 TimeoutMs) {
    {
        std::unique_lock Lock(Impl->QueueMutex);
        Impl->QueueCondition.wait_for(Lock, std::chrono::milliseconds(TimeoutMs), [this]() {
            return !Impl->PendingRequests.empty() || !Impl->Running.load(std::memory_order_acquire) ||
                Impl->Dispatcher.GetCommands().IsQuitRequested() || Impl->OwnerRuntime.GetPlatform().ShouldQuit();
        });
    }
    return ProcessPendingRequests();
}

void AgentIpcServer::ServeUntilShutdown() {
    while (IsRunning() && !Impl->Dispatcher.GetCommands().IsQuitRequested() &&
           !Impl->OwnerRuntime.GetPlatform().ShouldQuit()) {
        WaitAndProcessRequests(50);
    }
}

core::Json AgentIpcServer::Inspect() const {
    usize PendingCount = 0;
    {
        std::scoped_lock Lock(Impl->QueueMutex);
        PendingCount = Impl->PendingRequests.size();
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
