#include "LauncherWindow.h"

#include <Windows.h>
#include <objbase.h>

// Needs what the two above define.
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>
#include <dwmapi.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

#include "DesktopIntegration.h"
#include "WideText.h"
#include "plana/core/CanonicalJson.h"

namespace plana::launcher {

namespace {

using Microsoft::WRL::ComPtr;

constexpr const wchar_t* WindowClassName = L"PlanaLauncherWindow";
constexpr std::wstring_view PageOrigin = L"https://launcher.plana/";
// The size the page is drawn for, at 100% display scale.
constexpr i32 PageWidth = 1280;
constexpr i32 PageHeight = 720;
constexpr UINT_PTR TickTimer = 1;
constexpr UINT TickMs = 100;
constexpr ULONGLONG PageDeadlineMs = 30'000;
constexpr COLORREF BackgroundColor = RGB(23, 24, 28);
constexpr COLORREF OpeningTextColor = RGB(217, 214, 224);
// The page is one still picture with text: drawn by the CPU it looks the same on every PC, whatever its GPU driver
// does.
constexpr const wchar_t* BrowserArguments = L"--disable-gpu";
constexpr WORD AppIconResource = 1;
constexpr DWORD WindowStyle = WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX;

// A WebView2 callback made from a function object.
template <typename IHandler, typename Function, typename... Arguments>
class Callback final : public IHandler {
public:
    explicit Callback(Function InBody)
        : Body(std::move(InBody)) {}

    HRESULT STDMETHODCALLTYPE Invoke(Arguments... Values) override {
        return Body(Values...);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID Id, void** Out) override {
        if (Id == IID_IUnknown) {
            *Out = this;
            AddRef();
            return S_OK;
        }
        *Out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++References;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG Left = --References;
        if (Left == 0) {
            delete this;
        }
        return Left;
    }

private:
    Function Body;
    std::atomic<ULONG> References{0};
};

template <typename IHandler, typename... Arguments, typename Function>
ComPtr<IHandler> MakeCallback(Function Body) {
    return ComPtr<IHandler>(new Callback<IHandler, Function, Arguments...>(std::move(Body)));
}

struct PageFile {
    const BYTE* Bytes = nullptr;
    UINT Size = 0;
};

std::optional<PageFile> FindPageFile(const std::wstring& Name) {
    HRSRC Resource = FindResourceW(nullptr, Name.c_str(), RT_RCDATA);
    if (Resource == nullptr) {
        return std::nullopt;
    }
    const HGLOBAL Loaded = LoadResource(nullptr, Resource);
    return PageFile{
        .Bytes = static_cast<const BYTE*>(LockResource(Loaded)),
        .Size = SizeofResource(nullptr, Resource),
    };
}

const wchar_t* GetContentType(std::wstring_view Name) {
    if (Name.ends_with(L".html")) {
        return L"Content-Type: text/html; charset=utf-8";
    }
    if (Name.ends_with(L".css")) {
        return L"Content-Type: text/css; charset=utf-8";
    }
    if (Name.ends_with(L".js")) {
        return L"Content-Type: text/javascript; charset=utf-8";
    }
    if (Name.ends_with(L".webp")) {
        return L"Content-Type: image/webp";
    }
    if (Name.ends_with(L".svg")) {
        return L"Content-Type: image/svg+xml";
    }
    return L"Content-Type: font/woff2";
}

std::string DescribeStatus(HRESULT Status) {
    return std::format("{:#010x}", static_cast<u32>(Status));
}

}  // namespace

struct LauncherWindow::ImplState {
    HWND Window = nullptr;
    ComPtr<ICoreWebView2Environment> Environment;
    ComPtr<ICoreWebView2Controller> Controller;
    ComPtr<ICoreWebView2> WebView;
    std::function<void(const core::Json&)> OnMessage;
    std::function<void()> OnTick;
    bool IsPageLoaded = false;
    bool IsPageDrawn = false;
    ULONGLONG OpenedAtMs = 0;

