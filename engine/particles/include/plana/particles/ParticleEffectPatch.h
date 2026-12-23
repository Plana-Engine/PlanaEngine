#pragma once

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::particles {

// An effect file's JSON with its lists keyed by name: emitters by name, "init" and "update" modules by type. A patch
// has this shape too, so what is read can be sent back with one value changed.
[[nodiscard]] core::Json ToKeyedParticleEffect(const core::Json& Root);

// The effect JSON with a keyed patch put in. A given value replaces the old one whole, null takes an emitter, a module,
// a render option or a value away, and a name that is not there yet is added with its starting values. The result still
// has to go through ParseParticleEffect.
[[nodiscard]] core::Result<core::Json> PatchParticleEffect(const core::Json& Root, const core::Json& Patch);

// Now without the edit that turned Before into After: each value it changed is back as in Before, the rest stays. The
// result still has to go through ParseParticleEffect.
[[nodiscard]] core::Json RevertParticleEffectEdit(
    const core::Json& Before,
    const core::Json& After,
    const core::Json& Now
);

// Every value an effect may hold, in the keyed shape: per section its fields with their limits, the renderers it works
// with, and the values it starts with when it is added.
[[nodiscard]] core::Json BuildParticleEffectSchema();

}  // namespace plana::particles
