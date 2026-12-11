#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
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

    world::EntityId Add(const ui::NodeComponent& Node, world::EntityId Parent, std::optional<core::Vec4> Color) {
        const world::EntityId Entity = Entities.Spawn();
        Entities.AddOrReplace<ui::NodeComponent>(Entity, Node);
        if (Parent.IsValid()) {
            Entities.AddOrReplace<world::ChildOfComponent>(
                Entity,
                world::ChildOfComponent{.Parent = Entities.MakeRef(Parent)}
            );
        }
        if (Color) {
            Entities.AddOrReplace<ui::BackgroundColorComponent>(Entity, ui::BackgroundColorComponent{.Color = *Color});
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

// A game HUD in reference pixels (1920x1080): a top bar, a side panel and a main panel, and a row of three buttons
// at the bottom with a badge drawn over the middle one.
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
    (void)Builder.Add(Bar, Screen, core::Vec4{0.15f, 0.2f, 0.75f, 1.0f});

    ui::NodeComponent Middle{};
    Middle.FlexGrowFactor = 1.0f;
    Middle.FlexDirection = ui::UiFlexDirection::Row;
    Middle.ColumnGap = ui::UiLength::Px(48.0f);
    const world::EntityId Body = Builder.Add(Middle, Screen, std::nullopt);
    ui::NodeComponent Side{};
    Side.Width = ui::UiLength::Percent(25.0f);
    (void)Builder.Add(Side, Body, core::Vec4{0.1f, 0.6f, 0.2f, 1.0f});
    ui::NodeComponent Main{};
    Main.FlexGrowFactor = 1.0f;
    Main.Border = {.LeftPixels = 16.0f, .RightPixels = 16.0f, .TopPixels = 16.0f, .BottomPixels = 16.0f};
    Main.BorderRadiusPixels = core::Vec4{32.0f};
    const world::EntityId MainPanel = Builder.Add(Main, Body, core::Vec4{0.2f, 0.2f, 0.25f, 1.0f});
    Entities.AddOrReplace<ui::BorderColorComponent>(
        MainPanel,
        ui::BorderColorComponent{.Color = {0.9f, 0.9f, 0.9f, 1.0f}}
    );

    ui::NodeComponent Buttons{};
    Buttons.Height = ui::UiLength::Px(160.0f);
    Buttons.FlexDirection = ui::UiFlexDirection::Row;
    Buttons.JustifyContent = ui::UiJustifyContent::Center;
    Buttons.ColumnGap = ui::UiLength::Px(64.0f);
    const world::EntityId Row = Builder.Add(Buttons, Screen, std::nullopt);
    ui::NodeComponent Button{};
    Button.Width = ui::UiLength::Px(320.0f);
    Button.BorderRadiusPixels = core::Vec4{24.0f};
    (void)Builder.Add(Button, Row, core::Vec4{0.8f, 0.3f, 0.1f, 1.0f});
    const world::EntityId Center = Builder.Add(Button, Row, core::Vec4{0.8f, 0.3f, 0.1f, 1.0f});
    (void)Builder.Add(Button, Row, core::Vec4{0.8f, 0.3f, 0.1f, 1.0f});
    ui::NodeComponent Badge{};
    Badge.PositionType = ui::UiPositionType::Absolute;
    Badge.Right = ui::UiLength::Px(-32.0f);
    Badge.Top = ui::UiLength::Px(-32.0f);
    Badge.Width = ui::UiLength::Px(96.0f);
    Badge.Height = ui::UiLength::Px(96.0f);
    Badge.BorderRadiusPixels = core::Vec4{48.0f};
    (void)Builder.Add(Badge, Center, core::Vec4{0.95f, 0.85f, 0.1f, 1.0f});
    return Builder.Colored;
}

std::array<u8, 4> PixelAt(const render::ImageRgba8& Image, u32 X, u32 Y) {
    const usize Offset = (static_cast<usize>(Y) * Image.Width + X) * 4ULL;
    return {Image.Pixels[Offset], Image.Pixels[Offset + 1], Image.Pixels[Offset + 2], Image.Pixels[Offset + 3]};
}

// UI colors are sRGB values, as in CSS: 0.5 is byte 128 on screen.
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
    ui::UiWorld* Ui = Engine.GetUi();
    REQUIRE(Ui != nullptr);
    const std::vector<ColoredNode> Colored = BuildHud(Ui->GetWorld());
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    render::ImageRgba8 Frame{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Frame, true));
    REQUIRE(Frame.Width == Case.Width);
    CHECK(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls == 7u);

    // Every colored node shows its color at its center, inside the safe area.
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

    test::CheckGoldenImage(
        "ui_hud_" + std::string(Case.Name) + ".png",
        Frame,
        Engine.GetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer
    );
    Engine.Shutdown();
}
