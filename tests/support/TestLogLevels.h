#pragma once

#include <array>

#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"

namespace plana::test {

// Keeps every log category's lowest kept level for its scope and puts them back when the scope ends, also when a
// REQUIRE or SKIP leaves the test early, so a test that changes log levels leaves none changed for the next test.
class ScopedLogLevels {
public:
    ScopedLogLevels() {
        for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
            SavedLevels[static_cast<usize>(Category)] = core::Logger::GetMinLevel(Category);
        }
    }
    ~ScopedLogLevels() {
        for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
            core::Logger::SetMinLevel(Category, SavedLevels[static_cast<usize>(Category)]);
        }
    }
    ScopedLogLevels(const ScopedLogLevels&) = delete;
    ScopedLogLevels& operator=(const ScopedLogLevels&) = delete;
    ScopedLogLevels(ScopedLogLevels&&) = delete;
    ScopedLogLevels& operator=(ScopedLogLevels&&) = delete;

private:
    std::array<core::LogLevel, core::LogCategoryCount> SavedLevels{};
};

}  // namespace plana::test
