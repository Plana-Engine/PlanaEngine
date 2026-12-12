#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <utility>
#include <vector>

#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/Player.h"
#include "plana/platform/InputFrame.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

// Render interpolation: a 144 Hz screen over 60 Hz fixed ticks draws transforms and the camera blended between the
// previous and the latest tick (FrameTime::InterpolationAlpha, GlobalTransformRuntimeComponent), so motion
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
    World.AddOrReplace<world::MeshComponent>(Scene.Box).MeshAssetPath =
        core::MeshPath(std::string(asset::BuiltinBoxMeshPath));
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
    const test::ScopedTestSystem MoveHook(
        Engine,
        {
            .Name = "test.move",
            .Stage = world::SystemStage::PrePhysics,
            .Writes = world::Access<world::TransformComponent>(),
            .Run = [&](world::SystemContext&) {
                for (const world::EntityId Entity : {Moving.Camera, Moving.Box}) {
                    Engine.GetWorld().TryGet<world::TransformComponent>(Entity)->Position.X += SpeedMps * TickSec;
                }
                if (TeleportNextTick) {
                    auto* BoxTransform = Engine.GetWorld().TryGet<world::TransformComponent>(Moving.Box);
                    BoxTransform->Position.X += 100.0;
                    BoxTransform->MarkTeleported();
                    TeleportNextTick = false;
                }
            },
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
        const test::ScopedTestSystem CutHook(
            Engine,
            {
                .Name = "test.cut",
                .Stage = world::SystemStage::PostPhysics,
                .Writes = world::Access<world::CameraComponent>(),
                .Run = [&](world::SystemContext&) {
                    if (CutNextTick) {
                        Engine.GetWorld().TryGet<world::CameraComponent>(Moving.Camera)->MarkCut();
                        CutNextTick = false;
                    }
                },
            }
        );
        for (u64 Guard = 0; CutNextTick && Guard < 8u; ++Guard) {
            REQUIRE(Engine.StepFrame());
        }
        REQUIRE_FALSE(CutNextTick);
        const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
        CHECK(Drawn.Camera.WorldOrigin.X == TickX(Engine, Moving.Camera));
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

    Engine.Shutdown();
}

TEST_CASE("One tick per frame draws each tick as is", "[runtime][render_interpolation]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-render-interpolation-off")));
    const MovingScene Moving = SpawnMovingScene(Engine);
    const test::ScopedTestSystem MoveHook(
        Engine,
        {
            .Name = "test.move",
            .Stage = world::SystemStage::PrePhysics,
            .Writes = world::Access<world::TransformComponent>(),
            .Run = [&](world::SystemContext&) {
                Engine.GetWorld().TryGet<world::TransformComponent>(Moving.Camera)->Position.X += SpeedMps * TickSec;
            },
        }
    );
    REQUIRE(Engine.StepFrames(5) == 5);
    const auto* Time = Engine.GetWorld().TryGetResource<world::FrameTime>();
    REQUIRE(Time != nullptr);
    CHECK(Time->InterpolationAlpha == 1.0);
    const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
    CHECK(Drawn.Camera.WorldOrigin.X == TickX(Engine, Moving.Camera));
    Engine.Shutdown();
}

