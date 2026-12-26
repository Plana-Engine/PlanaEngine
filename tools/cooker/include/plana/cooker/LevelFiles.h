#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "plana/core/Result.h"

namespace plana::cooker {

// Level name -> the content files ("ui/title.png") that only this level uses, for a game whose scenes are its levels.
using LevelFiles = std::map<std::string, std::vector<std::string>, std::less<>>;

// GameFolder is games/<game> of the checkout, with its content cooked. A level uses what its scene and its C++ (the
// folders <level>_<game>) name, and what that names in turn. A file is left out when two levels or other C++ use it, or
// when nothing shows whose it is. Sources and licenses, which nothing names, go with the files beside them.
[[nodiscard]] core::Result<LevelFiles> FindLevelFiles(const std::filesystem::path& GameFolder);

}  // namespace plana::cooker
