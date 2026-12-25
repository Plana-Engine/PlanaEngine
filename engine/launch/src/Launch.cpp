#include "plana/launch/Launch.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Log.h"

namespace plana::launch {

i32 ReportContentCheck(const runtime::ContentCheck& Check) {
    for (const runtime::ContentProblem& Problem : Check.Problems) {
        std::cout << Problem.Path << ": " << Problem.Message << '\n';
    }
    std::cout << Check.CheckedFiles << " JSON files checked, " << Check.Problems.size() << " wrong\n";
    return Check.Problems.empty() ? 0 : 1;
}

i32 RunGame(i32 Argc, char** Argv, gameplay::IGameModule& GameModule, const runtime::GameProjectConfig& Project) {
#if defined(PLANA_HEADLESS_ONLY)
    constexpr bool BareRunOpensWindow = false;
#else
    constexpr bool BareRunOpensWindow = true;
#endif
    const std::vector<std::string> Args = ComposeArgs(Argc, Argv, Project.DefaultScene, BareRunOpensWindow);
    const std::vector<std::string_view> ArgViews(Args.begin(), Args.end());
    const core::Result<LaunchOptions> Parsed = ParseArgs(ArgViews, LaunchBuild::Shipping);
    if (!Parsed) {
        PLANA_LOG_ERROR("{}", Parsed.error().Message);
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
    if (Parsed->CheckContent) {
        const i32 ExitCode = ReportContentCheck(EngineRuntime.CheckContent());
        EngineRuntime.Shutdown();
        return ExitCode;
    }
    const core::Result<runtime::RuntimeStats> Played = EngineRuntime.Run();
    EngineRuntime.Shutdown();
    return Played ? 0 : 1;
}

}  // namespace plana::launch
