// Virtual UiList: a scrolling list of a long game array makes only the rows in view, scrolls with the mouse wheel and
// follows the focus moved by navigation.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct ContentResource {
    static constexpr std::string_view ResourceName = "Content";
    std::vector<std::string> Files;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ContentResource>("Test file list").Field("Files", &ContentResource::Files).Build();
        return Descriptor;
    }
};

constexpr const char* BrowserScreen = R"({
  "schema_version": 5,
  "screen": "browser",
  "input_mode": "menu",
  "entities": [
    {"name": "files", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "600px", "height": "400px",
               "overflow_y": "Scroll"},
      "ScrollPosition": {"bar": "scroll_bar"},
      "UiList": {"from": "Content.files", "template": "game://ui/file_row.ui.json", "virtual": true}}}
  ]
})";

constexpr const char* RowTemplate = R"({
  "schema_version": 5,
  "screen": "file_row",
  "entities": [
    {"name": "row", "components": {
      "Node": {"height": "40px"},
      "Button": {"style": "row"}}},
    {"name": "label", "components": {
      "Node": {},
      "Text": {"key": "file", "style": "body"},
      "UiBind": {"bindings": [{"to": "Text.args.name", "from": "item"}]},
      "ChildOf": {"parent": "row"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

std::string Replaced(std::string_view Text, std::string_view Old, std::string_view New) {
    std::string Changed(Text);
    const usize At = Changed.find(Old);
    REQUIRE(At != std::string::npos);
    Changed.replace(At, Old.size(), New);
    return Changed;
}

core::Json Edited(std::string_view Text, std::string_view Old, std::string_view New) {
    return Parse(Replaced(Text, Old, New));
}

struct BrowserWorld {
    world::World Game;
    u32 DisplayWidth = 1920;
    u32 DisplayHeight = 1080;
    std::string Template = RowTemplate;
    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = [this](std::string_view Path) -> core::Result<std::vector<u8>> {
            if (Path == "game://ui/file_row.ui.json") {
                return std::vector<u8>(Template.begin(), Template.end());
            }
            return test::MakeContentFileReader()(Path);
        },
    }};

    BrowserWorld() {
        Game.RegisterGameResource<ContentResource>();
        for (u32 Index = 0; Index < 1000; ++Index) {
            Files().push_back(std::format("file_{}", Index));
        }
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
    }

    std::vector<std::string>& Files() {
        return Game.TryGetResource<ContentResource>()->Files;
    }

    void Open() {
        REQUIRE(Ui.LoadScreen("game://ui/browser.ui.json", Parse(BrowserScreen)));
        Update();
        Update();
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{
                .DeltaSec = 1.0 / 60.0,
                .DisplayWidthPixels = DisplayWidth,
                .DisplayHeightPixels = DisplayHeight,
            }
        ));
    }

    ui::UiInputUse Input(const ui::UiInput& Frame) {
        ui::UiInputUse Used = Ui.HandleInput(Frame);
        Update();
        return Used;
    }

    world::EntityId List() {
        return Ui.GetWorld().FindEntityByName("files");
    }

    const ui::UiListRuntimeComponent& Rows() {
        const auto* Rows = Ui.GetWorld().TryGet<ui::UiListRuntimeComponent>(List());
        REQUIRE(Rows != nullptr);
        return *Rows;
    }

    const ui::NodeRuntimeComponent& Placed(world::EntityId Entity) {
        const auto* Placed = Ui.GetWorld().TryGet<ui::NodeRuntimeComponent>(Entity);
        REQUIRE(Placed != nullptr);
        return *Placed;
    }

    f32 ScrollOffset() {
        return Ui.GetWorld().Get<ui::ScrollPositionComponent>(List()).OffsetPixels.y;
    }

    // The file name the row showing Index binds into its label.
    std::string LabelOf(u32 Index) {
        const ui::UiListRuntimeComponent& Shown = Rows();
        for (usize Row = 0; Row < Shown.Items.size(); ++Row) {
            if (Shown.ItemIndexes[Row] != Index) {
                continue;
            }
            const world::EntityId RowEntity = Ui.GetWorld().Resolve(Shown.Items[Row]);
            std::string Label;
            Ui.GetWorld().Each<ui::TextComponent, world::ChildOfComponent>(
                [&](world::EntityId, const ui::TextComponent& Text, const world::ChildOfComponent& Parent) {
                    if (Ui.GetWorld().Resolve(Parent.Parent) == RowEntity) {
                        const core::Json* Name = Text.Args.Find("name");
                        Label = Name != nullptr && Name->AsString() != nullptr ? *Name->AsString() : "";
                    }
                }
            );
            return Label;
        }
        return {};
    }

    world::EntityId RowOf(u32 Index) {
        const ui::UiListRuntimeComponent& Shown = Rows();
        for (usize Row = 0; Row < Shown.Items.size(); ++Row) {
            if (Shown.ItemIndexes[Row] == Index) {
                return Ui.GetWorld().Resolve(Shown.Items[Row]);
            }
        }
        return {};
    }
};

}  // namespace

