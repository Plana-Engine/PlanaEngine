#pragma once

namespace plana::particles {

// The key a system view asks for before it writes the ParticleInstances resource (AGENTS.md rule `write-owner`). Only
// engine/particles/src (and the particles tests) include this header, so only the particles systems change what is
// drawn and render extraction reads it.
struct ParticlesWriteKey {};
inline constexpr ParticlesWriteKey ParticlesWrite{};

}  // namespace plana::particles
