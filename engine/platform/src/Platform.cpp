#include "plana/platform/Platform.h"

#include <cstdio>
#include <deque>
#include <mutex>
#include <nlohmann/json.hpp>

#include "plana/core/Log.h"

#if !defined(PLANA_HEADLESS_ONLY)
#include <SDL3/SDL.h>
#endif

namespace plana::platform {

struct Platform::ImplState {
    PlatformConfig Config{};
    bool Initialized = false;
    bool QuitRequested = false;
    u32 Width = 0;
    u32 Height = 0;
    u64 LastPolledTick = 0;
    u64 CurrentDownMask = 0;
    u64 PrevDownMask = 0;
    core::Vec2 PointerPos{0.0f, 0.0f};

    mutable std::mutex InjectedMutex;
    std::deque<InputFrame> InjectedFrames;

    Platform::NativeEventCallback EventCallback = nullptr;
    void* EventCallbackUserData = nullptr;

#if !defined(PLANA_HEADLESS_ONLY)
    SDL_Window* SdlWindow = nullptr;
    bool SdlInitialized = false;
#endif
};

Platform::Platform() : Impl(std::make_unique<ImplState>()) {}

Platform::~Platform() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][Platform] Exception during destructor Shutdown\n", stderr);
    }
}

bool Platform::Initialize(const PlatformConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }

    Impl->Config = Config;
    Impl->QuitRequested = false;
    Impl->LastPolledTick = 0;
    Impl->CurrentDownMask = 0;
    Impl->PrevDownMask = 0;
    Impl->PointerPos = core::Vec2{0.0f, 0.0f};
    {
        std::scoped_lock Lock(Impl->InjectedMutex);
        Impl->InjectedFrames.clear();
    }

    if (Config.Mode == PlatformMode::Headless) {
        Impl->Width = Config.Window.Width;
        Impl->Height = Config.Window.Height;
        Impl->Initialized = true;
        PLANA_LOG_INFO("Platform", "Initialized Headless platform ({}x{} virtual)", Impl->Width,
                       Impl->Height);
        return true;
    }

#if defined(PLANA_HEADLESS_ONLY)
    PLANA_LOG_ERROR("Platform",
                    "Window mode requested, but binary was built with PLANA_HEADLESS_ONLY=ON");
    return false;
#else
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        PLANA_LOG_ERROR("Platform", "SDL_Init failed: {}", SDL_GetError());
        return false;
    }
    Impl->SdlInitialized = true;

    SDL_WindowFlags Flags = 0;
    if (Config.Window.Resizable) {
        Flags |= SDL_WINDOW_RESIZABLE;
    }
    if (Config.Window.Hidden) {
        Flags |= SDL_WINDOW_HIDDEN;
    }
    if (Config.Window.VulkanSurface) {
        Flags |= SDL_WINDOW_VULKAN;
    }

    Impl->SdlWindow =
        SDL_CreateWindow(Config.Window.Title.c_str(), static_cast<int>(Config.Window.Width),
                         static_cast<int>(Config.Window.Height), Flags);
    if (Impl->SdlWindow == nullptr) {
        PLANA_LOG_ERROR("Platform", "SDL_CreateWindow failed: {}", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
        Impl->SdlInitialized = false;
        return false;
    }

    int ActualWidth = 0;
    int ActualHeight = 0;
    SDL_GetWindowSizeInPixels(Impl->SdlWindow, &ActualWidth, &ActualHeight);
    const SDL_WindowFlags CurFlags = SDL_GetWindowFlags(Impl->SdlWindow);
    if ((CurFlags & SDL_WINDOW_MINIMIZED) != 0) {
        Impl->Width = 0;
        Impl->Height = 0;
    } else {
        Impl->Width = ActualWidth > 0 ? static_cast<u32>(ActualWidth) : Config.Window.Width;
        Impl->Height = ActualHeight > 0 ? static_cast<u32>(ActualHeight) : Config.Window.Height;
    }
    Impl->Initialized = true;

    PLANA_LOG_INFO("Platform", "Initialized SDL3 Window '{}' ({}x{})", Config.Window.Title,
                   Impl->Width, Impl->Height);
    return true;
#endif
}

void Platform::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow != nullptr) {
        SDL_DestroyWindow(Impl->SdlWindow);
        Impl->SdlWindow = nullptr;
    }
    if (Impl->SdlInitialized) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
        Impl->SdlInitialized = false;
    }
#endif

    {
        std::scoped_lock Lock(Impl->InjectedMutex);
        Impl->InjectedFrames.clear();
    }
    Impl->Initialized = false;
}

bool Platform::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

