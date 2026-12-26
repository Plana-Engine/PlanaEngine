#pragma once

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <format>
#include <ios>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

#include "plana/core/Types.h"

namespace plana::test {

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

inline std::filesystem::path MakeUniqueTemporaryPath(std::string_view Stem, std::string_view Extension = {}) {
    std::string FileName(Stem);
    FileName += "_";
    FileName += GetProcessTemporaryToken();
    FileName += Extension;
    return std::filesystem::temp_directory_path() / FileName;
}

class ScopedTemporaryDirectory {
public:
    explicit ScopedTemporaryDirectory(std::string_view Name)
        : Path(MakeUniqueTemporaryPath(std::format("{}_{}", Name, NextNumber()))) {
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

private:
    [[nodiscard]] static u32 NextNumber() {
        static std::atomic<u32> Made{0};
        return Made++;
    }
};

}  // namespace plana::test
