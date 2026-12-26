#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <format>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/ProbeGiPlan.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render/ShaderInterop.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

[[nodiscard]] render::RenderGiVolume MakeVolume(u64 EntityId, core::Vec3 HalfExtents, f32 Spacing = 1.0f) {
    render::RenderGiVolume Volume{};
    Volume.EntityId = EntityId;
    Volume.HalfExtentsM = HalfExtents;
    Volume.ProbeSpacingM = Spacing;
    return Volume;
}

[[nodiscard]] render::RenderObject MakeBox(core::Vec3 Center, core::Vec3 Size) {
    render::RenderObject Box{};
    Box.MeshKind = render::RenderMeshKind::Box;
    Box.UseBindlessChecker = false;
    Box.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
    Box.Scale = Size;
    Box.TintColor = core::Vec4{0.8f, 0.8f, 0.8f, 1.0f};
    return Box;
}

[[nodiscard]] render::RenderScene MakeTwoRooms(f64 CameraRoomX, bool GiEnabled) {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{CameraRoomX, 1.0, 0.0};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.2f, 1.0f, 0.3f});
    Scene.Camera.Up = core::Axis::Forward;
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Gi.Enabled = GiEnabled;
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Environment.SkyIntensity = 0.0f;
    Scene.Objects.push_back(MakeBox({3.1f, -0.1f, 0.0f}, {12.6f, 0.2f, 6.4f}));
    Scene.Objects.push_back(MakeBox({3.1f, 3.1f, 0.0f}, {12.6f, 0.2f, 6.4f}));
    Scene.Objects.push_back(MakeBox({-3.1f, 1.5f, 0.0f}, {0.2f, 3.4f, 6.4f}));
    Scene.Objects.push_back(MakeBox({3.1f, 1.5f, 0.0f}, {0.2f, 3.4f, 6.4f}));
    Scene.Objects.push_back(MakeBox({9.3f, 1.5f, 0.0f}, {0.2f, 3.4f, 6.4f}));
    Scene.Objects.push_back(MakeBox({3.1f, 1.5f, 3.1f}, {12.6f, 3.4f, 0.2f}));
    Scene.Objects.push_back(MakeBox({3.1f, 1.5f, -3.1f}, {12.6f, 3.4f, 0.2f}));

    render::RenderLocalLight Spot{};
    Spot.Type = render::RenderLocalLightType::Spot;
    Spot.WorldPosition = core::WorldPosition64{0.0, 2.8, 0.0};
    Spot.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
    Spot.Right = core::Axis::Right;
    Spot.Intensity = 40.0f;
    Spot.RangeM = 10.0f;
    Spot.InnerConeRadians = 0.4f;
    Spot.OuterConeRadians = 0.6f;
    Spot.VolumetricScale = 0.0f;
    Scene.LocalLights.push_back(Spot);

    for (const auto& [EntityId, CenterX] : {std::pair{1u, 0.0}, std::pair{2u, 6.2}}) {
        render::RenderGiVolume Volume = MakeVolume(EntityId, core::Vec3{3.0f, 1.5f, 3.0f});
        Volume.WorldPosition = core::WorldPosition64{CenterX, 1.5, 0.0};
        Scene.GiVolumes.push_back(Volume);
    }
    return Scene;
}

void Settle(render::Renderer& TargetRenderer, render::RenderScene Scene) {
    TargetRenderer.SetRenderScene(std::move(Scene));
    for (u32 Frame = 0; Frame < 90u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
}

[[nodiscard]] render::ImageRgba8 RenderSettled(render::Renderer& TargetRenderer, render::RenderScene Scene) {
    Settle(TargetRenderer, std::move(Scene));
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
    return Image;
}

// Probe GI in the two rooms with materials a test registers.
struct MaterialRooms {
    plana::test::ScopedTemporaryDirectory Temporary{"plana_gi_material_test"};
    platform::VirtualFileSystem Files;
    core::JobSystem Jobs;
    asset::AssetManager Assets;
    render::Renderer TargetRenderer;
    std::vector<asset::MaterialLease> Materials;
    u64 NextVolumeId = 1;

    [[nodiscard]] bool Initialize() {
        Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Files, Jobs));
        render::RendererConfig Config{};
        Config.Width = 320;
        Config.Height = 240;
        Config.EnableValidation = true;
        Config.EnableSwapchain = false;
        Config.EnableReadback = true;
        Config.Files = &Files;
        Config.Assets = &Assets;
        return TargetRenderer.Initialize(Config).has_value();
    }

    [[nodiscard]] bool SupportsRayQuery() const {
        return TargetRenderer.GetDevice().GetProperties().SupportsRayQuery;
    }

    void RegisterMaterial(const char* Key, asset::MaterialAssetData Data) {
        Materials.push_back(Assets.RegisterMemoryMaterial(Key, std::move(Data)));
    }

    // The camera looks at the ceiling, which only bounced light reaches.
    [[nodiscard]] double CeilingLuma(render::RenderScene Scene) {
        for (render::RenderObject& Object : Scene.Objects) {
            Object.WaitForAssetLoad = true;
        }
        // New volumes start with dark probes, so no case begins with the light of the one before.
        for (render::RenderGiVolume& Volume : Scene.GiVolumes) {
            Volume.EntityId = NextVolumeId++;
        }
        return plana::test::MeanLuma(RenderSettled(TargetRenderer, Scene), 0, 0, 320, 240);
    }

    void ShutdownCleanly() {
        const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
        CHECK(Validation.ErrorCount == 0u);
        CHECK(Validation.WarningCount == 0u);
        TargetRenderer.Shutdown();
    }
};

}  // namespace