PlatformMode Platform::GetMode() const noexcept {
    return Impl ? Impl->Config.Mode : PlatformMode::Headless;
}

InputFrame Platform::PollEvents(u64 Tick, f32 DeltaSeconds) {
    Impl->LastPolledTick = Tick;

    // 1. Check queued synthetic input first (deterministic tests / AI agent / replay).
    {
        std::scoped_lock Lock(Impl->InjectedMutex);
        if (!Impl->InjectedFrames.empty()) {
            InputFrame Injected = Impl->InjectedFrames.front();
            Impl->InjectedFrames.pop_front();
            Injected.Tick = Tick;
            Injected.DeltaSeconds = DeltaSeconds;
            Injected.ComputeTransitions(Impl->PrevDownMask);
            Impl->PrevDownMask = Injected.DownMask;
            Impl->CurrentDownMask = Injected.DownMask;
            if (glm::dot(Injected.MoveAxis, Injected.MoveAxis) < 1e-8f) {
                const f32 MoveX = (Injected.IsDown(InputButton::MoveRight) ? 1.0f : 0.0f) -
                                  (Injected.IsDown(InputButton::MoveLeft) ? 1.0f : 0.0f);
                const f32 MoveY = (Injected.IsDown(InputButton::MoveForward) ? 1.0f : 0.0f) -
                                  (Injected.IsDown(InputButton::MoveBackward) ? 1.0f : 0.0f);
                Injected.MoveAxis = core::Vec2{MoveX, MoveY};
                if (glm::length(Injected.MoveAxis) > 1.0f) {
                    Injected.MoveAxis = glm::normalize(Injected.MoveAxis);
                }
                if (Injected.Throttle == 0.0f && Injected.IsDown(InputButton::MoveForward)) {
                    Injected.Throttle = 1.0f;
                }
                if (Injected.Brake == 0.0f && Injected.IsDown(InputButton::MoveBackward)) {
                    Injected.Brake = 1.0f;
                }
                if (Injected.Steer == 0.0f) {
                    Injected.Steer = MoveX;
                }
            }
            if (Injected.QuitRequested) {
                Impl->QuitRequested = true;
            }
            return Injected;
        }
    }

    InputFrame Frame{};
    Frame.Tick = Tick;
    Frame.DeltaSeconds = DeltaSeconds;

#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->Config.Mode == PlatformMode::Window && Impl->SdlWindow != nullptr) {
        SDL_Event Event{};
        while (SDL_PollEvent(&Event)) {
            if (Impl->EventCallback != nullptr) {
                Impl->EventCallback(&Event, Impl->EventCallbackUserData);
            }
            switch (Event.type) {
                case SDL_EVENT_QUIT:
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                    Impl->QuitRequested = true;
                    break;

                case SDL_EVENT_WINDOW_MINIMIZED:
                    Impl->Width = 0;
                    Impl->Height = 0;
                    Impl->CurrentDownMask = 0;
                    (void)SDL_CaptureMouse(false);
                    break;

                case SDL_EVENT_WINDOW_RESTORED:
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
                    int PixW = 0;
                    int PixH = 0;
                    SDL_GetWindowSizeInPixels(Impl->SdlWindow, &PixW, &PixH);
                    Impl->Width = PixW > 0 ? static_cast<u32>(PixW) : 0u;
                    Impl->Height = PixH > 0 ? static_cast<u32>(PixH) : 0u;
                    break;
                }

                case SDL_EVENT_WINDOW_FOCUS_LOST:
                    Impl->CurrentDownMask = 0;
                    (void)SDL_CaptureMouse(false);
                    break;

                case SDL_EVENT_KEY_DOWN:
                case SDL_EVENT_KEY_UP: {
                    const bool Down = (Event.type == SDL_EVENT_KEY_DOWN);
                    auto UpdateBtn = [&](InputButton Button) {
                        if (Down) {
                            Impl->CurrentDownMask |= ButtonBit(Button);
                        } else {
                            Impl->CurrentDownMask &= ~ButtonBit(Button);
                        }
                    };
                    switch (Event.key.scancode) {
                        case SDL_SCANCODE_W:
                            UpdateBtn(InputButton::MoveForward);
                            break;
                        case SDL_SCANCODE_S:
                            UpdateBtn(InputButton::MoveBackward);
                            break;
                        case SDL_SCANCODE_A:
                            UpdateBtn(InputButton::MoveLeft);
                            break;
                        case SDL_SCANCODE_D:
                            UpdateBtn(InputButton::MoveRight);
                            break;
                        case SDL_SCANCODE_SPACE:
                            UpdateBtn(InputButton::Jump);
                            break;
                        case SDL_SCANCODE_LSHIFT:
                            UpdateBtn(InputButton::Sprint);
                            break;
                        case SDL_SCANCODE_LCTRL:
                            UpdateBtn(InputButton::Crouch);
                            break;
                        case SDL_SCANCODE_E:
                            UpdateBtn(InputButton::Interact);
                            break;
                        case SDL_SCANCODE_ESCAPE:
                            UpdateBtn(InputButton::Pause);
                            break;
                        default:
                            break;
                    }
                    break;
                }

                case SDL_EVENT_MOUSE_MOTION:
                    Impl->PointerPos = core::Vec2{Event.motion.x, Event.motion.y};
                    Frame.LookDelta.x += Event.motion.xrel;
                    Frame.LookDelta.y += Event.motion.yrel;
                    break;

                case SDL_EVENT_MOUSE_WHEEL:
                    Frame.ScrollDelta += Event.wheel.y;
                    break;

                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                case SDL_EVENT_MOUSE_BUTTON_UP: {
                    const bool Down = (Event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
                    auto UpdateBtn = [&](InputButton Button) {
                        if (Down) {
                            Impl->CurrentDownMask |= ButtonBit(Button);
                        } else {
                            Impl->CurrentDownMask &= ~ButtonBit(Button);
                        }
                    };
                    if (Event.button.button == SDL_BUTTON_LEFT) {
                        UpdateBtn(InputButton::PrimaryAction);
                    } else if (Event.button.button == SDL_BUTTON_RIGHT) {
                        UpdateBtn(InputButton::SecondaryAction);
                    }
                    const u64 MouseHeldMask = ButtonBit(InputButton::PrimaryAction) |
                                              ButtonBit(InputButton::SecondaryAction);
                    (void)SDL_CaptureMouse((Impl->CurrentDownMask & MouseHeldMask) != 0);
                    break;
                }

                default:
                    break;
            }
        }
    }