TEST_CASE("A first-person view turns with the mouse on frames without a tick", "[runtime][render_interpolation]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-render-interpolation-look");
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();
    const world::EntityId Player = World.Spawn("LookPlayer");
    World.AddOrReplace<world::TransformComponent>(Player);
    const world::EntityId Camera = World.Spawn("LookCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Camera).Target = World.MakeRef(Player);
    // A held item on the camera (ChildOf): drawn where the turned view puts it, never a tick behind.
    const core::Vec3 HeldOffset{0.2f, -0.2f, -0.5f};
    const world::EntityId Held = World.Spawn("HeldItem");
    World.AddOrReplace<world::TransformComponent>(Held).Position = core::WorldPosition64{0.2, -0.2, -0.5};
    World.AddOrReplace<world::MeshComponent>(Held).MeshAssetPath =
        core::MeshPath(std::string(asset::BuiltinBoxMeshPath));
    World.AddOrReplace<world::ChildOfComponent>(Held).Parent = World.MakeRef(Camera);
    // This machine's player (slot 0) steers the character, so the rig turns by the mouse.
    World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("LocalPlayer")).Controlled = World.MakeRef(Player);
    REQUIRE(Engine.StepFrames(4) == 4);

    const f32 Sensitivity = World.TryGet<gameplay::FirstPersonCameraComponent>(Camera)->LookSensitivityDegPerUnit;
    const auto TickLook = [&]() {
        const auto* Look = std::as_const(World).TryGet<gameplay::FirstPersonCameraRuntimeComponent>(Camera);
        REQUIRE(Look != nullptr);
        return *Look;
    };
    const auto ForwardOf = [](core::Degrees YawDeg, core::Degrees PitchDeg) {
        return core::YawPitchForward(core::ToRadians(YawDeg).Value, core::ToRadians(PitchDeg).Value);
    };
    const auto CheckForward = [](const core::Vec3& Actual, const core::Vec3& Expected) {
        CHECK(Actual.x == Catch::Approx(Expected.x).margin(1.0e-4));
        CHECK(Actual.y == Catch::Approx(Expected.y).margin(1.0e-4));
        CHECK(Actual.z == Catch::Approx(Expected.z).margin(1.0e-4));
    };

    // The mouse moves on every frame; frames without a tick show the turn no tick has taken yet.
    const core::Vec2 MouseStep{1.5f, 0.0f};
    f32 PendingX = 0.0f;
    u64 FramesWithoutTick = 0;
    for (u64 Frame = 0; Frame < 24u; ++Frame) {
        const u64 TicksBefore = Engine.GetStats().SimTicksExecuted;
        platform::InputFrame Input{};
        Input.LookDelta = MouseStep;
        Engine.GetPlatform().InjectInput(Input);
        REQUIRE(Engine.StepFrame());
        const bool Ticked = Engine.GetStats().SimTicksExecuted != TicksBefore;
        PendingX = Ticked ? 0.0f : PendingX + MouseStep.x;
        FramesWithoutTick += Ticked ? 0u : 1u;
        INFO("frame " << Frame << (Ticked ? " (tick)" : " (no tick)"));
        const gameplay::FirstPersonCameraRuntimeComponent Look = TickLook();
        const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
        CheckForward(
            Drawn.Camera.Forward,
            ForwardOf(Look.YawDeg - core::Degrees{PendingX * Sensitivity}, Look.PitchDeg)
        );
        const render::RenderObject* HeldObject = FindObject(Drawn, Held);
        REQUIRE(HeldObject != nullptr);
        const core::Vec3 Right = glm::normalize(glm::cross(Drawn.Camera.Forward, Drawn.Camera.Up));
        CheckForward(
            core::Vec3{HeldObject->WorldPosition.OffsetFrom(Drawn.Camera.WorldOrigin)},
            Right * HeldOffset.x + Drawn.Camera.Up * HeldOffset.y - Drawn.Camera.Forward * HeldOffset.z
        );
        CheckForward(HeldObject->Rotation * core::Axis::Forward, Drawn.Camera.Forward);
        // Without the per-frame extraction (captures) the camera shows the tick's look.
        const render::RenderScene Captured = Engine.BuildWorldRenderScene({});
        CheckForward(Captured.Camera.Forward, ForwardOf(Look.YawDeg, Look.PitchDeg));
    }
    CHECK(FramesWithoutTick > 8u);

    // A held right stick turns the drawn view on every frame, ticks or not, always the same way.
    std::vector<f32> DrawnYawRad;
    for (u64 Frame = 0; Frame < 12u; ++Frame) {
        platform::InputFrame Input{};
        Input.HasGamepadAnalog = true;
        Input.RawRightStick = core::Vec2{0.8f, 0.0f};
        Engine.GetPlatform().InjectInput(Input);
        REQUIRE(Engine.StepFrame());
        const core::Vec3 Forward = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true}).Camera.Forward;
        DrawnYawRad.push_back(core::YawOf(Forward));
    }
    for (usize Index = 1; Index < DrawnYawRad.size(); ++Index) {
        INFO("frame " << Index);
        CHECK(DrawnYawRad[Index] < DrawnYawRad[Index - 1]);
    }
    Engine.Shutdown();
}

