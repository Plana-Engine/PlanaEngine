#include "plana/gameplay/CameraShake.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "CameraShakePose.h"
#include "GameplayWriteKey.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& CameraShakeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraShakeComponent>(
            "Lets the camera shake when the game sends a CameraShakeRequest (hits, explosions, footsteps of something "
            "big). Only the drawn view moves: the camera's Transform and what the game reads from it stay still"
        )
            .Requires<world::CameraComponent>()
            .Field("MaxOffsetM", &CameraShakeComponent::MaxOffsetM)
            .Describe("How far a full shake moves the view sideways and up")
            .AtLeast(0.0f)
            .Field("MaxAngleDeg", &CameraShakeComponent::MaxAngleDeg)
            .Describe("How far a full shake turns the view; 0 for a flat 2D view")
            .Range(0.0, 45.0)
            .Field("FrequencyHz", &CameraShakeComponent::FrequencyHz)
            .Describe("How fast the view swings back and forth")
            .AtLeast(0.0f)
            .Field("FadeOutSec", &CameraShakeComponent::FadeOutSec)
            .Describe("Seconds a full shake takes to end; a weaker one ends sooner")
            .AtLeast(0.0f)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CameraShakeRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraShakeRuntimeComponent>("The shake a camera is in, now and one tick ago (runtime only)")
            .Field("StrengthFraction", &CameraShakeRuntimeComponent::StrengthFraction)
            .Field("ElapsedSec", &CameraShakeRuntimeComponent::ElapsedSec)
            .Field("PreviousStrengthFraction", &CameraShakeRuntimeComponent::PreviousStrengthFraction)
            .Field("PreviousElapsedSec", &CameraShakeRuntimeComponent::PreviousElapsedSec)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CameraShakeRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraShakeRequest>("Shakes every camera that has a CameraShake")
            .Field("StrengthFraction", &CameraShakeRequest::StrengthFraction)
            .Describe("1 is a full shake; it adds to a shake still going on, up to a full one")
            .Range(0.0, 1.0)
            .Build();
    return Descriptor;
}

void RegisterCameraShakeTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<CameraShakeComponent>();
    TargetWorld.RegisterComponent<CameraShakeRuntimeComponent>();
    TargetWorld.RegisterRequest<CameraShakeRequest>();
}

CameraShakePose ResolveCameraShake(
    const CameraShakeComponent& Shake,
    const CameraShakeRuntimeComponent& Run,
    f64 InterpolationAlpha
) {
    const f64 Alpha = std::clamp(InterpolationAlpha, 0.0, 1.0);
    const f32 Strength = std::lerp(Run.PreviousStrengthFraction, Run.StrengthFraction, static_cast<f32>(Alpha));
    if (!(Strength > 0.0f)) {
        return {};
    }
    const f64 Cycles = std::lerp(Run.PreviousElapsedSec, Run.ElapsedSec, Alpha) * static_cast<f64>(Shake.FrequencyHz);
    // Two waves whose speeds share no period, so the swing never visibly repeats; Axis gives each direction its own.
    const auto Swing = [Cycles](f64 Axis) {
        const f64 Turns = (Cycles * (1.0 + (0.17 * Axis))) + (0.37 * Axis);
        const f64 Radians = Turns * 2.0 * std::numbers::pi;
        return static_cast<f32>((0.65 * std::cos(Radians)) + (0.35 * std::sin(Radians * std::numbers::phi)));
    };
    // Squared, so the end of a shake is felt as fading rather than as stopping.
    const f32 Amount = Strength * Strength;
    const f32 Angle = core::ToRadians(Shake.MaxAngleDeg).Value * Amount;
    return CameraShakePose{
        .OffsetM = core::Vec3{Swing(0.0), Swing(1.0), 0.0f} * (Shake.MaxOffsetM * Amount),
        .Turn = core::Quat{core::Vec3{Swing(2.0), Swing(3.0), Swing(4.0)} * Angle},
    };
}

namespace {

using CameraShakeWorld = world::SystemWorld<
    world::Reads<CameraShakeComponent, world::FixedTime>,
    world::Writes<CameraShakeRuntimeComponent>,
    world::Sends<>,
    world::Takes<CameraShakeRequest>>;

void StepCameraShakes(CameraShakeWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    f32 Added = 0.0f;
    for (const CameraShakeRequest& Request : World.TakeRequests<CameraShakeRequest>()) {
        Added += Request.StrengthFraction;
    }
    World.Each<CameraShakeComponent, CameraShakeRuntimeComponent>(
        [&](world::EntityId, const CameraShakeComponent& Shake, CameraShakeRuntimeComponent& Run) {
            Run.PreviousStrengthFraction = Run.StrengthFraction;
            Run.PreviousElapsedSec = Run.ElapsedSec;
            const f32 Faded = Shake.FadeOutSec > 0.0f ? DeltaSec / Shake.FadeOutSec : 1.0f;
            Run.StrengthFraction = std::clamp(Run.StrengthFraction - Faded, 0.0f, 1.0f);
            Run.StrengthFraction = std::min(Run.StrengthFraction + Added, 1.0f);
            Run.ElapsedSec = Run.StrengthFraction > 0.0f ? Run.ElapsedSec + static_cast<f64>(DeltaSec) : 0.0;
        }
    );
}

}  // namespace

core::Result<void> AddCameraShakeSystems(world::SystemScheduler& Systems) {
    // Runs in a pause too: a paused tick makes the previous state equal the current one, which holds the drawn view.
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.camera_shake",
             .Stage = world::SystemStage::Gameplay,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &StepCameraShakes,
            GameplayWrite
        )
    );
}

}  // namespace plana::gameplay