TEST_CASE("GI volume layout puts a probe in the middle of each cell of about the spacing", "[render][gi]") {
    const render::GiVolumeLayout Room = render::ComputeGiVolumeLayout(core::Vec3{5.0f, 1.5f, 3.0f}, 1.0f);
    CHECK(Room.ProbeCounts == std::array<u32, 3>{10u, 3u, 6u});
    CHECK(Room.ProbeSpacingM.x == Catch::Approx(1.0f));
    CHECK(Room.ProbeSpacingM.y == Catch::Approx(1.0f));
    CHECK(Room.GetProbeCount() == 10u * 3u * 6u);
    CHECK(Room.FirstProbeOffsetM.x == Catch::Approx(-4.5f));
    CHECK(Room.FirstProbeOffsetM.y == Catch::Approx(-1.0f));

    const render::GiVolumeLayout Uneven = render::ComputeGiVolumeLayout(core::Vec3{1.4f, 1.4f, 1.4f}, 1.0f);
    CHECK(Uneven.ProbeCounts[0] == 3u);
    CHECK(Uneven.ProbeSpacingM.x == Catch::Approx(2.8f / 3.0f));
    CHECK(Uneven.FirstProbeOffsetM.x == Catch::Approx(-1.4f + 1.4f / 3.0f));

    const render::GiVolumeLayout Thin = render::ComputeGiVolumeLayout(core::Vec3{0.1f, 0.0f, 100.0f}, 1.0f);
    CHECK(Thin.ProbeCounts[0] == 2u);
    CHECK(Thin.ProbeSpacingM.x == Catch::Approx(0.1f));
    CHECK(Thin.ProbeCounts[1] == 2u);
    CHECK(Thin.ProbeSpacingM.y == Catch::Approx(render::MinGiCellSizeM));
    CHECK(Thin.ProbeCounts[2] == render::interop::GiMaxProbesPerAxis);
}

TEST_CASE("GI volumes are used smallest first within the volume and probe budgets", "[render][gi]") {
    std::vector<render::RenderGiVolume> Volumes{
        MakeVolume(1u, core::Vec3{10.0f, 2.0f, 10.0f}),
        MakeVolume(2u, core::Vec3{2.0f, 1.5f, 2.0f}),
        MakeVolume(3u, core::Vec3{4.0f, 1.5f, 4.0f}),
        MakeVolume(4u, core::Vec3{2.0f, 1.5f, 2.0f}),
    };
    CHECK(render::SelectGiVolumes(Volumes) == std::vector<u32>{1u, 3u, 2u, 0u});

    Volumes.insert(Volumes.begin(), MakeVolume(5u, core::Vec3{2.0f, 2.0f, 2.0f}, 0.1f));
    const std::vector<u32> WithHuge = render::SelectGiVolumes(Volumes);
    CHECK(WithHuge == std::vector<u32>{2u, 4u, 3u, 1u});

    std::vector<render::RenderGiVolume> Many(render::interop::GiMaxVolumes + 3u, MakeVolume(9u, core::Vec3{1.0f}));
    CHECK(render::SelectGiVolumes(Many).size() == render::interop::GiMaxVolumes);
}

TEST_CASE("GI rays per probe round to whole trace groups within the limit", "[render][gi]") {
    CHECK(render::RoundGiRaysPerProbe(0u) == 32u);
    CHECK(render::RoundGiRaysPerProbe(128u) == 128u);
    CHECK(render::RoundGiRaysPerProbe(143u) == 128u);
    CHECK(render::RoundGiRaysPerProbe(144u) == 160u);
    CHECK(render::RoundGiRaysPerProbe(5000u) == render::interop::GiMaxRaysPerProbe);
}

TEST_CASE("GI probe updates walk round every probe and wrap", "[render][gi]") {
    CHECK(render::ScheduleGiProbeUpdates(0u, 64u, 3u).ProbeCount == 0u);
    CHECK(render::ScheduleGiProbeUpdates(100u, 0u, 3u).ProbeCount == 0u);

    const render::GiProbeUpdateRange Small = render::ScheduleGiProbeUpdates(100u, 2048u, 7u);
    CHECK(Small.ProbeCount == 100u);
    CHECK(Small.FirstProbe == 0u);

    std::set<u32> Updated;
    u32 Expected = 0u;
    for (u64 Frame = 0; Frame < 4u; ++Frame) {
        const render::GiProbeUpdateRange Range = render::ScheduleGiProbeUpdates(1000u, 300u, Frame);
        CHECK(Range.ProbeCount == 300u);
        CHECK(Range.FirstProbe == Expected);
        for (u32 Offset = 0; Offset < Range.ProbeCount; ++Offset) {
            Updated.insert((Range.FirstProbe + Offset) % 1000u);
        }
        Expected = (Expected + 300u) % 1000u;
    }
    CHECK(Updated.size() == 1000u);
}

TEST_CASE("Probe GI counts the frames until the old light is gone", "[render][gi]") {
    CHECK(render::CountGiSettleFrames(0u, 64u, 0.95f) == 0u);
    CHECK(render::CountGiSettleFrames(100u, 0u, 0.95f) == 0u);
    CHECK(render::CountGiSettleFrames(100u, 2048u, 0.0f) == 7u);
    CHECK(render::CountGiSettleFrames(100u, 2048u, 0.95f) == 182u);
    CHECK(render::CountGiSettleFrames(1000u, 300u, 0.95f) == 728u);
}

