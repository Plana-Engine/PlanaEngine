#include "plana/games/showcase/magic_showcase/FilmShots.h"

#include <algorithm>
#include <cmath>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/games/showcase/magic_showcase/SmoothRamp.h"
#include "plana/games/showcase/magic_showcase/Wobble.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::games::showcase {

namespace {

constexpr f32 HandheldHz = 0.37f;
constexpr f32 ShakeHz = 7.3f;
constexpr f32 AimSwayPerMeter = 0.18f;

using ShotWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime>,
    world::Writes<
        CameraShotComponent,
        world::CameraComponent,
        world::ProjectionComponent,
        world::DepthOfFieldComponent,
        world::TransformComponent>>;
using LoopWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime>,
    world::Writes<FilmLoopComponent>,
    world::Sends<gameplay::OpenScreenRequest, gameplay::SceneLoadRequest>>;

void FrameShot(ShotWorld& World, world::EntityId Camera, const CameraShotComponent& Shot) {
    const f32 Elapsed = std::clamp((Shot.AgeSec - Shot.StartSec) / Shot.DurationSec, 0.0f, 1.0f);
    const f32 Ratio = Shot.Eased ? SmoothRamp(Elapsed) : Elapsed;
    const f32 ShakenSec = Shot.AgeSec - Shot.ShakeStartSec;
    const f32 ShakeM = ShakenSec >= 0.0f ? Shot.ShakeM * std::exp(-ShakenSec / Shot.ShakeFallSec) : 0.0f;
    const core::Vec3 Sway = Wobble(Shot.AgeSec, HandheldHz) * Shot.HandheldM;
    const core::Vec3 Jolt = Wobble(Shot.AgeSec, ShakeHz) * ShakeM;
    const core::Vec3 Here = glm::mix(Shot.FromM, Shot.ToM, Ratio) + (Sway * 0.75f) + (Jolt * 0.6f);
    const core::Vec3 LookAt = glm::mix(Shot.LookFromM, Shot.LookToM, Ratio);
    const core::Vec3 Aim = LookAt + ((Sway + Jolt) * (glm::length(LookAt - Here) * AimSwayPerMeter));
    world::TransformComponent Transform = World.Get<world::TransformComponent>(Camera);
    Transform.Position = core::WorldPosition64{Here.x, Here.y, Here.z};
    Transform.Rotation = core::RotationFacing(glm::normalize(Aim - Here));
    World.Set(Camera, Transform);
    if (auto* const Lens = World.TryGet<world::ProjectionComponent>(Camera)) {
        Lens->FovYDeg = core::Degrees{glm::mix(Shot.FovFromDeg.Value, Shot.FovToDeg.Value, Ratio)};
    }
    if (auto* const Focus = World.TryGet<world::DepthOfFieldComponent>(Camera)) {
        Focus->FocusDistanceM = Shot.FocusDistanceM;
        Focus->ApertureFStop = Shot.ApertureFStop;
    }
}

void DirectCamera(ShotWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    const CameraShotComponent* Active = nullptr;
    World.Each<CameraShotComponent>([&](world::EntityId /*Entity*/, CameraShotComponent& Shot) {
        Shot.AgeSec += DeltaSec;
        if (Shot.AgeSec >= Shot.StartSec && (Active == nullptr || Shot.StartSec > Active->StartSec)) {
            Active = &Shot;
        }
    });
    if (Active == nullptr) {
        return;
    }
    const world::EntityId Camera = World.Resolve(Active->Camera);
    if (World.TryGet<world::TransformComponent>(Camera) == nullptr) {
        return;
    }
    FrameShot(World, Camera, *Active);
    if (Active->AgeSec - Active->StartSec < DeltaSec) {
        if (auto* const Cut = World.TryGet<world::CameraComponent>(Camera)) {
            Cut->MarkCut();
        }
    }
}

void LoopFilm(LoopWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<FilmLoopComponent>([&](world::EntityId /*Entity*/, FilmLoopComponent& Film) {
        if (!Film.Opened) {
            Film.Opened = true;
            World.SendRequest(gameplay::OpenScreenRequest{.Path = Film.Screen});
        }
        Film.AgeSec += DeltaSec;
        if (!Film.Ended && Film.AgeSec >= Film.EndSec) {
            Film.Ended = true;
            World.SendRequest(gameplay::SceneLoadRequest{.Path = Film.Scene});
        }
    });
}

}  // namespace

const core::TypeDescriptor& CameraShotComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraShotComponent>("Showcase: one film shot, which drives the camera until the next one")
            .Field("Camera", &CameraShotComponent::Camera)
            .Field("StartSec", &CameraShotComponent::StartSec)
            .Field("DurationSec", &CameraShotComponent::DurationSec)
            .Field("FromM", &CameraShotComponent::FromM)
            .Field("ToM", &CameraShotComponent::ToM)
            .Field("LookFromM", &CameraShotComponent::LookFromM)
            .Field("LookToM", &CameraShotComponent::LookToM)
            .Field("FovFromDeg", &CameraShotComponent::FovFromDeg)
            .Field("FovToDeg", &CameraShotComponent::FovToDeg)
            .Field("FocusDistanceM", &CameraShotComponent::FocusDistanceM)
            .Field("ApertureFStop", &CameraShotComponent::ApertureFStop)
            .Field("HandheldM", &CameraShotComponent::HandheldM)
            .Field("ShakeStartSec", &CameraShotComponent::ShakeStartSec)
            .Field("ShakeM", &CameraShotComponent::ShakeM)
            .Field("ShakeFallSec", &CameraShotComponent::ShakeFallSec)
            .Field("Eased", &CameraShotComponent::Eased)
            .Field("AgeSec", &CameraShotComponent::AgeSec)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FilmLoopComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FilmLoopComponent>("Showcase: opens a screen over the film and plays it again when it ends")
            .Field("Scene", &FilmLoopComponent::Scene)
            .Field("Screen", &FilmLoopComponent::Screen)
            .Field("EndSec", &FilmLoopComponent::EndSec)
            .Field("AgeSec", &FilmLoopComponent::AgeSec)
            .ReadOnlyNotSaved()
            .Field("Opened", &FilmLoopComponent::Opened)
            .ReadOnlyNotSaved()
            .Field("Ended", &FilmLoopComponent::Ended)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterFilmShotsComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<CameraShotComponent>();
    Components.RegisterComponent<FilmLoopComponent>();
}

void RegisterFilmShotsSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.direct_camera", .Stage = world::SystemStage::PrePhysics, .After = {"showcase.move_parts"}},
        DirectCamera
    );
    Systems.Add({.Name = "showcase.loop_film", .Stage = world::SystemStage::Gameplay}, LoopFilm);
}

}  // namespace plana::games::showcase
