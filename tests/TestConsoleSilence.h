#pragma once

#include "plana/core/Log.h"

namespace plana::test {

// Turns console logging off for its scope and restores the previous setting when the scope ends, also when a
// REQUIRE or SKIP leaves the test early.
class ScopedConsoleSilence {
public:
    ScopedConsoleSilence()
        : PreviousEnabled(core::Logger::IsConsoleEnabled()) {
        core::Logger::SetConsoleEnabled(false);
    }
    ~ScopedConsoleSilence() {
        core::Logger::SetConsoleEnabled(PreviousEnabled);
    }
    ScopedConsoleSilence(const ScopedConsoleSilence&) = delete;
    ScopedConsoleSilence& operator=(const ScopedConsoleSilence&) = delete;
    ScopedConsoleSilence(ScopedConsoleSilence&&) = delete;
    ScopedConsoleSilence& operator=(ScopedConsoleSilence&&) = delete;

private:
    bool PreviousEnabled = true;
};

}  // namespace plana::test
