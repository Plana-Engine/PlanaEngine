#pragma once

#include <string>
#include <string_view>

#include "TestPaths.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"

namespace plana::test {

[[nodiscard]] inline runtime::RuntimeConfig MakeHeadlessConfig(
    std::string_view InstanceName,
    std::string_view ScenePath = {}
) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = std::string(InstanceName);
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = std::string(ScenePath);
    Config.EnableHotReload = false;
    return Config;
}

[[nodiscard]] inline runtime::RuntimeConfig MakeGpuSceneConfig(
    std::string_view InstanceName,
    std::string_view ScenePath,
    u32 Width = 320,
    u32 Height = 240
) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = std::string(InstanceName);
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = std::string(ScenePath);
    Config.Window.Width = Width;
    Config.Window.Height = Height;
    return Config;
}

// Config with game:// naming the tests' own content (tests/content/).
[[nodiscard]] inline runtime::RuntimeConfig InTestGame(runtime::RuntimeConfig Config) {
    Config.GameContentRootDirectory = GetTestGameContentDirectory().string();
    return Config;
}

}  // namespace plana::test
