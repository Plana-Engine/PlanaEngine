#include <cstdio>
#include <exception>
#include <string_view>
#include <vector>

#include "plana/editor/EditorApp.h"

int main(int Argc, char** Argv) {
    try {
        std::vector<std::string_view> Args;
        if (Argc > 1) {
            Args.reserve(static_cast<std::size_t>(Argc - 1));
            for (int Index = 1; Index < Argc; ++Index) {
                Args.emplace_back(Argv[Index]);
            }
        }
        return plana::editor::RunStandaloneEditor(Args);
    } catch (const std::exception& Ex) {
        std::fprintf(stderr, "[FATAL][Editor] Unhandled exception: %s\n", Ex.what());
        return 1;
    } catch (...) {
        std::fputs("[FATAL][Editor] Unhandled unknown exception\n", stderr);
        return 1;
    }
}
