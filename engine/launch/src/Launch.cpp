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

i32 RunShippingGame(i32 Argc, char** Argv, gameplay::IGameModule& GameModule, std::string_view DefaultScene) {
#if defined(PLANA_HEADLESS_ONLY)
    constexpr bool BareRunOpensWindow = false;
#else
    constexpr bool BareRunOpensWindow = true;
#endif
    const std::vector<std::string> Args = ComposeArgs(Argc, Argv, DefaultScene, BareRunOpensWindow);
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
    if (!StartRuntime(EngineRuntime, *Parsed, &GameModule)) {
        return 1;
    }
    EngineRuntime.Run();
    EngineRuntime.Shutdown();
    return 0;
}

}  // namespace

i32 RunGame(i32 Argc, char** Argv, gameplay::IGameModule& GameModule, std::string_view DefaultScene) {
    try {
        return RunShippingGame(Argc, Argv, GameModule, DefaultScene);
    } catch (const std::exception& Ex) {
        std::fprintf(stderr, "[FATAL][Launch] Unhandled exception: %s\n", Ex.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "[FATAL][Launch] Unhandled unknown exception\n");
        return 1;
    }
}

}  // namespace plana::launch
