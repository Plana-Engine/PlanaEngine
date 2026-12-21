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
    WindowSafeArea HeadlessSafeArea{};
};

// A key press (repeats included) that edits text, with the modifiers held.
struct TextEditKeyPress {
    KeyCode Key = KeyCode::Count;
    bool Shift = false;
    bool Control = false;
};

// Text typing since the last TakeTextInput (window mode, while text input is on): finished text (UTF-8), the IME's
// unfinished text now, and the presses of Backspace, Delete, the arrows, Home, End, Enter, Escape, A, C, V and X.
struct TextInputFrame {
    std::string Typed;
    std::string Composition;
    std::vector<TextEditKeyPress> Presses;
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

    // Polls OS/SDL events (if in Window mode) or consumes queued agent/test inputs.
    InputFrame PollEvents(u64 Tick, f32 DeltaSec);

    void InjectInput(const InputFrame& Frame);

    void RequestQuit() noexcept;
    [[nodiscard]] bool ShouldQuit() const noexcept;

    [[nodiscard]] u32 GetWindowWidth() const noexcept;
    [[nodiscard]] u32 GetWindowHeight() const noexcept;
    [[nodiscard]] WindowSafeArea GetWindowSafeArea() const noexcept;
    [[nodiscard]] void* GetNativeWindowHandle() const noexcept;
    [[nodiscard]] std::vector<std::string> GetPreferredLanguages() const;

    [[nodiscard]] bool SetMouseLocked(bool Locked) noexcept;
    [[nodiscard]] bool IsMouseLocked() const noexcept;
    // False while another window has the keyboard; always true without a window.
    [[nodiscard]] bool HasWindowFocus() const noexcept;

    [[nodiscard]] bool SetWindowFullScreen(bool FullScreen) noexcept;
    [[nodiscard]] bool IsWindowFullScreen() const noexcept;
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

    [[nodiscard]] TextInputFrame TakeTextInput();
    // Adds finished text to the next TakeTextInput as if typed, while text input is on (any mode). Main thread only,
    // like TakeTextInput; tests type into text fields with it.
    void InjectTextInput(std::string_view Typed);
    // Turns the OS text input (and its IME) on over a window area, in pixels, or off.
    void SetTextInput(bool On, core::Vec2 AreaMinPixels, core::Vec2 AreaSizePixels) noexcept;
    // Files the person dropped on the window or picked in ShowOpenFileDialog since the last call, as UTF-8 paths,
    // oldest first. Main thread only.
    [[nodiscard]] std::vector<std::string> TakeOpenedFiles();
    // Adds a file to the next TakeOpenedFiles as if dropped on the window (any mode); tests drop files with it.
    void InjectOpenedFile(std::string_view Path);
    // Shows the OS dialog that picks files to open, listing those whose extension is in Extensions ("gltf;glb;png");
    // what the person picks arrives through TakeOpenedFiles. Window mode only: false without a window.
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
