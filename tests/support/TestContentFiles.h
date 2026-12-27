#pragma once

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>

#include "plana/editor/EditorApp.h"
#include "plana/runtime/Runtime.h"

namespace plana::test {

inline void WaitForContentFiles(runtime::Runtime& Engine, const editor::EditorSession& Session) {
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!Session.HasListedContentFiles() && std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        REQUIRE(Engine.StepFrames(1) == 1);
    }
    REQUIRE(Session.HasListedContentFiles());
}

}  // namespace plana::test
