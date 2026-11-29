#include "plana/cli/CliApp.h"

#include <charconv>
#include <cstdio>
#include <format>
#include <iostream>
#include <nlohmann/json.hpp>

#include "plana/core/Log.h"

namespace plana::cli {

namespace {

template <typename IntType>
bool ParseUnsigned(std::string_view Text, IntType& OutValue) {
    if (Text.empty()) {
        return false;
    }
    int Base = 10;
    if (Text.size() > 2 && Text[0] == '0' && (Text[1] == 'x' || Text[1] == 'X')) {
        Text.remove_prefix(2);
        Base = 16;
    }
    IntType Value = 0;
    const auto* Begin = Text.data();
    const auto* End = Text.data() + Text.size();
    const auto [Ptr, ErrorCode] = std::from_chars(Begin, End, Value, Base);
    if (ErrorCode != std::errc{} || Ptr != End) {
        return false;
    }
    OutValue = Value;
    return true;
}

bool ParseDouble(std::string_view Text, f64& OutValue) {
    if (Text.empty()) {
        return false;
    }
    f64 Value = 0.0;
    const auto* Begin = Text.data();
    const auto* End = Text.data() + Text.size();
    const auto [Ptr, ErrorCode] = std::from_chars(Begin, End, Value);
    if (ErrorCode != std::errc{} || Ptr != End) {
        return false;
    }
    OutValue = Value;
    return true;
}

}  // namespace

std::string GetUsageText() {
    return "Usage: plana [options]\n"
           "\n"
           "Options:\n"
           "  --headless          Run in headless simulation mode (default)\n"
           "  --window            Run with an SDL3 window (if built with window feature)\n"
           "  --frames <N>        Execute N frames and exit (default: 1 in headless, 0 in window)\n"
           "  --seed <U64>        Deterministic simulation seed (decimal or 0x hex)\n"
           "  --threads <N>       Worker thread count for JobSystem (0 = auto)\n"
           "  --hz <HZ>           Fixed simulation tick frequency (default: 60)\n"
           "  --width <PX>        Viewport/virtual width (default: 1280)\n"
           "  --height <PX>       Viewport/virtual height (default: 720)\n"
           "  --inspect           Print Runtime::Inspect() JSON to stdout upon exit\n"
           "  -h, --help          Show this help message\n";
}

ParseResult ParseArgs(std::span<const std::string_view> Args) {
    ParseResult Result{};

    for (usize Index = 0; Index < Args.size(); ++Index) {
        const std::string_view Arg = Args[Index];

        auto RequireValue = [&](std::string_view FlagName) -> std::string_view {
            if (Index + 1 >= Args.size()) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Missing value for '{}'", FlagName);
                return {};
            }
            return Args[++Index];
        };

        if (Arg == "-h" || Arg == "--help") {
            Result.Options.ShowHelp = true;
            return Result;
        } else if (Arg == "--headless") {
            Result.Options.Mode = runtime::RuntimeMode::Headless;
        } else if (Arg == "--window") {
            Result.Options.Mode = runtime::RuntimeMode::Window;
        } else if (Arg == "--inspect" || Arg == "--json") {
            Result.Options.PrintInspectJson = true;
        } else if (Arg == "--frames") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.Frames)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --frames: '{}'", Val);
                return Result;
            }
            Result.Options.FramesExplicit = true;
        } else if (Arg == "--seed") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.Seed)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --seed: '{}'", Val);
                return Result;
            }
        } else if (Arg == "--threads") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.WorkerThreads)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --threads: '{}'", Val);
                return Result;
            }
        } else if (Arg == "--hz") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseDouble(Val, Result.Options.TickHz) || Result.Options.TickHz <= 0.0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid positive number for --hz: '{}'", Val);
                return Result;
            }
        } else if (Arg == "--width") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.Width) || Result.Options.Width == 0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid width: '{}'", Val);
                return Result;
            }
        } else if (Arg == "--height") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.Height) || Result.Options.Height == 0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid height: '{}'", Val);
                return Result;
            }
        } else {
            Result.Ok = false;
            Result.ErrorMessage = std::format("Unknown option: '{}'", Arg);
            return Result;
        }
    }

    if (!Result.Options.FramesExplicit) {
        Result.Options.Frames = (Result.Options.Mode == runtime::RuntimeMode::Headless) ? 1u : 0u;
    }

    return Result;
}

int RunCli(std::span<const std::string_view> Args) {
    const ParseResult Parsed = ParseArgs(Args);
    if (!Parsed.Ok) {
        PLANA_LOG_ERROR("CLI", "{}", Parsed.ErrorMessage);
        std::cerr << GetUsageText();
        return 2;
    }

    if (Parsed.Options.ShowHelp) {
        std::cout << GetUsageText();
        return 0;
    }

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    if (Parsed.Options.PrintInspectJson) {
        core::Logger::SetConsoleEnabled(false);
    }

    runtime::RuntimeConfig Config{};
    Config.Mode = Parsed.Options.Mode;
    Config.Window.Width = Parsed.Options.Width;
    Config.Window.Height = Parsed.Options.Height;
    Config.FixedTimestepSeconds = 1.0 / Parsed.Options.TickHz;
    Config.RandomSeed = Parsed.Options.Seed;
    Config.WorkerThreads = Parsed.Options.WorkerThreads;
    Config.MaxFrames = Parsed.Options.Frames;

    runtime::Runtime EngineRuntime;
    if (!EngineRuntime.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_LOG_ERROR("CLI", "Failed to initialize PlanaEngine Runtime");
        return 1;
    }

    EngineRuntime.Run();

    if (Parsed.Options.PrintInspectJson) {
        std::cout << EngineRuntime.Inspect().dump(2) << '\n';
    }

    EngineRuntime.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
    return 0;
}

}  // namespace plana::cli