TEST_CASE("A virtual list makes only the rows in view of a long array", "[ui][list]") {
    BrowserWorld Test;
    Test.Open();

    // 400 px of 40 px rows in view: rows 0-9, and row 10 for the focus to move onto.
    const ui::UiListRuntimeComponent& Rows = Test.Rows();
    CHECK(Rows.ItemCount == 1000u);
    CHECK(Rows.ItemIndexes == std::vector<u32>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    CHECK(Test.LabelOf(3) == "file_3");

    const ui::NodeRuntimeComponent& List = Test.Placed(Test.List());
    CHECK(List.ContentSizePixels.y == 1000.0f * 40.0f);
    const ui::NodeRuntimeComponent& Row3 = Test.Placed(Test.RowOf(3));
    CHECK(Row3.PositionPixels.y == List.PositionPixels.y + (3.0f * 40.0f));
    CHECK(Row3.SizePixels == core::Vec2{590.0f, 40.0f});
}

TEST_CASE("The mouse wheel scrolls a virtual list and its rows follow", "[ui][list]") {
    BrowserWorld Test;
    Test.Open();
    const core::Vec2 OverList{200.0f, 150.0f};
    const world::EntityId FirstRow = Test.RowOf(5);

    const ui::UiInputUse Used =
        Test.Input(ui::UiInput{.PointerPresent = true, .PointerPixels = OverList, .WheelSteps = -5.0f});
    CHECK(Used.WheelUsed);
    CHECK(Test.ScrollOffset() == 480.0f);
    Test.Update();

    // 480 px down: rows 12-21 in view, 11 and 22 beside them; row 5 went away, row 12 sits at the list's top.
    const ui::UiListRuntimeComponent& Rows = Test.Rows();
    CHECK(Rows.ItemIndexes.front() == 11u);
    CHECK(Rows.ItemIndexes.back() == 22u);
    CHECK_FALSE(Test.Ui.GetWorld().IsAlive(FirstRow));
    CHECK(Test.LabelOf(12) == "file_12");
    const ui::NodeRuntimeComponent& List = Test.Placed(Test.List());
    CHECK(Test.Placed(Test.RowOf(12)).PositionPixels.y == List.PositionPixels.y);

    SECTION("it stops at either end") {
        (void)Test.Input(ui::UiInput{.PointerPresent = true, .PointerPixels = OverList, .WheelSteps = 100.0f});
        CHECK(Test.ScrollOffset() == 0.0f);
        (void)Test.Input(ui::UiInput{.PointerPresent = true, .PointerPixels = OverList, .WheelSteps = -1000.0f});
        CHECK(Test.ScrollOffset() == (1000.0f * 40.0f) - 400.0f);
        Test.Update();
        CHECK(Test.Rows().ItemIndexes.back() == 999u);
        CHECK(Test.LabelOf(999) == "file_999");
    }

    SECTION("a wheel away from the list scrolls nothing") {
        const ui::UiInputUse Away = Test.Input(
            ui::UiInput{.PointerPresent = true, .PointerPixels = core::Vec2{1500.0f, 900.0f}, .WheelSteps = -3.0f}
        );
        CHECK_FALSE(Away.WheelUsed);
        CHECK(Test.ScrollOffset() == 480.0f);
    }
}

namespace {

// Whether anything is drawn in the list's right-most 10 px, where its scroll bar sits (the rows draw no box there).
bool DrawsScrollBar(const BrowserWorld& Test) {
    return std::ranges::any_of(Test.Ui.GetDrawList().Vertices, [](const core::UiVertex& Vertex) {
        return Vertex.Position.x > 689.0f && Vertex.Position.x < 701.0f;
    });
}

ui::UiInput PointerAt(core::Vec2 At, bool Pressed, bool Down, bool Released) {
    return ui::UiInput{
        .PointerPresent = true,
        .PointerPixels = At,
        .PointerPressed = Pressed,
        .PointerDown = Down,
        .PointerReleased = Released,
    };
}

}  // namespace

TEST_CASE("A scrolling list draws its scroll bar only while its rows overflow it", "[ui][list][scroll_bar]") {
    BrowserWorld Test;
    Test.Open();
    CHECK(DrawsScrollBar(Test));

    Test.Files().resize(3);
    Test.Update();
    Test.Update();
    CHECK_FALSE(DrawsScrollBar(Test));
}

TEST_CASE("A list's rows end where its scroll bar begins, shown or not", "[ui][list][scroll_bar]") {
    BrowserWorld Test;
    Test.Open();
    // The list spans x 100-700; its 10 px bar takes 690-700.
    const auto RowRight = [&Test] {
        const ui::NodeRuntimeComponent& Row = Test.Placed(Test.RowOf(0));
        return Row.PositionPixels.x + Row.SizePixels.x;
    };
    CHECK(RowRight() == 690.0f);

    Test.Files().resize(3);
    Test.Update();
    Test.Update();
    CHECK(RowRight() == 690.0f);
}

TEST_CASE("The scroll bar's thumb drags the list, and a press on its track jumps there", "[ui][list][scroll_bar]") {
    BrowserWorld Test;
    Test.Open();
    // The bar is 10 px wide at the list's right edge (x 690-700) over its 400 px; 400 of 40000 px in view gives a
    // thumb of the style's 32 px minimum, travelling 368 px for 39600 px of scrolling.
    const f32 Reach = (1000.0f * 40.0f) - 400.0f;

    const ui::UiInputUse Pressed = Test.Input(PointerAt(core::Vec2{695.0f, 480.0f}, true, true, false));
    CHECK(Pressed.PointerUsed);
    // The thumb's middle went under the pointer: its top at 480 - 16 - 100 = 364 of 368 px.
    CHECK(Test.ScrollOffset() == (364.0f / 368.0f) * Reach);
    CHECK(Pressed.Actions.empty());

    (void)Test.Input(PointerAt(core::Vec2{695.0f, 300.0f}, false, true, false));
    CHECK(Test.ScrollOffset() == (184.0f / 368.0f) * Reach);
    (void)Test.Input(PointerAt(core::Vec2{695.0f, 20.0f}, false, true, false));
    CHECK(Test.ScrollOffset() == 0.0f);
    const ui::UiInputUse Released = Test.Input(PointerAt(core::Vec2{695.0f, 20.0f}, false, false, true));
    CHECK(Released.Actions.empty());

    SECTION("letting go ends the drag") {
        (void)Test.Input(PointerAt(core::Vec2{695.0f, 300.0f}, false, false, false));
        CHECK(Test.ScrollOffset() == 0.0f);
    }

    SECTION("a press on the thumb keeps the point it took") {
        // The thumb is at the top (100-132); taken 10 px into it and moved 92 px down: its top at 92 of 368 px.
        (void)Test.Input(PointerAt(core::Vec2{695.0f, 110.0f}, true, true, false));
        CHECK(Test.ScrollOffset() == 0.0f);
        (void)Test.Input(PointerAt(core::Vec2{695.0f, 202.0f}, false, true, false));
        CHECK(Test.ScrollOffset() == (92.0f / 368.0f) * Reach);
    }
}

TEST_CASE("The scroll bar sits inside the list's border and follows the display scale", "[ui][list][scroll_bar]") {
    BrowserWorld Test;
    Test.DisplayWidth = 960;
    Test.DisplayHeight = 540;
    REQUIRE(Test.Ui.LoadScreen(
        "game://ui/browser.ui.json",
        Edited(BrowserScreen, R"("overflow_y": "Scroll")", R"("overflow_y": "Scroll", "border_top_pixels": 4,
               "border_bottom_pixels": 4, "border_right_pixels": 4)")
    ));
    Test.Update();
    Test.Update();
    // Half scale: the list is 300 x 200 px at (50, 50) with 2 px borders; the bar is 5 px wide inside the right border
    // (x 343-348) over the 196 px between the borders, its thumb the style's 32 px minimum at half size (16 px).
    const ui::NodeRuntimeComponent& List = Test.Placed(Test.List());
    REQUIRE(List.SizePixels == core::Vec2{300.0f, 200.0f});
    const f32 ReachPixels = List.ContentSizePixels.y - 196.0f;

    // Pressed on the track 98 px below the bar's top: the thumb's middle goes there, its top 90 of 180 px down.
    (void)Test.Input(PointerAt(core::Vec2{345.0f, 150.0f}, true, true, false));
    CHECK(Test.ScrollOffset() == (90.0f / 180.0f) * ReachPixels * 2.0f);
    (void)Test.Input(PointerAt(core::Vec2{345.0f, 150.0f}, false, false, true));

    SECTION("a press left of the bar scrolls nothing") {
        (void)Test.Input(PointerAt(core::Vec2{341.0f, 60.0f}, true, true, false));
        CHECK(Test.ScrollOffset() == (90.0f / 180.0f) * ReachPixels * 2.0f);
    }
}

TEST_CASE("Moving the focus down a virtual list scrolls to the focused row", "[ui][list]") {
    BrowserWorld Test;
    Test.Open();
    (void)Test.Input(ui::UiInput{.DownPressed = true});
    for (u32 Step = 0; Step < 12; ++Step) {
        (void)Test.Input(ui::UiInput{.DownPressed = true});
    }
    const world::EntityId Focused =
        Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused);
    CHECK(Focused == Test.RowOf(12));
    // Row 12's bottom (13 rows of 40 px) meets the list's bottom (400 px).
    CHECK(Test.ScrollOffset() == (13.0f * 40.0f) - 400.0f);
    const ui::NodeRuntimeComponent& List = Test.Placed(Test.List());
    const ui::NodeRuntimeComponent& Row = Test.Placed(Focused);
    CHECK(Row.PositionPixels.y + Row.SizePixels.y == List.PositionPixels.y + List.SizePixels.y);
}

