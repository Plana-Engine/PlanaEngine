#pragma once

#include <filesystem>

namespace plana::test {

// The repository's content/ folder (tests/CMakeLists.txt defines PLANA_TEST_CONTENT_DIR for every test).
inline std::filesystem::path GetContentDirectory() {
    return {PLANA_TEST_CONTENT_DIR};
}

}  // namespace plana::test
