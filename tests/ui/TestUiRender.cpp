#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestUiFiles.h"
#include "plana/asset/AssetManager.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct ColoredNode {
    world::EntityId Entity{};
    core::Vec4 Color{};
};

struct HudBuilder {
    world::World& Entities;
    std::vector<ColoredNode> Colored;

    world::EntityId Add(
        const ui::NodeComponent& Node,
        world::EntityId Parent,
        std::optional<core::Vec4> Color,
        std::optional<core::Vec4> Border = std::nullopt
    ) {
        const world::EntityId Entity = Entities.Spawn();
        Entities.AddOrReplace<ui::NodeComponent>(Entity, Node);
        if (Parent.IsValid()) {
            Entities.AddOrReplace<world::ChildOfComponent>(
                Entity,
                world::ChildOfComponent{.Parent = Entities.MakeRef(Parent)}
            );
        }
        if (Color || Border) {
            const core::StringId Style = core::StringId::FromText(std::format("hud_{}", Entity.Pack64()));
            Entities.TryGetResource<ui::UiStyles>()->PanelStyles.insert_or_assign(
                Style,
                ui::UiPanelStyle{.BackgroundColor = Color, .BorderColor = Border}
            );
            Entities.AddOrReplace<ui::PanelComponent>(Entity, ui::PanelComponent{.Style = Style});
        }
        if (Color) {
            Colored.push_back({.Entity = Entity, .Color = *Color});
        }
        return Entity;
    }
};

ui::UiEdges AllEdges(f32 Pixels) {
    return {
        .Left = ui::UiLength::Px(Pixels),
        .Right = ui::UiLength::Px(Pixels),
        .Top = ui::UiLength::Px(Pixels),
        .Bottom = ui::UiLength::Px(Pixels)
    };
}

std::vector<ColoredNode> BuildHud(world::World& Entities) {
    HudBuilder Builder{.Entities = Entities, .Colored = {}};
    ui::NodeComponent Root{};
    Root.Width = ui::UiLength::Percent(100.0f);
    Root.Height = ui::UiLength::Percent(100.0f);
    Root.FlexDirection = ui::UiFlexDirection::Column;
    Root.Padding = AllEdges(48.0f);
    Root.RowGap = ui::UiLength::Px(48.0f);
    const world::EntityId Screen = Builder.Add(Root, {}, std::nullopt);

    ui::NodeComponent Bar{};
    Bar.Height = ui::UiLength::Px(160.0f);
    Bar.BorderRadiusPixels = core::Vec4{48.0f};
    Builder.Add(Bar, Screen, core::Vec4{0.15f, 0.2f, 0.75f, 1.0f});

    ui::NodeComponent Middle{};
    Middle.FlexGrowFactor = 1.0f;
    Middle.FlexDirection = ui::UiFlexDirection::Row;
    Middle.ColumnGap = ui::UiLength::Px(48.0f);
    const world::EntityId Body = Builder.Add(Middle, Screen, std::nullopt);
    ui::NodeComponent Side{};
    Side.Width = ui::UiLength::Percent(25.0f);
    Builder.Add(Side, Body, core::Vec4{0.1f, 0.6f, 0.2f, 1.0f});
    ui::NodeComponent Main{};
    Main.FlexGrowFactor = 1.0f;
    Main.Border = {.LeftPixels = 16.0f, .RightPixels = 16.0f, .TopPixels = 16.0f, .BottomPixels = 16.0f};
    Main.BorderRadiusPixels = core::Vec4{32.0f};
    Builder.Add(Main, Body, core::Vec4{0.2f, 0.2f, 0.25f, 1.0f}, core::Vec4{0.9f, 0.9f, 0.9f, 1.0f});

    ui::NodeComponent Buttons{};
    Buttons.Height = ui::UiLength::Px(160.0f);
    Buttons.FlexDirection = ui::UiFlexDirection::Row;
    Buttons.JustifyContent = ui::UiJustifyContent::Center;
    Buttons.ColumnGap = ui::UiLength::Px(64.0f);
    const world::EntityId Row = Builder.Add(Buttons, Screen, std::nullopt);
    ui::NodeComponent Button{};
    Button.Width = ui::UiLength::Px(320.0f);
    Button.BorderRadiusPixels = core::Vec4{24.0f};
    Builder.Add(Button, Row, core::Vec4{0.8f, 0.3f, 0.1f, 1.0f});
    const world::EntityId Center = Builder.Add(Button, Row, core::Vec4{0.8f, 0.3f, 0.1f, 1.0f});
    Builder.Add(Button, Row, core::Vec4{0.8f, 0.3f, 0.1f, 1.0f});
    ui::NodeComponent Badge{};
    Badge.PositionType = ui::UiPositionType::Absolute;
    Badge.Right = ui::UiLength::Px(-32.0f);
    Badge.Top = ui::UiLength::Px(-32.0f);
    Badge.Width = ui::UiLength::Px(96.0f);
    Badge.Height = ui::UiLength::Px(96.0f);
    Badge.BorderRadiusPixels = core::Vec4{48.0f};
    Builder.Add(Badge, Center, core::Vec4{0.95f, 0.85f, 0.1f, 1.0f});
    return Builder.Colored;
}

