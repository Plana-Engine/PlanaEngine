#pragma once

// TimedEffects: small components that play once on their own clock: light up, grow, sway, disappear, spawn a prefab,
// or fall apart under physics.

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct LightPulseComponent {
    f32 PeakLm = 1000.0f;
    f32 DelaySec = 0.0f;
    f32 RiseSec = 0.05f;
    f32 HoldSec = 0.0f;
    f32 FallSec = 0.5f;
    f32 AgeSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GrowComponent {
    f32 DelaySec = 0.0f;
    f32 GrowSec = 0.12f;
    f32 HoldSec = 1.0f;
    f32 ShrinkSec = 0.4f;
    core::Vec3 Scale{1.0f};
    f32 AgeSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SwayComponent {
    core::Degrees PitchDeg{3.0f};
    f32 SpeedHz = 0.3f;
    f32 StretchRatio = 0.06f;
    f32 AgeSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ExpireComponent {
    f32 RemainingSec = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SpawnAfterComponent {
    core::PrefabPath Prefab;
    f32 DelaySec = 0.0f;
    f32 AgeSec = 0.0f;
    bool Spawned = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BreakAwayComponent {
    f32 DelaySec = 0.0f;
    core::PrefabPath Dust;
    core::ParticleEffectPath Trail;
    f32 DustSlowdownMps = 2.5f;
    u32 DustPuffs = 2;
    f32 AgeSec = 0.0f;
    f32 SpeedMps = 0.0f;
    bool Loose = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterTimedEffectsComponents(gameplay::GameComponentRegistrar& Components);
void RegisterTimedEffectsSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
