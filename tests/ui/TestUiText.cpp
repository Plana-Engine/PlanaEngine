#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Approx;

namespace {

core::Json ParseJson(std::string_view Text) {
    const core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return Parsed.value_or(core::Json());
}

struct TextTestWorld {
    ui::UiWorld Ui;

    explicit TextTestWorld(u32 AtlasSizePixels = 2048)
        : Ui(ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader(), .GlyphAtlasSizePixels = AtlasSizePixels}) {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        ui::NodeComponent RootNode{};
        RootNode.Width = ui::UiLength::Percent(100.0f);
        RootNode.Height = ui::UiLength::Percent(100.0f);
        RootNode.FlexDirection = ui::UiFlexDirection::Column;
        RootNode.AlignItems = ui::UiAlignItems::FlexStart;
        Root = Ui.GetWorld().Spawn();
        Ui.GetWorld().AddOrReplace<ui::NodeComponent>(Root, RootNode);
    }

    world::EntityId Root{};

    world::World& Entities() {
        return Ui.GetWorld();
    }

    void SetStrings(const char* JsonText) {
        const core::Json Parsed = ParseJson(JsonText);
        core::Result<ui::UiStringTable> Table = ui::UiStringTable::FromJson(Parsed);
        REQUIRE(Table);
        Entities().SetResource(std::move(*Table));
    }

    world::EntityId SpawnText(
        const std::string& Key,
        std::optional<f32> WidthPixels = std::nullopt,
        ui::TextLayoutComponent Layout = {},
        ui::UiTextArgs Args = {}
    ) {
        world::World& Target = Entities();
        ui::NodeComponent Node{};
        if (WidthPixels) {
            Node.Width = ui::UiLength::Px(*WidthPixels);
        }
        const world::EntityId Entity = Target.Spawn();
        Target.AddOrReplace<ui::NodeComponent>(Entity, Node);
        Target.AddOrReplace<world::ChildOfComponent>(Entity, world::ChildOfComponent{.Parent = Target.MakeRef(Root)});
        Target.AddOrReplace<ui::TextComponent>(
            Entity,
            ui::TextComponent{.Key = core::StringId::FromText(Key), .Args = std::move(Args), .Style = "body"_id}
        );
        Target.AddOrReplace<ui::TextLayoutComponent>(Entity, Layout);
        return Entity;
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    const ui::TextRuntimeComponent& Laid(world::EntityId Entity) {
        const auto* Found = Entities().TryGet<ui::TextRuntimeComponent>(Entity);
        REQUIRE(Found != nullptr);
        return *Found;
    }

    const ui::NodeRuntimeComponent& Placed(world::EntityId Entity) {
        const auto* Found = Entities().TryGet<ui::NodeRuntimeComponent>(Entity);
        REQUIRE(Found != nullptr);
        return *Found;
    }
};

f32 LeftmostGlyph(const ui::TextRuntimeComponent& Text) {
    f32 Left = 1.0e9f;
    for (const core::UiQuad& Glyph : Text.Glyphs) {
        Left = std::min(Left, Glyph.Min.x);
    }
    return Left;
}

f32 RightmostGlyph(const ui::TextRuntimeComponent& Text) {
    f32 Right = -1.0e9f;
    for (const core::UiQuad& Glyph : Text.Glyphs) {
        Right = std::max(Right, Glyph.Min.x + Glyph.Size.x);
    }
    return Right;
}

}  // namespace

TEST_CASE("Text args read and write as an object of strings, numbers and booleans", "[ui][text]") {
    const core::Json Parsed = ParseJson(R"({"ammo": 12, "name": "레아", "ready": true})");
    core::Result<ui::UiTextArgs> Read = core::FieldCodec<ui::UiTextArgs>::FromJson(Parsed);
    REQUIRE(Read);
    const ui::UiTextArgs& Args = *Read;
    REQUIRE(Args.Values.size() == 3u);
    CHECK(Args.Values[0].first == "ammo");
    CHECK(ui::UiTextArgs::FormatValue(*Args.Find("ammo")) == "12");
    CHECK(ui::UiTextArgs::FormatValue(*Args.Find("name")) == "레아");
    CHECK(ui::UiTextArgs::FormatValue(*Args.Find("ready")) == "true");
    CHECK(ui::UiTextArgs::FormatValue(core::Json(1.5)) == "1.5");
    CHECK(core::FieldCodec<ui::UiTextArgs>::ToJson(Args) == Parsed);

    const core::Json Nested = ParseJson(R"({"list": [1, 2]})");
    CHECK_FALSE(core::FieldCodec<ui::UiTextArgs>::FromJson(Nested));
    CHECK_FALSE(core::FieldCodec<ui::UiTextArgs>::FromJson(core::Json("text")));

    const core::TypeDescriptor& Text = ui::TextComponent::DescribeType();
    REQUIRE(Text.Fields.size() == 3u);
    CHECK(Text.Fields[0].JsonKey == "key");
    CHECK(Text.Fields[1].JsonKey == "args");
    CHECK(Text.Fields[2].JsonKey == "style");
}

