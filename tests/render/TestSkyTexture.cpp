#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

// A panorama in four colors: red around -Z, green around +X, blue around +Z, yellow around -X.
asset::TextureLease RegisterFourColorSky(runtime::Runtime& Engine, std::string_view Key) {
    constexpr u32 Width = 64;
    constexpr u32 Height = 32;
    asset::TextureAssetData Data;
    Data.LogicalPath = std::string(Key);
    Data.Header.Width = Width;
    Data.Header.Height = Height;
    Data.Header.PixelFormat = asset::CookedPixelFormat::RGBA8Unorm;
    asset::TextureMipPayload Top{.Width = Width, .Height = Height};
    constexpr std::array<std::array<u8, 4>, 4> Colors{{
        {0, 0, 255, 255},
        {255, 255, 0, 255},
        {255, 0, 0, 255},
        {0, 255, 0, 255},
    }};
    for (u32 Y = 0; Y < Height; ++Y) {
        for (u32 X = 0; X < Width; ++X) {
            const std::array<u8, 4>& Pixel = Colors[((X + Width / 8u) / (Width / 4u)) % 4u];
            Top.Pixels.insert(Top.Pixels.end(), Pixel.begin(), Pixel.end());
        }
    }
    Data.Mips.push_back(std::move(Top));
    return Engine.GetAssetManager().RegisterMemoryTexture(Key, std::move(Data));
}

std::array<i32, 3> PixelAt(const render::ImageRgba8& Image, u32 X, u32 Y) {
    const usize Offset = (static_cast<usize>(Y) * Image.Width + X) * 4u;
    return {Image.Pixels[Offset], Image.Pixels[Offset + 1u], Image.Pixels[Offset + 2u]};
}

}  // namespace

TEST_CASE("A sky texture is the visible sky and the ambient light, turned by its yaw", "[render][sky]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(test::MakeGpuSceneConfig("plana-sky-texture", ""))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sky texture test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Fxaa"}, {"auto_exposure_enabled", false}}));
    const asset::TextureLease Sky = RegisterFourColorSky(Engine, "engine://tests/four_color_sky");
    world::World& SimWorld = Engine.GetWorld();

    const world::EntityId Camera = SimWorld.Spawn("Camera");
    SimWorld.AddOrReplace<world::TransformComponent>(Camera);
    SimWorld.AddOrReplace<world::CameraComponent>(Camera).Order = 100;
    SimWorld.AddOrReplace<world::ProjectionComponent>(Camera);
    SimWorld.AddOrReplace<world::ExposureComponent>(Camera).Ev100 = 14.0f;

    // Its visible face looks back at the camera, toward +Z.
    const world::EntityId Box = SimWorld.Spawn("Box");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Box,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.0, -4.0}}
    );
    SimWorld.AddOrReplace<world::MeshComponent>(Box).MeshAssetPath = core::MeshPath{"engine://primitives/box"};

    const world::EntityId Environment = SimWorld.Spawn("Environment");
    SimWorld.AddOrReplace<world::TransformComponent>(Environment);
    SimWorld.AddOrReplace<world::EnvironmentComponent>(Environment);

    const auto Capture = [&Engine]() {
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };
    const render::ImageRgba8 Gradient = Capture();
    const u32 CenterX = Gradient.Width / 2u;
    const u32 CenterY = Gradient.Height / 2u;
    const u32 SkyY = Gradient.Height / 8u;

    SimWorld.Get<world::EnvironmentComponent>(Environment).SkyTexturePath =
        core::TexturePath{"engine://tests/four_color_sky"};
    const render::ImageRgba8 Facing = Capture();
    (void)test::SaveTestImage("sky_texture_yaw_0", Facing);
    const std::array<i32, 3> FacingSky = PixelAt(Facing, CenterX, SkyY);
    CHECK(FacingSky[0] > FacingSky[1] + 60);
    CHECK(FacingSky[0] > FacingSky[2] + 60);
    const std::array<i32, 3> FacingBox = PixelAt(Facing, CenterX, CenterY);
    INFO("box " << FacingBox[0] << " " << FacingBox[1] << " " << FacingBox[2]);
    CHECK(FacingBox[2] > FacingBox[0]);
    CHECK(FacingBox[2] > FacingBox[1]);

    // A coarser or finer baked sky keeps the ambient light it gives.
    for (const u32 Resolution : {256u, 2048u}) {
        REQUIRE(Engine.PatchTuning("render", core::Json{{"advanced_sky_panorama_cube_resolution", Resolution}}));
        const std::array<i32, 3> ResizedBox = PixelAt(Capture(), CenterX, CenterY);
        INFO("resolution " << Resolution << ": " << ResizedBox[0] << " " << ResizedBox[1] << " " << ResizedBox[2]);
        for (usize Channel = 0; Channel < ResizedBox.size(); ++Channel) {
            CHECK(std::abs(ResizedBox[Channel] - FacingBox[Channel]) <= 2);
        }
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"advanced_sky_panorama_cube_resolution", 1024}}));

    // A left turn brings what was on the right (+X, green) to the front and leaves yellow behind the camera.
    SimWorld.Get<world::EnvironmentComponent>(Environment).SkyYawDeg = core::Degrees{90.0f};
    const render::ImageRgba8 Turned = Capture();
    (void)test::SaveTestImage("sky_texture_yaw_90", Turned);
    const std::array<i32, 3> TurnedSky = PixelAt(Turned, CenterX, SkyY);
    CHECK(TurnedSky[1] > TurnedSky[0] + 60);
    CHECK(TurnedSky[1] > TurnedSky[2] + 60);
    const std::array<i32, 3> TurnedBox = PixelAt(Turned, CenterX, CenterY);
    CHECK(TurnedBox[0] > TurnedBox[2]);
    CHECK(TurnedBox[1] > TurnedBox[2]);

    SimWorld.Get<world::EnvironmentComponent>(Environment).SkyTexturePath = core::TexturePath{};
    CHECK(test::MeanAbsoluteDifference(Capture(), Gradient) < 0.002);
    Engine.Shutdown();
}