    static LRESULT CALLBACK HandleWindowMessage(HWND Window, UINT Message, WPARAM WideParameter, LPARAM LongParameter) {
        // NOLINTBEGIN(performance-no-int-to-ptr): window messages carry pointers in integers.
        auto* Self = reinterpret_cast<ImplState*>(GetWindowLongPtrW(Window, GWLP_USERDATA));
        switch (Message) {
            case WM_NCCREATE: {
                const auto* Creation = reinterpret_cast<const CREATESTRUCTW*>(LongParameter);
                SetWindowLongPtrW(Window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Creation->lpCreateParams));
                break;
            }
            case WM_SIZE:
                if (Self != nullptr && Self->Controller != nullptr) {
                    // A hidden page stops its animations and video.
                    Self->Controller->put_IsVisible(WideParameter == SIZE_MINIMIZED ? FALSE : TRUE);
                    Self->FitPage();
                }
                return 0;
            case WM_SETFOCUS:
                if (Self != nullptr && Self->Controller != nullptr) {
                    Self->Controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
                }
                return 0;
            case WM_DPICHANGED: {
                const auto* Suggested = reinterpret_cast<const RECT*>(LongParameter);
                SetWindowPos(
                    Window,
                    nullptr,
                    Suggested->left,
                    Suggested->top,
                    Suggested->right - Suggested->left,
                    Suggested->bottom - Suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE
                );
                return 0;
            }
            case WM_PAINT:
                PaintOpeningText(Window);
                return 0;
            case WM_TIMER:
                if (Self->IsPageLoaded) {
                    Self->OnTick();
                }
                if (!Self->IsPageDrawn && GetTickCount64() - Self->OpenedAtMs > PageDeadlineMs) {
                    Self->FailToOpen(L"draw", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
                }
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                break;
        }
        // NOLINTEND(performance-no-int-to-ptr)
        return DefWindowProcW(Window, Message, WideParameter, LongParameter);
    }

    // What the window shows until the page covers it.
    static void PaintOpeningText(HWND Window) {
        PAINTSTRUCT Paint{};
        HDC Canvas = BeginPaint(Window, &Paint);
        RECT Area{};
        GetClientRect(Window, &Area);
        HFONT Font = CreateFontW(
            -Area.bottom / 36,
            0,
            0,
            0,
            FW_NORMAL,
            FALSE,
            FALSE,
            FALSE,
            DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,
            DEFAULT_PITCH,
            L"Malgun Gothic"
        );
        HGDIOBJ Previous = SelectObject(Canvas, Font);
        SetBkMode(Canvas, TRANSPARENT);
        SetTextColor(Canvas, OpeningTextColor);
        DrawTextW(Canvas, L"프라나 엔진을 여는 중입니다", -1, &Area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(Canvas, Previous);
        DeleteObject(Font);
        EndPaint(Window, &Paint);
    }

    [[nodiscard]] bool CreateWindowOnScreen() {
        WNDCLASSEXW Class{};
        Class.cbSize = sizeof(Class);
        Class.lpfnWndProc = HandleWindowMessage;
        Class.hInstance = GetModuleHandleW(nullptr);
        Class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        Class.hIcon = LoadIconW(Class.hInstance, MAKEINTRESOURCEW(AppIconResource));
        Class.hbrBackground = CreateSolidBrush(BackgroundColor);
        Class.lpszClassName = WindowClassName;
        RegisterClassExW(&Class);

        RECT Desktop{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &Desktop, 0);
        const f64 DesktopWidth = Desktop.right - Desktop.left;
        const f64 DesktopHeight = Desktop.bottom - Desktop.top;
        // On a small screen the whole page shrinks, keeping its shape.
        const f64 Scale =
            std::min({GetDpiForSystem() / 96.0, DesktopWidth * 0.96 / PageWidth, DesktopHeight * 0.96 / PageHeight});
        const i32 Width = static_cast<i32>(std::lround(PageWidth * Scale));
        const i32 Height = static_cast<i32>(std::lround(PageHeight * Scale));
        Window = CreateWindowExW(
            WS_EX_APPWINDOW,
            WindowClassName,
            L"프라나 엔진",
            WindowStyle,
            Desktop.left + static_cast<i32>((DesktopWidth - Width) / 2.0),
            Desktop.top + static_cast<i32>((DesktopHeight - Height) / 2.0),
            Width,
            Height,
            nullptr,
            nullptr,
            Class.hInstance,
            this
        );
        if (Window == nullptr) {
            return false;
        }
        // Windows 11 rounds the corners; Windows 10 refuses, which leaves them square.
        const DWM_WINDOW_CORNER_PREFERENCE Corners = DWMWCP_ROUND;
        DwmSetWindowAttribute(Window, DWMWA_WINDOW_CORNER_PREFERENCE, &Corners, sizeof(Corners));
        const MARGINS Shadow{.cxLeftWidth = 0, .cxRightWidth = 0, .cyTopHeight = 0, .cyBottomHeight = 1};
        DwmExtendFrameIntoClientArea(Window, &Shadow);
        // Before WebView2 starts: in a window that is hidden then, its page stays invisible for good.
        ShowWindow(Window, SW_SHOW);
        SetForegroundWindow(Window);
        UpdateWindow(Window);
        return true;
    }

    // Always shows PageWidth x PageHeight, whatever the window's size and display scale are.
    void FitPage() {
        RECT Bounds{};
        GetClientRect(Window, &Bounds);
        if (Bounds.right == 0) {
            return;
        }
        Controller->put_Bounds(Bounds);
        const f64 WindowScale = GetDpiForWindow(Window) / 96.0;
        Controller->put_ZoomFactor(Bounds.right / (PageWidth * WindowScale));
    }

    void FailToOpen(std::wstring_view Step, HRESULT Status) {
        // The message box runs the timer too.
        KillTimer(Window, TickTimer);
        MessageBoxW(
            Window,
            std::format(
                L"런처 화면을 열지 못했습니다. PC를 다시 시작한 뒤 실행해 주세요.\n"
                L"그래도 같으면 이 창을 찍어 보내 주세요. ({} {:#010x})",
                Step,
                static_cast<u32>(Status)
            )
                .c_str(),
            L"프라나 엔진",
            MB_ICONERROR
        );
        DestroyWindow(Window);
    }

    void ServePage(ICoreWebView2WebResourceRequestedEventArgs* Event) {
        ComPtr<ICoreWebView2WebResourceRequest> Request;
        LPWSTR Address = nullptr;
        if (FAILED(Event->get_Request(&Request)) || FAILED(Request->get_Uri(&Address))) {
            return;
        }
        std::wstring Name(Address);
        CoTaskMemFree(Address);
        Name.erase(0, PageOrigin.size());
        ComPtr<IStream> Stream;
        if (const std::optional<PageFile> File = FindPageFile(Name)) {
            Stream.Attach(SHCreateMemStream(File->Bytes, File->Size));
        }
        ComPtr<ICoreWebView2WebResourceResponse> Response;
        const bool IsFound = Stream != nullptr;
        if (SUCCEEDED(Environment->CreateWebResourceResponse(
                Stream.Get(),
                IsFound ? 200 : 404,
                IsFound ? L"OK" : L"Not Found",
                IsFound ? GetContentType(Name) : L"",
                &Response
            ))) {
            Event->put_Response(Response.Get());
        }
    }

    void ConfigureWebView() {
        ComPtr<ICoreWebView2Settings> Settings;
        if (SUCCEEDED(WebView->get_Settings(&Settings))) {
            Settings->put_AreDefaultContextMenusEnabled(FALSE);
            Settings->put_AreDevToolsEnabled(FALSE);
            Settings->put_IsStatusBarEnabled(FALSE);
            Settings->put_IsZoomControlEnabled(FALSE);
            ComPtr<ICoreWebView2Settings9> DragSettings;
            if (SUCCEEDED(Settings->QueryInterface(
                    IID_ICoreWebView2Settings9,
                    reinterpret_cast<void**>(DragSettings.GetAddressOf())
                ))) {
                // Lets the page's `app-region: drag` areas move the window.
                DragSettings->put_IsNonClientRegionSupportEnabled(TRUE);
            }
        }
        ComPtr<ICoreWebView2Controller2> Background;
        if (SUCCEEDED(Controller->QueryInterface(
                IID_ICoreWebView2Controller2,
                reinterpret_cast<void**>(Background.GetAddressOf())
            ))) {
            Background->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{.A = 255, .R = 23, .G = 24, .B = 28});
        }
    }

