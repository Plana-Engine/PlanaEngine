#include "plana/cli/CliApp.h"
#include "plana/platform/CrashHandler.h"

int main(int Argc, char** Argv) {
    plana::platform::InstallCrashHandler();
    return plana::cli::RunMain(Argc, Argv, nullptr, plana::runtime::GameProjectConfig{});
}