std::array<u8, 4> PixelAt(const render::ImageRgba8& Image, u32 X, u32 Y) {
    const usize Offset = (static_cast<usize>(Y) * Image.Width + X) * 4ULL;
    return {Image.Pixels[Offset], Image.Pixels[Offset + 1], Image.Pixels[Offset + 2], Image.Pixels[Offset + 3]};
}

bool IsNearColor(const std::array<u8, 4>& Pixel, const core::Vec4& Color) {
    for (u32 Channel = 0; Channel < 3u; ++Channel) {
        const i32 Expected = static_cast<i32>(std::lround(Color[static_cast<i32>(Channel)] * 255.0f));
        if (std::abs(static_cast<i32>(Pixel[Channel]) - Expected) > 3) {
            return false;
        }
    }
    return true;
}

struct DisplayCase {
    const char* Name = "";
    u32 Width = 0;
    u32 Height = 0;
    platform::WindowSafeArea SafeArea{};
    bool HasGolden = false;
};

}  // namespace

TEST_CASE("UI HUD fits 16:9, 21:9, 4:3 and a notched portrait phone", "[ui][render][golden]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const DisplayCase Case = GENERATE(
        DisplayCase{.Name = "16x9", .Width = 320, .Height = 180},
        DisplayCase{.Name = "21x9", .Width = 420, .Height = 180},
        DisplayCase{.Name = "4x3", .Width = 240, .Height = 180},
        DisplayCase{
            .Name = "phone_portrait",
            .Width = 180,
            .Height = 390,
            .SafeArea = {.LeftPixels = 0, .TopPixels = 24, .RightPixels = 0, .BottomPixels = 16},
            .HasGolden = true,
        }
    );
    INFO(Case.Name);

    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-hud", "", Case.Width, Case.Height);
    Config.Window.HeadlessSafeArea = Case.SafeArea;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping UI HUD goldens");
    }
    test::TurnOffAntiAliasingForGolden(Engine);
    ui::UiWorld* Ui = Engine.TryGetUi();
    REQUIRE(Ui != nullptr);
    const std::vector<ColoredNode> Colored = BuildHud(Ui->GetWorld());
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    render::ImageRgba8 Frame{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Frame, true));
    REQUIRE(Frame.Width == Case.Width);
    CHECK(Engine.TryGetRenderer()->GetLastFrameStats().OverlayDrawCalls == 7u);

    for (const ColoredNode& Node : Colored) {
        const auto* Placed = Ui->GetWorld().TryGet<ui::NodeRuntimeComponent>(Node.Entity);
        REQUIRE(Placed != nullptr);
        CHECK(Placed->PositionPixels.y >= static_cast<f32>(Case.SafeArea.TopPixels));
        CHECK(
            Placed->PositionPixels.y + Placed->SizePixels.y <=
            static_cast<f32>(Case.Height - Case.SafeArea.BottomPixels) + 0.5f
        );
        const auto CenterX = static_cast<u32>(Placed->PositionPixels.x + Placed->SizePixels.x * 0.5f);
        const auto CenterY = static_cast<u32>(Placed->PositionPixels.y + Placed->SizePixels.y * 0.5f);
        INFO("node " << Node.Entity.Index << " at " << CenterX << "," << CenterY);
        CHECK(IsNearColor(PixelAt(Frame, CenterX, CenterY), Node.Color));
    }

    if (Case.HasGolden) {
        test::CheckGoldenImage(
            "ui_hud_" + std::string(Case.Name) + ".png",
            Frame,
            Engine.TryGetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer
        );
    }
    Engine.Shutdown();
}

