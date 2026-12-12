#include "plana/launch/Launch.h"

#include <cstdio>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Log.h"

namespace plana::launch {

namespace {

i32 RunShippingGame(
    i32 Argc,
    char** Argv,
    gameplay::IGameModule& GameModule,
    const runtime::GameProjectConfig& Project
) {
#if defined(PLANA_HEADLESS_ONLY)
    constexpr bool BareRunOpensWindow = false;
#else
    constexpr bool BareRunOpensWindow = true;
#endif
    const std::vector<std::string> Args = ComposeArgs(Argc, Argv, Project.DefaultScene, BareRunOpensWindow);
    const std::vector<std::string_view> ArgViews(Args.begin(), Args.end());
    const core::Result<LaunchOptions> Parsed = ParseArgs(ArgViews, LaunchBuild::Shipping);
    if (!Parsed) {
        PLANA_LOG_ERROR(Launch, "{}", Parsed.error().Message);
        std::cerr << GetUsageText(LaunchBuild::Shipping);
        return 2;
    }
    if (Parsed->ShowHelp) {
        std::cout << GetUsageText(LaunchBuild::Shipping);
        return 0;
    }
    ApplyLogLevels(*Parsed);

    runtime::Runtime EngineRuntime;
    if (!StartRuntime(EngineRuntime, *Parsed, &GameModule, Project)) {
        return 1;
    }
    EngineRuntime.Run();
    EngineRuntime.Shutdown();
    return 0;
}

}  // namespace

i32 RunGame(i32 Argc, char** Argv, gameplay::IGameModule& GameModule, const runtime::GameProjectConfig& Project) {
    try {
        return RunShippingGame(Argc, Argv, GameModule, Project);
    } catch (const std::exception& Ex) {
        // fputs, not std::println: the fatal path must not throw or allocate.
        std::fputs("[FATAL][Launch] Unhandled exception: ", stderr);
        std::fputs(Ex.what(), stderr);
        std::fputs("\n", stderr);
        return 1;
    } catch (...) {
        std::fputs("[FATAL][Launch] Unhandled unknown exception\n", stderr);
        return 1;
    }
}

}  // namespace plana::launch
