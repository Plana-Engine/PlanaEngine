#include <array>
#include <bit>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cmath>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "TestJsonText.h"
#include "TestResult.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"

using plana::core::Json;

TEST_CASE("Json preserves comment delimiters inside strings while skipping surrounding comments", "[core]") {
    const Json Parsed = plana::test::ValueOf(Json::Parse(R"({
        /* asset */ "path": "engine://textures/stone",
        "pattern": "a/*b*/c" // literal delimiters
    })"));
    CHECK(Parsed == Json{{"path", "engine://textures/stone"}, {"pattern", "a/*b*/c"}});
}

TEST_CASE("Json builds objects and arrays and keeps members sorted", "[core]") {
    using namespace plana;

    Json Entry{{"name", "Chisa"}, {"scale", 1.5}, {"tags", Json::MakeArray({"hero", "npc"})}};
    REQUIRE(Entry.IsObject());
    Entry["hidden"] = true;
    Entry["count"] = 3;
    REQUIRE(Entry.Size() == 5u);
    CHECK(std::next(Entry.Members().begin(), 0)->first == "count");
    CHECK(std::next(Entry.Members().begin(), 1)->first == "hidden");
    CHECK(std::next(Entry.Members().begin(), 4)->first == "tags");

    CHECK(Json{1, 2, 3}.IsArray());
    CHECK(Json{{"a", 1}, {2, 3}}.IsArray());
    CHECK(Json{}.IsNull());
    CHECK(Json(nullptr).IsNull());
    CHECK(Json::MakeObject().IsObject());
    CHECK(Json::MakeObject().IsEmpty());
    CHECK(Json::MakeArray().IsEmpty());
    CHECK(Json("").IsEmpty());
    CHECK_FALSE(Json(0).IsEmpty());

    CHECK(Json(std::vector<std::string>{"a", "b"}) == Json::MakeArray({"a", "b"}));
    CHECK(Json(std::array<f32, 2>{1.0f, 2.0f}) == Json::MakeArray({1.0, 2.0}));

    Json Built;
    Built["a"]["b"] = 1;
    CHECK(Built == Json{{"a", Json{{"b", 1}}}});
    Json List;
    List.PushBack(1);
    List.PushBack("two");
    CHECK(List == Json{1, "two"});
    Built.Erase("other");
    CHECK(Built.Contains("a"));
    Built.Erase("a");
    CHECK(Built.IsEmpty());
    Built.Erase("a");
    CHECK(Built.IsEmpty());
    List.Erase("a");
    CHECK(List == Json{1, "two"});
}

TEST_CASE("Json readers check the type and never insert", "[core]") {
    using namespace plana;

    const Json Value{
        {"flag", true},
        {"small", 7},
        {"negative", -3},
        {"big", std::numeric_limits<u64>::max()},
        {"float", 2.5},
        {"huge", 1e300},
        {"text", "hi"},
        {"list", Json::MakeArray({1, 2})},
    };
    CHECK(Value.Find("flag")->AsBool() == true);
    CHECK_FALSE(Value.Find("small")->AsBool().has_value());
    CHECK(Value.Find("small")->AsI32() == 7);
    CHECK(Value.Find("small")->AsU32() == 7u);
    CHECK(Value.Find("small")->AsF32() == 7.0f);
    CHECK(Value.Find("negative")->AsI64() == -3);
    CHECK_FALSE(Value.Find("negative")->AsU64().has_value());
    CHECK_FALSE(Value.Find("negative")->AsU32().has_value());
    CHECK(Value.Find("big")->AsU64() == std::numeric_limits<u64>::max());
    CHECK_FALSE(Value.Find("big")->AsI64().has_value());
    CHECK_FALSE(Value.Find("big")->AsI32().has_value());
    CHECK(Value.Find("big")->AsF64().has_value());
    CHECK(Value.Find("float")->AsF64() == 2.5);
    CHECK_FALSE(Value.Find("float")->AsI64().has_value());
    CHECK(Value.Find("huge")->AsF64().has_value());
    CHECK_FALSE(Value.Find("huge")->AsF32().has_value());
    CHECK(*Value.Find("text")->AsString() == "hi");
    CHECK(Value.Find("flag")->AsString() == nullptr);
    CHECK_FALSE(Value.Find("text")->AsF64().has_value());
    CHECK(Value.Find("missing") == nullptr);
    CHECK_FALSE(Value.Contains("missing"));
    CHECK(Value.Find("list")->Element(1)->AsI32() == 2);
    CHECK(Value.Find("list")->Element(2) == nullptr);
    CHECK(Value.Find("list")->Find("x") == nullptr);
    CHECK(Value.Element(0) == nullptr);
    CHECK(Value.Find("text")->Elements().empty());
    CHECK(Value.Find("text")->Members().empty());
    CHECK(Value.Find("text")->Size() == 0u);
    CHECK(Json(std::nan("")).IsNumber());
    CHECK_FALSE(Json(std::nan("")).AsF64().has_value());
    CHECK(Value.Size() == 8u);

    Json Mutable = Value;
    REQUIRE(Mutable.Find("small") != nullptr);
    *Mutable.Find("small") = 8;
    Mutable.Find("list")->Elements()[0] = "first";
    Mutable["big"] = false;
    CHECK(Mutable.Find("small")->AsI32() == 8);
    CHECK(*Mutable.Find("list")->Element(0)->AsString() == "first");
    CHECK(Mutable.Find("big")->AsBool() == false);
    CHECK(Mutable.Find("nothing") == nullptr);
}

