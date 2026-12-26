#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "plana/core/BitStream.h"
#include "plana/core/Random.h"
#include "plana/core/Types.h"
#include "plana/net/LoopbackTransport.h"
#include "plana/net/NetConnections.h"

using namespace plana;

namespace {

constexpr f64 FrameSec = 1.0 / 60.0;

// One machine that accepts and one that connects.
struct TwoMachines {
    explicit TwoMachines(const net::LoopbackOptions& Options = {}, u32 MaxIncoming = 1)
        : Network(Options)
        , HostTransport(Network.MakeTransport())
        , ClientTransport(Network.MakeTransport())
        , Host(*HostTransport, {.MaxIncoming = MaxIncoming})
        , Client(*ClientTransport, {}) {}

    void Step(u32 Frames = 1) {
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            Network.AdvanceTime(FrameSec);
            for (net::NetConnections* const Machine : {&Host, &Client}) {
                Machine->Receive(Network.GetNowSec());
                Machine->Send(Network.GetNowSec());
            }
        }
    }

    void Open() {
        const net::NetConnectionId Id = Client.Connect(HostTransport->GetAddress());
        for (u32 Frame = 0; Frame < 600 && Client.Find(Id) == nullptr; ++Frame) {
            Step();
        }
        REQUIRE(Client.Find(Id) != nullptr);
        REQUIRE(Host.List().size() == 1u);
    }

    [[nodiscard]] net::NetConnection& AtHost() {
        return *Host.Find(Host.List().back());
    }
    [[nodiscard]] net::NetConnection& AtClient() {
        return *Client.Find(Client.List().back());
    }

    net::LoopbackNetwork Network;
    std::unique_ptr<net::LoopbackTransport> HostTransport;
    std::unique_ptr<net::LoopbackTransport> ClientTransport;
    net::NetConnections Host;
    net::NetConnections Client;
};

[[nodiscard]] net::LoopbackOptions BadLine(u64 Seed) {
    return {.LatencySec = 0.06, .JitterSec = 0.05, .LossRate = 0.1f, .DuplicateRate = 0.05f, .Seed = Seed};
}

[[nodiscard]] std::vector<u8> RandomBytes(usize Count, u64 Seed) {
    core::RandomStream Random(Seed);
    std::vector<u8> Bytes(Count);
    for (u8& Byte : Bytes) {
        Byte = static_cast<u8>(Random.NextU64() & 0xFFu);
    }
    return Bytes;
}

[[nodiscard]] std::optional<net::NetCloseReason> CloseReasonOf(net::NetConnections& Machine) {
    std::optional<net::NetCloseReason> Reason;
    for (const net::NetConnectionEvent& Event : Machine.TakeEvents()) {
        if (Event.Closed) {
            Reason = Event.Closed;
        }
    }
    return Reason;
}

}  // namespace