TEST_CASE("A settled frame does not keep the light of a lamp that was dimmed before", "[render][gi][capture]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping settled GI test");
    }
    if (!Rooms.SupportsRayQuery()) {
        SKIP("The device has no ray queries, so probe GI is off (checked by the test below)");
    }
    render::Renderer& Target = Rooms.TargetRenderer;
    const auto Draw = [&Target](u32 Frames) {
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            REQUIRE(Target.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(Target.ReadLastFrameImage(Image));
        return Image;
    };
    render::RenderScene Lit = MakeTwoRooms(0.0, true);
    Target.SetRenderScene(Lit);
    const render::ImageRgba8 Bright = Draw(1u);
    const render::ImageRgba8 BeforeDimming = Draw(Target.CountSettleFrames());
    REQUIRE(plana::test::MeanAbsoluteDifference(Bright, BeforeDimming) > 0.004);

    // A smaller change than the one that makes a probe follow faster.
    Lit.LocalLights.front().Intensity *= 0.6f;
    Target.SetRenderScene(Lit);
    const render::ImageRgba8 Settled = Draw(Target.CountSettleFrames());
    const render::ImageRgba8 Later = Draw(Target.CountSettleFrames());
    const f64 Left = plana::test::MeanAbsoluteDifference(Settled, Later);
    const f64 Change = plana::test::MeanAbsoluteDifference(BeforeDimming, Later);
    INFO("left " << Left << " of a change of " << Change);
    CHECK(Left < Change * 0.15);
}

TEST_CASE("A settled image waits for the light again only when the light changed", "[render][gi][capture]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping kept GI light test");
    }
    if (!Rooms.SupportsRayQuery()) {
        SKIP("The device has no ray queries, so probe GI is off");
    }
    Rooms.RegisterMaterial("engine://test/wall", asset::MaterialAssetData{});
    render::Renderer& Target = Rooms.TargetRenderer;
    struct SettledImage {
        render::ImageRgba8 Image;
        u64 Frames = 0;
    };
    u64 CutKey = 0;
    const auto DrawSettled = [&](render::RenderScene Scene) {
        Scene.CameraCutKey = ++CutKey;
        Target.SetRenderScene(std::move(Scene));
        REQUIRE(Target.RenderUntilSettled());
    };
    const auto Settle = [&](const render::RenderScene& Scene) {
        const auto CountFrames = [&Target] {
            return test::ValueOf(Target.Inspect()["rendered_frames"].AsU64());
        };
        const u64 FramesBefore = CountFrames();
        DrawSettled(Scene);
        REQUIRE(Target.RenderFrame(true));
        SettledImage Result{.Image = {}, .Frames = CountFrames() - FramesBefore};
        REQUIRE(Target.ReadLastFrameImage(Result.Image));
        return Result;
    };
    // Every pass in every frame, from the light another scene left.
    const auto DrawAllFrames = [&](const render::RenderScene& Before, const render::RenderScene& Scene) {
        DrawSettled(Before);
        Target.SetRenderScene(Scene);
        REQUIRE(Target.RenderFrame(true));
        for (u32 Left = Target.CountSettleFrames(); Left > 1u; --Left) {
            REQUIRE(Target.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(Target.ReadLastFrameImage(Image));
        return Image;
    };

    render::RenderScene Scene = MakeTwoRooms(0.0, true);
    Scene.PostProcess.Gi.HistoryWeight = 0.9f;
    for (render::RenderObject& Object : Scene.Objects) {
        Object.MaterialOverridePath = core::StringId::FromText("engine://test/wall");
        Object.TintColor = core::Vec4{0.5f, 0.5f, 0.5f, 1.0f};
        Object.WaitForAssetLoad = true;
    }
    const SettledImage First = Settle(Scene);
    const u64 WaitsForLight = Target.CountSettleFrames();
    CHECK(First.Frames >= WaitsForLight);

    const SettledImage Again = Settle(Scene);
    CHECK(Again.Frames < WaitsForLight / 2u);
    CHECK(plana::test::MeanAbsoluteDifference(First.Image, Again.Image) < 0.0005);

    render::RenderScene Moved = Scene;
    Moved.Camera.WorldOrigin.Z += 0.7;
    Moved.Camera.Forward = glm::normalize(core::Vec3{0.5f, 1.0f, -0.3f});
    const SettledImage OtherView = Settle(Moved);
    CHECK(OtherView.Frames < WaitsForLight / 2u);
    render::RenderScene Dimmed = Scene;
    Dimmed.LocalLights.front().Intensity *= 0.6f;
    CHECK(plana::test::MeanAbsoluteDifference(OtherView.Image, DrawAllFrames(Dimmed, Moved)) < 0.002);

    const auto CheckWaits = [&](const char* Change, const render::RenderScene& Changed) {
        INFO(Change);
        DrawSettled(Scene);
        const SettledImage Result = Settle(Changed);
        CHECK(Result.Frames >= WaitsForLight);
        CHECK(plana::test::MeanAbsoluteDifference(Result.Image, DrawAllFrames(Scene, Changed)) < 0.002);
    };
    CheckWaits("a dimmed lamp", Dimmed);

    render::RenderScene Flashing = Scene;
    Flashing.Weather.LightningIlluminance = 0.5f;
    CheckWaits("a flash of lightning", Flashing);

    render::RenderScene Cloudy = Scene;
    Cloudy.Environment.SkyAtmosphere = render::RenderSkyAtmosphereSettings{};
    Cloudy.Environment.CloudCover = 0.5f;
    CheckWaits("clouds that come up", Cloudy);
    DrawSettled(Cloudy);
    Cloudy.Weather.CloudTravelM = {30.0f, 0.0f, -20.0f};
    CHECK(Settle(Cloudy).Frames < WaitsForLight / 2u);

    render::RenderScene WithBox = Scene;
    WithBox.Objects.push_back(MakeBox({-2.0f, 1.0f, 2.0f}, {0.6f, 2.0f, 0.6f}));
    CheckWaits("a new object", WithBox);
    WithBox.Objects.back().WorldPosition.X = 2.0;
    CheckWaits("a moved object", WithBox);

    render::RenderScene Glowing = Scene;
    asset::MaterialBinaryDescription Glow{};
    Glow.EmissiveNits = {0.4f, 0.1f, 0.0f};
    Glowing.MaterialOverrides =
        std::make_shared<const render::MaterialOverrideMap>(render::MaterialOverrideMap{{"engine://test/wall", Glow}});
    CheckWaits("a glowing material", Glowing);

    // A frame between two captures, as in the running game.
    DrawSettled(Scene);
    Target.SetRenderScene(Dimmed);
    REQUIRE(Target.RenderFrame(false));
    CHECK(Settle(Scene).Frames >= WaitsForLight);
    Rooms.ShutdownCleanly();
}

TEST_CASE("Probe GI runs only on a device with ray queries", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe GI test");
    }
    const bool SupportsRayQuery = TargetRenderer.GetDevice().GetProperties().SupportsRayQuery;

    TargetRenderer.SetRenderScene(MakeTwoRooms(0.0, true));
    REQUIRE(TargetRenderer.RenderFrame(true));
    CHECK(plana::test::GraphHasPass(TargetRenderer, "GiTracePass") == SupportsRayQuery);
    CHECK(plana::test::GraphHasPass(TargetRenderer, "GiLookupPass") == SupportsRayQuery);
    CHECK(plana::test::GraphHasPass(TargetRenderer, "GiRelocatePass") == SupportsRayQuery);

    TargetRenderer.SetRenderScene(MakeTwoRooms(0.0, false));
    REQUIRE(TargetRenderer.RenderFrame(true));
    CHECK_FALSE(plana::test::GraphHasPass(TargetRenderer, "GiTracePass"));
    CHECK_FALSE(plana::test::GraphHasPass(TargetRenderer, "GiLookupPass"));

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    TargetRenderer.Shutdown();
}

