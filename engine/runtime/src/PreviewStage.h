#pragma once

#include "plana/runtime/EntityBounds.h"

namespace plana::particles {
struct ParticleEffectDescription;
}

namespace plana::world {
class World;
}

namespace plana::runtime {

// Lights, a floor and a camera around an asset that is open by itself. They are spawned at runtime, so no save ever
// holds them; the light is left out when the asset brings its own.
void SpawnPreviewStage(world::World& TargetWorld, const EntityBounds& Subject);

// The effect playing toward up on a day or night floor, whichever shows it better, over and over when it plays once.
void SpawnParticlePreview(world::World& TargetWorld, const particles::ParticleEffectDescription& Effect);
// For an effect that an edit may have made play once, or go on.
void UpdateParticlePreview(world::World& TargetWorld, const particles::ParticleEffectDescription& Effect);

}  // namespace plana::runtime
