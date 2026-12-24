#pragma once

#include <memory>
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

struct TextEditKeyPress {
    KeyCode Key = KeyCode::Count;
    bool Shift = false;
    bool Control = false;
};

struct TextInputFrame {
    std::string Typed;
    std::string Composition;
    std::vector<TextEditKeyPress> Presses;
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

    void InjectInput(const InputFrame& Frame);
    // With more than one, InputFrame::PlayerGamepads holds each player's own gamepad.
    void SetLocalPlayers(u32 Count);

    void RequestQuit() noexcept;
    // While on, closing the window does not quit: TakeCloseRequest tells the Editor, which asks and then calls
    // RequestQuit.
    void SetCloseAsks(bool Asks) noexcept;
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
    // Family of the gamepad used last (Xbox when none is connected or SDL cannot tell).
    [[nodiscard]] GamepadFamily GetGamepadFamily() const noexcept;

    void SetWindowTitle(const std::string& Title) noexcept;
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
    void InjectTextEditKey(KeyCode Key);
    void SetTextInput(const TextInputRequest& Request) noexcept;
    [[nodiscard]] std::vector<std::string> TakeOpenedFiles();
    void InjectOpenedFile(std::string_view Path);
    [[nodiscard]] bool ShowOpenFileDialog(std::string_view FilterName, std::string_view Extensions);
    [[nodiscard]] std::string GetClipboardText() const;
    void SetClipboardText(const std::string& Text) noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

[[nodiscard]] std::vector<u8> EncodeBmpRgb24(u32 Width, u32 Height, std::span<const u8> Rgba8);

}  // namespace plana::platform
