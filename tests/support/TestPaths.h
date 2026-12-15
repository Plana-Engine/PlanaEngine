#pragma once

#include <filesystem>

namespace plana::test {

inline std::filesystem::path GetContentDirectory() {
    return {PLANA_TEST_CONTENT_DIR};
}

}  // namespace plana::test
