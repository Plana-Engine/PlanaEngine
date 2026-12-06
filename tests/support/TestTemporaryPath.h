#pragma once

#include <cstdio>
#include <filesystem>
#include <ios>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

#include "plana/core/Types.h"

namespace plana::test {

// Random token generated once per test process, so parallel `plana_tests` runs (several git worktrees on one
// machine, or several CTest shards) never share or delete each other's temp files.
inline const std::string& GetProcessTemporaryToken() {
    static const std::string Token = [] {
        std::random_device Device;
        std::uniform_int_distribution<u64> Distribution;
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

// A fresh directory at `MakeUniqueTemporaryPath(Name)`, removed again when the scope ends.
class ScopedTemporaryDirectory {
public:
    explicit ScopedTemporaryDirectory(std::string_view Name)
        : Path(MakeUniqueTemporaryPath(Name)) {
        std::error_code Ec;
        std::filesystem::remove_all(Path, Ec);
        std::filesystem::create_directories(Path, Ec);
    }

    ~ScopedTemporaryDirectory() {
        try {
            std::error_code Ec;
            std::filesystem::remove_all(Path, Ec);
        } catch (...) {
            std::fputs("[WARN][Test] Failed to clean ScopedTemporaryDirectory\n", stderr);
        }
    }

    ScopedTemporaryDirectory(const ScopedTemporaryDirectory&) = delete;
    ScopedTemporaryDirectory& operator=(const ScopedTemporaryDirectory&) = delete;

    std::filesystem::path Path;
};

}  // namespace plana::test
