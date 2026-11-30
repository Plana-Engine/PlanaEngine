#include <cstdio>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

#include "plana/cli/CliApp.h"
#include "plana/samples/vehicle_sandbox/VehicleSandboxModule.h"

int main(int Argc, char** Argv) {
    try {
        std::vector<std::string> OwnedArgs;
        if (Argc > 1) {
            OwnedArgs.reserve(static_cast<std::size_t>(Argc - 1) + 2u);
        } else {
            OwnedArgs.reserve(2u);
        }

        bool HasSceneArg = false;
        bool WantsHelp = false;
        for (int Idx = 1; Idx < Argc; ++Idx) {
            const std::string_view Arg(Argv[Idx]);
            OwnedArgs.emplace_back(Arg);
            if (Arg == "--scene") {
                HasSceneArg = true;
            } else if (Arg == "-h" || Arg == "--help") {
                WantsHelp = true;
            }
        }

        if (!HasSceneArg && !WantsHelp) {
            OwnedArgs.emplace_back("--scene");
            OwnedArgs.emplace_back("scenes/m4_vehicle_sandbox.scene.json");
        }

        std::vector<std::string_view> ViewArgs;
        ViewArgs.reserve(OwnedArgs.size());
        for (const std::string& Item : OwnedArgs) {
            ViewArgs.emplace_back(Item);
        }

        plana::samples::vehicle_sandbox::VehicleSandboxModule Module;
        return plana::cli::RunCli(ViewArgs, &Module);
    } catch (const std::exception& Ex) {
        std::fprintf(stderr, "[FATAL][VehicleSandbox] Unhandled exception: %s\n", Ex.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "[FATAL][VehicleSandbox] Unhandled unknown exception\n");
        return 1;
    }
}
