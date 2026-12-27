#include <array>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <vector>

#include "plana/core/BitStream.h"
#include "plana/core/Types.h"

using namespace plana;

TEST_CASE("A BitReader reads back what a BitWriter wrote", "[core][net]") {
    constexpr std::array<i64, 7> Signed{
        0,
        1,
        -1,
        12345,
        -12345,
        std::numeric_limits<i64>::max(),
        std::numeric_limits<i64>::min(),
    };
    core::BitWriter Inner;
    Inner.WriteBits(0b10110u, 5u);
    Inner.WriteText("프라나");
    core::BitWriter Writer;
    Writer.WriteBool(true);
    Writer.WriteBits(~u64{0}, 64u);
    for (const i64 Value : Signed) {
        Writer.WriteSigned(Value);
    }
    Writer.WriteUnsigned(~u64{0});
    Writer.Append(Inner.GetBytes(), Inner.GetBitCount());
    Writer.WriteBits(5u, 3u);

    core::BitReader Reader(Writer.GetBytes());
    CHECK(Reader.ReadBool());
    CHECK(Reader.ReadBits(64u) == ~u64{0});
    for (const i64 Value : Signed) {
        CHECK(Reader.ReadSigned() == Value);
    }
    CHECK(Reader.ReadUnsigned() == ~u64{0});
    CHECK(Reader.ReadBits(5u) == 0b10110u);
    CHECK(Reader.ReadText(100) == "프라나");
    CHECK(Reader.ReadBits(3u) == 5u);
    CHECK_FALSE(Reader.HasFailed());
}

TEST_CASE("Small numbers take few bits", "[core][net]") {
    core::BitWriter Writer;
    Writer.WriteSigned(-3);
    CHECK(Writer.GetBitCount() == 5u);
    CHECK(core::BitsFor(0u) == 0u);
    CHECK(core::BitsFor(1u) == 1u);
    CHECK(core::BitsFor(256u) == 9u);
}

TEST_CASE("A BitReader fails for good on bytes that end early or lie about a length", "[core][net]") {
    core::BitWriter Writer;
    Writer.WriteUnsigned(1'000'000u);
    core::BitReader LongText(Writer.GetBytes());
    CHECK(LongText.ReadText(2'000'000).empty());
    CHECK(LongText.HasFailed());
    CHECK(LongText.ReadBits(1u) == 0u);

    core::BitReader AboveMax(Writer.GetBytes());
    CHECK(AboveMax.ReadUnsigned(10u) == 0u);
    CHECK(AboveMax.HasFailed());

    const std::vector<u8> Endless(64, 0xFFu);
    core::BitReader NeverStops(Endless);
    CHECK(NeverStops.ReadUnsigned() == 0u);
    CHECK(NeverStops.HasFailed());
}
