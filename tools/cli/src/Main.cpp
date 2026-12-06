#include <cstdio>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

#include "plana/cli/CliApp.h"
#include "plana/core/Types.h"
#include "plana/platform/CrashHandler.h"

int main(int Argc, char** Argv) {
    plana::platform::InstallCrashHandler();
    try {
        std::vector<std::string_view> RawArgs;
        if (Argc > 1) {
            RawArgs.reserve(static_cast<std::size_t>(Argc - 1));
            for (plana::i32 Index = 1; Index < Argc; ++Index) {
                RawArgs.emplace_back(Argv[Index]);
            }
        }
#if defined(PLANA_HEADLESS_ONLY)
        constexpr bool BareRunOpensWindow = false;
#else
        constexpr bool BareRunOpensWindow = true;
#endif
        const std::vector<std::string> OwnedArgs = plana::cli::BuildEngineCliArgs(RawArgs, BareRunOpensWindow);
        const std::vector<std::string_view> Args(OwnedArgs.begin(), OwnedArgs.end());
        return plana::cli::RunCli(Args);
    } catch (const std::exception& Ex) {
        std::fprintf(stderr, "[FATAL][CLI] Unhandled exception: %s\n", Ex.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "[FATAL][CLI] Unhandled unknown exception\n");
        return 1;
    }
}
