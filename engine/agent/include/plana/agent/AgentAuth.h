#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

inline constexpr std::string_view AgentAuthMethod = "agent.auth";
inline constexpr std::string_view AgentTokenEnvironmentVar = "PLANA_AGENT_TOKEN";
inline constexpr std::string_view AgentTokenDirectoryEnvironmentVar = "PLANA_AGENT_TOKEN_DIR";

[[nodiscard]] std::filesystem::path GetDefaultAgentTokenDirectory();
[[nodiscard]] std::filesystem::path GetAgentTokenFilePath(const std::filesystem::path& Directory, u16 Port);
[[nodiscard]] std::filesystem::path GetAgentToolCatalogFilePath(const std::filesystem::path& Directory);

[[nodiscard]] std::string GenerateAgentAuthToken();

[[nodiscard]] bool AgentTokensEqual(std::string_view Expected, std::string_view Provided) noexcept;

[[nodiscard]] core::Result<void> WriteAgentTokenFile(const std::filesystem::path& FilePath, std::string_view Token);
[[nodiscard]] std::string ReadAgentTokenFile(const std::filesystem::path& FilePath);

[[nodiscard]] std::string ResolveClientAgentToken(
    std::string_view ExplicitToken,
    const std::filesystem::path& TokenDirectory,
    u16 Port
);

[[nodiscard]] bool LooksLikeHttpRequest(std::string_view Buffer) noexcept;

}  // namespace plana::agent
