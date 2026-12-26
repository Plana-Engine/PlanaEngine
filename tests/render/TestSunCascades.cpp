#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <span>

#include "RendererPassHelpers.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

[[nodiscard]] core::Vec3 LowSun() {
    return glm::normalize(core::Vec3{0.8f, 0.35f, 0.4f});
}

// The four sides of a cascade in meters, as the culling shader tests them.
[[nodiscard]] bool IsInside(const render::ViewPlanes& Planes, core::Vec4 Insets, core::Vec3 Center, f32 Radius) {
    return std::ranges::all_of(std::array{0, 1, 2, 3}, [&](i32 Side) {
        const core::Vec4& Plane = Planes[static_cast<usize>(Side)];
        return glm::dot(core::Vec3{Plane}, Center) + Plane.w - Insets[Side] >= Radius;
    });
}

// A floor with pillars from close by to beyond the last cascade, seen from the height of a person.
[[nodiscard]] render::RenderScene MakePillars(core::Vec3 SunDirection) {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.7, 0.0};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.1f, -0.15f, -1.0f});
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.SunDirection = SunDirection;
    Scene.Environment.SunIntensity = 3.2f;
    Scene.Environment.ShadowMaxDistanceM = 60.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.RayTracedShadows = false;
    const auto AddBox = [&Scene](core::Vec3 Center, core::Vec3 Size) {
        render::RenderObject& Box = Scene.Objects.emplace_back();
        Box.MeshKind = render::RenderMeshKind::Box;
        Box.UseBindlessChecker = false;
        Box.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
        Box.Scale = Size;
        Box.TintColor = core::Vec4{0.7f, 0.7f, 0.7f, 1.0f};
    };
    AddBox({0.0f, -0.1f, -40.0f}, {120.0f, 0.2f, 120.0f});
    for (i32 Row = 0; Row < 16; ++Row) {
        for (i32 Column = -3; Column <= 3; ++Column) {
            const f32 DistanceM = 1.5f + (0.3f * static_cast<f32>(Row * Row));
            const f32 SideM = (0.6f + (0.12f * DistanceM)) * static_cast<f32>(Column);
            const f32 HeightM = 0.4f + (0.5f * static_cast<f32>((Row + Column + 3) % 4));
            AddBox({SideM, 0.5f * HeightM, -DistanceM}, {0.15f, HeightM, 0.15f});
        }
    }
    return Scene;
}

}  // namespace

TEST_CASE("The inner part of a finer cascade is where the insets of the next one say", "[render][shadows]") {
    render::CameraData Camera{};
    Camera.WorldOrigin = core::WorldPosition64{120.0, 3.0, -45.0};
    Camera.Forward = glm::normalize(core::Vec3{0.3f, -0.2f, -1.0f});
    u32 Cascades = 0;
    core::Vec4 Splits{0.0f};
    std::array<core::Mat4, 4> Matrices{};
    render::ComputeCascadedShadowMatrices(Camera, LowSun(), {}, 2048u, Cascades, Splits, Matrices);
    REQUIRE(Cascades == 4u);
    constexpr f32 ReachM = 0.05f;
    for (u32 Cascade = 1; Cascade < Cascades; ++Cascade) {
        const render::ViewPlanes Planes = render::ExtractFrustumPlanesZo(Matrices[Cascade]);
        const core::Mat4& Finer = Matrices[Cascade - 1u];
        const core::Vec4 Insets = render::InsetsToFinerCascade(Planes, render::ExtractFrustumPlanesZo(Finer), ReachM);
        const core::Mat4 FromFiner = glm::inverse(Finer);
        const f32 MetersPerUnit = glm::length(core::Vec3{FromFiner[0]});
        const f32 LimitM = (render::SunCascadeBlendStart * MetersPerUnit) - ReachM;
        for (const core::Vec2 Side : {core::Vec2{1, 0}, core::Vec2{-1, 0}, core::Vec2{0, 1}, core::Vec2{0, -1}}) {
            const auto IsPlaceInside = [&](f32 FromMiddleM, f32 Radius) {
                const core::Vec2 Place = Side * (FromMiddleM / MetersPerUnit);
                return IsInside(Planes, Insets, core::Vec3{FromFiner * core::Vec4{Place, 0.4f, 1.0f}}, Radius);
            };
            INFO("cascade " << Cascade << " side " << Side.x << ' ' << Side.y);
            CHECK(IsPlaceInside(LimitM - 0.52f, 0.5f));
            CHECK_FALSE(IsPlaceInside(LimitM - 0.48f, 0.5f));
        }
    }
}

TEST_CASE("The sun cascades leave out what no pixel needs", "[render][shadows]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sun cascade test");
    }
    const auto Draw = [&TargetRenderer](const render::RenderScene& Scene) {
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
        REQUIRE(TargetRenderer.RenderFrame(true));
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image;
    };
    for (const core::Vec3 Sun : {LowSun(), glm::normalize(core::Vec3{-0.2f, 1.0f, 0.3f}), core::Axis::Up}) {
        INFO("sun " << Sun.x << ' ' << Sun.y << ' ' << Sun.z);
        render::RenderScene Scene = MakePillars(Sun);
        const render::ImageRgba8 Culled = Draw(Scene);
        Scene.PostProcess.GpuCullingEnabled = false;
        CHECK(Draw(Scene).Pixels == Culled.Pixels);
        // The shadows are there to be lost.
        for (usize Index = 1; Index < Scene.Objects.size(); ++Index) {
            Scene.Objects[Index].CastShadows = false;
        }
        CHECK(plana::test::MeanAbsoluteDifference(Draw(Scene), Culled) > 0.002);
    }
    render::RenderScene Dark = MakePillars(LowSun());
    static_cast<void>(Draw(Dark));
    CHECK(TargetRenderer.GetLastFrameStats().ShadowCascadesRendered == 4u);
    Dark.Environment.SunIntensity = 0.0f;
    static_cast<void>(Draw(Dark));
    CHECK(TargetRenderer.GetLastFrameStats().ShadowCascadesRendered == 0u);
    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    TargetRenderer.Shutdown();
}