TEST_CASE("A spring-arm view follows the drawn character and turns with the mouse", "[runtime][render_interpolation]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-render-interpolation-orbit");
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();
    const world::EntityId Player = World.Spawn("OrbitPlayer");
    World.AddOrReplace<world::TransformComponent>(Player);
    const world::EntityId Camera = World.Spawn("OrbitCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera).Target = World.MakeRef(Player);
    // This machine's player (slot 0) steers the character, so the rig turns by the mouse.
    World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("LocalPlayer")).Controlled = World.MakeRef(Player);
    bool Moving = true;
    const test::ScopedTestSystem MoveHook(
        Engine,
        {
            .Name = "test.move",
            .Stage = world::SystemStage::PrePhysics,
            .Writes = world::Access<world::TransformComponent>(),
            .Run = [&](world::SystemContext&) {
                if (Moving) {
                    Engine.GetWorld().TryGet<world::TransformComponent>(Player)->Position.X += SpeedMps * TickSec;
                }
            },
        }
    );
    REQUIRE(Engine.StepFrames(4) == 4);

    // The player walks: the camera is carried along at even steps on every drawn frame.
    std::vector<f64> CameraX;
    for (u64 Frame = 0; Frame < 30u; ++Frame) {
        REQUIRE(Engine.StepFrame());
        CameraX.push_back(Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true}).Camera.WorldOrigin.X);
    }
    for (usize Index = 1; Index < CameraX.size(); ++Index) {
        INFO("frame " << Index);
        CHECK(CameraX[Index] - CameraX[Index - 1] == Catch::Approx(SpeedMps * FrameSec).margin(1.0e-6));
    }

    // The player stands; the mouse turns the view on frames without a tick too.
    Moving = false;
    REQUIRE(Engine.StepFrames(4) == 4);
    const f32 Sensitivity = World.TryGet<gameplay::ThirdPersonCameraComponent>(Camera)->LookSensitivityDegPerUnit;
    const core::Vec2 MouseStep{1.5f, 0.0f};
    f32 PendingX = 0.0f;
    u64 FramesWithoutTick = 0;
    for (u64 Frame = 0; Frame < 24u; ++Frame) {
        const u64 TicksBefore = Engine.GetStats().SimTicksExecuted;
        platform::InputFrame Input{};
        Input.LookDelta = MouseStep;
        Engine.GetPlatform().InjectInput(Input);
        REQUIRE(Engine.StepFrame());
        const bool Ticked = Engine.GetStats().SimTicksExecuted != TicksBefore;
        PendingX = Ticked ? 0.0f : PendingX + MouseStep.x;
        FramesWithoutTick += Ticked ? 0u : 1u;
        INFO("frame " << Frame << (Ticked ? " (tick)" : " (no tick)"));
        const auto* Orbit = std::as_const(World).TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(Camera);
        REQUIRE(Orbit != nullptr);
        const core::Vec3 Expected = core::YawPitchForward(
            core::ToRadians(Orbit->OrbitYawDeg - core::Degrees{PendingX * Sensitivity}).Value,
            core::ToRadians(Orbit->OrbitPitchDeg).Value
        );
        const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
        CHECK(Drawn.Camera.Forward.x == Catch::Approx(Expected.x).margin(1.0e-4));
        CHECK(Drawn.Camera.Forward.y == Catch::Approx(Expected.y).margin(1.0e-4));
        CHECK(Drawn.Camera.Forward.z == Catch::Approx(Expected.z).margin(1.0e-4));
    }
    CHECK(FramesWithoutTick > 8u);
    Engine.Shutdown();
}

