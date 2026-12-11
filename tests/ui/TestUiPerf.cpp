#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <string>

#include "TestUiFiles.h"
#include "plana/core/Log.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr u32 PanelCount = 50;
constexpr u32 RowsPerPanel = 19;

// 1000 nodes: a root, 50 panels in a wrapping row, 19 colored rows in each (minus one to land on 1000).
usize BuildThousandNodes(world::World& Entities) {
    Entities.TryGetResource<ui::UiStyles>()->PanelStyles.insert_or_assign(
        "gray"_id,
        ui::UiPanelStyle{.BackgroundColor = core::Vec4{0.5f, 0.5f, 0.5f, 1.0f}}
    );
    ui::NodeComponent RootNode{};
    RootNode.Width = ui::UiLength::Percent(100.0f);
    RootNode.Height = ui::UiLength::Percent(100.0f);
    RootNode.FlexWrap = ui::UiFlexWrap::Wrap;
    const world::EntityId Root = Entities.Spawn();
    Entities.AddOrReplace<ui::NodeComponent>(Root, RootNode);
    usize Count = 1;
    for (u32 Panel = 0; Panel < PanelCount; ++Panel) {
        ui::NodeComponent PanelNode{};
        PanelNode.Width = ui::UiLength::Px(180.0f);
        PanelNode.FlexDirection = ui::UiFlexDirection::Column;
        PanelNode.Padding = {
            .Left = ui::UiLength::Px(4.0f),
            .Right = ui::UiLength::Px(4.0f),
            .Top = ui::UiLength::Px(4.0f),
            .Bottom = ui::UiLength::Px(4.0f)
        };
        const world::EntityId PanelEntity = Entities.Spawn();
        Entities.AddOrReplace<ui::NodeComponent>(PanelEntity, PanelNode);
        Entities.AddOrReplace<world::ChildOfComponent>(
            PanelEntity,
            world::ChildOfComponent{.Parent = Entities.MakeRef(Root)}
        );
        ++Count;
        const u32 Rows = Panel + 1 == PanelCount ? RowsPerPanel - 1 : RowsPerPanel;
        for (u32 Row = 0; Row < Rows; ++Row) {
            ui::NodeComponent RowNode{};
            RowNode.Height = ui::UiLength::Px(10.0f);
            RowNode.Margin.Bottom = ui::UiLength::Px(2.0f);
            const world::EntityId RowEntity = Entities.Spawn();
            Entities.AddOrReplace<ui::NodeComponent>(RowEntity, RowNode);
            Entities.AddOrReplace<world::ChildOfComponent>(
                RowEntity,
                world::ChildOfComponent{.Parent = Entities.MakeRef(PanelEntity)}
            );
            Entities.AddOrReplace<ui::PanelComponent>(RowEntity, ui::PanelComponent{.Style = "gray"_id});
            ++Count;
        }
    }
    return Count;
}

f64 MeasureUpdateMs(ui::UiWorld& Ui) {
    const auto Start = std::chrono::steady_clock::now();
    REQUIRE(
        Ui.Update(ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080})
    );
    return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - Start).count();
}

// Budget: 1.5x the slowest time seen on a CI Windows runner (hosted runners differ about 2x from run to run: first
// layout 1.8 to 3.2 ms, frame with nothing changed 0.5 to 1.0 ms, frame after 50 panels changed width 1.2 to 2.1 ms).
// Losing Yoga's cache or redoing the tree every frame costs several times more, which this still catches. Checked only
// in optimized builds: Debug and sanitizer builds run many times slower and only log their times.
constexpr f64 FirstLayoutBudgetMs = 3.2 * 1.5;
constexpr f64 UnchangedFrameBudgetMs = 1.0 * 1.5;
constexpr f64 ChangedFrameBudgetMs = 2.1 * 1.5;

}  // namespace

