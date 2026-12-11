#include <array>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "plana/core/ByteIo.h"
#include "plana/core/Types.h"

namespace {

using namespace plana;

struct Pair {
    u32 First = 0;
    u16 Second = 0;
    u16 Third = 0;
};

}  // namespace

TEST_CASE("ReadPod reads a value at an offset and refuses one past the end", "[core][bytes]") {
    const Pair Written{.First = 0x01020304u, .Second = 7u, .Third = 9u};
    std::vector<u8> Bytes{0xAAu, 0xBBu};
    const std::span<const u8> PairBytes = core::BytesOf(Written);
    CHECK(PairBytes.size() == sizeof(Pair));
    Bytes.insert(Bytes.end(), PairBytes.begin(), PairBytes.end());

    const Pair Read = core::ReadPod<Pair>(Bytes, 2u).value_or(Pair{});
    CHECK(Read.First == 0x01020304u);
    CHECK(Read.Second == 7u);
    CHECK(Read.Third == 9u);
    CHECK(core::ReadPod<u16>(Bytes) == u16{0xBBAAu});
    CHECK_FALSE(core::ReadPod<Pair>(Bytes, 3u).has_value());  // one byte short
    CHECK_FALSE(core::ReadPod<u8>(Bytes, Bytes.size()).has_value());
    CHECK_FALSE(core::ReadPod<u8>(Bytes, Bytes.size() + 5u).has_value());
    CHECK(core::ReadPod<u8>(Bytes, Bytes.size() - 1u) == Bytes.back());
}

TEST_CASE("ReadPodArray reads whole elements only", "[core][bytes]") {
    const std::vector<u32> Values{1u, 2u, 0xFFFFFFFFu};
    const std::span<const u8> Bytes = core::BytesOfArray(Values);
    REQUIRE(Bytes.size() == 12u);

    std::vector<u32> Read;
    REQUIRE(core::ReadPodArray(Bytes, Read));
    CHECK(Read == Values);
    REQUIRE(core::ReadPodArray(Bytes.first(0), Read));
    CHECK(Read.empty());

    std::vector<u32> Unchanged{5u};
    CHECK_FALSE(core::ReadPodArray(Bytes.first(7), Unchanged));
    CHECK(Unchanged == std::vector<u32>{5u});

    // Counted read at an offset: exactly fitting, one element too many, offset past the end.
    REQUIRE(core::ReadPodArray(Bytes, 4u, 2u, Read));
    CHECK(Read == std::vector<u32>{2u, 0xFFFFFFFFu});
    CHECK_FALSE(core::ReadPodArray(Bytes, 4u, 3u, Unchanged));
    CHECK_FALSE(core::ReadPodArray(Bytes, 13u, 0u, Unchanged));
    REQUIRE(core::ReadPodArray(Bytes, 12u, 0u, Read));
    CHECK(Read.empty());
    CHECK(Unchanged == std::vector<u32>{5u});
}

TEST_CASE("Big-endian reads, byte writes and text views", "[core][bytes]") {
    const std::array<u8, 5> Png{0x00u, 0x00u, 0x01u, 0x02u, 0x03u};
    CHECK(core::ReadBigEndianU32(Png) == u32{0x00000102u});
    CHECK(core::ReadBigEndianU32(Png, 1u) == u32{0x00010203u});
    CHECK_FALSE(core::ReadBigEndianU32(Png, 2u).has_value());
    CHECK_FALSE(core::ReadBigEndianU32(Png, 9u).has_value());

    std::array<u8, 6> Destination{};
    core::WriteBytes(Destination, 2u, core::TextBytes("abcd"));
    CHECK(core::AsText(Destination).substr(2) == "abcd");
    CHECK(Destination[0] == 0u);
    core::WriteBytes(Destination, 6u, {});
    CHECK(core::AsText(core::TextBytes("plana")) == std::string_view("plana"));
}