TEST_CASE("Json compares numbers by value and parses text without exceptions", "[core]") {
    using namespace plana;

    CHECK(Json(1) == Json(1.0));
    CHECK(Json(1) == Json(u64{1}));
    CHECK(Json(-1) != Json(u64{1}));
    CHECK(Json(u64{5}) == Json(5));
    CHECK(Json(true) != Json(1));
    CHECK(Json("a") == "a");
    CHECK(Json("a") != Json("b"));
    CHECK(Json() == Json(nullptr));
    CHECK(Json(true) == Json(true));
    CHECK(Json{1, 2} != Json{1, 3});
    CHECK(Json{{"a", 1}} != Json{{"b", 1}});
    CHECK(Json{{"a", 1}} != Json::MakeArray({1}));

    const plana::core::Result<Json> ParsedText =
        Json::Parse(R"({"b": [1, -2, 3.5, null, true, "s"], "a": {"c": 18446744073709551615}})");
    REQUIRE(ParsedText.has_value());
    const Json Document = ParsedText.value_or(Json());
    const Json* Parsed = &Document;
    CHECK(Parsed->Members().begin()->first == "a");
    CHECK(Parsed->Find("b")->Element(0)->GetKind() == Json::Kind::Unsigned);
    CHECK(Parsed->Find("b")->Element(1)->GetKind() == Json::Kind::Integer);
    CHECK(Parsed->Find("b")->Element(2)->GetKind() == Json::Kind::Number);
    CHECK(Parsed->Find("b")->Element(3)->IsNull());
    CHECK(Parsed->Find("b")->Element(4)->IsBool());
    CHECK(Parsed->Find("b")->Element(5)->IsString());
    CHECK(Parsed->Find("a")->Find("c")->AsU64() == std::numeric_limits<u64>::max());
    CHECK(plana::test::ValueOf(Json::Parse("[1, [2, [3]]]")) == Json{1, Json{2, Json::MakeArray({3})}});
    const Json Duplicates = Json::Parse(R"({"k": 1, "k": 2})").value_or(Json());
    CHECK(Duplicates.Find("k")->AsI32() == 2);

    const std::string Error = plana::test::FailureMessage(Json::Parse("{\n  \"a\": }"));
    CHECK(Error == R"(parse error at line 2, column 8 near '"a": }')");
    CHECK_FALSE(Json::Parse("[1] trailing").has_value());
    CHECK_FALSE(Json::Parse("").has_value());
    const Json Commented = Json::Parse("// header\n{\"a\": 1 /* inline */}").value_or(Json());
    CHECK(Commented.Find("a")->AsI32() == 1);

    CHECK(
        core::ToCompactJsonText(Json{{"b", 1}, {"a", Json{1.5, "x", nullptr, false}}}) ==
        R"({"a":[1.5,"x",null,false],"b":1})"
    );
    CHECK(core::ToCanonicalJsonText(Json{{"a", 1}}) == "{\n  \"a\": 1\n}\n");
}