TEST_CASE("Probe GI lights a room with bounced light and none leaks through its wall", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe GI test");
    }
    if (!TargetRenderer.GetDevice().GetProperties().SupportsRayQuery) {
        TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off (checked by the test above)");
    }

    const render::ImageRgba8 LitRoomWithoutGi = RenderSettled(TargetRenderer, MakeTwoRooms(0.0, false));
    const render::ImageRgba8 LitRoomWithGi = RenderSettled(TargetRenderer, MakeTwoRooms(0.0, true));
    const render::ImageRgba8 DarkRoomWithGi = RenderSettled(TargetRenderer, MakeTwoRooms(6.2, true));
    test::SaveTestImage("probe_gi_lit_room_off", LitRoomWithoutGi);
    test::SaveTestImage("probe_gi_lit_room_on", LitRoomWithGi);
    test::SaveTestImage("probe_gi_dark_room_on", DarkRoomWithGi);

    const double CeilingOff = plana::test::MeanLuma(LitRoomWithoutGi, 0, 0, 320, 240);
    const double CeilingOn = plana::test::MeanLuma(LitRoomWithGi, 0, 0, 320, 240);
    const double DarkRoom = plana::test::MeanLuma(DarkRoomWithGi, 0, 0, 320, 240);
    INFO("lit room ceiling luma GI off=" << CeilingOff << " on=" << CeilingOn << ", dark room on=" << DarkRoom);
    CHECK(CeilingOff < 0.01);
    CHECK(CeilingOn > CeilingOff + 0.05);
    CHECK(DarkRoom < 0.01);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    TargetRenderer.Shutdown();
}

TEST_CASE("Probe GI lights toon surfaces with the light of their own room", "[render][gi][toon]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping toon probe GI test");
    }
    if (!TargetRenderer.GetDevice().GetProperties().SupportsRayQuery) {
        TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }

    const auto ToonCeilingLuma = [&](f64 CameraRoomX, bool GiEnabled) {
        render::RenderScene Scene = MakeTwoRooms(CameraRoomX, GiEnabled);
        for (render::RenderObject& Object : Scene.Objects) {
            Object.ShadingOverride = render::RenderShadingModelOverride::Toon;
        }
        return plana::test::MeanLuma(RenderSettled(TargetRenderer, Scene), 0, 0, 320, 240);
    };
    const double LitRoomOff = ToonCeilingLuma(0.0, false);
    const double LitRoomOn = ToonCeilingLuma(0.0, true);
    const double DarkRoomOff = ToonCeilingLuma(6.2, false);
    const double DarkRoomOn = ToonCeilingLuma(6.2, true);
    INFO("lit room GI off=" << LitRoomOff << " on=" << LitRoomOn);
    INFO("dark room GI off=" << DarkRoomOff << " on=" << DarkRoomOn);
    CHECK(LitRoomOn > LitRoomOff + 0.05);
    CHECK(std::abs(DarkRoomOn - DarkRoomOff) < 0.01);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    TargetRenderer.Shutdown();
}

