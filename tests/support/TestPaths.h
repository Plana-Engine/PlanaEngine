#pragma once

#include <filesystem>

namespace plana::test {

inline std::filesystem::path GetContentDirectory() {
    return {PLANA_TEST_CONTENT_DIR};
}

// The content of the tests' own game: scenes, prefabs and sounds only tests and benchmarks load.
inline std::filesystem::path GetTestGameContentDirectory() {
    return {PLANA_TEST_GAME_CONTENT_DIR};
}

}  // namespace plana::test
