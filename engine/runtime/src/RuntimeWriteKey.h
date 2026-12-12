#pragma once

namespace plana::runtime {

// The key World asks for before it hands out a writable FootPlacementRuntimeComponent, TimelineRuntimeComponent,
// DirectionalLightRuntimeComponent or GlobalTransformRuntimeComponent (AGENTS.md rule `write-owner`). Only
// engine/runtime/src includes this header: the runtime glue that needs several modules at once (the physics foot
// probe, the audio-clocked timeline) is the only writer of what it computes.
struct RuntimeWriteKey {};
inline constexpr RuntimeWriteKey RuntimeWrite{};

}  // namespace plana::runtime
