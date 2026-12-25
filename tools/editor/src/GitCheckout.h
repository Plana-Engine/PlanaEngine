#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace plana::editor {

struct GitCheckout {
    // The last part of the origin remote's address, or the folder's name without one.
    std::string Repository;
    // The start of the commit's hash while no branch is checked out.
    std::string Branch;
};

// The checkout that Directory is in, read from its .git files, so it needs no git program.
[[nodiscard]] std::optional<GitCheckout> ReadGitCheckout(const std::filesystem::path& Directory);

}  // namespace plana::editor