TEST_CASE("Text reads its string from the string table and fills in its arguments", "[ui][text]") {
    TextTestWorld Test;
    Test.SetStrings(R"({"hud.ammo": "탄약 {ammo} / {max}", "hud.unknown": "{missing} 남음"})");
    ui::UiTextArgs Args;
    Args.Set("ammo", core::Json(12));
    Args.Set("max", core::Json(30));
    const world::EntityId Ammo = Test.SpawnText("hud.ammo", std::nullopt, {}, Args);
    const world::EntityId Unknown = Test.SpawnText("hud.unknown");
    const world::EntityId Missing = Test.SpawnText("hud.not_in_table");
    Test.Update();
    CHECK(Test.Laid(Ammo).String == "탄약 12 / 30");
    CHECK(Test.Laid(Unknown).String == "{missing} 남음");
    CHECK(Test.Laid(Missing).String == "hud.not_in_table");

    Test.Entities().Get<ui::TextComponent>(Ammo).Args.Set("ammo", core::Json(11));
    Test.Update();
    CHECK(Test.Laid(Ammo).String == "탄약 11 / 30");

    const core::Json Bad = ParseJson(R"({"hud.count": 3})");
    CHECK_FALSE(ui::UiStringTable::FromJson(Bad));
}

TEST_CASE("A text node is as large as its text, and a narrower node wraps it", "[ui][text]") {
    TextTestWorld Test;
    Test.SetStrings(
        R"({"line": "PlanaEngine 엔진 2026", "long": "한글 English 섞인 긴 문장은 상자 너비에서 줄을 바꾼다 12345"})"
    );
    const world::EntityId Line = Test.SpawnText("line");
    const world::EntityId Long = Test.SpawnText("long", 240.0f);
    Test.Update();

    const ui::TextRuntimeComponent& One = Test.Laid(Line);
    CHECK(One.LineCount == 1u);
    CHECK(One.Glyphs.size() == 17u);
    CHECK(One.SizePixels.y == Approx(40.0f));
    CHECK(Test.Placed(Line).SizePixels.x >= One.SizePixels.x);
    CHECK(Test.Placed(Line).SizePixels.x <= One.SizePixels.x + 1.0f);
    CHECK(Test.Placed(Line).SizePixels.y == Approx(40.0f));

    const ui::TextRuntimeComponent& Wrapped = Test.Laid(Long);
    CHECK(Wrapped.LineCount >= 3u);
    CHECK(Wrapped.SizePixels.x <= 241.0f);
    CHECK(Test.Placed(Long).SizePixels.y == Approx(40.0f * static_cast<f32>(Wrapped.LineCount)));
    for (const core::UiQuad& Glyph : Wrapped.Glyphs) {
        CHECK(Glyph.Min.x >= -6.0f);
        CHECK(Glyph.Min.x + Glyph.Size.x <= 247.0f);
        CHECK(Glyph.UvMin.x >= 0.0f);
        CHECK(Glyph.UvMax.y <= 1.0f);
    }
}

