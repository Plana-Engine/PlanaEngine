#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

}  // namespace

TEST_CASE("An orthographic camera draws the same picture from any distance", "[render][camera]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-orthographic-camera", "engine://scenes/default_sandbox.scene.json");
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping orthographic camera test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    plana::test::TurnOffAntiAliasingForGolden(Engine);

    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.FindEntityByName("MainCamera");
    REQUIRE(Camera.IsValid());
    auto& Projection = World.GetOrAdd<world::ProjectionComponent>(Camera);
    const auto CaptureAt = [&](f64 BackM) {
        // A quarter view: 45 degrees around, 35 degrees down, BackM meters back from a point above the origin.
        auto CameraTransform = World.Get<world::TransformComponent>(Camera);
        CameraTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{-35.0f, 45.0f, 0.0f});
        CameraTransform.Position =
            core::WorldPosition64{0.0, 0.5, 0.0}.Translated(-CameraTransform.GetForward() * static_cast<f32>(BackM));
        World.Set(Camera, CameraTransform);
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };

    const render::ImageRgba8 PerspectiveNear = CaptureAt(10.0);
    const render::ImageRgba8 PerspectiveFar = CaptureAt(20.0);
    Projection.Kind = world::ProjectionKind::Orthographic;
    Projection.OrthographicHeightM = 8.0f;
    const render::ImageRgba8 OrthographicNear = CaptureAt(10.0);
    const render::ImageRgba8 OrthographicFar = CaptureAt(20.0);
    Projection.OrthographicHeightM = 16.0f;
    const render::ImageRgba8 OrthographicWide = CaptureAt(10.0);

    const double PerspectiveMoved = plana::test::MeanAbsoluteDifference(PerspectiveNear, PerspectiveFar);
    const double OrthographicMoved = plana::test::MeanAbsoluteDifference(OrthographicNear, OrthographicFar);
    const double OrthographicZoomed = plana::test::MeanAbsoluteDifference(OrthographicNear, OrthographicWide);
    INFO("perspective moved: " << PerspectiveMoved);
    INFO("orthographic moved: " << OrthographicMoved << ", zoomed: " << OrthographicZoomed);
    // Moving back shrinks a perspective picture; an orthographic one keeps every size, so only the view height zooms.
    CHECK(PerspectiveMoved > 0.02);
    CHECK(OrthographicMoved < 0.004);
    CHECK(OrthographicZoomed > 0.02);

    const rhi::ValidationStats Validation = Engine.TryGetRenderer()->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    Engine.Shutdown();
}