TEST_CASE("Probe GI bounces light off metal and off the reflection of other surfaces", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping metallic probe GI test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }

    // Blue of the occlusion, roughness and metallic texture is the metallic part.
    asset::TextureAssetData NotMetal{};
    NotMetal.Header.Width = 1;
    NotMetal.Header.Height = 1;
    NotMetal.Header.PixelFormat = asset::CookedPixelFormat::RGBA8Unorm;
    NotMetal.Mips.push_back(asset::TextureMipPayload{.Width = 1, .Height = 1, .Pixels = {255, 255, 0, 255}});
    const asset::TextureLease Texture =
        Rooms.Assets.RegisterMemoryTexture("engine://test/not_metal", std::move(NotMetal));
    const auto RegisterMaterial = [&](const char* Key, f32 MetallicFactor, const char* OrmTexturePath) {
        asset::MaterialAssetData Data{};
        Data.Description.MetallicFactor = MetallicFactor;
        Data.TexturePaths[asset::MaterialTextureSlot::Orm] = OrmTexturePath;
        Rooms.RegisterMaterial(Key, std::move(Data));
    };
    RegisterMaterial("engine://test/plain", 0.0f, "");
    RegisterMaterial("engine://test/textured", 1.0f, "engine://test/not_metal");
    RegisterMaterial("engine://test/metal", 1.0f, "");
    const auto RegisterBlack = [&](const char* Key, f32 SpecularFactor) {
        asset::MaterialAssetData Black{};
        Black.Description.MetallicFactor = 0.0f;
        Black.Description.SpecularFactor = SpecularFactor;
        for (u32 Channel = 0; Channel < 3u; ++Channel) {
            Black.Description.BaseColorFactor[Channel] = 0.0f;
        }
        Rooms.RegisterMaterial(Key, std::move(Black));
    };
    RegisterBlack("engine://test/black", 1.0f);
    RegisterBlack("engine://test/black_without_reflection", 0.0f);

    // The ceiling stays plain, so only the light the other surfaces bounce at it can differ.
    const auto CeilingLuma = [&](const char* MaterialPath) {
        render::RenderScene Scene = MakeTwoRooms(0.0, true);
        for (usize Index = 0; Index < Scene.Objects.size(); ++Index) {
            constexpr usize CeilingIndex = 1;
            Scene.Objects[Index].MaterialOverridePath =
                core::StringId::FromText(Index == CeilingIndex ? "engine://test/plain" : MaterialPath);
        }
        return Rooms.CeilingLuma(std::move(Scene));
    };
    const double PlainLuma = CeilingLuma("engine://test/plain");
    const double TexturedLuma = CeilingLuma("engine://test/textured");
    const double MetalLuma = CeilingLuma("engine://test/metal");
    const double BlackLuma = CeilingLuma("engine://test/black");
    const double AbsorbingLuma = CeilingLuma("engine://test/black_without_reflection");
    INFO(
        "ceiling luma plain=" << PlainLuma << " textured=" << TexturedLuma << " metal=" << MetalLuma
                              << " black=" << BlackLuma << " black without reflection=" << AbsorbingLuma
    );
    CHECK(PlainLuma > MetalLuma + 0.05);
    CHECK(MetalLuma > BlackLuma + 0.05);
    CHECK(BlackLuma > AbsorbingLuma + 0.01);
    CHECK(std::abs(TexturedLuma - PlainLuma) < 0.01);
    Rooms.ShutdownCleanly();
}

TEST_CASE("A rough or smooth surface in a dark closed room does not reflect the sky outside", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe reflection test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }

    for (const f32 Roughness : {0.6f, 0.1f}) {
        const std::string MaterialPath = std::format("engine://test/metal_{}", Roughness);
        asset::MaterialAssetData Metal{};
        Metal.Description.MetallicFactor = 1.0f;
        Metal.Description.RoughnessFactor = Roughness;
        Rooms.RegisterMaterial(MaterialPath.c_str(), std::move(Metal));
        const auto DarkRoomLuma = [&](bool GiEnabled) {
            render::RenderScene Scene = MakeTwoRooms(6.2, GiEnabled);
            Scene.Environment.SkyIntensity = 1.0f;
            for (render::RenderObject& Object : Scene.Objects) {
                Object.MaterialOverridePath = core::StringId::FromText(MaterialPath);
            }
            return Rooms.CeilingLuma(std::move(Scene));
        };
        const double SkyLuma = DarkRoomLuma(false);
        const double RoomLuma = DarkRoomLuma(true);
        INFO("roughness " << Roughness << ": dark room luma GI off=" << SkyLuma << " on=" << RoomLuma);
        CHECK(SkyLuma > 0.1);
        CHECK(RoomLuma < 0.01);
    }
    Rooms.ShutdownCleanly();
}

TEST_CASE("A dark closed room under a bright sky is dark from the first frames", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe GI test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }

    render::RenderScene Scene = MakeTwoRooms(6.2, true);
    Scene.LocalLights.clear();
    Scene.Environment.SkyIntensity = 50.0f;
    Rooms.TargetRenderer.SetRenderScene(Scene);
    for (const u32 FrameCount : {1u, 9u}) {
        for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
            REQUIRE(Rooms.TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(Rooms.TargetRenderer.ReadLastFrameImage(Image));
        const double Luma = plana::test::MeanLuma(Image, 0, 0, 320, 240);
        INFO("luma after " << FrameCount << " more frames=" << Luma);
        CHECK(Luma < 0.01);
    }
    Rooms.ShutdownCleanly();
}

TEST_CASE("Fog takes its surrounding light from the probes of its room", "[render][gi][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe GI test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }

    // The lamp is in the first room. The second one, with the camera, is dark.
    const auto LumaInFog = [&Rooms](f64 CameraRoomX, bool GiEnabled) {
        render::RenderScene Scene = MakeTwoRooms(CameraRoomX, GiEnabled);
        Scene.Volumetrics.Enabled = true;
        Scene.Volumetrics.DensityPerM = 0.5f;
        Scene.Volumetrics.LocalLightScatterScale = 0.0f;
        Scene.Volumetrics.AmbientRadianceNits = core::Vec3{0.5f};
        return Rooms.CeilingLuma(std::move(Scene));
    };
    const double WithoutProbes = LumaInFog(6.2, false);
    const double DarkRoom = LumaInFog(6.2, true);
    const double LitRoom = LumaInFog(0.0, true);
    INFO("without probes=" << WithoutProbes << " dark room=" << DarkRoom << " lit room=" << LitRoom);
    CHECK(WithoutProbes > 0.1);
    CHECK(DarkRoom < 0.01);
    CHECK(LitRoom > 0.02);
    Rooms.ShutdownCleanly();
}