TEST_CASE("An absolute text node with a max width is as tall as its wrapped lines", "[ui][text]") {
    TextTestWorld Test;
    Test.SetStrings(R"({"long": "한글 English 섞인 긴 문장은 상자 너비에서 줄을 바꾼다 12345"})");
    const world::EntityId Tip = Test.SpawnText("long");
    auto& Node = Test.Entities().Get<ui::NodeComponent>(Tip);
    Node.PositionType = ui::UiPositionType::Absolute;
    Node.MaxWidth = ui::UiLength::Px(256.0f);
    Node.Padding.Left = ui::UiLength::Px(8.0f);
    Node.Padding.Right = ui::UiLength::Px(8.0f);
    Test.Update();

    const ui::TextRuntimeComponent& Wrapped = Test.Laid(Tip);
    CHECK(Wrapped.LineCount >= 3u);
    CHECK(Test.Placed(Tip).SizePixels.x <= 256.0f);
    CHECK(Test.Placed(Tip).SizePixels.y == Approx(40.0f * static_cast<f32>(Wrapped.LineCount)));
}

TEST_CASE("Text lines break at spaces, between Hangul syllables, at line breaks or nowhere", "[ui][text]") {
    TextTestWorld Test;
    Test.SetStrings(R"({"words": "alpha beta", "hangul": "가나다라마바사아자차카타", "lines": "첫 줄\n\n셋째 줄"})");
    const world::EntityId ByWord = Test.SpawnText("words", 130.0f);
    const world::EntityId ByCharacter =
        Test.SpawnText("words", 130.0f, ui::TextLayoutComponent{.LineBreak = ui::UiLineBreak::AnyCharacter});
    const world::EntityId NoWrap =
        Test.SpawnText("words", 40.0f, ui::TextLayoutComponent{.LineBreak = ui::UiLineBreak::NoWrap});
    const world::EntityId Hangul = Test.SpawnText("hangul", 130.0f);
    const world::EntityId Lines = Test.SpawnText("lines");
    Test.Update();

    CHECK(Test.Laid(ByWord).LineCount == 2u);
    CHECK(Test.Laid(ByCharacter).LineCount == 2u);
    CHECK(Test.Laid(ByCharacter).SizePixels.x > Test.Laid(ByWord).SizePixels.x);
    CHECK(Test.Laid(NoWrap).LineCount == 1u);
    CHECK(Test.Laid(Hangul).LineCount >= 3u);
    CHECK(Test.Laid(Lines).LineCount == 3u);
}

TEST_CASE("Hangul words stay whole on one line, and a word wider than the line is cut", "[ui][text]") {
    TextTestWorld Test;
    Test.SetStrings(R"({"one": "공격력", "two": "공격력 증가", "long": "공격력증가속도"})");
    const world::EntityId One = Test.SpawnText("one");
    Test.Update();
    const f32 WordWidth = Test.Laid(One).SizePixels.x;
    const world::EntityId Two = Test.SpawnText("two", WordWidth * 1.5f);
    const world::EntityId Long = Test.SpawnText("long", WordWidth * 1.5f);
    Test.Update();

    CHECK(Test.Laid(Two).LineCount == 2u);
    CHECK(Test.Laid(Two).SizePixels.x == Approx(WordWidth));
    CHECK(Test.Laid(Long).LineCount == 2u);
    CHECK(Test.Laid(Long).SizePixels.x > WordWidth);
}

TEST_CASE("TextLayout aligns lines left, center and right", "[ui][text]") {
    TextTestWorld Test;
    Test.SetStrings(R"({"score": "점수 1,234"})");
    const world::EntityId Left = Test.SpawnText("score", 600.0f);
    const world::EntityId Center =
        Test.SpawnText("score", 600.0f, ui::TextLayoutComponent{.Justify = ui::UiJustifyText::Center});
    const world::EntityId Right =
        Test.SpawnText("score", 600.0f, ui::TextLayoutComponent{.Justify = ui::UiJustifyText::Right});
    Test.Update();

    const f32 Width = Test.Laid(Left).SizePixels.x;
    REQUIRE(Width > 50.0f);
    REQUIRE(Width < 600.0f);
    CHECK(LeftmostGlyph(Test.Laid(Left)) < 8.0f);
    CHECK(LeftmostGlyph(Test.Laid(Center)) - LeftmostGlyph(Test.Laid(Left)) == Approx((600.0f - Width) * 0.5f));
    CHECK(LeftmostGlyph(Test.Laid(Right)) - LeftmostGlyph(Test.Laid(Left)) == Approx(600.0f - Width));
    CHECK(RightmostGlyph(Test.Laid(Right)) > 590.0f);
}

