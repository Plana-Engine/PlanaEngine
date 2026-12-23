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
            {"--editor", "--scene", "engine://scenes/a.scene.json", "--after-crash", "11", "--no-validation"},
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
    CHECK_FALSE(Relaunch.Update("engine://scenes/a.scene.json", Start));
    SECTION("a normal run is ready at once") {
        Relaunch.Start("ai_chat", 0, false, Start);
        CHECK(Relaunch.Update("engine://scenes/a.scene.json", Start));
    }
    SECTION("a run started after a crash has to last first") {
        Relaunch.Start("ai_chat", 0, true, Start);
        const auto Proven = Start + editor::CrashRelaunch::ProvenRunTime;
        CHECK_FALSE(Relaunch.Update("engine://scenes/a.scene.json", Proven - std::chrono::milliseconds(1)));
        CHECK(Relaunch.Update("engine://scenes/a.scene.json", Proven));
    }
    Relaunch.Stop();
    CHECK_FALSE(Relaunch.Update("engine://scenes/a.scene.json", Start + std::chrono::hours(1)));
}

#endif
