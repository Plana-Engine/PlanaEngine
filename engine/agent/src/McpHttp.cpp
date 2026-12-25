#include "McpHttp.h"

#include <format>
#include <optional>
#include <utility>

#include "plana/agent/JsonRpcFraming.h"
#include "plana/core/AsciiText.h"

namespace plana::agent {

namespace {

constexpr std::string_view LineEnd = "\r\n";
constexpr std::string_view HeaderEnd = "\r\n\r\n";

// Cuts the text before Separator, or all of it, off the front of Text.
[[nodiscard]] std::string_view TakeUntil(std::string_view& Text, std::string_view Separator) {
    const usize Found = Text.find(Separator);
    const std::string_view Taken = Text.substr(0, Found);
    Text = Found == std::string_view::npos ? std::string_view{} : Text.substr(Found + Separator.size());
    return Taken;
}

[[nodiscard]] std::string_view TrimSpaces(std::string_view Text) {
    const usize First = Text.find_first_not_of(" \t");
    return First == std::string_view::npos ? std::string_view{}
                                           : Text.substr(First, Text.find_last_not_of(" \t") - First + 1);
}

[[nodiscard]] std::string_view GetReason(McpHttpStatus Status) {
    switch (Status) {
        case McpHttpStatus::Ok:
            return "OK";
        case McpHttpStatus::Accepted:
            return "Accepted";
        case McpHttpStatus::NotFound:
            return "Not Found";
        case McpHttpStatus::MethodNotAllowed:
            return "Method Not Allowed";
    }
    return "";
}

}  // namespace

McpHttpRead ExtractMcpHttpHead(std::string& Buffer, McpHttpHead& OutHead) {
    const usize End = Buffer.find(HeaderEnd);
    if (End == std::string::npos) {
        return McpHttpRead::Incomplete;
    }
    std::string_view Lines = std::string_view(Buffer).substr(0, End);
    std::string_view FirstLine = TakeUntil(Lines, LineEnd);
    const std::string_view Headers = Lines;

    McpHttpHead Head;
    Head.Method = TakeUntil(FirstLine, " ");
    Head.Path = TakeUntil(FirstLine, " ");
    if (!FirstLine.starts_with("HTTP/1.1")) {
        return McpHttpRead::Malformed;
    }
    bool HasLength = false;
    while (!Lines.empty()) {
        std::string_view Value = TakeUntil(Lines, LineEnd);
        const std::string Name = core::ToLowerAscii(TakeUntil(Value, ":"));
        Value = TrimSpaces(Value);
        constexpr std::string_view Bearer = "bearer ";
        if (Name == "transfer-encoding") {
            return McpHttpRead::Malformed;
        }
        if (Name == "authorization" && core::ToLowerAscii(Value.substr(0, Bearer.size())) == Bearer) {
            Head.BearerToken = TrimSpaces(Value.substr(Bearer.size()));
        }
        Head.HasOrigin = Head.HasOrigin || Name == "origin";
        HasLength = HasLength || Name == "content-length";
    }
    if (HasLength) {
        const std::optional<usize> Length = ReadContentLength(Headers);
        if (!Length.has_value()) {
            return McpHttpRead::Malformed;
        }
        Head.BodyBytes = *Length;
    }
    OutHead = std::move(Head);
    Buffer.erase(0, End + HeaderEnd.size());
    return McpHttpRead::Complete;
}

std::string MakeMcpHttpResponse(McpHttpStatus Status, std::string_view JsonBody) {
    return std::format(
        "HTTP/1.1 {} {}\r\n{}Content-Length: {}\r\n\r\n{}",
        static_cast<u32>(Status),
        GetReason(Status),
        JsonBody.empty() ? "" : "Content-Type: application/json\r\n",
        JsonBody.size(),
        JsonBody
    );
}

}  // namespace plana::agent