TEST_CASE("The edges of a dark closed room do not reflect the sky outside", "[render][gi][reflections]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe reflection test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }

    render::RenderScene Scene = MakeTwoRooms(6.2, true);
    Scene.LocalLights.clear();
    Scene.Environment.SkyIntensity = 50.0f;
    // The boxes of the walls and the ceiling overlap, and a rare ray that starts right at an edge ends between them.
    for (render::RenderGiVolume& Volume : Scene.GiVolumes) {
        Volume.HalfExtentsM += core::Vec3{0.1f};
    }
    Scene.Camera.Forward = glm::normalize(core::Vec3{1.0f, 0.6f, 0.3f});
    Scene.Camera.Up = core::Axis::Up;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::Taa;
    Scene.PostProcess.ScreenReflections.Quality = render::ScreenReflectionQuality::High;
    Scene.PostProcess.ScreenReflections.MaxRoughness = 1.0f;
    const render::ImageRgba8 Image = RenderSettled(Rooms.TargetRenderer, std::move(Scene));
    test::SaveTestImage("probe_gi_dark_room_edges", Image);
    CHECK(plana::test::GraphHasPass(Rooms.TargetRenderer, "GiTracePass"));
    u8 Brightest = 0;
    for (usize Index = 0; Index < Image.Pixels.size(); ++Index) {
        Brightest = Index % 4u == 3u ? Brightest : std::max(Brightest, Image.Pixels[Index]);
    }
    CHECK(static_cast<u32>(Brightest) < 8u);
    Rooms.ShutdownCleanly();
}

TEST_CASE("Probe GI passes through the cut-out parts of a surface", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping cut-out probe GI test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }

    asset::MaterialAssetData Solid{};
    Rooms.RegisterMaterial("engine://test/solid", std::move(Solid));
    asset::MaterialAssetData CutAway{};
    CutAway.Description.AlphaMode = asset::MaterialAlphaMode::Mask;
    CutAway.Description.BaseColorFactor[3] = 0.0f;
    Rooms.RegisterMaterial("engine://test/cut_away", std::move(CutAway));

    // A sheet above the camera, between the lit floor and the ceiling.
    const auto CeilingLuma = [&](const char* SheetMaterialPath) {
        render::RenderScene Scene = MakeTwoRooms(0.0, true);
        if (SheetMaterialPath != nullptr) {
            render::RenderObject Sheet = MakeBox({0.0f, 2.0f, 0.0f}, {6.0f, 0.02f, 6.0f});
            Sheet.MaterialOverridePath = core::StringId::FromText(SheetMaterialPath);
            Scene.Objects.push_back(Sheet);
        }
        // Below the sheet, or a solid one would stop the light before it reaches the floor.
        Scene.LocalLights[0].WorldPosition = core::WorldPosition64{0.0, 1.8, 0.0};
        return Rooms.CeilingLuma(std::move(Scene));
    };
    const double NoSheet = CeilingLuma(nullptr);
    const double CutAwaySheet = CeilingLuma("engine://test/cut_away");
    INFO("ceiling luma without a sheet=" << NoSheet << ", behind a cut-away one=" << CutAwaySheet);
    CHECK(NoSheet > 0.05);
    CHECK(std::abs(CutAwaySheet - NoSheet) < 0.01);
    Rooms.ShutdownCleanly();
}

TEST_CASE("Probe GI gives the same light with fewer or more rays per probe", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe GI test");
    }
    if (!TargetRenderer.GetDevice().GetProperties().SupportsRayQuery) {
        TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }

    const auto CeilingWithRays = [&](u32 RaysPerProbe) {
        render::RenderScene Scene = MakeTwoRooms(0.0, true);
        Scene.PostProcess.Advanced.GiRaysPerProbe = RaysPerProbe;
        return plana::test::MeanLuma(RenderSettled(TargetRenderer, Scene), 0, 0, 320, 240);
    };
    const double Default = CeilingWithRays(128u);
    const double Fewest = CeilingWithRays(32u);
    const double Most = CeilingWithRays(render::interop::GiMaxRaysPerProbe);
    INFO("ceiling luma with 32 rays=" << Fewest << ", 128=" << Default << ", 256=" << Most);
    CHECK(Default > 0.05);
    CHECK(std::abs(Fewest - Default) < Default * 0.15);
    CHECK(std::abs(Most - Default) < Default * 0.15);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    TargetRenderer.Shutdown();
}

TEST_CASE("Probe GI does not flash when a rare ray hits a tiny bright mesh", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe GI flash test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }
    const auto RegisterGlow = [&](const char* Key, f32 Radiance) {
        asset::MaterialAssetData Glow{};
        Glow.Description.EmissiveNits = {Radiance, Radiance, Radiance};
        Rooms.RegisterMaterial(Key, std::move(Glow));
    };
    // Both meshes give the same light, but far fewer rays hit the small one.
    constexpr f32 SmallSizeM = 0.08f;
    constexpr f32 LargeSizeM = 0.8f;
    constexpr f32 SizeRatio = LargeSizeM / SmallSizeM;
    constexpr f32 LargeRadiance = 1.0f;
    RegisterGlow("engine://test/small_glow", LargeRadiance * SizeRatio * SizeRatio);
    RegisterGlow("engine://test/large_glow", LargeRadiance);

    struct CeilingLight {
        double Mean = 0.0;
        double Brightest = 0.0;
    };
    const auto WatchCeiling = [&](const char* MaterialPath, f32 SizeM) {
        render::RenderScene Scene = MakeTwoRooms(0.0, true);
        Scene.LocalLights.clear();
        render::RenderObject Glow = MakeBox({0.4f, 0.5f, 0.3f}, {SizeM, SizeM, SizeM});
        Glow.MaterialOverridePath = core::StringId::FromText(MaterialPath);
        Scene.Objects.push_back(Glow);
        for (render::RenderGiVolume& Volume : Scene.GiVolumes) {
            Volume.EntityId = Rooms.NextVolumeId++;
        }
        Settle(Rooms.TargetRenderer, Scene);
        CeilingLight Light{};
        constexpr u32 PictureCount = 60u;
        for (u32 Picture = 0; Picture < PictureCount; ++Picture) {
            for (u32 Frame = 0; Frame < 5u; ++Frame) {
                REQUIRE(Rooms.TargetRenderer.RenderFrame(true));
            }
            render::ImageRgba8 Image{};
            REQUIRE(Rooms.TargetRenderer.ReadLastFrameImage(Image));
            const double Luma = plana::test::MeanLuma(Image, 0, 0, 320, 240);
            Light.Mean += Luma / PictureCount;
            Light.Brightest = std::max(Light.Brightest, Luma);
        }
        return Light;
    };
    const CeilingLight Large = WatchCeiling("engine://test/large_glow", LargeSizeM);
    const CeilingLight Small = WatchCeiling("engine://test/small_glow", SmallSizeM);
    INFO("large glow: mean " << Large.Mean << ", brightest " << Large.Brightest);
    INFO("small glow: mean " << Small.Mean << ", brightest " << Small.Brightest);
    CHECK(Large.Mean > 0.05);
    CHECK(Small.Brightest < Small.Mean * 1.3);
    CHECK(Small.Mean == Catch::Approx(Large.Mean).epsilon(0.15));
    Rooms.ShutdownCleanly();
}