    void ListenToPage() {
        EventRegistrationToken Token{};
        WebView->AddWebResourceRequestedFilter(
            (std::wstring(PageOrigin) + L"*").c_str(),
            COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL
        );
        WebView->add_WebResourceRequested(
            MakeCallback<
                ICoreWebView2WebResourceRequestedEventHandler,
                ICoreWebView2*,
                ICoreWebView2WebResourceRequestedEventArgs*>(
                [this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* Event) -> HRESULT {
                    ServePage(Event);
                    return S_OK;
                }
            ).Get(),
            &Token
        );
        WebView->add_WebMessageReceived(
            MakeCallback<
                ICoreWebView2WebMessageReceivedEventHandler,
                ICoreWebView2*,
                ICoreWebView2WebMessageReceivedEventArgs*>(
                [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* Event) -> HRESULT {
                    LPWSTR Text = nullptr;
                    if (SUCCEEDED(Event->get_WebMessageAsJson(&Text))) {
                        if (const core::Result<core::Json> Message = core::Json::Parse(ToUtf8(Text))) {
                            OnMessage(*Message);
                        }
                        CoTaskMemFree(Text);
                    }
                    return S_OK;
                }
            ).Get(),
            &Token
        );
        WebView->add_NavigationCompleted(
            MakeCallback<
                ICoreWebView2NavigationCompletedEventHandler,
                ICoreWebView2*,
                ICoreWebView2NavigationCompletedEventArgs*>(
                [this](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                    IsPageLoaded = true;
                    OnTick();
                    if (GetFocus() == Window) {
                        Controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
                    }
                    return S_OK;
                }
            ).Get(),
            &Token
        );
        WebView->add_ProcessFailed(
            MakeCallback<ICoreWebView2ProcessFailedEventHandler, ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*>(
                [this](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* Event) -> HRESULT {
                    COREWEBVIEW2_PROCESS_FAILED_KIND Kind{};
                    Event->get_ProcessFailedKind(&Kind);
                    // WebView2 restarts its other processes by itself.
                    if (Kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED ||
                        Kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) {
                        FailToOpen(L"process", E_ABORT);
                    }
                    return S_OK;
                }
            ).Get(),
            &Token
        );
    }

