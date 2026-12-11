#pragma once

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <utility>

#include "plana/runtime/Runtime.h"
#include "plana/world/SystemScheduler.h"

namespace plana::test {

// A test's own system on a Runtime's scheduler (a test that acts inside a fixed tick; Runtime::RegisterFrameHook only
// observes frames). Registered last, it runs after its stage's engine systems unless Description orders it; it is
// removed when the guard goes out of scope. Name it "test.<what>" and declare what Run touches in Reads/Writes, so the
// scheduler orders it against the systems that touch the same data.
class ScopedTestSystem final {
public:
    ScopedTestSystem(runtime::Runtime& InEngine, world::SystemDescription Description)
        : Engine(InEngine)
        , Name(Description.Name) {
        const core::Result<void> Registered = Engine.GetSystemScheduler().AddSystem(std::move(Description));
        Added = Registered.has_value();
        if (!Added) {
            FAIL_CHECK("test system '" << Name << "' was not added: " << Registered.error().Message);
        }
    }
    ~ScopedTestSystem() {
        if (Added) {
            (void)Engine.GetSystemScheduler().RemoveSystem(Name);
        }
    }

    ScopedTestSystem(const ScopedTestSystem&) = delete;
    ScopedTestSystem& operator=(const ScopedTestSystem&) = delete;
    ScopedTestSystem(ScopedTestSystem&&) = delete;
    ScopedTestSystem& operator=(ScopedTestSystem&&) = delete;

private:
    runtime::Runtime& Engine;
    std::string Name;
    bool Added = false;
};

}  // namespace plana::test