TEST_CASE("Messages of any size arrive whole and in order over a bad line", "[net]") {
    for (const u64 Seed : {1u, 2u, 3u}) {
        INFO("seed " << Seed);
        TwoMachines Two(BadLine(Seed));
        Two.Open();
        std::vector<std::vector<u8>> Sent;
        for (const usize Size : {usize{5}, usize{0}, usize{300'000}, usize{1}, usize{2000}}) {
            Sent.push_back(RandomBytes(Size, Seed + Size));
            Two.AtHost().SendMessage(Sent.back());
            Two.AtClient().SendMessage(Sent.back());
        }
        std::vector<std::vector<u8>> AtClient;
        std::vector<std::vector<u8>> AtHost;
        for (u32 Frame = 0; Frame < 60 * 60 && (AtClient.size() < Sent.size() || AtHost.size() < Sent.size());
             ++Frame) {
            Two.Step();
            while (std::optional<std::vector<u8>> Message = Two.AtClient().TakeMessage()) {
                AtClient.push_back(*std::move(Message));
            }
            while (std::optional<std::vector<u8>> Message = Two.AtHost().TakeMessage()) {
                AtHost.push_back(*std::move(Message));
            }
        }
        CHECK(AtClient == Sent);
        CHECK(AtHost == Sent);
        CHECK(Two.AtHost().GetStats().LostPackets > 0u);
    }
}

TEST_CASE("The sender hears once about each state packet, and never that a lost one arrived", "[net]") {
    TwoMachines Two(BadLine(7));
    Two.Open();
    std::set<u32> SentStates;
    std::set<u32> Received;
    std::set<u32> SaidToArrive;
    std::set<u32> SaidLost;
    const auto Listen = [&] {
        Two.Step();
        for (const net::ReceivedState& State : Two.AtClient().TakeStates()) {
            CHECK(Received.insert(State.PacketNumber).second);
        }
        for (const net::StateDelivery& Delivery : Two.AtHost().TakeStateDeliveries()) {
            CHECK((Delivery.Arrived ? SaidToArrive : SaidLost).insert(Delivery.PacketNumber).second);
        }
    };
    const std::vector<u8> State = RandomBytes(net::MaxStateBytes, 3);
    for (u32 Frame = 0; Frame < 600; ++Frame) {
        SentStates.insert(Two.AtHost().SendState(State));
        Listen();
    }
    for (u32 Frame = 0; Frame < 120; ++Frame) {
        Listen();
    }
    CHECK(SaidToArrive.size() + SaidLost.size() == SentStates.size());
    CHECK(SaidLost.size() > 30u);
    CHECK(SaidToArrive.size() > 400u);
    for (const u32 PacketNumber : SaidToArrive) {
        CHECK(Received.contains(PacketNumber));
        CHECK_FALSE(SaidLost.contains(PacketNumber));
    }
}

TEST_CASE("A large message uses the line and does not wait for each packet", "[net]") {
    TwoMachines Two({.LatencySec = 0.05});
    Two.Open();
    const std::vector<u8> Sent = RandomBytes(usize{4} * 1024u * 1024u, 11);
    Two.AtHost().SendMessage(Sent);
    u32 Frames = 0;
    std::optional<std::vector<u8>> Received;
    while (!Received && Frames < 60 * 60) {
        Two.Step();
        Received = Two.AtClient().TakeMessage();
        ++Frames;
    }
    REQUIRE(Received);
    CHECK(Received == Sent);
    // 256 KB every round trip of 0.1 s would be 1.6 s.
    CHECK(Frames < 60 * 5);
}

TEST_CASE("A connection says how it ended", "[net]") {
    SECTION("closed by the other side") {
        TwoMachines Two;
        Two.Open();
        Two.Client.CloseAll();
        Two.Step(2);
        CHECK(CloseReasonOf(Two.Host) == net::NetCloseReason::Left);
        CHECK(Two.Host.List().empty());
    }
    SECTION("nothing comes any more") {
        TwoMachines Two;
        Two.Open();
        Two.Network.SetOptions({.LossRate = 1.0f});
        Two.Step(60 * 14);
        CHECK(Two.Host.List().size() == 1u);
        Two.Step(60 * 2);
        CHECK(CloseReasonOf(Two.Host) == net::NetCloseReason::TimedOut);
        CHECK(CloseReasonOf(Two.Client) == net::NetCloseReason::TimedOut);
    }
    SECTION("nobody answers") {
        TwoMachines Two({}, 0);
        REQUIRE(Two.Client.Connect(Two.HostTransport->GetAddress()).Value > 0u);
        Two.Step(60 * 6);
        CHECK(CloseReasonOf(Two.Client) == net::NetCloseReason::NoAnswer);
    }
    SECTION("the host is full") {
        TwoMachines Two;
        Two.Open();
        const std::unique_ptr<net::LoopbackTransport> ThirdTransport = Two.Network.MakeTransport();
        net::NetConnections Third(*ThirdTransport, {});
        REQUIRE(Third.Connect(Two.HostTransport->GetAddress()).Value > 0u);
        for (u32 Frame = 0; Frame < 30; ++Frame) {
            Third.Receive(Two.Network.GetNowSec());
            Third.Send(Two.Network.GetNowSec());
            Two.Step();
        }
        CHECK(CloseReasonOf(Third) == net::NetCloseReason::Full);
        CHECK(Two.Host.List().size() == 1u);
    }
}

TEST_CASE("A machine that stood still for a while keeps its connections", "[net]") {
    TwoMachines Two;
    Two.Open();
    Two.Network.AdvanceTime(60.0);
    Two.Step(10);
    CHECK(Two.Host.List().size() == 1u);
    CHECK(Two.Client.List().size() == 1u);
}

TEST_CASE("A program that starts again at the same address replaces its old connection", "[net]") {
    TwoMachines Two;
    Two.Open();
    const net::NetConnectionId Old = Two.Host.List().front();
    REQUIRE(Two.Host.TakeEvents().size() == 1u);
    net::NetConnections Restarted(*Two.ClientTransport, {});
    REQUIRE(Restarted.Connect(Two.HostTransport->GetAddress()).Value > 0u);
    for (u32 Frame = 0; Frame < 30; ++Frame) {
        Two.Network.AdvanceTime(FrameSec);
        for (net::NetConnections* const Machine : {&Two.Host, &Restarted}) {
            Machine->Receive(Two.Network.GetNowSec());
            Machine->Send(Two.Network.GetNowSec());
        }
    }
    REQUIRE(Two.Host.List().size() == 1u);
    CHECK(Two.Host.List().front() != Old);
    CHECK(Restarted.List().size() == 1u);
    CHECK(CloseReasonOf(Two.Host) == net::NetCloseReason::Left);
}

TEST_CASE("Made-up packets open and break nothing", "[net]") {
    TwoMachines Two;
    Two.Open();
    const std::unique_ptr<net::LoopbackTransport> Stranger = Two.Network.MakeTransport();
    core::RandomStream Random(99);
    for (u32 Packet = 0; Packet < 5000; ++Packet) {
        std::vector<u8> Bytes = RandomBytes(static_cast<usize>(Random.NextIntInRange(0, 200)), Random.NextU64());
        if (!Bytes.empty()) {
            Bytes[0] = static_cast<u8>(Random.NextIntInRange(0, 6));
        }
        // From a stranger, and from the client's own address without knowing the connection's token.
        Stranger->Send(Two.HostTransport->GetAddress(), Bytes);
        Two.ClientTransport->Send(Two.HostTransport->GetAddress(), Bytes);
    }
    Two.Step(10);
    CHECK(Two.Host.List().size() == 1u);
    CHECK_FALSE(CloseReasonOf(Two.Host));
}

TEST_CASE("A connection survives packets with changed bits", "[net]") {
    core::RandomStream Random(5);
    u32 Understood = 0;
    for (u32 Round = 0; Round < 5'000; ++Round) {
        net::NetConnection Sender(0.0);
        net::NetConnection Receiver(0.0);
        Sender.SendMessage(RandomBytes(3'000, Round));
        Sender.SendState(RandomBytes(40, Round));
        Sender.Advance(0.1);
        for (std::vector<u8>& Bytes : Sender.TakePackets()) {
            for (i32 Changes = Random.NextIntInRange(1, 4); Changes > 0; --Changes) {
                // Most of what can go wrong is in the header.
                const auto At = static_cast<usize>(Random.NextU64() % std::min<u64>(Bytes.size(), 24u));
                Bytes[At] ^= static_cast<u8>(1u << (Random.NextU64() % 8u));
            }
            core::BitReader Reader(Bytes);
            Understood += Receiver.ReceivePacket(Reader, Bytes.size()) ? 1u : 0u;
        }
        while (const std::optional<std::vector<u8>> Message = Receiver.TakeMessage()) {
            CHECK(Message->size() <= 3'000u);
        }
        Receiver.Advance(0.2);
        CHECK(Receiver.TakePackets().size() < 10u);
    }
    CHECK(Understood > 1'000u);
}
