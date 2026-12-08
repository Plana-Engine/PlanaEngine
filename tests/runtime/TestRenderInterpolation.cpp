#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <utility>
#include <vector>

#include "TestRuntimeConfig.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

// Render interpolation: a 144 Hz screen over 60 Hz fixed ticks draws transforms and the camera blended between the
// previous and the latest tick (FrameTime::InterpolationAlpha, TransformInterpolationRuntimeComponent), so motion
// advances the same distance every rendered frame instead of standing still on frames without a tick. Checked without
// a monitor on the deterministic clock with a virtual 144 Hz frame step (RuntimeConfig::DeterministicFrameDeltaSec).

namespace {

using namespace plana;

constexpr f64 TickSec = 1.0 / 60.0;
constexpr f64 FrameSec = 1.0 / 144.0;
constexpr f64 SpeedMps = 3.0;

struct MovingScene {
    world::EntityId Camera{};
    world::EntityId Box{};
};

// An active camera and a box primitive, both moving along +X at SpeedMps in every fixed tick.
[[nodiscard]] MovingScene SpawnMovingScene(runtime::Runtime& Engine) {
    world::World& World = Engine.GetWorld();
    MovingScene Scene{};
    Scene.Camera = World.Spawn("InterpolatedCamera");
    World.AddOrReplace<world::TransformComponent>(Scene.Camera).Position = core::WorldPosition64{0.0, 1.5, 4.0};
    World.AddOrReplace<world::CameraComponent>(Scene.Camera);
    Scene.Box = World.Spawn("InterpolatedBox");
    World.AddOrReplace<world::TransformComponent>(Scene.Box).Position = core::WorldPosition64{0.0, 0.5, 0.0};
    World.AddOrReplace<world::StaticMeshComponent>(Scene.Box).MeshAssetPath = std::string(asset::BuiltinBoxMeshPath);
    return Scene;
}

[[nodiscard]] const render::RenderObject* FindObject(const render::RenderScene& Scene, world::EntityId Entity) {
    const auto Found = std::ranges::find_if(Scene.Objects, [&](const render::RenderObject& Object) {
        return Object.EntityId == Entity.Pack64();
    });
    return Found != Scene.Objects.end() ? &*Found : nullptr;
}

[[nodiscard]] f64 TickX(runtime::Runtime& Engine, world::EntityId Entity) {
    const auto* Global = std::as_const(Engine.GetWorld()).TryGet<world::GlobalTransformComponent>(Entity);
    REQUIRE(Global != nullptr);
    return Global->Position.X;
}

}  // namespace

