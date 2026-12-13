#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestRuntimeConfig.h"
#include "plana/core/Angle.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/Player.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("A spring-arm rig sets the field of view and arm length of its own fields", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-fov")));
    world::World& World = Engine.GetWorld();

    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.GetOrAdd<world::ProjectionComponent>(Camera).FovYDeg = core::Degrees{90.0f};
    auto& Added = World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera);
    Added.Target = World.MakeRef(Target);
    const f32 DefaultFovDeg = Added.FovDeg.Value;
    const auto FovOf = [&World, Camera] {
        return World.TryGet<world::ProjectionComponent>(Camera)->FovYDeg.Value;
    };
    const auto ArmOf = [&World, Camera] {
        return World.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(Camera)->CurrentArmLengthM;
    };

    // The first tick puts the rig's field of view in place of the authored one and starts the arm at full length.
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(DefaultFovDeg));
    CHECK(ArmOf() == Catch::Approx(3.6f));

    // A field edit (an agent's entity_patch, a prefab reload) takes effect on the next tick.
    REQUIRE(World.ApplyEntityComponentsJson(
        Camera,
        core::Json{{"ThirdPersonCamera", {{"fov_deg", 75.0}, {"arm_length_m", 5.0}}}}
    ));
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(75.0f));
    REQUIRE(Engine.StepFrames(60) == 60);
    CHECK(ArmOf() == Catch::Approx(5.0f).margin(0.01f));

    // The look limits cannot cross: a minimum above level or a maximum below it is refused.
    CHECK_FALSE(World.ApplyEntityComponentsJson(Camera, core::Json{{"ThirdPersonCamera", {{"pitch_min_deg", 10.0}}}}));
    CHECK_FALSE(World.ApplyEntityComponentsJson(Camera, core::Json{{"ThirdPersonCamera", {{"pitch_max_deg", -5.0}}}}));
}

TEST_CASE("A first-person rig takes its field of view and pitch limits from its own fields", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-first-person")));
    world::World& World = Engine.GetWorld();

    const world::EntityId Target = World.Spawn("Eyes");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("FirstPersonCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.GetOrAdd<world::ProjectionComponent>(Camera).FovYDeg = core::Degrees{90.0f};
    const auto Default = World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Camera);
    World.TryGet<gameplay::FirstPersonCameraComponent>(Camera)->Target = World.MakeRef(Target);
    const auto FovOf = [&World, Camera] {
        return World.TryGet<world::ProjectionComponent>(Camera)->FovYDeg.Value;
    };
    const auto PitchOf = [&World, Camera] {
        return World.TryGet<gameplay::FirstPersonCameraRuntimeComponent>(Camera)->PitchDeg.Value;
    };
    const auto AimDown = [&World, Camera] {
        World.SendRequest(
            gameplay::CameraAimRequest{
                .Camera = World.MakeRef(Camera),
                .YawDeg = core::Degrees{0.0f},
                .PitchDeg = core::Degrees{89.0f},
            }
        );
    };

    // The default fields: their field of view, and an aim past the limit stops at the pitch limit.
    AimDown();
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(Default.FovDeg.Value));
    CHECK(PitchOf() == Catch::Approx(Default.PitchMaxDeg.Value));

    // Other field values change both at once.
    REQUIRE(World.ApplyEntityComponentsJson(
        Camera,
        core::Json{{"FirstPersonCamera", {{"fov_deg", 50.0}, {"pitch_max_deg", 30.0}}}}
    ));
    AimDown();
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(50.0f));
    CHECK(PitchOf() == Catch::Approx(30.0f));
}

TEST_CASE("Look input turns a camera rig only on ticks that move", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-paused-look")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera).Target = World.MakeRef(Target);
    World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("Player")) =
        gameplay::PlayerComponent{.Slot = 1, .Controlled = World.MakeRef(Target)};
    REQUIRE(Engine.StepFrame());
    const auto LookAndStep = [&] {
        platform::ResolvedInputActions Look{};
        Look.LookDelta = core::Vec2{10.0f, 0.0f};
        REQUIRE(Engine.SubmitPlayerInput(1u, Look));
        REQUIRE(Engine.StepFrame());
        return World.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(Camera)->OrbitYawDeg.Value;
    };

    const f32 StartYawDeg = World.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(Camera)->OrbitYawDeg.Value;
    Engine.SetSimulationPaused(true);
    CHECK(LookAndStep() == StartYawDeg);
    Engine.SetSimulationPaused(false);
    CHECK(LookAndStep() < StartYawDeg);
}
