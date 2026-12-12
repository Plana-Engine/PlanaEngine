#pragma once

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"

namespace plana::platform {

enum class PlatformMode : u8 {
    Headless = 0,
    Window = 1,
};

// Window pixels at each edge that a notch, a rounded corner or a system bar covers (SDL_GetWindowSafeArea).
struct WindowSafeArea {
    u32 LeftPixels = 0;
    u32 TopPixels = 0;
    u32 RightPixels = 0;
    u32 BottomPixels = 0;
};

struct WindowDescription {
    std::string Title = "PlanaEngine";
    u32 Width = 1280;
    u32 Height = 720;
    bool Resizable = true;
    bool Maximized = false;
    bool Hidden = false;
    bool VulkanSurface = false;
    // Headless only: the safe area the virtual window reports, to check UI on notched displays without one.
    WindowSafeArea HeadlessSafeArea{};
};

struct PlatformConfig {
    PlatformMode Mode = PlatformMode::Headless;
    WindowDescription Window{};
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

    [[nodiscard]] core::Result<void> Initialize(const PlatformConfig& Config);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    // Polls OS/SDL events (if in Window mode) or consumes queued agent/test inputs.
    InputFrame PollEvents(u64 Tick, f32 DeltaSec);

    // Enqueues a synthetic InputFrame for deterministic tests, replays, or AI agent control.
    void InjectInput(const InputFrame& Frame);

    void RequestQuit() noexcept;
    [[nodiscard]] bool ShouldQuit() const noexcept;

    [[nodiscard]] u32 GetWindowWidth() const noexcept;
    [[nodiscard]] u32 GetWindowHeight() const noexcept;
    // The window's safe area now (Headless: WindowDescription::HeadlessSafeArea).
    [[nodiscard]] WindowSafeArea GetWindowSafeArea() const noexcept;
    [[nodiscard]] void* GetNativeWindowHandle() const noexcept;
    // The OS's preferred UI languages, most wanted first, as lowercase codes ("ko-kr", "en"). Window mode only: empty
    // headless, so headless results never depend on the machine, and when the OS does not say.
    [[nodiscard]] std::vector<std::string> GetPreferredLanguages() const;

    // Locks the mouse for look controls (window mode): the cursor hides and stays in the window, and mouse motion
    // keeps arriving as InputFrame::LookDelta even at the screen edge. Losing focus or minimizing unlocks it.
    // Returns false when there is no window or the OS refuses.
    [[nodiscard]] bool SetMouseLocked(bool Locked) noexcept;
    [[nodiscard]] bool IsMouseLocked() const noexcept;

    // Window mode: shows the window full screen (borderless, on its display) or puts it back. False when there is no
    // window or the OS refuses.
    [[nodiscard]] bool SetWindowFullScreen(bool FullScreen) noexcept;
    [[nodiscard]] bool IsWindowFullScreen() const noexcept;
    // F11 toggles full screen in the window itself (games, plain windows) until a tool takes the key: DevTools turns
    // this off while it runs, as its key table gives F11 to Immersive mode (DevToolsCommand::ToggleImmersive).
    void SetFullScreenKeyEnabled(bool Enabled) noexcept;

    // True once for each F12 or PrintScreen key press since the last call (window mode). The CLI turns it into a
    // screenshot (tools/cli ScreenshotKey). Kept apart from InputFrame keys: Windows sends PrintScreen down and up in
    // one poll.
    [[nodiscard]] bool ConsumeScreenshotKeyPress() noexcept;

    // Puts an RGBA8 image on the OS clipboard as a bitmap (Windows CF_DIB) and, when Png is given, as image/png
    // (other OSes). Window mode only: the error says when it is not, or why the image or the OS refused.
    [[nodiscard]] core::Result<void> CopyImageToClipboard(
        u32 Width,
        u32 Height,
        std::span<const u8> Rgba8,
        std::span<const u8> Png = {}
    );

    // Registers an optional raw platform event observer (used by plana::devtools in .cpp without
    // exposing <SDL3/SDL.h> in public headers).
    void SetNativeEventCallback(NativeEventCallback Callback, void* UserData) noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

// Bottom-up 24-bit BMP file (BITMAPFILEHEADER + BITMAPINFOHEADER) of an RGBA8 image; alpha is dropped. The
// clipboard bitmap format; empty when the sizes do not match.
[[nodiscard]] std::vector<u8> EncodeBmpRgb24(u32 Width, u32 Height, std::span<const u8> Rgba8);

}  // namespace plana::platform
