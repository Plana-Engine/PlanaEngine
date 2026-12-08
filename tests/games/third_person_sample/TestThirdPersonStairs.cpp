#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <nlohmann/json.hpp>

#include "TestRuntimeConfig.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRigSystem.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE(
    "Third person character climbs stairs and the spring arm pulls in behind a wall",
    "[third_person_sample][character][camera]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::RuntimeConfig Config =
        plana::test::MakeHeadlessConfig("plana-stairs-and-spring-arm", "game://scenes/third_person_sample.scene.json");
    Config.GameModule = &Module;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Player = WorldRef.FindEntityByName("PlayerMannequin");
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("PlayerCamera");
    REQUIRE(Player.IsValid());
    REQUIRE(CameraEntity.IsValid());

    // 1. Settle on foot, then walk up the 0.2 m stairs (x 7, first step at z 3.0, top 1.2 m) without jumping.
    REQUIRE(Engine.StepFrames(10) == 10);
    CHECK(WorldRef.TryGet<physics::CharacterControllerRuntimeComponent>(Player)->IsGrounded);
    WorldRef.SendRequest(
        physics::TeleportRequest{
            .Target = WorldRef.MakeRef(Player),
            .Position = core::WorldPosition64{7.0, 0.02, 1.8},
            .Rotation = WorldRef.TryGet<world::TransformComponent>(Player)->Rotation,
        }
    );
    WorldRef.TryGet<gameplay::ThirdPersonCameraComponent>(CameraEntity)->OrbitYawDeg = core::Degrees{0.0f};
    f64 HighestY = 0.0;
    for (plana::i32 Tick = 0; Tick < 180; ++Tick) {
        platform::InputFrame WalkFrame{};
        WalkFrame.MoveAxis = core::Vec2{0.0f, 1.0f};
        Engine.GetPlatform().InjectInput(WalkFrame);
        REQUIRE(Engine.StepFrame());
        HighestY = std::max(HighestY, WorldRef.TryGet<world::TransformComponent>(Player)->Position.Y);
    }
    CHECK(HighestY > 0.75);

    // 2. Spring-arm sphere-sweep wall avoidance when a wall stands between the pivot and the camera. Stand on open
    // ground behind the start first, so nothing but the test panel can touch the arm.
    WorldRef.SendRequest(
        physics::TeleportRequest{
            .Target = WorldRef.MakeRef(Player),
            .Position = core::WorldPosition64{0.0, 0.02, -8.0},
            .Rotation = WorldRef.TryGet<world::TransformComponent>(Player)->Rotation,
        }
    );
    REQUIRE(Engine.StepFrames(10) == 10);
    auto* CameraRigComponent = WorldRef.TryGet<gameplay::ThirdPersonCameraComponent>(CameraEntity);
    REQUIRE(CameraRigComponent != nullptr);
    const auto* CameraRigRun = WorldRef.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(CameraEntity);
    REQUIRE(CameraRigRun != nullptr);
    for (plana::i32 Tick = 0; Tick < 60 && CameraRigRun->CurrentProfileBlend < 1.0f; ++Tick) {
        REQUIRE(Engine.StepFrame());
    }
    REQUIRE(CameraRigRun->CurrentProfileBlend == 1.0f);
    for (plana::i32 Tick = 0; Tick < 60 && CameraRigRun->WallOccluded; ++Tick) {
        REQUIRE(Engine.StepFrame());
    }
    const f32 DesiredArm =
        Engine.GetCameraRig().GetCameraTuning().GetProfile(CameraRigComponent->TuningProfile).ArmLengthM;
    REQUIRE_FALSE(CameraRigRun->WallOccluded);
    REQUIRE(CameraRigRun->CurrentArmLengthM == Catch::Approx(DesiredArm).margin(1e-3));

    // Rebuild the rig's pivot from the camera pose: the camera sits at Pivot - LookDirection * CurrentArmLengthM.
    const f32 YawRad = core::ToRadians(CameraRigComponent->OrbitYawDeg).Value;
    const f32 PitchRad = core::ToRadians(CameraRigComponent->OrbitPitchDeg).Value;
    const core::Vec3 LookDirection = glm::normalize(
        core::Vec3{
            std::sin(YawRad) * std::cos(PitchRad),
            -std::sin(PitchRad),
            std::cos(YawRad) * std::cos(PitchRad),
        }
    );
    const core::WorldPosition64 CameraPosition = WorldRef.TryGet<world::TransformComponent>(CameraEntity)->Position;
    const core::WorldPosition64 PivotPosition =
        CameraPosition.Translated(LookDirection * CameraRigRun->CurrentArmLengthM);
    const core::WorldPosition64 PlayerPositionBeforeOcclusion =
        WorldRef.TryGet<world::TransformComponent>(Player)->Position;

    // A small panel across the pivot -> camera segment only.
    const world::EntityId CameraWall = WorldRef.Spawn("CameraOccluderWall");
    auto& CameraWallTransform = WorldRef.AddOrReplace<world::TransformComponent>(CameraWall);
    CameraWallTransform.Position = PivotPosition.Translated(-LookDirection * (DesiredArm * 0.45f));
    CameraWallTransform.Rotation = glm::angleAxis(YawRad, core::Vec3{0.0f, 1.0f, 0.0f});
    auto& CameraWallCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(CameraWall);
    CameraWallCollider.Shape = physics::ColliderShapeKind::Box;
    CameraWallCollider.HalfExtents = core::Vec3{0.9f, 0.6f, 0.15f};

    // The idle player must stay put across the occlude/recover window, so nothing but the panel moves the arm.
    f64 MaxPlayerDriftSquared = 0.0;
    auto StepAndTrackDrift = [&](plana::i32 Frames) {
        for (plana::i32 Tick = 0; Tick < Frames; ++Tick) {
            REQUIRE(Engine.StepFrame());
            MaxPlayerDriftSquared = std::max(
                MaxPlayerDriftSquared,
                WorldRef.TryGet<world::TransformComponent>(Player)->Position.DistanceSquaredTo(
                    PlayerPositionBeforeOcclusion
                )
            );
        }
    };

    StepAndTrackDrift(4);
    CHECK(CameraRigRun->WallOccluded);
    CHECK(CameraRigRun->CurrentArmLengthM < DesiredArm * 0.75f);

    // Removing the occluder smoothly recovers the spring-arm length.
    REQUIRE(WorldRef.Despawn(CameraWall));
    StepAndTrackDrift(30);
    CHECK_FALSE(CameraRigRun->WallOccluded);
    CHECK(CameraRigRun->CurrentArmLengthM > DesiredArm * 0.97f);
    CHECK(MaxPlayerDriftSquared < 0.05 * 0.05);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