TEST_CASE("UI frame budget with 1000 nodes", "[ui][perf]") {
    // The first layout of a fresh UI world, best of three worlds.
    f64 FirstMs = 1.0e9;
    for (u32 Run = 0; Run < 3; ++Run) {
        ui::UiWorld Fresh;
        REQUIRE(ui::RegisterUi(Fresh));
        REQUIRE(BuildThousandNodes(Fresh.GetWorld()) == 1000u);
        FirstMs = std::min(FirstMs, MeasureUpdateMs(Fresh));
        REQUIRE(Fresh.GetDrawList().Commands.size() == 949u);
    }

    ui::UiWorld Ui;
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(BuildThousandNodes(Ui.GetWorld()) == 1000u);
    (void)MeasureUpdateMs(Ui);
    f64 UnchangedMs = 1.0e9;
    f64 ChangedMs = 1.0e9;
    for (u32 Run = 0; Run < 5; ++Run) {
        UnchangedMs = std::min(UnchangedMs, MeasureUpdateMs(Ui));
        Ui.GetWorld().Each<ui::NodeComponent>([Run](world::EntityId, ui::NodeComponent& Node) {
            if (Node.FlexDirection == ui::UiFlexDirection::Column) {
                Node.Width = ui::UiLength::Px(180.0f + static_cast<f32>(Run + 1));
            }
        });
        ChangedMs = std::min(ChangedMs, MeasureUpdateMs(Ui));
    }
    PLANA_LOG_INFO(
        Test,
        "UI perf: first {:.2f} ms, unchanged {:.2f} ms, changed {:.2f} ms",
        FirstMs,
        UnchangedMs,
        ChangedMs
    );
#ifdef NDEBUG
    CHECK(FirstMs < FirstLayoutBudgetMs);
    CHECK(UnchangedMs < UnchangedFrameBudgetMs);
    CHECK(ChangedMs < ChangedFrameBudgetMs);
#endif
}

namespace {

// 500 text nodes in a wrapping row: a Hangul label and a number each ("아이템 17 x 3"), all different.
void BuildTextNodes(ui::UiWorld& Ui, u32 Count) {
    world::World& Entities = Ui.GetWorld();
    ui::UiStringTable Table;
    Table.Strings["item"_id] = "아이템 {index} x {count}";
    Entities.SetResource(std::move(Table));
    const core::StringId Style = test::AddTextStyle(Ui, "item", ui::UiTextStyle{.SizePixels = 18.0f});
    ui::NodeComponent RootNode{};
    RootNode.Width = ui::UiLength::Percent(100.0f);
    RootNode.Height = ui::UiLength::Percent(100.0f);
    RootNode.FlexWrap = ui::UiFlexWrap::Wrap;
    const world::EntityId Root = Entities.Spawn();
    Entities.AddOrReplace<ui::NodeComponent>(Root, RootNode);
    for (u32 Index = 0; Index < Count; ++Index) {
        const world::EntityId Label = Entities.Spawn();
        Entities.AddOrReplace<ui::NodeComponent>(Label, ui::NodeComponent{});
        Entities.AddOrReplace<world::ChildOfComponent>(
            Label,
            world::ChildOfComponent{.Parent = Entities.MakeRef(Root)}
        );
        ui::TextComponent Text{.Key = "item"_id, .Style = Style};
        Text.Args.Set("index", core::Json(Index));
        Text.Args.Set("count", core::Json(Index % 7u));
        Entities.AddOrReplace<ui::TextComponent>(Label, std::move(Text));
    }
}

// Budget: 1.5x twice the reference PC's best (Windows Release: the first frame of 500 new texts, their glyphs already
// in the atlas, 2.7 ms; a frame with nothing changed 0.5 ms), since CI's hosted runners run up to about 2x slower.
constexpr f64 FirstTextFrameBudgetMs = 2.7 * 2.0 * 1.5;
constexpr f64 UnchangedTextFrameBudgetMs = 0.5 * 2.0 * 1.5;

}  // namespace

TEST_CASE("UI frame budget with 500 text nodes", "[ui][perf][text]") {
    f64 FirstMs = 1.0e9;
    for (u32 Run = 0; Run < 3; ++Run) {
        ui::UiWorld Fresh(ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()});
        REQUIRE(ui::RegisterUi(Fresh));
        // Loads the font and rasterizes every glyph the texts use, so the measured frame only shapes and places.
        BuildTextNodes(Fresh, 10);
        (void)MeasureUpdateMs(Fresh);
        BuildTextNodes(Fresh, 500);
        FirstMs = std::min(FirstMs, MeasureUpdateMs(Fresh));
        REQUIRE(Fresh.GetDrawList().Commands.size() == 510u);
    }

    ui::UiWorld Ui(ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()});
    REQUIRE(ui::RegisterUi(Ui));
    BuildTextNodes(Ui, 500);
    (void)MeasureUpdateMs(Ui);
    f64 UnchangedMs = 1.0e9;
    for (u32 Run = 0; Run < 5; ++Run) {
        UnchangedMs = std::min(UnchangedMs, MeasureUpdateMs(Ui));
    }
    PLANA_LOG_INFO(Test, "UI text perf: first {:.2f} ms, unchanged {:.2f} ms", FirstMs, UnchangedMs);
#ifdef NDEBUG
    CHECK(FirstMs < FirstTextFrameBudgetMs);
    CHECK(UnchangedMs < UnchangedTextFrameBudgetMs);
#endif
}
