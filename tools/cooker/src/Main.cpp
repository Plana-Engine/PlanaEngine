#include <cstdio>
#include <exception>
#include <print>
#include <string_view>
#include <vector>

#include "plana/cooker/CookerApp.h"
#include "plana/core/Types.h"
#include "plana/platform/CrashHandler.h"

int main(int Argc, char** Argv) {
    plana::platform::InstallCrashHandler();
    try {
        std::vector<std::string_view> Args;
        if (Argc > 1) {
            Args.reserve(static_cast<std::size_t>(Argc - 1));
            for (plana::i32 Index = 1; Index < Argc; ++Index) {
                Args.emplace_back(Argv[Index]);
            }
        }
        return plana::cooker::RunCookerCli(Args);
    } catch (const std::exception& Ex) {
        std::println(stderr, "[FATAL][Cooker] Unhandled exception: {}", Ex.what());
        return 1;
    } catch (...) {
        std::println(stderr, "[FATAL][Cooker] Unhandled unknown exception");
        return 1;
    }
}
