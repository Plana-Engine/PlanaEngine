#pragma once

namespace plana::agent {

// Reference-counted start and stop of the OS socket library (WSAStartup / WSACleanup on Windows, nothing
// elsewhere), shared by the agent server and client. Every successful Acquire needs one Release.
[[nodiscard]] bool AcquireSocketSubsystem();
void ReleaseSocketSubsystem();

}  // namespace plana::agent