TEST_CASE(
    "Frames between ticks draw a skinned pose blended between the last two ticks",
    "[runtime][render_interpolation]"
) {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig(
        "plana-render-interpolation-pose",
        PLANA_TEST_SCENE_DIR "/character_closeup.scene.json"
    );
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(6) == 6);
    const world::World& World = Engine.GetWorld();

    // A frame without a tick, so it is drawn between the previous and the latest tick.
    for (u64 Guard = 0; Guard < 4u; ++Guard) {
        const u64 TicksBefore = Engine.GetStats().SimTicksExecuted;
        REQUIRE(Engine.StepFrame());
        if (Engine.GetStats().SimTicksExecuted == TicksBefore) {
            break;
        }
    }
    const auto* Time = World.TryGetResource<world::FrameTime>();
    REQUIRE(Time != nullptr);
    REQUIRE(Time->InterpolationAlpha < 1.0);
    const auto Alpha = static_cast<f32>(Time->InterpolationAlpha);

    const render::RenderScene Drawn =
        Engine.BuildWorldRenderScene({.WaitForAssets = true, .InterpolateBetweenTicks = true});
    const render::RenderScene Latest = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    usize CheckedJoints = 0;
    usize MovedJoints = 0;
    World.Each<anim::SkinnedMeshRuntimeComponent>([&](world::EntityId Entity,
                                                      const anim::SkinnedMeshRuntimeComponent& Pose) {
        const auto* Previous = World.TryGet<world::GlobalTransformRuntimeComponent>(Entity);
        const render::RenderObject* DrawnObject = FindObject(Drawn, Entity);
        const render::RenderObject* LatestObject = FindObject(Latest, Entity);
        if (Pose.ShowsLeaderPose || Previous == nullptr || DrawnObject == nullptr || LatestObject == nullptr ||
            !DrawnObject->HasSkinning || Previous->SkinningMatrices.size() != Pose.SkinningMatrices.size()) {
            return;
        }
        for (usize Joint = 0; Joint < Pose.SkinningMatrices.size(); ++Joint) {
            const core::Mat4& Before = Previous->SkinningMatrices[Joint];
            const core::Mat4& After = Pose.SkinningMatrices[Joint];
            const core::Mat4& DrawnJoint = Drawn.BoneMatrices[DrawnObject->BonePaletteOffset + Joint];
            // Captures and one-tick frames show the latest pose; the blend puts each joint between the two.
            CHECK(Latest.BoneMatrices[LatestObject->BonePaletteOffset + Joint] == After);
            const core::Vec4 Expected = glm::mix(Before[3], After[3], Alpha);
            CHECK(DrawnJoint[3].x == Catch::Approx(Expected.x).margin(1.0e-4));
            CHECK(DrawnJoint[3].y == Catch::Approx(Expected.y).margin(1.0e-4));
            CHECK(DrawnJoint[3].z == Catch::Approx(Expected.z).margin(1.0e-4));
            MovedJoints += glm::length(core::Vec3(After[3] - Before[3])) > 1.0e-5f ? 1u : 0u;
            ++CheckedJoints;
        }
    });
    CHECK(CheckedJoints > 0u);
    CHECK(MovedJoints > 0u);

    Engine.Shutdown();
}

TEST_CASE(
    "Render extraction takes the camera aspect from the window when no renderer draws",
    "[runtime][render_extract]"
) {
    SECTION("A wide window sets width over height") {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-render-extract-aspect");
        Config.Window.Width = 1000;
        Config.Window.Height = 400;
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        CHECK(Engine.BuildWorldRenderScene({}).Camera.AspectRatio == Catch::Approx(2.5f));
        Engine.Shutdown();
    }
    SECTION("A window without height keeps the default aspect") {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-render-extract-flat");
        Config.Window.Width = 1000;
        Config.Window.Height = 0;
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        CHECK(Engine.BuildWorldRenderScene({}).Camera.AspectRatio == Catch::Approx(render::CameraData{}.AspectRatio));
        Engine.Shutdown();
    }
}

TEST_CASE(
    "A free-fly camera on the headless deterministic clock is drawn between ticks",
    "[runtime][render_extract][render_interpolation]"
) {
    // Outside the deterministic clock a free-fly camera moves on the wall clock and is drawn where it is; on it, it
    // moves in ticks like everything else, so frames between ticks blend it.
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-render-extract-free-fly");
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.SetFreeCameraEnabled(true);
    const MovingScene Moving = SpawnMovingScene(Engine);
    Engine.GetWorld().AddOrReplace<world::FreeFlyCameraComponent>(Moving.Camera);
    const test::ScopedTestSystem MoveHook(
        Engine,
        {
            .Name = "test.move",
            .Stage = world::SystemStage::PrePhysics,
            .Writes = world::Access<world::TransformComponent>(),
            .Run = [&](world::SystemContext&) {
                Engine.GetWorld().TryGet<world::TransformComponent>(Moving.Camera)->Position.X += SpeedMps * TickSec;
            },
        }
    );
    REQUIRE(Engine.StepFrames(4) == 4);

    u64 BlendedFrames = 0;
    for (u64 Frame = 0; Frame < 12u; ++Frame) {
        REQUIRE(Engine.StepFrame());
        const render::RenderScene Drawn = Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
        BlendedFrames += Drawn.Camera.WorldOrigin.X < TickX(Engine, Moving.Camera) ? 1u : 0u;
    }
    CHECK(BlendedFrames > 0u);
    Engine.Shutdown();
}

