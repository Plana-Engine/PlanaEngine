#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>

#include "plana/core/StringId.h"

namespace {

using plana::operator""_id;
using plana::core::StringId;
using plana::core::StringIdHasher;

inline constexpr StringId Jump = "jump"_id;

// A std::string or a C string never turns into a StringId by itself: mixing names and text is a compile error.
static_assert(!std::is_constructible_v<StringId, std::string>);
static_assert(!std::is_convertible_v<const char*, StringId>);
static_assert(!std::is_convertible_v<std::string_view, StringId>);
static_assert(sizeof(StringId) == sizeof(plana::u64));
static_assert(Jump == StringId::HashOf("jump"));
static_assert(Jump != "Jump"_id);
static_assert(""_id.IsEmpty());
static_assert(StringId{}.IsEmpty());

}  // namespace

TEST_CASE("StringId values are the FNV-1a hash of the text, the same in every run", "[core][string_id]") {
    // Known answers: replays, saves and network messages store these numbers, so they must never change.
    CHECK(Jump.GetValue() == 0xeb1776ddf832a4cdULL);
    CHECK(StringId::FromText("default").GetValue() == 0xebada5168620c5feULL);
}

TEST_CASE("StringId from text equals the literal and gives its text back", "[core][string_id]") {
    const std::string ReadFromData = "jump";
    const StringId FromData = StringId::FromText(ReadFromData);

    CHECK(FromData == Jump);
    CHECK(FromData.GetText() == "jump");
    CHECK_FALSE(FromData.IsEmpty());
    CHECK(StringId::FromText("run") != Jump);
}

TEST_CASE("StringId literals record their text before main", "[core][string_id]") {
    // This name appears nowhere else and never goes through FromText.
    constexpr StringId OnlyInCode = "string_id_test_only_in_code"_id;

    CHECK(OnlyInCode.GetText() == "string_id_test_only_in_code");
}

TEST_CASE("The empty StringId names nothing", "[core][string_id]") {
    CHECK(StringId::FromText("").IsEmpty());
    CHECK(StringId::FromText("") == StringId{});
    CHECK(StringId{}.GetText().empty());
    CHECK(StringId::FromText("a") != StringId{});
}

TEST_CASE("StringId keys hash maps and orders by value", "[core][string_id]") {
    std::unordered_map<StringId, plana::i32, StringIdHasher> Counts;
    Counts[Jump] = 1;
    Counts[StringId::FromText("jump")] += 1;
    Counts["crouch"_id] = 5;

    CHECK(Counts.size() == 2);
    CHECK(Counts.at(Jump) == 2);
    CHECK(StringIdHasher{}(Jump) == static_cast<plana::usize>(Jump.GetValue()));

    const StringId Lower = Jump.GetValue() < "crouch"_id.GetValue() ? Jump : "crouch"_id;
    const StringId Higher = Lower == Jump ? "crouch"_id : Jump;
    CHECK(Lower < Higher);
}
