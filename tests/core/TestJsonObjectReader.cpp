#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/JsonObjectReader.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace {

using plana::f32;
using plana::f64;
using plana::i32;
using plana::u32;
using plana::u64;
using plana::core::JsonObjectReader;

enum class SampleMode : plana::u8 {
    Walk,
    Run,
    Count,
};

struct SampleItem {
    std::string Clip;
    f32 Weight = 1.0f;
};

// The first error of Reader after Finish, or "" when it succeeded.
std::string FinishError(JsonObjectReader& Reader) {
    std::string Error;
    return Reader.Finish(Error) ? std::string{} : Error;
}

}  // namespace

TEST_CASE(
    "JsonObjectReader reads scalars, vectors and scalar arrays and keeps defaults for absent keys",
    "[core][json]"
) {
    const nlohmann::json Object = {
        {"f64", 2.5},
        {"i32", -7},
        {"u64", 5000000000ull},
        {"color", {0.1, 0.2, 0.3, 1.0}},
        {"weights", {0.5, 1.5}},
        {"offsets", {-1, 2}},
        {"indices", {3, 4, 5}},
    };
    JsonObjectReader Reader(Object, "sample");
    f64 F64 = 0.0;
    i32 I32 = 0;
    u64 U64 = 0;
    plana::core::Vec4 Color{};
    std::vector<f32> Weights;
    std::vector<i32> Offsets;
    std::vector<u32> Indices;
    f32 Absent = 9.0f;
    Reader.Read("f64", F64);
    Reader.Read("i32", I32);
    Reader.Read("u64", U64);
    Reader.Read("color", Color);
    Reader.Read("weights", Weights);
    Reader.Read("offsets", Offsets);
    Reader.Read("indices", Indices);
    Reader.Read("absent", Absent);
    CHECK(FinishError(Reader).empty());
    CHECK(F64 == 2.5);
    CHECK(I32 == -7);
    CHECK(U64 == 5000000000ull);
    CHECK(Color == plana::core::Vec4{0.1f, 0.2f, 0.3f, 1.0f});
    CHECK(Weights == std::vector<f32>{0.5f, 1.5f});
    CHECK(Offsets == std::vector<i32>{-1, 2});
    CHECK(Indices == std::vector<u32>{3u, 4u, 5u});
    CHECK(Absent == 9.0f);
}

TEST_CASE("JsonObjectReader rejects wrong types, out-of-range integers and mixed arrays", "[core][json]") {
    std::vector<u32> Indices{1u};
    const nlohmann::json MixedArrayJson = nlohmann::json{{"indices", {1, -2}}};
    JsonObjectReader MixedArray(MixedArrayJson, "mesh");
    MixedArray.Read("indices", Indices);
    CHECK(FinishError(MixedArray) == "mesh.indices: must be an array of integers from 0 to 4294967295");
    CHECK(Indices == std::vector<u32>{1u});

    i32 Value = 0;
    const nlohmann::json TooBigJson = nlohmann::json{{"value", 3000000000ll}};
    JsonObjectReader TooBig(TooBigJson, "limits");
    TooBig.Read("value", Value);
    CHECK(FinishError(TooBig) == "limits.value: must be an integer from -2147483648 to 2147483647");
}

TEST_CASE("JsonObjectReader reads enums by enumerator name and lists the names on error", "[core][json]") {
    SampleMode Mode = SampleMode::Walk;
    const nlohmann::json GoodJson = nlohmann::json{{"mode", "Run"}};
    JsonObjectReader Good(GoodJson, "gait");
    Good.Read("mode", Mode);
    CHECK(FinishError(Good).empty());
    CHECK(Mode == SampleMode::Run);

    const nlohmann::json BadJson = nlohmann::json{{"mode", "Count"}};
    JsonObjectReader Bad(BadJson, "gait");
    Bad.Read("mode", Mode);
    CHECK(FinishError(Bad) == "gait.mode: unknown value 'Count' (known: Walk, Run)");
    CHECK(Mode == SampleMode::Run);

    const nlohmann::json NotTextJson = nlohmann::json{{"mode", 1}};
    JsonObjectReader NotText(NotTextJson, "gait");
    NotText.Read("mode", Mode);
    CHECK(FinishError(NotText) == "gait.mode: must be a string");
}

TEST_CASE("JsonObjectReader optional fields tell absent from present", "[core][json]") {
    std::optional<f32> Present;
    std::optional<f32> Absent;
    std::optional<SampleMode> Mode;
    const nlohmann::json ReaderJson = nlohmann::json{{"present", 0.0}, {"mode", "Walk"}};
    JsonObjectReader Reader(ReaderJson, "options");
    Reader.Read("present", Present);
    Reader.Read("absent", Absent);
    Reader.Read("mode", Mode);
    CHECK(FinishError(Reader).empty());
    CHECK(Present == std::optional<f32>{0.0f});
    CHECK_FALSE(Absent.has_value());
    CHECK(Mode == std::optional<SampleMode>{SampleMode::Walk});

    std::optional<f32> Wrong;
    const nlohmann::json WrongTypeJson = nlohmann::json{{"value", "x"}};
    JsonObjectReader WrongType(WrongTypeJson, "options");
    WrongType.Read("value", Wrong);
    CHECK_FALSE(Wrong.has_value());
    CHECK(FinishError(WrongType) == "options.value: must be a finite number");
}

