#pragma once

#include <span>
#include <string>
#include <string_view>

#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"

namespace plana::cli {

struct CliOptions {
    runtime::RuntimeMode Mode = runtime::RuntimeMode::Headless;
    u64 Frames = 1;
    bool FramesExplicit = false;
    u64 Seed = 0x504C414E415F4D30ULL;
    u32 WorkerThreads = 0;
    f64 TickHz = 60.0;
    u32 Width = 1280;
    u32 Height = 720;
    bool PrintInspectJson = false;
    bool ShowHelp = false;
};

struct ParseResult {
    bool Ok = true;
    CliOptions Options{};
    std::string ErrorMessage;
};

[[nodiscard]] ParseResult ParseArgs(std::span<const std::string_view> Args);
[[nodiscard]] std::string GetUsageText();
[[nodiscard]] int RunCli(std::span<const std::string_view> Args);

}  // namespace plana::cli