TEST_CASE("UI text: Hangul, Latin and numbers, wrapped and aligned", "[ui][render][golden][text]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-text", "", 320, 180);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI text golden");
    }
    test::TurnOffAntiAliasingForGolden(Engine);
    ui::UiWorld* Ui = Engine.TryGetUi();
    REQUIRE(Ui != nullptr);
    world::World& Entities = Ui->GetWorld();
    ui::UiStringTable Table;
    Table.Strings["hud.title"_id] = "PlanaEngine 한글 UI";
    Table.Strings["hud.health"_id] = "체력 {hp} / {max}";
    Table.Strings["hud.story"_id] = "다람쥐 헌 쳇바퀴에 타고파. The quick brown fox jumps over the lazy dog 0123456789";
    Entities.SetResource(std::move(Table));

    ui::NodeComponent Root{};
    Root.Width = ui::UiLength::Percent(100.0f);
    Root.Height = ui::UiLength::Percent(100.0f);
    Root.FlexDirection = ui::UiFlexDirection::Column;
    Root.Padding = AllEdges(64.0f);
    Root.RowGap = ui::UiLength::Px(32.0f);
    HudBuilder Builder{.Entities = Entities, .Colored = {}};
    const world::EntityId Screen = Builder.Add(Root, {}, core::Vec4{0.08f, 0.09f, 0.12f, 1.0f});
    const auto AddText = [&](const char* Key, f32 SizePixels, ui::UiJustifyText Justify, core::Vec4 Color) {
        ui::NodeComponent Node{};
        const world::EntityId Entity = Builder.Add(Node, Screen, std::nullopt);
        const core::StringId Style =
            test::AddTextStyle(*Ui, Key, ui::UiTextStyle{.SizePixels = SizePixels, .Color = Color});
        Entities.AddOrReplace<ui::TextComponent>(
            Entity,
            ui::TextComponent{.Key = core::StringId::FromText(Key), .Style = Style}
        );
        Entities.AddOrReplace<ui::TextLayoutComponent>(Entity, ui::TextLayoutComponent{.Justify = Justify});
        return Entity;
    };
    AddText("hud.title", 120.0f, ui::UiJustifyText::Center, {1.0f, 1.0f, 1.0f, 1.0f});
    const world::EntityId Health = AddText("hud.health", 72.0f, ui::UiJustifyText::Right, {0.4f, 0.95f, 0.5f, 1.0f});
    auto* HealthText = Entities.TryGet<ui::TextComponent>(Health);
    HealthText->Args.Set("hp", core::Json(87));
    HealthText->Args.Set("max", core::Json(100));
    const world::EntityId Story = AddText("hud.story", 80.0f, ui::UiJustifyText::Left, {0.95f, 0.85f, 0.4f, 1.0f});
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    render::ImageRgba8 Frame{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Frame, true));
    CHECK(Engine.TryGetRenderer()->GetLastFrameStats().OverlayDrawCalls == 4u);
    const auto* StoryText = Entities.TryGet<ui::TextRuntimeComponent>(Story);
    REQUIRE(StoryText != nullptr);
    CHECK(StoryText->LineCount >= 2u);
    test::CheckGoldenImage(
        "ui_text_mixed.png",
        Frame,
        Engine.TryGetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer
    );
    Engine.Shutdown();
}

