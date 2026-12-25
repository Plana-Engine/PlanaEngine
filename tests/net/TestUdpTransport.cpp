#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "plana/core/Timer.h"
#include "plana/core/Types.h"
#include "plana/net/NetConnections.h"
#include "plana/net/UdpTransport.h"

using namespace plana;

TEST_CASE("An address is an IPv4 number with or without a port", "[net]") {
    core::Result<std::unique_ptr<net::UdpTransport>> Transport = net::UdpTransport::Open(0);
    REQUIRE(Transport);
    const auto Read = [&](std::string_view Text) {
        const core::Result<net::NetAddress> Address = net::UdpTransport::ParseAddress(Text);
        return Address ? (*Transport)->DescribeAddress(*Address) : std::string("refused");
    };
    CHECK(Read("192.168.0.5:1234") == "192.168.0.5:1234");
    CHECK(Read("10.0.0.7") == "10.0.0.7:7777");
    CHECK(Read("localhost:80") == "127.0.0.1:80");
    for (const std::string_view Wrong :
         {"", "1.2.3", "1.2.3.4.5", "1.2.3.256", "1.2.3.4:", "1.2.3.4:0", "1.2.3.4:70000", "example.com", "1..2.3"}) {
        INFO(Wrong);
        CHECK(Read(Wrong) == "refused");
    }
}

TEST_CASE("Two machines talk over real UDP", "[net]") {
    core::Result<std::unique_ptr<net::UdpTransport>> HostTransport = net::UdpTransport::Open(0);
    core::Result<std::unique_ptr<net::UdpTransport>> ClientTransport = net::UdpTransport::Open(0);
    REQUIRE(HostTransport);
    REQUIRE(ClientTransport);
    net::NetConnections Host(**HostTransport, {.MaxIncoming = 1});
    net::NetConnections Client(**ClientTransport, {});
    const core::Result<net::NetAddress> Address =
        net::UdpTransport::ParseAddress(std::format("localhost:{}", (*HostTransport)->GetPort()));
    REQUIRE(Address);
    const net::NetConnectionId Id = Client.Connect(*Address);

    const std::vector<u8> Sent(100'000, 42u);
    bool HasSent = false;
    std::optional<std::vector<u8>> Received;
    const core::Timer Clock;
    while (!Received && Clock.ElapsedMs() < 20'000.0) {
        for (net::NetConnections* const Machine : {&Host, &Client}) {
            Machine->Receive(Clock.ElapsedMs() / 1000.0);
            Machine->Send(Clock.ElapsedMs() / 1000.0);
        }
        if (net::NetConnection* const Open = Client.Find(Id); Open != nullptr && !HasSent) {
            Open->SendMessage(Sent);
            HasSent = true;
        }
        for (const net::NetConnectionId Each : Host.List()) {
            Received = Host.Find(Each)->TakeMessage();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(Received);
    CHECK(*Received == Sent);
}

TEST_CASE("A UDP port that is taken is an error that names it", "[net]") {
    core::Result<std::unique_ptr<net::UdpTransport>> First = net::UdpTransport::Open(0);
    REQUIRE(First);
    const core::Result<std::unique_ptr<net::UdpTransport>> Second = net::UdpTransport::Open((*First)->GetPort());
    REQUIRE_FALSE(Second);
    CHECK(Second.error().Message.contains(std::format("{}", (*First)->GetPort())));
}