TEST_CASE("Probe GI follows light that changes for good", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe GI response test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }
    const auto CeilingLuma = [&] {
        render::ImageRgba8 Image{};
        REQUIRE(Rooms.TargetRenderer.ReadLastFrameImage(Image));
        return plana::test::MeanLuma(Image, 0, 0, 320, 240);
    };
    // Frames until the ceiling has made nine tenths of the change to its new brightness.
    const auto FramesToFollow = [&](const render::RenderScene& Before, const render::RenderScene& After) {
        constexpr u32 FramesPerPicture = 2u;
        const double Target = Rooms.CeilingLuma(After);
        const double Start = plana::test::MeanLuma(RenderSettled(Rooms.TargetRenderer, Before), 0, 0, 320, 240);
        CAPTURE(Start, Target);
        CHECK(std::abs(Target - Start) > 0.05);
        Rooms.TargetRenderer.SetRenderScene(After);
        u32 Frames = 0;
        double Luma = Start;
        while (std::abs(Luma - Target) > 0.1 * std::abs(Target - Start) && Frames < 150u) {
            for (u32 Frame = 0; Frame < FramesPerPicture; ++Frame) {
                REQUIRE(Rooms.TargetRenderer.RenderFrame(true));
            }
            Frames += FramesPerPicture;
            Luma = CeilingLuma();
        }
        return Frames;
    };

    const render::RenderScene Lit = MakeTwoRooms(0.0, true);
    render::RenderScene Dark = Lit;
    Dark.LocalLights.clear();
    render::RenderScene Closed = Dark;
    Closed.DirectionToSun = glm::normalize(core::Vec3{0.0f, 1.0f, 1.0f});
    Closed.Environment.SunIntensity = 10.0f;
    render::RenderScene Open = Closed;
    constexpr usize DaylightWallIndex = 5;
    Open.Objects.erase(Open.Objects.begin() + DaylightWallIndex);

    const u32 LightOff = FramesToFollow(Lit, Dark);
    const u32 LightOn = FramesToFollow(Dark, Lit);
    const u32 DoorOpen = FramesToFollow(Closed, Open);
    CAPTURE(LightOff, LightOn, DoorOpen);
    // Light goes on bouncing in a closed room, so the ceiling darkens much slower than a probe follows.
    CHECK(LightOff < 120u);
    CHECK(LightOn < 50u);
    CHECK(DoorOpen < 38u);

    // A light that crosses the room in a second: the ceiling may lag, but not by a visible step.
    render::RenderScene Moving = Lit;
    const auto PlaceLight = [&](f64 X) {
        Moving.LocalLights.front().WorldPosition.X = X;
    };
    PlaceLight(-2.0);
    Settle(Rooms.TargetRenderer, Moving);
    constexpr u32 CrossingFrames = 60u;
    for (u32 Frame = 1; Frame <= CrossingFrames; ++Frame) {
        PlaceLight(-2.0 + (2.0 * Frame / CrossingFrames));
        Rooms.TargetRenderer.SetRenderScene(Moving);
        REQUIRE(Rooms.TargetRenderer.RenderFrame(true));
    }
    const double Arrived = CeilingLuma();
    const double Settled = plana::test::MeanLuma(RenderSettled(Rooms.TargetRenderer, Moving), 0, 0, 320, 240);
    CAPTURE(Arrived, Settled);
    CHECK(Arrived == Catch::Approx(Settled).epsilon(0.1));
    Rooms.ShutdownCleanly();
}

TEST_CASE("Probe GI follows the exposure of the camera at once", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe GI exposure test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }
    const auto CeilingLumaAt = [&](f32 Ev100, u32 Frames) {
        // The light a scene holds is already multiplied by the camera's exposure.
        render::RenderScene Scene = MakeTwoRooms(0.0, true);
        Scene.PostProcess.CameraExposureEv100 = Ev100;
        Scene.LocalLights[0].Intensity *= std::exp2(-Ev100);
        Rooms.TargetRenderer.SetRenderScene(std::move(Scene));
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            REQUIRE(Rooms.TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(Rooms.TargetRenderer.ReadLastFrameImage(Image));
        return plana::test::MeanLuma(Image, 0, 0, 320, 240);
    };
    const double Dark = CeilingLumaAt(4.0f, 180u);
    const double FirstBright = CeilingLumaAt(0.0f, 1u);
    const double SettledBright = CeilingLumaAt(0.0f, 90u);
    INFO("ceiling luma before=" << Dark << ", in the first bright frame=" << FirstBright);
    INFO("settled=" << SettledBright);
    CHECK(SettledBright > Dark + 0.05);
    CHECK(std::abs(FirstBright - SettledBright) < SettledBright * 0.05);
    Rooms.ShutdownCleanly();
}

