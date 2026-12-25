#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "McpHttp.h"

namespace {

using plana::agent::ExtractMcpHttpHead;
using plana::agent::McpHttpHead;
using plana::agent::McpHttpRead;

McpHttpRead ReadHead(std::string Buffer) {
    McpHttpHead Head;
    return ExtractMcpHttpHead(Buffer, Head);
}

}  // namespace

TEST_CASE("The head of an MCP request over HTTP is taken out and its body stays", "[agent][ipc]") {
    std::string Buffer = "POST /mcp HTTP/1.1\r\nHOST: x\r\nAuthorization:  bearer abc \r\nContent-Length: 2\r\n\r\n{}";
    McpHttpHead Head;
    REQUIRE(ExtractMcpHttpHead(Buffer, Head) == McpHttpRead::Complete);
    CHECK(Buffer == "{}");
    CHECK(Head.Method == "POST");
    CHECK(Head.Path == "/mcp");
    CHECK(Head.BearerToken == "abc");
    CHECK(Head.BodyBytes == 2u);
    CHECK_FALSE(Head.HasOrigin);

    Buffer = "GET /mcp HTTP/1.1\r\nOrigin: https://example.invalid\r\n\r\n";
    REQUIRE(ExtractMcpHttpHead(Buffer, Head) == McpHttpRead::Complete);
    CHECK(Head.HasOrigin);
    CHECK(Head.BearerToken.empty());
    CHECK(Head.BodyBytes == 0u);
}

TEST_CASE("An MCP request over HTTP waits for its whole head and refuses what it does not understand", "[agent][ipc]") {
    CHECK(ReadHead("POST /mcp HTTP/1.1\r\nContent-Length: 2\r\n") == McpHttpRead::Incomplete);
    CHECK(ReadHead("POST /mcp HTTP/1.1\r\nContent-Length: two\r\n\r\n") == McpHttpRead::Malformed);
    CHECK(ReadHead("POST /mcp HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n") == McpHttpRead::Malformed);
    CHECK(ReadHead("POST /mcp\r\n\r\n") == McpHttpRead::Malformed);
}

TEST_CASE("An MCP answer over HTTP says how long it is", "[agent][ipc]") {
    using plana::agent::MakeMcpHttpResponse;
    using plana::agent::McpHttpStatus;
    CHECK(
        MakeMcpHttpResponse(McpHttpStatus::Ok, "{}") ==
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\n\r\n{}"
    );
    CHECK(MakeMcpHttpResponse(McpHttpStatus::Accepted) == "HTTP/1.1 202 Accepted\r\nContent-Length: 0\r\n\r\n");
}
