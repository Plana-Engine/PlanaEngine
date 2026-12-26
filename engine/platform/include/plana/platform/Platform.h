#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/InputPrompt.h"

namespace plana::platform {

enum class PlatformMode : u8 {
    Headless = 0,
    Window = 1,
};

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
    WindowSafeArea HeadlessSafeArea{};
};

// Where a window lies on the desktop while it is not maximized, in the desktop's coordinates.
struct WindowPlacement {
    i32 X = 0;
    i32 Y = 0;
    i32 Width = 0;
    i32 Height = 0;
    bool Maximized = false;

    bool operator==(const WindowPlacement&) const = default;
};

struct TextInputRequest {
    bool On = false;
    core::Vec2 AreaMinPixels{0.0f, 0.0f};
    core::Vec2 AreaSizePixels{0.0f, 0.0f};
    f32 CaretOffsetPixels = 0.0f;
    bool DropComposition = false;
};

struct PlatformConfig {
    PlatformMode Mode = PlatformMode::Headless;
    WindowDescription Window{};
};

// The letter that the person's keyboard layout has on a key; any other key as it is. Shortcuts go by the letter, and a
// game's keys by their place.
[[nodiscard]] KeyCode ReadKeyLabel(KeyCode Place) noexcept;

class Platform {
public:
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

    InputFrame PollEvents(u64 Tick, f32 DeltaSec);

    // Comes in as if the devices had made it.
    void InjectInput(const InputFrame& Frame);
    // Plays the game in place of the devices for one frame; an Editor around the game does not see it.
    void InjectGameInput(const InputFrame& Frame);
    // The next injected game frame, or else what the devices gave.
    [[nodiscard]] InputFrame TakeGameInput(const InputFrame& Devices);
    // With more than one, InputFrame::PlayerGamepads holds each player's own gamepad.
    void SetLocalPlayerCount(u32 Count);

    void RequestQuit() noexcept;
    // While on, closing the window does not quit: TakeCloseRequest tells the Editor, which asks and then calls
    // RequestQuit.
    void SetConfirmOnClose(bool Asks) noexcept;
    [[nodiscard]] bool TakeCloseRequest() noexcept;
    [[nodiscard]] bool ShouldQuit() const noexcept;

    [[nodiscard]] u32 GetWindowWidth() const noexcept;
    [[nodiscard]] u32 GetWindowHeight() const noexcept;
    [[nodiscard]] WindowSafeArea GetWindowSafeArea() const noexcept;
    [[nodiscard]] void* GetNativeWindowHandle() const noexcept;
    [[nodiscard]] std::vector<std::string> GetPreferredLanguages() const;

    [[nodiscard]] bool LockMouse() noexcept;
    void UnlockMouse() noexcept;
    [[nodiscard]] bool IsMouseLocked() const noexcept;
    [[nodiscard]] bool HasWindowFocus() const noexcept;
    // In front of the other windows, also from the task bar.
    void RaiseWindow() noexcept;
    // Asks for attention in the taskbar until the window gets the focus.
    void FlashWindow() noexcept;
    // Family of the gamepad used last (Xbox when none is connected or SDL cannot tell).
    [[nodiscard]] GamepadFamily GetGamepadFamily() const noexcept;

    void SetWindowTitle(const std::string& Title) noexcept;
    // Nothing without a window, or while it is minimized or full screen.
    [[nodiscard]] std::optional<WindowPlacement> GetWindowPlacement() const noexcept;
    // A window that would lie outside every display opens on the main one, and one too large for its display shrinks.
    void SetWindowPlacement(const WindowPlacement& Placement) noexcept;
    void SetSmallestWindowSize(u32 Width, u32 Height) noexcept;
    // How much larger the desktop shows text and buttons than at 100 %.
    [[nodiscard]] f32 GetDisplayScale() const noexcept;
    void SetWindowFullScreen(bool FullScreen) noexcept;
    [[nodiscard]] bool IsWindowFullScreen() const noexcept;
    void SetFullScreenKeyEnabled(bool Enabled) noexcept;

    [[nodiscard]] bool ConsumeScreenshotKeyPress() noexcept;

    [[nodiscard]] core::Result<void> CopyImageToClipboard(
        u32 Width,
        u32 Height,
        std::span<const u8> Rgba8,
        std::span<const u8> Png = {}
    );

    [[nodiscard]] TextInputFrame TakeTextInput();
    void InjectTextInput(std::string_view Typed);
    void InjectTextEditKey(KeyCode Key, bool Shift = false);
    void SetTextInput(const TextInputRequest& Request) noexcept;
    // Dropped on the window or given at the start.
    [[nodiscard]] std::vector<std::string> TakeOpenedFiles();
    // From the dialog of ShowOpenFileDialog.
    [[nodiscard]] std::vector<std::string> TakePickedFiles();
    void InjectOpenedFile(std::string_view Path);
    // False without a window; a dialog that does not open shows later in TakeOpenFileDialogError.
    [[nodiscard]] bool ShowOpenFileDialog(std::string_view FilterName, std::string_view Extensions);
    [[nodiscard]] std::optional<std::string> TakeOpenFileDialogError();
    [[nodiscard]] std::string GetClipboardText() const;
    void SetClipboardText(const std::string& Text);

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

[[nodiscard]] std::vector<u8> EncodeBmpRgb24(u32 Width, u32 Height, std::span<const u8> Rgba8);

}  // namespace plana::platform
