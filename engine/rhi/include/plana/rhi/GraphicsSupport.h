#pragma once

namespace plana::rhi {

// Whether this PC has a graphics driver the engine can draw a window with. For programs without a Device, such as the
// launcher: it loads Vulkan anew, which would break a Device of the same process.
[[nodiscard]] bool CanRunEngine();

}  // namespace plana::rhi
