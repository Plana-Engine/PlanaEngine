#pragma once

#include <filesystem>
#include <ios>
#include <random>
#include <sstream>
#include <string>
#include <string_view>

namespace plana::test {

// Random token generated once per test process, so parallel `plana_tests` runs (several git worktrees on one
// machine, or several CTest shards) never share or delete each other's temp files.
inline const std::string& GetProcessTemporaryToken() {
    static const std::string Token = [] {
        std::random_device Device;
        std::uniform_int_distribution<unsigned long long> Distribution;
        std::ostringstream Stream;
        Stream << std::hex << Distribution(Device);
        return Stream.str();
    }();
    return Token;
}

// `<temp>/<Stem>_<process token><Extension>`: a path unique to this test process. `Extension` keeps file
// names such as `.png` intact; pass an empty one for directories.
inline std::filesystem::path MakeUniqueTemporaryPath(std::string_view Stem, std::string_view Extension = {}) {
    std::string FileName(Stem);
    FileName += "_";
    FileName += GetProcessTemporaryToken();
    FileName += Extension;
    return std::filesystem::temp_directory_path() / FileName;
}

}  // namespace plana::test
