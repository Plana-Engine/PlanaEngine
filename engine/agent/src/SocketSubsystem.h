#pragma once

namespace plana::agent {

[[nodiscard]] bool AcquireSocketSubsystem();
void ReleaseSocketSubsystem();

}  // namespace plana::agent