TEST_CASE("UI looks: a gradient, a gauge swept like a clock and outlined letters", "[ui][render]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-looks", "", 480, 270);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI looks");
    }
    test::TurnOffAntiAliasingForGolden(Engine);
    ui::UiWorld* Ui = Engine.TryGetUi();
    REQUIRE(Ui != nullptr);
    world::World& Entities = Ui->GetWorld();
    ui::UiStringTable Table;
    Table.Strings["label"_id] = "ㅡ";
    Entities.SetResource(std::move(Table));
    constexpr core::Vec4 Red{1.0f, 0.0f, 0.0f, 1.0f};
    constexpr core::Vec4 Green{0.0f, 1.0f, 0.0f, 1.0f};
    constexpr core::Vec4 Blue{0.0f, 0.0f, 1.0f, 1.0f};
    HudBuilder Builder{.Entities = Entities, .Colored = {}};
    ui::NodeComponent Root{};
    Root.Width = ui::UiLength::Percent(100.0f);
    Root.Height = ui::UiLength::Percent(100.0f);
    const world::EntityId Screen = Builder.Add(Root, {}, Blue);
    const auto Box = [](f32 Left) {
        ui::NodeComponent Node{};
        Node.PositionType = ui::UiPositionType::Absolute;
        Node.Left = ui::UiLength::Px(Left);
        Node.Top = ui::UiLength::Px(400.0f);
        Node.Width = ui::UiLength::Px(400.0f);
        Node.Height = ui::UiLength::Px(400.0f);
        return Node;
    };
    const world::EntityId Fade = Builder.Add(Box(0.0f), Screen, Red);
    const core::StringId FadeStyle = Entities.Get<ui::PanelComponent>(Fade).Style;
    Entities.TryGetResource<ui::UiStyles>()->PanelStyles.at(FadeStyle).BackgroundEndColor = Green;
    const world::EntityId Gauge = Builder.Add(Box(640.0f), Screen, Red);
    Entities.AddOrReplace<ui::UiRadialFillComponent>(Gauge, ui::UiRadialFillComponent{.Fraction = 0.25f});
    const world::EntityId Label = Builder.Add(Box(1280.0f), Screen, std::nullopt);
    const core::StringId Outlined = test::AddTextStyle(
        *Ui,
        "outlined",
        ui::UiTextStyle{.SizePixels = 400.0f, .Color = Red, .OutlineColor = Green, .OutlinePixels = 40.0f}
    );
    Entities.AddOrReplace<ui::TextComponent>(Label, ui::TextComponent{.Key = "label"_id, .Style = Outlined});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 Frame{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Frame, true));

    const std::array<u8, 4> FadeTop = PixelAt(Frame, 50, 101);
    const std::array<u8, 4> FadeBottom = PixelAt(Frame, 50, 198);
    CHECK(FadeTop[0] > FadeTop[1] + 150u);
    CHECK(FadeBottom[1] > FadeBottom[0] + 150u);
    CHECK(IsNearColor(PixelAt(Frame, 235, 125), Red));
    CHECK(IsNearColor(PixelAt(Frame, 185, 125), Blue));
    CHECK(IsNearColor(PixelAt(Frame, 235, 175), Blue));
    u32 LetterPixels = 0;
    u32 OutlinePixels = 0;
    for (u32 Y = 100; Y < 200; ++Y) {
        const auto Pixel = PixelAt(Frame, 370, Y);
        LetterPixels += IsNearColor(Pixel, Red) ? 1u : 0u;
        OutlinePixels += IsNearColor(Pixel, Green) ? 1u : 0u;
    }
    CHECK(LetterPixels > 3u);
    CHECK(OutlinePixels >= 16u);
    CHECK(OutlinePixels <= 22u);
    Engine.Shutdown();
}

namespace {

asset::TextureLease RegisterImage(runtime::Runtime& Engine, std::string_view Key, u32 Size, auto&& Paint) {
    asset::TextureAssetData Data;
    Data.LogicalPath = std::string(Key);
    Data.Header.Width = Size;
    Data.Header.Height = Size;
    Data.Header.PixelFormat = asset::CookedPixelFormat::RGBA8Srgb;
    asset::TextureMipPayload Top{.Width = Size, .Height = Size};
    for (u32 Y = 0; Y < Size; ++Y) {
        for (u32 X = 0; X < Size; ++X) {
            const std::array<u8, 4> Pixel = Paint(X, Y);
            Top.Pixels.insert(Top.Pixels.end(), Pixel.begin(), Pixel.end());
        }
    }
    Data.Mips.push_back(std::move(Top));
    return Engine.GetAssetManager().RegisterMemoryTexture(Key, std::move(Data));
}

}  // namespace