TEST_CASE("Shrinking the array of a scrolled virtual list keeps rows in range", "[ui][list]") {
    BrowserWorld Test;
    Test.Open();
    (void)Test.Input(
        ui::UiInput{.PointerPresent = true, .PointerPixels = core::Vec2{200.0f, 150.0f}, .WheelSteps = -50.0f}
    );
    Test.Files().resize(3);
    Test.Update();
    Test.Update();
    CHECK(Test.Rows().ItemCount == 3u);
    CHECK(Test.Rows().ItemIndexes == std::vector<u32>{0, 1, 2});
    CHECK(Test.LabelOf(2) == "file_2");
}

TEST_CASE("A virtual list that cannot scroll or has no fixed row height is refused", "[ui][list]") {
    test::ScopedConsoleSilence Quiet;
    BrowserWorld Test;
    CHECK_FALSE(Test.Ui.LoadScreen(
        "game://ui/browser.ui.json",
        Edited(BrowserScreen, R"("overflow_y": "Scroll")", R"("overflow_y": "Clip")")
    ));
    CHECK_FALSE(Test.Ui.LoadScreen(
        "game://ui/browser.ui.json",
        Edited(BrowserScreen, R"("ScrollPosition": {"bar": "scroll_bar"},)", "")
    ));
    Test.Template = Replaced(RowTemplate, R"("height": "40px")", R"("height": "10%")");
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/browser.ui.json", Parse(BrowserScreen)));
}