TEST_CASE("Canonical JSON puts the keys that say what an object is first", "[core]") {
    using namespace plana;

    const Json Module{{"angle_deg", 10.0}, {"speed_mps", Json{{"random", Json{0.3, 0.6}}}}, {"type", "ConeVelocity"}};
    CHECK(
        core::ToCanonicalJsonText(Module) ==
        "{\n  \"type\": \"ConeVelocity\",\n  \"angle_deg\": 10.0,\n  \"speed_mps\": {\n    \"random\": [0.3, 0.6]\n  "
        "}\n}\n"
    );
    const Json Header{{"entities", Json::MakeArray()}, {"name", Json{{"x", 1}}}, {"schema_version", 5}, {"a", 1}};
    CHECK(
        core::ToCanonicalJsonText(Header) ==
        "{\n  \"schema_version\": 5,\n  \"name\": {\n    \"x\": 1\n  },\n  \"a\": 1,\n  \"entities\": []\n}\n"
    );
}

TEST_CASE("Json merge patch follows RFC 7386", "[core]") {
    Json Target{{"a", "b"}, {"c", Json{{"d", "e"}, {"f", "g"}}}};
    Target.MergePatch(Json{{"a", "z"}, {"c", Json{{"f", nullptr}}}});
    CHECK(Target == Json{{"a", "z"}, {"c", Json{{"d", "e"}}}});

    Json Scalar = 5;
    Scalar.MergePatch(Json{{"x", 1}});
    CHECK(Scalar == Json{{"x", 1}});
    Scalar.MergePatch(Json::MakeArray({1}));
    CHECK(Scalar == Json::MakeArray({1}));
}

TEST_CASE("Json parses and writes text: integer kinds, big numbers, non-finite floats, one-item braces", "[core]") {
    using namespace plana;

    const plana::core::Result<Json> ParsedText =
        Json::Parse(R"({"a": [1, -2, 2.5, "s", true, null], "o": {"k": 18446744073709551615}})");
    REQUIRE(ParsedText.has_value());
    const Json Parsed = ParsedText.value_or(Json());
    CHECK(Parsed.Find("a")->Element(0)->GetKind() == Json::Kind::Unsigned);
    CHECK(Parsed.Find("a")->Element(1)->GetKind() == Json::Kind::Integer);
    CHECK(core::ToCompactJsonText(Parsed) == "{\"a\":[1,-2,2.5,\"s\",true,null],\"o\":{\"k\":18446744073709551615}}");
    CHECK(plana::test::ValueOf(Json::Parse(core::ToCompactJsonText(Parsed))) == Parsed);
    CHECK(core::ToCompactJsonText(Json(std::nan(""))) == "null");
    CHECK(core::ToCompactJsonText(Json("tab\there")) == "\"tab\\there\"");
    CHECK_FALSE(Json::Parse("{").has_value());

    const Json Item{{"x", 1}};
    const Json Wrapped{{"items", {Item}}};
    REQUIRE(Wrapped["items"].IsArray());
    CHECK(Wrapped["items"].Size() == 1u);
    CHECK(Wrapped["items"][0] == Item);
    const Json Pair{{"pair", {Item, Item}}};
    CHECK(Pair["pair"].Size() == 2u);
    CHECK(Json::MakeArray({Item}).Size() == 1u);
    CHECK(Json::MakeArray({Item})[0] == Item);
}