TEST_CASE("UI images: 9-slice frames at three sizes and a clipped scrolling list", "[ui][render][golden][image]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-image", "", 480, 270);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI image golden");
    }
    test::TurnOffAntiAliasingForGolden(Engine);
    const asset::TextureLease Frame = RegisterImage(Engine, "game://ui/frame.png", 64u, [](u32 X, u32 Y) {
        const u32 Edge = std::min({X, Y, 63u - X, 63u - Y});
        const bool Notch = std::max(std::min(X, 63u - X), std::min(Y, 63u - Y)) < 12u;
        if (Edge < 4u || Notch) {
            return std::array<u8, 4>{255, 255, 255, 255};
        }
        return Edge < 24u ? std::array<u8, 4>{230, 170, 40, 255} : std::array<u8, 4>{0, 0, 0, 0};
    });
    const asset::TextureLease Icon = RegisterImage(Engine, "game://ui/icon.png", 16u, [](u32 X, u32 Y) {
        return ((X / 4u) + (Y / 4u)) % 2u == 0u ? std::array<u8, 4>{40, 200, 220, 255}
                                                : std::array<u8, 4>{20, 40, 90, 255};
    });
    ui::UiWorld* Ui = Engine.TryGetUi();
    REQUIRE(Ui != nullptr);
    world::World& Entities = Ui->GetWorld();
    auto& Panels = Entities.TryGetResource<ui::UiStyles>()->PanelStyles;
    Panels.insert_or_assign(
        "framed"_id,
        ui::UiPanelStyle{
            .BackgroundColor = core::Vec4{0.12f, 0.1f, 0.2f, 1.0f},
            .Image = "game://ui/frame.png",
            .SlicePixels = core::Vec4{24.0f},
        }
    );

    HudBuilder Builder{.Entities = Entities, .Colored = {}};
    ui::NodeComponent Root{};
    Root.Width = ui::UiLength::Percent(100.0f);
    Root.Height = ui::UiLength::Percent(100.0f);
    Root.Padding = AllEdges(80.0f);
    Root.ColumnGap = ui::UiLength::Px(80.0f);
    Root.AlignItems = ui::UiAlignItems::FlexStart;
    const world::EntityId Screen = Builder.Add(Root, {}, core::Vec4{0.05f, 0.06f, 0.08f, 1.0f});
    const auto AddFramed = [&](f32 Width, f32 Height) {
        ui::NodeComponent Node{};
        Node.Width = ui::UiLength::Px(Width);
        Node.Height = ui::UiLength::Px(Height);
        Node.FlexShrinkFactor = 0.0f;
        const world::EntityId Entity = Builder.Add(Node, Screen, std::nullopt);
        Entities.AddOrReplace<ui::PanelComponent>(Entity, ui::PanelComponent{.Style = "framed"_id});
        return Entity;
    };
    AddFramed(240.0f, 240.0f);
    AddFramed(520.0f, 240.0f);
    AddFramed(240.0f, 720.0f);

    ui::NodeComponent ListNode{};
    ListNode.Width = ui::UiLength::Px(480.0f);
    ListNode.Height = ui::UiLength::Px(720.0f);
    ListNode.FlexDirection = ui::UiFlexDirection::Column;
    ListNode.OverflowY = ui::UiOverflow::Scroll;
    ListNode.FlexShrinkFactor = 0.0f;
    const world::EntityId List = Builder.Add(ListNode, Screen, std::nullopt);
    Entities.AddOrReplace<ui::ScrollPositionComponent>(
        List,
        ui::ScrollPositionComponent{.OffsetPixels = core::Vec2{0.0f, 90.0f}}
    );
    const std::array<core::Vec4, 2> RowColors = {
        core::Vec4{0.75f, 0.25f, 0.3f, 1.0f},
        core::Vec4{0.25f, 0.55f, 0.35f, 1.0f},
    };
    world::EntityId FirstRow{};
    for (u32 Row = 0; Row < 12; ++Row) {
        ui::NodeComponent RowNode{};
        RowNode.Height = ui::UiLength::Px(120.0f);
        RowNode.FlexShrinkFactor = 0.0f;
        RowNode.Padding = AllEdges(12.0f);
        const world::EntityId RowEntity = Builder.Add(RowNode, List, RowColors[Row % 2u]);
        FirstRow = Row == 0 ? RowEntity : FirstRow;
        ui::NodeComponent IconNode{};
        IconNode.Width = ui::UiLength::Px(96.0f);
        const world::EntityId IconEntity = Builder.Add(IconNode, RowEntity, std::nullopt);
        Entities.AddOrReplace<ui::ImageNodeComponent>(
            IconEntity,
            ui::ImageNodeComponent{.Image = "game://ui/icon.png"}
        );
    }
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    const auto* ListBox = Entities.TryGet<ui::NodeRuntimeComponent>(List);
    REQUIRE(ListBox != nullptr);
    const auto ListX = static_cast<u32>(ListBox->PositionPixels.x + 80.0f);
    const auto ListTop = static_cast<u32>(ListBox->PositionPixels.y);
    CHECK(IsNearColor(PixelAt(Captured, ListX, ListTop + 2u), RowColors[0]));
    CHECK(IsNearColor(PixelAt(Captured, ListX, ListTop - 3u), core::Vec4{0.05f, 0.06f, 0.08f, 1.0f}));
    CHECK(Entities.Get<ui::NodeRuntimeComponent>(FirstRow).PositionPixels.y < ListBox->PositionPixels.y);
    CHECK(Ui->Inspect()["images"] == core::Json(2u));
    test::SaveTestImage("ui_image_slices", Captured);
    test::CheckGoldenImage(
        "ui_image_slices.png",
        Captured,
        Engine.TryGetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer
    );
    Engine.Shutdown();
}