namespace {

struct CountedFileItem {
    std::string Label;
    mutable u32 Reads = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = [] {
            auto Type = core::TypeBuilder<CountedFileItem>("Counted virtual list row")
                            .Field("Label", &CountedFileItem::Label)
                            .Build();
            auto& Read = Type.Fields.front().ReadJson;
            Read = [Original = Read](const void* Instance, core::FieldFilter Filter) {
                ++static_cast<const CountedFileItem*>(Instance)->Reads;
                return Original(Instance, Filter);
            };
            return Type;
        }();
        return Descriptor;
    }
};

struct CountedContentResource {
    static constexpr std::string_view ResourceName = "CountedContent";
    std::vector<CountedFileItem> Files;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<CountedContentResource>("Counted file list")
                                                           .Field("Files", &CountedContentResource::Files)
                                                           .Build();
        return Descriptor;
    }
};

}  // namespace

TEST_CASE("A virtual list reads only the elements of the rows in view", "[ui][list]") {
    world::World Game;
    Game.RegisterGameResource<CountedContentResource>();
    std::vector<CountedFileItem>& Files = Game.TryGetResource<CountedContentResource>()->Files;
    Files.resize(1000);
    for (u32 Index = 0; Index < 1000; ++Index) {
        Files[Index].Label = std::format("file_{}", Index);
    }

    const std::string CountedRow = Replaced(RowTemplate, R"("from": "item")", R"("from": "item.label")");
    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = [&CountedRow](std::string_view Path) -> core::Result<std::vector<u8>> {
            if (Path == "game://ui/file_row.ui.json") {
                return std::vector<u8>(CountedRow.begin(), CountedRow.end());
            }
            return test::MakeContentFileReader()(Path);
        },
    }};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    Ui.SetGameWorld(&Game);
    REQUIRE(Ui.LoadScreen(
        "game://ui/browser.ui.json",
        Edited(BrowserScreen, R"("from": "Content.files")", R"("from": "CountedContent.files")")
    ));

    const auto Update = [&] {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    };
    const auto ResetReads = [&] {
        for (CountedFileItem& Item : Files) {
            Item.Reads = 0;
        }
    };
    const auto TotalReads = [&] {
        u32 Sum = 0;
        for (const CountedFileItem& Item : Files) {
            Sum += Item.Reads;
        }
        return Sum;
    };

    // Before the first layout pass the list uses the 1080 px display height (rows 0-27), then settles to its 400 px
    // laid-out height (rows 0-10); rows 28-999 are never serialized at all.
    Update();
    Update();
    CHECK(TotalReads() == 39u);
    CHECK(Files[28].Reads == 0u);
    CHECK(Files[999].Reads == 0u);

    ResetReads();
    Update();
    CHECK(TotalReads() == 11u);
    for (u32 Index = 0; Index <= 10u; ++Index) {
        CHECK(Files[Index].Reads == 1u);
    }
    CHECK(Files[11].Reads == 0u);

    (void)Ui.HandleInput(
        ui::UiInput{.PointerPresent = true, .PointerPixels = core::Vec2{200.0f, 150.0f}, .WheelSteps = -5.0f}
    );
    Update();
    ResetReads();
    Update();
    CHECK(TotalReads() == 12u);
    CHECK(Files[10].Reads == 0u);
    for (u32 Index = 11u; Index <= 22u; ++Index) {
        CHECK(Files[Index].Reads == 1u);
    }
    CHECK(Files[23].Reads == 0u);
}
