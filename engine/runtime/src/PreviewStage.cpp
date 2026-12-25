#include "PreviewStage.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <utility>

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/PathText.h"
#include "plana/particles/ParticleEffect.h"
#include "plana/world/Components.h"
#include "plana/world/Particles.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

constexpr f64 MinFloorSizeM = 20.0;
constexpr f64 FloorSizePerRadius = 16.0;
constexpr f64 MinFarPlaneM = 500.0;
constexpr f64 FarPlanePerRadius = 40.0;
constexpr core::DVec3 CameraSide{0.55, 0.45, -1.0};
constexpr core::DVec3 ParticleCameraSide{0.0, 0.2, 1.0};
constexpr core::Degrees CameraFovY{30.0f};
constexpr core::Degrees SunYaw{140.7f};
constexpr core::Degrees SunPitch{-44.6f};

[[nodiscard]] core::Quat GetSunRotation() {
    return glm::angleAxis(core::ToRadians(SunYaw).Value, core::Axis::Up) *
        glm::angleAxis(core::ToRadians(SunPitch).Value, core::Axis::Right);
}

void SpawnPreviewCamera(
    world::Commands& Commands,
    const core::PrefabPath& Prefab,
    const EntityBounds& Subject,
    const core::DVec3& Side
) {
    const world::TransformComponent View = FrameBounds(Subject, Side, CameraFovY);
    world::PrefabSpawnOptions Camera{.Position = View.Position, .Rotation = View.Rotation, .Name = "PreviewCamera"};
    Camera.SetRootField(&world::CameraComponent::Order, std::numeric_limits<i32>::max());
    Camera.SetRootField(&world::ProjectionComponent::FovYDeg, CameraFovY);
    Camera.SetRootField(
        &world::ProjectionComponent::FarPlaneM,
        static_cast<f32>(std::max(MinFarPlaneM, Subject.GetRadiusM() * FarPlanePerRadius))
    );
    Commands.SpawnPrefab(Prefab, std::move(Camera));
}

[[nodiscard]] f32 GetLargestScale(const particles::ParticleCurve& Curve) {
    f32 Largest = Curve.Keys.empty() ? 1.0f : 0.0f;
    for (const particles::ParticleCurveKey& Key : Curve.Keys) {
        Largest = std::max(Largest, Key.Value);
    }
    return Largest;
}

// Where an emitter's middling particles go, thrown along the axis and all around the rim of its cone. What is thrown up
// is followed until it is back on the floor; what falls or flies to all sides hangs above it.
void AddEmitterPath(const particles::ParticleEmitterDescription& Emitter, EntityBounds& Bounds) {
    constexpr u32 RimDirections = 8;
    constexpr u32 PathSteps = 32;
    const f32 LifetimeSec = std::midpoint(Emitter.Lifetime.Sec.Min, Emitter.Lifetime.Sec.Max);
    const f32 SpeedMps = std::midpoint(Emitter.ConeVelocity.SpeedMps.Min, Emitter.ConeVelocity.SpeedMps.Max);
    const f32 HalfSizeM =
        std::midpoint(Emitter.Size.M.Min, Emitter.Size.M.Max) * GetLargestScale(Emitter.SizeOverLife.Scale) * 0.5f;
    const f32 StandsM = 2.0f * HalfSizeM * Emitter.Render.Standing.HeightRatio;
    const f32 MarginM = HalfSizeM + std::max(Emitter.SpawnSphere.RadiusM, Emitter.SpawnRing.RadiusM);
    const bool ThrownUp = SpeedMps > 0.0f && Emitter.ConeVelocity.AngleDeg.Value <= 90.0f;
    const f32 ConeRadians = core::ToRadians(Emitter.ConeVelocity.AngleDeg).Value;
    const f32 StepSec = LifetimeSec / static_cast<f32>(PathSteps);
    for (u32 Direction = 0; Direction <= RimDirections; ++Direction) {
        const f32 Around =
            2.0f * std::numbers::pi_v<f32> * static_cast<f32>(Direction) / static_cast<f32>(RimDirections);
        const core::Vec3 Rim{
            std::sin(ConeRadians) * std::cos(Around),
            std::cos(ConeRadians),
            std::sin(ConeRadians) * std::sin(Around),
        };
        core::Vec3 Velocity = (Direction == RimDirections ? core::Axis::Up : Rim) * SpeedMps;
        core::Vec3 Position{0.0f};
        for (u32 Step = 0; Step <= PathSteps && !(ThrownUp && Position.y < 0.0f); ++Step) {
            Bounds.Min = glm::min(Bounds.Min, core::DVec3{Position - core::Vec3{MarginM}});
            Bounds.Max =
                glm::max(Bounds.Max, core::DVec3{Position + core::Vec3{MarginM, std::max(MarginM, StandsM), MarginM}});
            Velocity += Emitter.Acceleration.Mps2 * StepSec;
            Velocity *= std::exp(-Emitter.Drag.PerSec * StepSec);
            Position += Velocity * StepSec;
        }
    }
}

