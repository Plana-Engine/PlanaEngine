#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestRuntimeConfig.h"
#include "plana/core/Angle.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE(
    "A spring-arm rig sets the field of view of its tuning profile and eases it on a switch",
    "[gameplay][camera]"
) {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-fov")));
    world::World& World = Engine.GetWorld();
    gameplay::CameraTuningStore& Tuning = Engine.GetCameraRigEngine().GetCameraTuning();
    const f32 DefaultFovDeg = Tuning.GetProfile("default"_id).BaseFovDeg.Value;
    gameplay::CameraTuningParams Wide = Tuning.GetProfile("default"_id);
    Wide.BaseFovDeg = core::Degrees{DefaultFovDeg + 20.0f};
    Tuning.SetProfile("wide"_id, Wide);
    const f32 WideFovDeg = Wide.BaseFovDeg.Value;

    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.GetOrAdd<world::ProjectionComponent>(Camera).FovYDeg = core::Degrees{90.0f};
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera).Target = World.MakeRef(Target);
    const auto FovOf = [&World, Camera] {
        return World.TryGet<world::ProjectionComponent>(Camera)->FovYDeg.Value;
    };

    // The first tick puts the profile's field of view in place of the authored one.
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(DefaultFovDeg));

    // A profile switch blends toward the new field of view over the profile blend, then holds it.
    World.TryGet<gameplay::ThirdPersonCameraComponent>(Camera)->TuningProfile = "wide"_id;
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() > DefaultFovDeg);
    CHECK(FovOf() < WideFovDeg);
    REQUIRE(Engine.StepFrames(60) == 60);
    CHECK(FovOf() == Catch::Approx(WideFovDeg));
}

TEST_CASE(
    "A first-person rig takes its field of view and pitch limits from its own tuning profile",
    "[gameplay][camera]"
) {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-first-person")));
    world::World& World = Engine.GetWorld();
    gameplay::FirstPersonCameraTuningStore& Tuning = Engine.GetCameraRigEngine().GetFirstPersonCameraTuning();
    const gameplay::FirstPersonCameraTuningParams Default = Tuning.GetProfile("default"_id);
    gameplay::FirstPersonCameraTuningParams Narrow = Default;
    Narrow.FovDeg = core::Degrees{50.0f};
    Narrow.PitchMaxDeg = core::Degrees{30.0f};
    Tuning.SetProfile("narrow"_id, Narrow);

    const world::EntityId Target = World.Spawn("Eyes");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("FirstPersonCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.GetOrAdd<world::ProjectionComponent>(Camera).FovYDeg = core::Degrees{90.0f};
    World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Camera).Target = World.MakeRef(Target);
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

    // The default profile: its field of view, and an aim past the limit stops at its pitch limit.
    AimDown();
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(Default.FovDeg.Value));
    CHECK(PitchOf() == Catch::Approx(Default.PitchMaxDeg.Value));

    // Another profile changes both at once (a first-person rig does not blend profiles).
    World.TryGet<gameplay::FirstPersonCameraComponent>(Camera)->TuningProfile = "narrow"_id;
    AimDown();
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(50.0f));
    CHECK(PitchOf() == Catch::Approx(30.0f));
}