    HRESULT StartPage(HRESULT Status, ICoreWebView2Controller* Created) {
        if (FAILED(Status) || Created == nullptr) {
            FailToOpen(L"controller", Status);
            return S_OK;
        }
        Controller = Created;
        Controller->get_CoreWebView2(&WebView);
        ConfigureWebView();
        ListenToPage();
        FitPage();
        WebView->Navigate((std::wstring(PageOrigin) + L"index.html").c_str());
        return S_OK;
    }

    HRESULT CreateWebView(HRESULT Status, ICoreWebView2Environment* Created) {
        if (FAILED(Status) || Created == nullptr) {
            FailToOpen(L"environment", Status);
            return S_OK;
        }
        Environment = Created;
        return Environment->CreateCoreWebView2Controller(
            Window,
            MakeCallback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller*>(
                [this](HRESULT Result, ICoreWebView2Controller* NewController) {
                    return StartPage(Result, NewController);
                }
            ).Get()
        );
    }
};

LauncherWindow::LauncherWindow()
    : Impl(std::make_unique<ImplState>()) {}

LauncherWindow::~LauncherWindow() = default;

core::Result<void> LauncherWindow::Open(
    std::function<void(const core::Json&)> OnMessage,
    std::function<void()> OnTick
) {
    LPWSTR BrowserVersion = nullptr;
    const HRESULT HasBrowser = GetAvailableCoreWebView2BrowserVersionString(nullptr, &BrowserVersion);
    CoTaskMemFree(BrowserVersion);
    if (FAILED(HasBrowser)) {
        return core::Fail(core::ErrorCode::NotFound, "this PC has no WebView2 runtime");
    }
    Impl->OnMessage = std::move(OnMessage);
    Impl->OnTick = std::move(OnTick);
    if (!Impl->CreateWindowOnScreen()) {
        return core::Fail(core::ErrorCode::Internal, std::format("CreateWindowEx failed (error {})", GetLastError()));
    }
    const auto Options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    Options->put_AdditionalBrowserArguments(BrowserArguments);
    const HRESULT Started = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        GetLauncherDataFolder().c_str(),
        Options.Get(),
        MakeCallback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment*>(
            [this](HRESULT Result, ICoreWebView2Environment* Created) {
                return Impl->CreateWebView(Result, Created);
            }
        ).Get()
    );
    if (FAILED(Started)) {
        return core::Fail(core::ErrorCode::Internal, "WebView2 did not start: " + DescribeStatus(Started));
    }
    Impl->OpenedAtMs = GetTickCount64();
    SetTimer(Impl->Window, TickTimer, TickMs, nullptr);
    return {};
}

void LauncherWindow::SendToPage(const core::Json& Message) {
    if (Impl->WebView != nullptr) {
        Impl->WebView->PostWebMessageAsJson(ToWide(core::ToCompactJsonText(Message)).c_str());
    }
}

void LauncherWindow::ConfirmPageDrawn() {
    Impl->IsPageDrawn = true;
}

void LauncherWindow::Minimize() {
    ShowWindow(Impl->Window, SW_MINIMIZE);
}

void LauncherWindow::Close() {
    if (Impl->Controller != nullptr) {
        Impl->Controller->Close();
    }
    DestroyWindow(Impl->Window);
}

HWND LauncherWindow::GetHandle() const noexcept {
    return Impl->Window;
}

void LauncherWindow::RunUntilClosed() {
    MSG Message{};
    while (GetMessageW(&Message, nullptr, 0, 0) > 0) {
        TranslateMessage(&Message);
        DispatchMessageW(&Message);
    }
}

bool LauncherWindow::FocusOpenLauncher() {
    HWND Open = FindWindowW(WindowClassName, nullptr);
    if (Open == nullptr) {
        return false;
    }
    ShowWindow(Open, SW_RESTORE);
    SetForegroundWindow(Open);
    return true;
}

}  // namespace plana::launcher