[[nodiscard]] core::ParticlePlayback ChoosePlayback(const particles::ParticleEffectDescription& Effect) {
    const bool PlaysOnce =
        std::ranges::none_of(Effect.Emitters, [](const particles::ParticleEmitterDescription& Emitter) {
            return Emitter.Spawn.SpawnsOverTime() && Emitter.Spawn.DurationSec <= 0.0f;
        });
    return PlaysOnce ? core::ParticlePlayback::Repeat : core::ParticlePlayback::Continuous;
}

[[nodiscard]] bool GivesLight(const particles::ParticleEffectDescription& Effect) {
    return std::ranges::any_of(Effect.Emitters, [](const particles::ParticleEmitterDescription& Emitter) {
        return Emitter.Render.EmissiveNits > 0.0f || Emitter.Render.BlendMode == particles::ParticleBlendMode::Additive;
    });
}

}  // namespace

void SpawnPreviewStage(world::World& TargetWorld, const EntityBounds& Subject) {
    const f64 RadiusM = Subject.GetRadiusM();
    const core::DVec3 Center = Subject.GetCenter();
    world::Commands& Commands = TargetWorld.GetCommands();

    const bool BringsLight = TargetWorld.Find<world::DirectionalLightComponent>().IsValid() ||
        TargetWorld.Find<world::EnvironmentComponent>().IsValid();
    if (!BringsLight) {
        Commands.SpawnPrefab(
            core::PrefabPath("engine://editor/prefabs/prefab_thumbnail/sun_and_sky.prefab.json"),
            {.Rotation = GetSunRotation(), .Name = "PreviewSunAndSky"}
        );
    }

    const f32 FloorSizeM = static_cast<f32>(std::max(MinFloorSizeM, RadiusM * FloorSizePerRadius));
    world::PrefabSpawnOptions Floor{
        .Position = core::WorldPosition64(core::DVec3{Center.x, Subject.Min.y, Center.z}),
        .Scale = core::Vec3{FloorSizeM, 1.0f, FloorSizeM},
    };
    Commands.SpawnPrefab(core::PrefabPath("engine://editor/prefabs/preview_stage/floor.prefab.json"), std::move(Floor));

    SpawnPreviewCamera(
        Commands,
        core::PrefabPath("engine://editor/prefabs/prefab_thumbnail/thumbnail_camera.prefab.json"),
        Subject,
        CameraSide
    );

    TargetWorld.ApplyCommands();
    TargetWorld.SyncTransforms();
}

void SpawnParticlePreview(world::World& TargetWorld, const particles::ParticleEffectDescription& Effect) {
    EntityBounds Subject;
    for (const particles::ParticleEmitterDescription& Emitter : Effect.Emitters) {
        AddEmitterPath(Emitter, Subject);
    }
    // An effect that mostly falls hangs above the floor; any other one starts on it.
    const f64 HeightM = -Subject.Min.y > Subject.Max.y ? -Subject.Min.y : 0.0;
    Subject.Min.y = std::max(Subject.Min.y + HeightM, 0.0);
    Subject.Max.y += HeightM;

    const bool Night = GivesLight(Effect);
    world::Commands& Commands = TargetWorld.GetCommands();
    Commands.SpawnPrefab(
        Night ? core::PrefabPath("engine://editor/prefabs/particle_preview/night_stage.prefab.json")
              : core::PrefabPath("engine://editor/prefabs/particle_preview/day_stage.prefab.json")
    );
    SpawnPreviewCamera(
        Commands,
        Night ? core::PrefabPath("engine://editor/prefabs/particle_preview/night_camera.prefab.json")
              : core::PrefabPath("engine://editor/prefabs/particle_preview/day_camera.prefab.json"),
        Subject,
        ParticleCameraSide
    );
    world::PrefabSpawnOptions Playing{
        .Position = core::WorldPosition64(0.0, HeightM, 0.0),
        .Rotation = glm::angleAxis(core::ToRadians(core::Degrees{90.0f}).Value, core::Axis::Right),
    };
    Playing.SetRootField(
        &world::ParticleEffectComponent::EffectPath,
        core::ParticleEffectPath(core::PathText{Effect.Path})
    );
    Playing.SetRootField(&world::ParticleEffectComponent::Playback, ChoosePlayback(Effect));
    Commands.SpawnPrefab(
        core::PrefabPath("engine://editor/prefabs/particle_preview/effect.prefab.json"),
        std::move(Playing)
    );

    TargetWorld.ApplyCommands();
    TargetWorld.SyncTransforms();
}

void UpdateParticlePreview(world::World& TargetWorld, const particles::ParticleEffectDescription& Effect) {
    TargetWorld.Each<world::ParticleEffectComponent>([&](world::EntityId, world::ParticleEffectComponent& Shown) {
        if (Shown.EffectPath.GetPath() == Effect.Path) {
            Shown.Playback = ChoosePlayback(Effect);
        }
    });
}

}  // namespace plana::runtime
