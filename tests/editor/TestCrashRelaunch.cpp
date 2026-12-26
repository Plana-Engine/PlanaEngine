// How the Editor starts itself again after a crash (tools/editor/src/CrashRelaunch).

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <string>
#include <vector>

#if defined(PLANA_BUILD_EDITOR)

#include "CrashRelaunch.h"
#include "plana/platform/CrashHandler.h"

using namespace plana;

TEST_CASE("The Editor starts again after a crash where it was, once", "[editor][crash]") {
    CHECK(
        editor::BuildCrashRelaunchArguments(
            {"--editor",
             "--scene",
             "engine://scenes/a.scene.json",
             "--after-crash",
             "11",
             "--after-restart",
             "10",
             "--no-validation"},
            "engine://scenes/b.scene.json",
            "exe/ai_chat_2",
            4000,
            22
        ) ==
        std::vector<std::string>{
            "--editor",
            "--no-validation",
            "--ai-chat-dir",
            "exe/ai_chat_2",
            "--scene",
            "engine://scenes/b.scene.json",
            "--agent-port",
            "4000",
            "--after-crash",
            "22"
        }
    );

    const editor::CrashRelaunch::TimePoint Start{};
    editor::CrashRelaunch Relaunch;
    Relaunch.Update("engine://scenes/a.scene.json", Start);
    CHECK_FALSE(Relaunch.IsReady());
    SECTION("a normal run is ready at once") {
        Relaunch.Start("ai_chat", 0, false, Start);
        Relaunch.Update("engine://scenes/a.scene.json", Start);
        CHECK(Relaunch.IsReady());
    }
    SECTION("a run started after a crash has to last first") {
        Relaunch.Start("ai_chat", 0, true, Start);
        const auto Proven = Start + editor::CrashRelaunch::ProvenRunTime;
        Relaunch.Update("engine://scenes/a.scene.json", Proven - std::chrono::milliseconds(1));
        CHECK_FALSE(Relaunch.IsReady());
        Relaunch.Update("engine://scenes/a.scene.json", Proven);
        CHECK(Relaunch.IsReady());
    }
    Relaunch.Stop();
    Relaunch.Update("engine://scenes/a.scene.json", Start + std::chrono::hours(1));
    CHECK_FALSE(Relaunch.IsReady());
}

#endif
