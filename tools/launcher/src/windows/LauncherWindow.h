#pragma once

#include <Windows.h>

#include <functional>
#include <memory>
#include <string>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::launcher {

// A borderless window showing the page of tools/launcher/ui in WebView2, the browser that ships with Windows 11 and
// updated Windows 10. The page and this program talk in JSON messages.
class LauncherWindow final {
public:
    LauncherWindow();
    ~LauncherWindow();
    LauncherWindow(const LauncherWindow&) = delete;
    LauncherWindow& operator=(const LauncherWindow&) = delete;

    // OnMessage: a message of the page. OnTick: ten times a second while the page is loaded.
    [[nodiscard]] core::Result<void> Open(
        std::function<void(const core::Json&)> OnMessage,
        std::function<void()> OnTick
    );
    void SendToPage(const core::Json& Message);
    // Without this in time, the window says that it cannot open and closes.
    void ConfirmPageDrawn();
    void Minimize();
    void Close();
    [[nodiscard]] HWND GetHandle() const noexcept;

    void RunUntilClosed();

    // Brings the launcher that is already open to the front. False when there is none.
    [[nodiscard]] static bool FocusOpenLauncher();

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::launcher