TEST_CASE("A GI volume that needs too many probes is named in one warning", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe GI budget test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }
    std::vector<std::string> Warnings;
    const u64 Sink = core::Logger::AddSink([&](const core::LogRecord& Record) {
        if (Record.Message.contains("GI volume")) {
            Warnings.emplace_back(Record.Message);
        }
    });
    const auto RenderWith = [&](render::RenderGiVolume Volume) {
        render::RenderScene Scene = MakeTwoRooms(0.0, true);
        Scene.GiVolumes = {Volume};
        Rooms.TargetRenderer.SetRenderScene(std::move(Scene));
        for (u32 Frame = 0; Frame < 3u; ++Frame) {
            REQUIRE(Rooms.TargetRenderer.RenderFrame(true));
        }
    };
    RenderWith(MakeVolume(1u, core::Vec3{18.0f, 1.5f, 10.0f}, 0.5f));
    CHECK(Warnings.empty());
    RenderWith(MakeVolume(1u, core::Vec3{18.0f, 1.5f, 10.0f}, 0.4f));
    core::Logger::RemoveSink(Sink);
    REQUIRE(Warnings.size() == 1u);
    CHECK(Warnings.front().contains("16384"));
    Rooms.ShutdownCleanly();
}

namespace {

// A sheet of 6 x 6 m with an upper and a lower side and one colour on all its vertices.
[[nodiscard]] asset::MeshAssetData MakeColoredSheet(u32 ColorRgba8) {
    asset::MeshAssetData Mesh{};
    for (const f32 Side : {1.0f, -1.0f}) {
        const u32 First = static_cast<u32>(Mesh.Vertices.size());
        for (const core::Vec2 Corner :
             {core::Vec2{-3.0f, -3.0f}, core::Vec2{-3.0f, 3.0f}, core::Vec2{3.0f, 3.0f}, core::Vec2{3.0f, -3.0f}}) {
            Mesh.Vertices.push_back(
                asset::PbrStaticVertex{
                    .Position = {Corner.x * Side, Side * 0.005f, Corner.y},
                    .Normal = {0.0f, Side, 0.0f},
                }
            );
            Mesh.ExtraVertices.push_back(asset::ExtraMeshVertex{.Color0Rgba8 = ColorRgba8});
        }
        for (const u32 Index : {0u, 1u, 2u, 0u, 2u, 3u}) {
            Mesh.Indices.push_back(First + Index);
        }
    }
    Mesh.Header.VertexFlags = asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasColor0;
    Mesh.Header.TotalVertexCount = static_cast<u32>(Mesh.Vertices.size());
    Mesh.Header.TotalIndexCount = static_cast<u32>(Mesh.Indices.size());
    Mesh.Header.SubmeshCount = 1;
    Mesh.Header.BoundingSphere = {0.0f, 0.0f, 0.0f, 4.5f};
    asset::SubmeshBinaryDescription Submesh{};
    Submesh.VertexCount = Mesh.Header.TotalVertexCount;
    Submesh.BoundingSphere = Mesh.Header.BoundingSphere;
    Submesh.Lods[0].IndexCount = Mesh.Header.TotalIndexCount;
    Mesh.Submeshes.push_back(Submesh);
    return Mesh;
}

}  // namespace

TEST_CASE("Probe GI sees the vertex colours and the vertex alpha of a mesh", "[render][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    MaterialRooms Rooms;
    if (!Rooms.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping vertex colour probe GI test");
    }
    if (!Rooms.SupportsRayQuery()) {
        Rooms.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }
    Rooms.RegisterMaterial("engine://test/plain", {});
    asset::MaterialAssetData Mask{};
    Mask.Description.AlphaMode = asset::MaterialAlphaMode::Mask;
    Rooms.RegisterMaterial("engine://test/mask", std::move(Mask));
    const std::vector<asset::MeshLease> Sheets{
        Rooms.Assets.RegisterMemoryMesh("engine://test/white_sheet", MakeColoredSheet(0xFFFFFFFFu)),
        Rooms.Assets.RegisterMemoryMesh("engine://test/black_sheet", MakeColoredSheet(0xFF000000u)),
        Rooms.Assets.RegisterMemoryMesh("engine://test/clear_sheet", MakeColoredSheet(0x00FFFFFFu)),
    };
    const auto CeilingLuma = [&](const char* Sheet, const char* Material, f64 SheetY, f64 LampY) {
        render::RenderScene Scene = MakeTwoRooms(0.0, true);
        Scene.LocalLights[0].WorldPosition = core::WorldPosition64{0.0, LampY, 0.0};
        if (Sheet != nullptr) {
            render::RenderObject Object = MakeBox({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
            Object.WorldPosition.Y = SheetY;
            Object.CookedMeshPath = core::StringId::FromText(Sheet);
            Object.MaterialOverridePath = core::StringId::FromText(Material);
            Scene.Objects.push_back(Object);
        }
        return Rooms.CeilingLuma(std::move(Scene));
    };
    // A carpet under the lamp: the ceiling only gets the light that the carpet bounces.
    const double WhiteCarpet = CeilingLuma("engine://test/white_sheet", "engine://test/plain", 0.02, 2.8);
    const double BlackCarpet = CeilingLuma("engine://test/black_sheet", "engine://test/plain", 0.02, 2.8);
    // A sheet above the lamp and the camera.
    const double NoSheet = CeilingLuma(nullptr, nullptr, 2.0, 1.8);
    const double ClearSheet = CeilingLuma("engine://test/clear_sheet", "engine://test/mask", 2.0, 1.8);
    INFO("ceiling luma over a white carpet=" << WhiteCarpet << ", a black one=" << BlackCarpet);
    INFO("ceiling luma without a sheet=" << NoSheet << ", behind a clear one=" << ClearSheet);
    CHECK(WhiteCarpet > 0.05);
    CHECK(BlackCarpet < WhiteCarpet * 0.5);
    CHECK(NoSheet > 0.05);
    CHECK(std::abs(ClearSheet - NoSheet) < 0.01);
    Rooms.ShutdownCleanly();
}