TEST_CASE("Json refuses text nested so deep that visiting it would use up the stack", "[core]") {
    const auto Nested = [](plana::usize Levels) {
        return std::string(Levels, '[') + std::string(Levels, ']');
    };
    CHECK(Json::Parse(Nested(256)).has_value());
    const plana::core::Result<Json> TooDeep = Json::Parse(Nested(300'000));
    REQUIRE_FALSE(TooDeep.has_value());
    CHECK_THAT(TooDeep.error().Message, Catch::Matchers::ContainsSubstring("256 levels"));
}

TEST_CASE("Json index operators, element erase and StringOr", "[core]") {
    const Json Object{{"name", "Chisa"}, {"count", 3}, {"list", Json::MakeArray({10, 20})}};
    CHECK(Object["name"] == "Chisa");
    CHECK(Object["missing"].IsNull());
    CHECK(Object["list"][1] == 20);
    CHECK(Object["list"][5].IsNull());
    CHECK(Object[0].IsNull());
    CHECK(Object.StringOr("name") == "Chisa");
    CHECK(Object.StringOr("count", "none") == "none");
    CHECK(Object.StringOr("missing").empty());

    Json List;
    List[2] = "c";
    REQUIRE(List.IsArray());
    CHECK(List.Size() == 3u);
    CHECK(List[0].IsNull());
    List[0] = "a";
    REQUIRE(List.Element(0) != nullptr);
    *List.Element(1) = "b";
    CHECK(List == Json::MakeArray({"a", "b", "c"}));
    CHECK(List.Element(3) == nullptr);
    List.EraseElement(1);
    List.EraseElement(5);
    CHECK(List == Json::MakeArray({"a", "c"}));
    Json Text("x");
    CHECK(Text.Element(0) == nullptr);
    Text.EraseElement(0);
    CHECK(Text == "x");
}

TEST_CASE("Json member references stay valid while other members are added", "[core]") {
    Json Assets = Json::MakeObject();
    Assets["m"] = "mesh";
    const Json& Mesh = Assets["m"];
    for (char Letter = 'a'; Letter <= 'z'; ++Letter) {
        Assets[std::string(1, Letter) + "_alias"] = Assets["m"];
    }
    CHECK(Mesh == "mesh");
    CHECK(Assets["a_alias"] == "mesh");
    CHECK(Assets.Size() == 27u);
}

namespace {

template <typename ValueType>
concept HasElementsView = requires(ValueType&& Value) { std::forward<ValueType>(Value).Elements(); };
template <typename ValueType>
concept HasMembersView = requires(ValueType&& Value) { std::forward<ValueType>(Value).Members(); };

}  // namespace

TEST_CASE("Json views refuse temporaries, so a range-for never reads a destroyed value", "[core]") {
    STATIC_CHECK_FALSE(HasElementsView<Json>);
    STATIC_CHECK_FALSE(HasElementsView<const Json>);
    STATIC_CHECK_FALSE(HasMembersView<Json>);
    STATIC_CHECK(HasElementsView<Json&>);
    STATIC_CHECK(HasElementsView<const Json&>);
    STATIC_CHECK(HasMembersView<const Json&>);

    const Json Named = Json::MakeArray({1, 2});
    CHECK(Named.Elements().size() == 2u);
}

TEST_CASE("Json holds an f32 as its shortest decimal and an f64 exactly", "[core]") {
    using namespace plana;

    CHECK(Json(0.01f) == Json(0.01));
    CHECK(Json(std::numeric_limits<f32>::max()).AsF32() == std::numeric_limits<f32>::max());
    CHECK(Json(std::numeric_limits<f32>::denorm_min()).AsF32() == std::numeric_limits<f32>::denorm_min());
    for (u32 Bits = 1u; Bits < 0x7F800000u; Bits += 104'729u) {
        const f32 Number = std::bit_cast<f32>(Bits);
        if (Json(Number).AsF32() != Number) {
            FAIL("f32 bits " << Bits << " changed");
        }
    }
    // All of these are exact in an f32 too, whose shorter text would move them by up to 25 mm.
    for (const f64 Position : {1234567.125, 131072.0625, 65536.03125}) {
        const Json Read = test::ParseJsonText(core::ToCanonicalJsonText(Json{{"x", Position}}));
        CHECK(Read["x"].AsF64() == Position);
    }
}