namespace {

// An entity whose clip walks its hips 1 m forward in its one second, moved by the clip's root motion.
[[nodiscard]] world::EntityId SpawnRootMotionWalker(runtime::Runtime& Engine) {
    asset::SkeletonAssetData Skeleton{};
    Skeleton.RootJointIndex = 0u;
    Skeleton.Joints.push_back(
        asset::SkeletonJointDescription{
            .Name = "Hips",
            .ParentIndex = -1,
            .BindTranslation = core::Vec3{0.0f, 1.0f, 0.0f},
        }
    );
    (void)Engine.GetAssetManager().RegisterMemorySkeleton("engine://test_walker/skeleton", Skeleton);
    asset::HumanoidAvatarData Avatar{};
    Avatar.SkeletonLogicalPath = "engine://test_walker/skeleton";
    Avatar.ReferenceHipsHeightM = 1.0f;
    Avatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)] = asset::HumanoidBoneMapping{
        .JointIndex = 0,
        .JointName = "Hips",
        .BindModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
        .TPoseModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
    };
    Engine.GetAssetManager().RegisterMemoryAvatar("engine://test_walker/avatar", Avatar);
    asset::AnimationAssetData Walk{};
    Walk.ClipName = "Walk";
    Walk.DurationSec = 1.0f;
    Walk.KeyframeTimes = {0.0f, 1.0f};
    Walk.KeyframeValues = {0.0f, 1.0f, 0.0f, 0.0f, 1.0f, -1.0f};
    asset::AnimationChannelBinaryDescription Channel{};
    Channel.TargetJointIndex = 0u;
    Channel.TargetProperty = asset::AnimationTargetProperty::Translation;
    Channel.Interpolation = asset::AnimationInterpolation::Linear;
    Channel.SampleCount = 2u;
    Walk.Channels.push_back(Channel);
    (void)Engine.GetAssetManager().RegisterMemoryAnimation("engine://test_walker/anim_walk", Walk);

    world::World& World = Engine.GetWorld();
    const world::EntityId Walker = World.Spawn("Walker");
    World.AddOrReplace<world::TransformComponent>(Walker);
    World.AddOrReplace<world::MeshComponent>(Walker);
    auto& Skinned = World.AddOrReplace<anim::SkinnedMeshComponent>(Walker);
    Skinned.SkeletonAssetPath = core::SkeletonPath("engine://test_walker/skeleton");
    Skinned.AvatarAssetPath = core::AvatarPath("engine://test_walker/avatar");
    World.AddOrReplace<anim::AnimatorComponent>(Walker).EnableRootMotion = true;
    auto& Player = World.AddOrReplace<anim::AnimationClipPlayerComponent>(Walker);
    Player.ClipAssetPath = core::AnimationClipPath("engine://test_walker/anim_walk");
    Player.Looping = false;
    return Walker;
}

}  // namespace

TEST_CASE(
    "Frames without a tick and paused ticks keep the root motion the next tick moves by",
    "[runtime][render_interpolation][anim]"
) {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-root-motion-without-tick");
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const world::EntityId Walker = SpawnRootMotionWalker(Engine);
    const auto WalkedM = [&] {
        return -std::as_const(Engine.GetWorld()).TryGet<world::TransformComponent>(Walker)->Position.Z;
    };

    // Half the walk, with frames that run no tick between the ticks.
    REQUIRE(Engine.StepFrames(72) == 72);
    REQUIRE(Engine.GetStats().SimTicksExecuted < 40u);
    CHECK(WalkedM() == Catch::Approx(0.5).margin(0.06));

    // A pause moves nothing and loses nothing.
    Engine.SetSimulationPaused(true);
    const f64 HeldM = WalkedM();
    REQUIRE(Engine.StepFrames(12) == 12);
    CHECK(WalkedM() == HeldM);
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(100) == 100);
    CHECK(WalkedM() == Catch::Approx(1.0).margin(0.02));
    Engine.Shutdown();
}