TEST_CASE("Frames between 60 Hz ticks draw motion at even steps", "[runtime][render_interpolation]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-render-interpolation");
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const MovingScene Moving = SpawnMovingScene(Engine);

    bool TeleportNextTick = false;
    const u64 MoveHook = Engine.RegisterStageCallback(
        world::SystemStage::PrePhysics,
        [&](const runtime::FrameContext& Context, core::JobSystem& /*Jobs*/) {
            for (const world::EntityId Entity : {Moving.Camera, Moving.Box}) {
                Engine.GetWorld().TryGet<world::TransformComponent>(Entity)->Position.X +=
                    SpeedMps * Context.FixedDeltaSec;
            }
            if (TeleportNextTick) {
                auto* BoxTransform = Engine.GetWorld().TryGet<world::TransformComponent>(Moving.Box);
                BoxTransform->Position.X += 100.0;
                BoxTransform->MarkTeleported();
                TeleportNextTick = false;
            }
        }
    );

    // Warm up until both have a record from before the latest tick.
    REQUIRE(Engine.StepFrames(4) == 4);

    constexpr u64 MeasuredFrames = 144;
    std::vector<f64> CameraX;
    std::vector<f64> BoxX;
    std::vector<f64> TickOnlyBoxX;
    u64 FramesWithoutTick = 0;
    for (u64 Frame = 0; Frame < MeasuredFrames; ++Frame) {
        const u64 TicksBefore = Engine.GetStats().SimTicksExecuted;
        REQUIRE(Engine.StepFrame());
        if (Engine.GetStats().SimTicksExecuted == TicksBefore) {
            ++FramesWithoutTick;
        }
        const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
        CameraX.push_back(Drawn.Camera.WorldOrigin.X);
        const render::RenderObject* Box = FindObject(Drawn, Moving.Box);
        REQUIRE(Box != nullptr);
        BoxX.push_back(Box->WorldPosition.X);
        TickOnlyBoxX.push_back(TickX(Engine, Moving.Box));
    }
    // One second of 144 Hz frames over 60 Hz ticks: about 84 of them run no tick.
    CHECK(FramesWithoutTick >= MeasuredFrames - 61u);
    CHECK(FramesWithoutTick <= MeasuredFrames - 59u);

    // Every drawn frame moves the same distance: SpeedMps / 144 Hz.
    const f64 ExpectedStep = SpeedMps * FrameSec;
    for (usize Index = 1; Index < BoxX.size(); ++Index) {
        INFO("frame " << Index);
        CHECK(CameraX[Index] - CameraX[Index - 1] == Catch::Approx(ExpectedStep).margin(1.0e-9));
        CHECK(BoxX[Index] - BoxX[Index - 1] == Catch::Approx(ExpectedStep).margin(1.0e-9));
    }
    // The tick state itself still moves in 60 Hz steps (still on frames without a tick): what the blend smooths out.
    usize StillFrames = 0;
    for (usize Index = 1; Index < TickOnlyBoxX.size(); ++Index) {
        StillFrames += TickOnlyBoxX[Index] == TickOnlyBoxX[Index - 1] ? 1u : 0u;
    }
    CHECK(StillFrames > 0u);
    // The blend lags the latest tick by at most one tick of motion.
    CHECK(TickOnlyBoxX.back() - BoxX.back() <= SpeedMps * TickSec + 1.0e-9);

    SECTION("A teleport draws the new place at once, without sliding") {
        TeleportNextTick = true;
        for (u64 Guard = 0; TeleportNextTick && Guard < 8u; ++Guard) {
            REQUIRE(Engine.StepFrame());
        }
        REQUIRE_FALSE(TeleportNextTick);
        const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
        const render::RenderObject* Box = FindObject(Drawn, Moving.Box);
        REQUIRE(Box != nullptr);
        CHECK(Box->WorldPosition.X == TickX(Engine, Moving.Box));
        // The camera did not jump and keeps blending.
        CHECK(Drawn.Camera.WorldOrigin.X < TickX(Engine, Moving.Camera));
    }

    SECTION("A camera cut snaps the view to the latest tick") {
        bool CutNextTick = true;
        const u64 CutHook = Engine.RegisterStageCallback(
            world::SystemStage::PostPhysics,
            [&](const runtime::FrameContext& /*Context*/, core::JobSystem& /*Jobs*/) {
                if (CutNextTick) {
                    Engine.GetWorld().TryGet<world::CameraComponent>(Moving.Camera)->MarkCut();
                    CutNextTick = false;
                }
            }
        );
        for (u64 Guard = 0; CutNextTick && Guard < 8u; ++Guard) {
            REQUIRE(Engine.StepFrame());
        }
        Engine.UnregisterStageCallback(world::SystemStage::PostPhysics, CutHook);
        REQUIRE_FALSE(CutNextTick);
        const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
        CHECK(Drawn.Camera.WorldOrigin.X == TickX(Engine, Moving.Camera));
    }

    SECTION("TransformInterpolation off draws the entity where the latest tick put it") {
        Engine.GetWorld().AddOrReplace<world::TransformInterpolationComponent>(Moving.Box).Enabled = false;
        REQUIRE(Engine.StepFrames(3) == 3);
        const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
        const render::RenderObject* Box = FindObject(Drawn, Moving.Box);
        REQUIRE(Box != nullptr);
        CHECK(Box->WorldPosition.X == TickX(Engine, Moving.Box));
    }

    SECTION("Paused frames show the latest tick as is") {
        Engine.SetSimulationPaused(true);
        REQUIRE(Engine.StepFrames(3) == 3);
        const auto* Time = Engine.GetWorld().TryGetResource<world::FrameTime>();
        REQUIRE(Time != nullptr);
        CHECK(Time->InterpolationAlpha == 1.0);
        const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
        CHECK(Drawn.Camera.WorldOrigin.X == TickX(Engine, Moving.Camera));
    }

    Engine.UnregisterStageCallback(world::SystemStage::PrePhysics, MoveHook);
    Engine.Shutdown();
}

TEST_CASE("One tick per frame draws each tick as is", "[runtime][render_interpolation]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-render-interpolation-off")));
    const MovingScene Moving = SpawnMovingScene(Engine);
    const u64 MoveHook = Engine.RegisterStageCallback(
        world::SystemStage::PrePhysics,
        [&](const runtime::FrameContext& Context, core::JobSystem& /*Jobs*/) {
            Engine.GetWorld().TryGet<world::TransformComponent>(Moving.Camera)->Position.X +=
                SpeedMps * Context.FixedDeltaSec;
        }
    );
    REQUIRE(Engine.StepFrames(5) == 5);
    const auto* Time = Engine.GetWorld().TryGetResource<world::FrameTime>();
    REQUIRE(Time != nullptr);
    CHECK(Time->InterpolationAlpha == 1.0);
    const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
    CHECK(Drawn.Camera.WorldOrigin.X == TickX(Engine, Moving.Camera));
    Engine.UnregisterStageCallback(world::SystemStage::PrePhysics, MoveHook);
    Engine.Shutdown();
}