TEST_CASE("JsonObjectReader nested objects and arrays of objects report full paths", "[core][json]") {
    const nlohmann::json Object = {
        {"blend", {{"half_life_sec", 0.2}}},
        {"items", {{{"clip", "a"}}, {{"clip", "b"}, {"weight", 0.5}}}},
    };
    f32 HalfLifeSec = 0.0f;
    std::vector<SampleItem> Items;
    const auto ReadItem = [](JsonObjectReader& Item, SampleItem& Out) {
        Item.ReadRequired("clip", Out.Clip);
        Item.Read("weight", Out.Weight);
    };
    JsonObjectReader Reader(Object, "graph");
    Reader.ReadObject("blend", [&HalfLifeSec](JsonObjectReader& Blend) {
        Blend.Read("half_life_sec", HalfLifeSec);
    });
    Reader.ReadArray("items", Items, ReadItem);
    CHECK(FinishError(Reader).empty());
    CHECK(HalfLifeSec == 0.2f);
    REQUIRE(Items.size() == 2u);
    CHECK(Items[0].Clip == "a");
    CHECK(Items[0].Weight == 1.0f);
    CHECK(Items[1].Weight == 0.5f);

    // An unknown key two levels down names its whole path, and the target vector stays as it was.
    const nlohmann::json Typo = {{"items", {{{"clip", "a"}}, {{"clip", "b"}, {"wieght", 0.5}}}}};
    JsonObjectReader TypoReader(Typo, "graph");
    TypoReader.ReadArray("items", Items, ReadItem);
    CHECK(FinishError(TypoReader) == "graph.items[1]: unknown key 'wieght' (known: clip, weight)");
    CHECK(Items.size() == 2u);

    const nlohmann::json MissingJson = nlohmann::json{{"items", {nlohmann::json::object()}}};
    JsonObjectReader Missing(MissingJson, "graph");
    Missing.ReadArray("items", Items, ReadItem);
    CHECK(FinishError(Missing) == "graph.items[0].clip: is required");

    const nlohmann::json NotObjectJson = nlohmann::json{{"items", {1}}, {"blend", 2}};
    JsonObjectReader NotObject(NotObjectJson, "graph");
    NotObject.ReadArray("items", Items, ReadItem);
    CHECK(FinishError(NotObject) == "graph.items[0] must be an object");

    const nlohmann::json BlendNotObjectJson = nlohmann::json{{"blend", 2}};
    JsonObjectReader BlendNotObject(BlendNotObjectJson, "graph");
    BlendNotObject.ReadObject("blend", [](JsonObjectReader&) {});
    CHECK(FinishError(BlendNotObject) == "graph.blend: must be an object");

    const nlohmann::json ItemsNotArrayJson = nlohmann::json{{"items", 2}};
    JsonObjectReader ItemsNotArray(ItemsNotArrayJson, "graph");
    ItemsNotArray.ReadArray("items", Items, ReadItem);
    CHECK(FinishError(ItemsNotArray) == "graph.items: must be an array");
}

TEST_CASE("JsonObjectReader allow-unknown mode and raw passthrough", "[core][json]") {
    const nlohmann::json Object = {{"name", "hair"}, {"vendor_extension", {{"x", 1}}}, {"extras", {{"note", "kept"}}}};
    std::string Name;
    nlohmann::json Extras;
    JsonObjectReader Reader(Object, "spring", JsonObjectReader::UnknownKeys::Allow);
    Reader.Read("name", Name);
    Reader.ReadRaw("extras", Extras);
    CHECK(FinishError(Reader).empty());
    CHECK(Name == "hair");
    CHECK(Extras == nlohmann::json{{"note", "kept"}});

    // The same object in the default mode names the key nothing read.
    JsonObjectReader Strict(Object, "spring");
    Strict.Read("name", Name);
    Strict.ReadRaw("extras", Extras);
    CHECK(FinishError(Strict) == "spring: unknown key 'vendor_extension' (known: name, extras)");

    // An object used as a map: every key is listed and read by name.
    const nlohmann::json MapJson = {{"weights", {{"2", 0.5}, {"7", 1.0}}}};
    JsonObjectReader MapReader(MapJson, "morph");
    std::vector<std::pair<std::string, f32>> Weights;
    MapReader.ReadObject("weights", [&Weights](JsonObjectReader& Map) {
        for (const std::string& Key : Map.Keys()) {
            f32 Weight = 0.0f;
            Map.Read(Key, Weight);
            Weights.emplace_back(Key, Weight);
        }
    });
    CHECK(FinishError(MapReader).empty());
    CHECK(Weights == std::vector<std::pair<std::string, f32>>{{"2", 0.5f}, {"7", 1.0f}});

    // Nested readers inherit the mode.
    const nlohmann::json OuterJson = nlohmann::json{{"inner", {{"extra", 1}}}};
    JsonObjectReader Outer(OuterJson, "outer", JsonObjectReader::UnknownKeys::Allow);
    Outer.ReadObject("inner", [](JsonObjectReader&) {});
    CHECK(FinishError(Outer).empty());
}