#endif

    Frame.DownMask = Impl->CurrentDownMask;
    Frame.ComputeTransitions(Impl->PrevDownMask);
    Impl->PrevDownMask = Frame.DownMask;
    Frame.PointerPos = Impl->PointerPos;

    const f32 MoveX = (Frame.IsDown(InputButton::MoveRight) ? 1.0f : 0.0f) -
                      (Frame.IsDown(InputButton::MoveLeft) ? 1.0f : 0.0f);
    const f32 MoveY = (Frame.IsDown(InputButton::MoveForward) ? 1.0f : 0.0f) -
                      (Frame.IsDown(InputButton::MoveBackward) ? 1.0f : 0.0f);
    Frame.MoveAxis = core::Vec2{MoveX, MoveY};
    if (glm::length(Frame.MoveAxis) > 1.0f) {
        Frame.MoveAxis = glm::normalize(Frame.MoveAxis);
    }

    Frame.Throttle = Frame.IsDown(InputButton::MoveForward) ? 1.0f : 0.0f;
    Frame.Brake = Frame.IsDown(InputButton::MoveBackward) ? 1.0f : 0.0f;
    Frame.Steer = MoveX;
    Frame.QuitRequested = Impl->QuitRequested;

    return Frame;
}

void Platform::InjectInput(const InputFrame& Frame) {
    std::scoped_lock Lock(Impl->InjectedMutex);
    Impl->InjectedFrames.push_back(Frame);
}

void Platform::RequestQuit() noexcept {
    Impl->QuitRequested = true;
}

bool Platform::ShouldQuit() const noexcept {
    return Impl && Impl->QuitRequested;
}

u32 Platform::GetWindowWidth() const noexcept {
    return Impl ? Impl->Width : 0u;
}

u32 Platform::GetWindowHeight() const noexcept {
    return Impl ? Impl->Height : 0u;
}

void* Platform::GetNativeWindowHandle() const noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    return Impl ? Impl->SdlWindow : nullptr;
#else
    return nullptr;
#endif
}

void Platform::SetNativeEventCallback(NativeEventCallback Callback, void* UserData) noexcept {
    if (Impl) {
        Impl->EventCallback = Callback;
        Impl->EventCallbackUserData = UserData;
    }
}

nlohmann::json Platform::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::platform::Platform"},
        {"initialized", Impl->Initialized},
        {"mode", Impl->Config.Mode == PlatformMode::Headless ? "Headless" : "Window"},
        {"window_build_supported", IsWindowBuildSupported()},
        {"width", Impl->Width},
        {"height", Impl->Height},
        {"last_polled_tick", Impl->LastPolledTick},
        {"quit_requested", Impl->QuitRequested},
    };
}

}  // namespace plana::platform