TEST_CASE("Text scales with UiScale and its font size", "[ui][text]") {
    TextTestWorld Test;
    Test.SetStrings(R"({"label": "체력"})");
    const world::EntityId Label = Test.SpawnText("label");
    Test.Update();
    const f32 Width = Test.Laid(Label).SizePixels.x;

    Test.Entities().Get<ui::TextComponent>(Label).Style =
        test::AddTextStyle(Test.Ui, "big", ui::UiTextStyle{.SizePixels = 64.0f});
    Test.Update();
    CHECK(Test.Laid(Label).SizePixels.x == Approx(Width * 2.0f));

    REQUIRE(Test.Ui.Update(ui::UiFrameOptions{.DeltaSec = 0.0, .DisplayWidthPixels = 960, .DisplayHeightPixels = 540}));
    CHECK(Test.Laid(Label).SizePixels.x == Approx(Width));
    CHECK(Test.Laid(Label).SizePixels.y == Approx(40.0f));
}

TEST_CASE("Glyphs a Text's font lacks or cannot load come from the default font", "[ui][text]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    TextTestWorld Test;
    Test.SetStrings(R"({"label": "Missing 폰트 42"})");
    const world::EntityId Label = Test.SpawnText("label");
    Test.Entities().Get<ui::TextComponent>(Label).Style =
        test::AddTextStyle(Test.Ui, "missing_font", ui::UiTextStyle{.Font = "engine://fonts/missing/Missing.otf"});
    Test.Update();
    CHECK(Test.Laid(Label).LineCount == 1u);
    CHECK(Test.Laid(Label).Glyphs.size() == 11u);
    CHECK(Test.Ui.Inspect()["fonts"] == 2u);
}

TEST_CASE("A full glyph atlas is emptied and every text placed again", "[ui][text]") {
    TextTestWorld Test(320);
    const world::EntityId Label = Test.SpawnText("text");
    const std::u8string Syllables =
        u8"가나다라마바사아자차카타파하거너더러머버서어저처커터퍼허고노도로모보소오조초코토포호";
    const usize SyllableCount = Syllables.size() / 3u;
    usize LastGlyphCount = 0;
    bool Emptied = false;
    for (usize Frame = 0; Frame * 6u + 6u <= SyllableCount && !Emptied; ++Frame) {
        const std::u8string Six = Syllables.substr(Frame * 18u, 18u);
        ui::UiStringTable Table;
        Table.Strings["text"_id] = std::string(Six.begin(), Six.end());
        Test.Entities().SetResource(std::move(Table));
        Test.Update();
        CHECK(Test.Laid(Label).Glyphs.size() == 6u);
        const usize GlyphCount = Test.Ui.Inspect()["atlas_glyphs"].AsU64().value_or(0);
        Emptied = GlyphCount < LastGlyphCount;
        LastGlyphCount = GlyphCount;
    }
    CHECK(Emptied);
    for (const core::UiQuad& Glyph : Test.Laid(Label).Glyphs) {
        CHECK(Glyph.UvMin.x >= 0.0f);
        CHECK(Glyph.UvMax.x <= 1.0f);
        CHECK(Glyph.UvMax.y <= 1.0f);
    }
}

TEST_CASE(
    "A glyph in the atlas is a distance field that falls to nothing eight texels outside its edge",
    "[ui][text]"
) {
    TextTestWorld Test;
    Test.SetStrings(R"({"label": "l"})");
    const world::EntityId Label = Test.SpawnText("label");
    Test.Update();
    REQUIRE(Test.Laid(Label).Glyphs.size() == 1u);
    const core::UiQuad& Glyph = Test.Laid(Label).Glyphs.front();
    const ui::UiGlyphAtlasInfo Atlas = Test.Ui.GetGlyphAtlas();
    const auto Width = static_cast<f32>(Atlas.WidthPixels);
    const auto Left = static_cast<usize>(std::lround(Glyph.UvMin.x * Width));
    const auto Right = static_cast<usize>(std::lround(Glyph.UvMax.x * Width));
    const auto Middle = static_cast<usize>(std::lround((Glyph.UvMin.y + Glyph.UvMax.y) * 0.5f * Width));
    const std::span<const u8> Row = Atlas.Pixels.subspan(Middle * Atlas.WidthPixels + Left, Right - Left);
    const auto Inside = std::ranges::find_if(Row, [](u8 Value) {
        return Value >= 128u;
    });
    REQUIRE(Inside != Row.end());
    CHECK(std::ranges::distance(Row.begin(), Inside) >= 7);
    CHECK(std::ranges::distance(Row.begin(), Inside) <= 9);
    CHECK(std::ranges::is_sorted(Row.begin(), Inside));
    CHECK(Row.front() < 32u);
}

