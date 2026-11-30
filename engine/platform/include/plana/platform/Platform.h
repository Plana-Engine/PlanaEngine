#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>

#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"

namespace plana::platform {

enum class PlatformMode : u8 {
    Headless = 0,
    Window = 1,
};

struct WindowDesc {
    std::string Title = "PlanaEngine";
    u32 Width = 1280;
    u32 Height = 720;
    bool Resizable = true;
    bool Maximized = false;
    bool Hidden = false;
    bool VulkanSurface = false;
};

struct PlatformConfig {
    PlatformMode Mode = PlatformMode::Headless;
    WindowDesc Window{};
};

class Platform {
public:
    using NativeEventCallback = void (*)(const void* NativeEvent, void* UserData);

    Platform();
    ~Platform();

    Platform(const Platform&) = delete;
    Platform& operator=(const Platform&) = delete;

    [[nodiscard]] static constexpr bool IsWindowBuildSupported() noexcept {
#if defined(PLANA_HEADLESS_ONLY)
        return false;
#else
        return true;
#endif
    }

    bool Initialize(const PlatformConfig& Config);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] PlatformMode GetMode() const noexcept;

    // Polls OS/SDL events (if in Window mode) or consumes queued agent/test inputs.
    InputFrame PollEvents(u64 Tick, f32 DeltaSeconds);

    // Enqueues a synthetic InputFrame for deterministic tests, replays, or AI agent control.
    void InjectInput(const InputFrame& Frame);

    void RequestQuit() noexcept;
    [[nodiscard]] bool ShouldQuit() const noexcept;

    [[nodiscard]] u32 GetWindowWidth() const noexcept;
    [[nodiscard]] u32 GetWindowHeight() const noexcept;
    [[nodiscard]] void* GetNativeWindowHandle() const noexcept;

    // Registers an optional raw platform event observer (used by plana::inspector in .cpp without
    // exposing <SDL3/SDL.h> in public headers).
    void SetNativeEventCallback(NativeEventCallback Callback, void* UserData) noexcept;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::platform
