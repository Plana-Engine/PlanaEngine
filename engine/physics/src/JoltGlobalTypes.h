#pragma once

namespace plana::physics {

// Jolt's types are registered for as long as one user holds them.
void AcquireJoltGlobalTypes();
void ReleaseJoltGlobalTypes() noexcept;

}  // namespace plana::physics
