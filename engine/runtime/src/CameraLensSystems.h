#pragma once

#include <string>

namespace plana::world {
class SystemScheduler;
}  // namespace plana::world

namespace plana::runtime {

// The camera lens systems (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders them.
//   runtime.camera_lens (Input): gives every DepthOfField camera its focus pull state, in the fixed tick because a
//   per-frame stage may not add components (runtime.camera_focus updates it every rendered frame).
[[nodiscard]] bool AddCameraLensSystems(world::SystemScheduler& Systems, std::string& OutError);

}  // namespace plana::runtime