TEST_CASE(
    "UI transforms: panels faded to 0, 50 and 100% and a turned, scaled card",
    "[ui][render][golden][transform]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-transform", "", 480, 270);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI transform golden");
    }
    test::TurnOffAntiAliasingForGolden(Engine);
    ui::UiWorld* Ui = Engine.TryGetUi();
    REQUIRE(Ui != nullptr);
    world::World& Entities = Ui->GetWorld();
    ui::UiStringTable Table;
    Table.Strings["card.title"_id] = "PLANA 카드";
    Entities.SetResource(std::move(Table));

    HudBuilder Builder{.Entities = Entities, .Colored = {}};
    ui::NodeComponent Root{};
    Root.Width = ui::UiLength::Percent(100.0f);
    Root.Height = ui::UiLength::Percent(100.0f);
    Root.Padding = AllEdges(120.0f);
    Root.ColumnGap = ui::UiLength::Px(80.0f);
    Root.AlignItems = ui::UiAlignItems::Center;
    const core::Vec4 Background{0.05f, 0.06f, 0.08f, 1.0f};
    const world::EntityId Screen = Builder.Add(Root, {}, Background);
    const core::Vec4 Faded{0.95f, 0.75f, 0.2f, 1.0f};
    std::array<world::EntityId, 3> Fades{};
    const std::array<f32, 3> Opacities = {0.0f, 0.5f, 1.0f};
    for (usize Index = 0; Index < Fades.size(); ++Index) {
        ui::NodeComponent Node{};
        Node.Width = ui::UiLength::Px(240.0f);
        Node.Height = ui::UiLength::Px(240.0f);
        Node.FlexShrinkFactor = 0.0f;
        Fades[Index] = Builder.Add(Node, Screen, Faded);
        Entities.AddOrReplace<ui::UiOpacityComponent>(Fades[Index], ui::UiOpacityComponent{.Value = Opacities[Index]});
    }

    ui::NodeComponent CardNode{};
    CardNode.Width = ui::UiLength::Px(560.0f);
    CardNode.Height = ui::UiLength::Px(320.0f);
    CardNode.FlexShrinkFactor = 0.0f;
    CardNode.Padding = AllEdges(40.0f);
    CardNode.Border = {.LeftPixels = 12.0f, .RightPixels = 12.0f, .TopPixels = 12.0f, .BottomPixels = 12.0f};
    CardNode.BorderRadiusPixels = core::Vec4{48.0f};
    const world::EntityId Card =
        Builder.Add(CardNode, Screen, core::Vec4{0.2f, 0.35f, 0.7f, 1.0f}, core::Vec4{0.9f, 0.9f, 1.0f, 1.0f});
    Entities.AddOrReplace<ui::UiTransformComponent>(
        Card,
        ui::UiTransformComponent{.Scale = core::Vec2{1.25f, 1.25f}, .Rotation = core::Degrees{20.0f}}
    );
    const world::EntityId Title = Builder.Add(ui::NodeComponent{}, Card, std::nullopt);
    const core::StringId TitleStyle =
        test::AddTextStyle(*Ui, "card.title", ui::UiTextStyle{.SizePixels = 80.0f, .Color = {1.0f, 1.0f, 1.0f, 1.0f}});
    Entities.AddOrReplace<ui::TextComponent>(Title, ui::TextComponent{.Key = "card.title"_id, .Style = TitleStyle});
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    const auto CenterOf = [&](world::EntityId Entity) {
        const auto* Placed = Entities.TryGet<ui::NodeRuntimeComponent>(Entity);
        REQUIRE(Placed != nullptr);
        return Placed->DrawCenterPixels;
    };
    const auto PixelAtCenter = [&](world::EntityId Entity) {
        const core::Vec2 Center = CenterOf(Entity);
        return PixelAt(Captured, static_cast<u32>(Center.x), static_cast<u32>(Center.y));
    };
    CHECK(IsNearColor(PixelAtCenter(Fades[0]), Background));
    CHECK(IsNearColor(PixelAtCenter(Fades[2]), Faded));
    CHECK(Entities.Get<ui::NodeRuntimeComponent>(Fades[1]).DrawOpacity == 0.5f);
    test::SaveTestImage("ui_transform_fade", Captured);
    test::CheckGoldenImage(
        "ui_transform_fade.png",
        Captured,
        Engine.TryGetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer
    );
    Engine.Shutdown();
}
