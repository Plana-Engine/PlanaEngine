#include "plana/agent/AgentIpcClient.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <optional>
#include <utility>

#include "Socket.h"
#include "plana/agent/AgentAuth.h"
#include "plana/core/CanonicalJson.h"

namespace plana::agent {

namespace {

constexpr std::chrono::seconds ReceiveTimeout{30};

[[nodiscard]] bool IsNotification(const core::Json& Message) {
    const core::Json* Method = Message.Find("method");
    return Method != nullptr && Method->IsString() && !Message.Contains("id");
}

// The engine answers a request it cannot parse, but not a notification or a batch of only notifications.
[[nodiscard]] bool GetsAnswer(std::string_view RequestText) {
    const core::Result<core::Json> Request = core::Json::Parse(RequestText);
    if (!Request) {
        return true;
    }
    if (Request->IsArray() && !Request->IsEmpty()) {
        return !std::ranges::all_of(Request->Elements(), IsNotification);
    }
    return !IsNotification(*Request);
}

}  // namespace

struct AgentIpcClient::ImplState {
    NativeSocket Socket = InvalidSocket;
    std::string ReceiveBuffer;
    u64 NextRequestId = 1;
    std::string ExplicitToken;
    std::string TokenDirectory;

    // Empty when the connection ends first.
    [[nodiscard]] std::optional<std::string> ReceiveLine() {
        usize LineEnd = ReceiveBuffer.find('\n');
        while (LineEnd == std::string::npos) {
            const usize Searched = ReceiveBuffer.size();
            if (!ReceiveSomeBytes(Socket, ReceiveBuffer)) {
                return std::nullopt;
            }
            LineEnd = ReceiveBuffer.find('\n', Searched);
        }
        std::string Line = ReceiveBuffer.substr(0, LineEnd);
        ReceiveBuffer.erase(0, LineEnd + 1);
        if (Line.ends_with('\r')) {
            Line.pop_back();
        }
        return Line;
    }
};

AgentIpcClient::AgentIpcClient()
    : Impl(std::make_unique<ImplState>()) {}

AgentIpcClient::~AgentIpcClient() {
    Disconnect();
}

void AgentIpcClient::SetAuthToken(std::string Token) {
    Impl->ExplicitToken = std::move(Token);
}

void AgentIpcClient::SetTokenDirectory(std::string Directory) {
    Impl->TokenDirectory = std::move(Directory);
}

core::Result<void> AgentIpcClient::Connect(u16 Port, std::string_view Host) {
    if (core::Result<void> Opened = ConnectUnauthenticated(Port, Host); !Opened) {
        return Opened;
    }
    const std::string Token = ResolveClientAgentToken(Impl->ExplicitToken, Impl->TokenDirectory, Port);
    if (Token.empty()) {
        Disconnect();
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "no agent token for port {}: pass one, set {}, or run on the machine and account that "
                "started the engine (token file in {})",
                Port,
                AgentTokenEnvironmentVar,
                (Impl->TokenDirectory.empty() ? GetDefaultAgentTokenDirectory()
                                              : std::filesystem::path(Impl->TokenDirectory))
                    .string()
            )
        );
    }
    core::Result<void> Accepted = Authenticate(Token);
    if (!Accepted) {
        Disconnect();
    }
    return Accepted;
}

core::Result<void> AgentIpcClient::Authenticate(std::string_view Token) {
    core::Result<core::Json> Answer = Call(AgentAuthMethod, core::Json{{"token", Token}});
    if (!Answer) {
        return core::Fail(std::move(Answer).error().WithContext("agent authentication failed"));
    }
    if (const core::Json* Error = Answer->Find("error")) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("agent authentication rejected: {}", core::ToCompactJsonText(*Error))
        );
    }
    const core::Json* Result = Answer->Find("result");
    const core::Json* Authenticated = Result != nullptr ? Result->Find("authenticated") : nullptr;
    if (Authenticated == nullptr || !Authenticated->AsBool().value_or(false)) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("agent authentication failed: unexpected answer {}", core::ToCompactJsonText(*Answer))
        );
    }
    return {};
}

core::Result<void> AgentIpcClient::ConnectUnauthenticated(u16 Port, std::string_view Host) {
    Disconnect();
    core::Result<NativeSocket> Connected = ConnectToHost(Host, Port);
    if (!Connected) {
        return core::Fail(std::move(Connected).error());
    }
    Impl->Socket = *Connected;
    SetReceiveTimeout(Impl->Socket, ReceiveTimeout);
    return {};
}

void AgentIpcClient::Disconnect() {
    CloseSocket(Impl->Socket);
    Impl->ReceiveBuffer.clear();
}

bool AgentIpcClient::IsConnected() const noexcept {
    return Impl->Socket != InvalidSocket;
}

core::Result<std::string> AgentIpcClient::SendRawRequest(std::string_view RequestJsonLine) {
    if (!IsConnected()) {
        return core::Fail(core::ErrorCode::Refused, "AgentIpcClient is not connected");
    }
    while (RequestJsonLine.ends_with('\r') || RequestJsonLine.ends_with('\n')) {
        RequestJsonLine.remove_suffix(1);
    }
    if (!SendAllBytes(Impl->Socket, std::string(RequestJsonLine) + "\n")) {
        Disconnect();
        return core::Fail(core::ErrorCode::IoFailed, "socket send failed");
    }
    if (!GetsAnswer(RequestJsonLine)) {
        return std::string();
    }
    std::optional<std::string> Answer = Impl->ReceiveLine();
    if (!Answer) {
        Disconnect();
        return core::Fail(core::ErrorCode::IoFailed, "connection closed while waiting for JSON-RPC response");
    }
    return *std::move(Answer);
}

core::Result<core::Json> AgentIpcClient::Call(std::string_view Method, const core::Json& Params) {
    const core::Json Request{
        {"jsonrpc", "2.0"},
        {"id", Impl->NextRequestId++},
        {"method", std::string(Method)},
        {"params", Params},
    };
    const core::Result<std::string> Answer = SendRawRequest(core::ToCompactJsonText(Request));
    if (!Answer) {
        return core::Fail(Answer.error());
    }
    core::Result<core::Json> Parsed = core::Json::Parse(*Answer);
    if (!Parsed) {
        return core::Fail(
            std::move(Parsed).error().WithContext(std::format("received malformed JSON from IPC server: {}", *Answer))
        );
    }
    return Parsed;
}

}  // namespace plana::agent
