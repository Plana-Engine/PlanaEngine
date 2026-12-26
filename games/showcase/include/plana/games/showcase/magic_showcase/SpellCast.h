#pragma once

// SpellCast: a mage casts one spell at a target. The cast prefab opens at the caster, the bolt prefab flies to the
// target, and the impact prefab replaces it there.

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct SpellCasterComponent {
    core::PrefabPath Cast;
    core::PrefabPath Bolt;
    core::PrefabPath Impact;
    world::EntityRef Target{};
    world::EntityRef Body{};
    f32 FirstCastSec = 0.0f;
    f32 ReleaseSec = 1.0f;
    f32 BoltSpeedMps = 30.0f;
    f32 BoltArcM = 0.0f;
    core::Vec3 RightHandM{0.0f};
    core::Vec3 LeftHandM{0.0f};
    f32 HandRaiseSec = 0.5f;
    f32 HandDrawM = 0.0f;
    f32 HandPushM = 0.0f;
    f32 HandPushSec = 0.1f;
    f32 HandLowerDelaySec = 0.5f;
    f32 HandLowerSec = 0.7f;
    f32 TimeSec = 0.0f;
    bool CastSpawned = false;
    bool BoltSpawned = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SpellBoltComponent {
    core::PrefabPath Impact;
    core::WorldPosition64 From{0.0, 0.0, 0.0};
    core::WorldPosition64 To{0.0, 0.0, 0.0};
    f32 DurationSec = 1.0f;
    f32 ArcM = 0.0f;
    f32 AgeSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterSpellCastComponents(gameplay::GameComponentRegistrar& Components);
void RegisterSpellCastSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