TEST_CASE("A text shown in part keeps the place of its lines", "[ui][text]") {
    TextTestWorld Test;
    Test.SetStrings(R"({"line": "가나다라"})");
    const world::EntityId Label = Test.SpawnText("line");
    Test.Update();
    const core::Vec2 Whole = Test.Laid(Label).SizePixels;
    const f32 First = Test.Laid(Label).Glyphs.front().Min.x;
    REQUIRE(Test.Laid(Label).Glyphs.size() == 4u);
    Test.Entities().Get<ui::TextLayoutComponent>(Label).VisibleRatio = 0.5f;
    Test.Update();
    REQUIRE(Test.Laid(Label).Glyphs.size() == 2u);
    CHECK(Test.Laid(Label).SizePixels == Whole);
    CHECK(Test.Laid(Label).Glyphs.front().Min.x == First);
    Test.Entities().Get<ui::TextLayoutComponent>(Label).VisibleRatio = 0.0f;
    Test.Update();
    CHECK(Test.Laid(Label).Glyphs.empty());
}

TEST_CASE("Large text takes a finer glyph than small text and is as wide for its size", "[ui][text]") {
    TextTestWorld Test;
    const std::vector<core::Json> Files{ParseJson(
        R"({"palette": {"ink": [1, 1, 1, 1]}, "text_styles": {"body": {"size_pixels": 32, "color": "ink"},
            "poster": {"size_pixels": 320, "color": "ink"}}})"
    )};
    core::Result<ui::UiStyles> Styles = ui::UiStyles::FromJson(Files);
    REQUIRE(Styles);
    Test.Entities().SetResource(std::move(*Styles));
    Test.SetStrings(R"({"label": "가"})");
    const auto GlyphOf = [&Test](core::StringId Style) {
        const world::EntityId Label = Test.SpawnText("label");
        Test.Entities().Get<ui::TextComponent>(Label).Style = Style;
        Test.Update();
        REQUIRE(Test.Laid(Label).Glyphs.size() == 1u);
        return Test.Laid(Label).Glyphs.front();
    };
    const core::UiQuad Small = GlyphOf("body"_id);
    const core::UiQuad Large = GlyphOf("poster"_id);
    CHECK((Large.UvMax.x - Large.UvMin.x) > (Small.UvMax.x - Small.UvMin.x) * 2.0f);
    const f32 SmallInk = Small.Size.x - (2.0f * 8.0f * 32.0f / 48.0f);
    const f32 LargeInk = Large.Size.x - (2.0f * 8.0f * 320.0f / 192.0f);
    CHECK(std::abs(LargeInk - (SmallInk * 10.0f)) < 20.0f);
}

TEST_CASE("A Text node lays out no children and its text draws over its background", "[ui][text]") {
    TextTestWorld Test;
    Test.SetStrings(R"({"label": "확인"})");
    const world::EntityId Label = Test.SpawnText("label");
    Test.Entities().AddOrReplace<ui::PanelComponent>(Label, ui::PanelComponent{.Style = "panel"_id});
    const world::EntityId Child = Test.Entities().Spawn();
    Test.Entities().AddOrReplace<ui::NodeComponent>(Child, ui::NodeComponent{});
    Test.Entities().AddOrReplace<ui::PanelComponent>(Child, ui::PanelComponent{.Style = "panel"_id});
    Test.Entities().AddOrReplace<world::ChildOfComponent>(
        Child,
        world::ChildOfComponent{.Parent = Test.Entities().MakeRef(Label)}
    );
    Test.Update();
    const core::UiDrawList& List = Test.Ui.GetDrawList();
    REQUIRE(List.Commands.size() == 2u);
    CHECK(List.Commands[0].Kind == core::UiShapeKind::Rect);
    CHECK(List.Commands[1].Kind == core::UiShapeKind::SdfText);
    CHECK(List.Commands[1].IndexCount == 2u * 6u);
}
