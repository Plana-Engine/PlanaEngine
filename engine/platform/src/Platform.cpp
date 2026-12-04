#include "plana/platform/Platform.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string_view>
#include <vector>

#include "plana/core/Log.h"

#if !defined(PLANA_HEADLESS_ONLY)
#include <SDL3/SDL.h>
#endif

namespace plana::platform {

namespace {

// Only the SDL3 event path sets key bits; keeping it out of headless builds avoids an unused-function error.
#if !defined(PLANA_HEADLESS_ONLY)
constexpr void SetKeyBit(std::array<u64, KeyBitWordCount>& Mask, KeyCode Key, bool Down) noexcept {
    const auto BitIndex = static_cast<usize>(Key);
    if (BitIndex >= static_cast<usize>(KeyCode::Count)) {
        return;
    }
    const u64 Bit = 1ULL << (BitIndex % 64u);
    if (Down) {
        Mask[BitIndex / 64u] |= Bit;
    } else {
        Mask[BitIndex / 64u] &= ~Bit;
    }
}

[[nodiscard]] KeyCode MapSdlScancodeToKeyCode(SDL_Scancode Scancode) noexcept {
    switch (Scancode) {
        case SDL_SCANCODE_A:
            return KeyCode::KeyA;
        case SDL_SCANCODE_B:
            return KeyCode::KeyB;
        case SDL_SCANCODE_C:
            return KeyCode::KeyC;
        case SDL_SCANCODE_D:
            return KeyCode::KeyD;
        case SDL_SCANCODE_E:
            return KeyCode::KeyE;
        case SDL_SCANCODE_F:
            return KeyCode::KeyF;
        case SDL_SCANCODE_G:
            return KeyCode::KeyG;
        case SDL_SCANCODE_H:
            return KeyCode::KeyH;
        case SDL_SCANCODE_I:
            return KeyCode::KeyI;
        case SDL_SCANCODE_J:
            return KeyCode::KeyJ;
        case SDL_SCANCODE_K:
            return KeyCode::KeyK;
        case SDL_SCANCODE_L:
            return KeyCode::KeyL;
        case SDL_SCANCODE_M:
            return KeyCode::KeyM;
        case SDL_SCANCODE_N:
            return KeyCode::KeyN;
        case SDL_SCANCODE_O:
            return KeyCode::KeyO;
        case SDL_SCANCODE_P:
            return KeyCode::KeyP;
        case SDL_SCANCODE_Q:
            return KeyCode::KeyQ;
        case SDL_SCANCODE_R:
            return KeyCode::KeyR;
        case SDL_SCANCODE_S:
            return KeyCode::KeyS;
        case SDL_SCANCODE_T:
            return KeyCode::KeyT;
        case SDL_SCANCODE_U:
            return KeyCode::KeyU;
        case SDL_SCANCODE_V:
            return KeyCode::KeyV;
        case SDL_SCANCODE_W:
            return KeyCode::KeyW;
        case SDL_SCANCODE_X:
            return KeyCode::KeyX;
        case SDL_SCANCODE_Y:
            return KeyCode::KeyY;
        case SDL_SCANCODE_Z:
            return KeyCode::KeyZ;
        case SDL_SCANCODE_0:
            return KeyCode::Digit0;
        case SDL_SCANCODE_1:
            return KeyCode::Digit1;
        case SDL_SCANCODE_2:
            return KeyCode::Digit2;
        case SDL_SCANCODE_3:
            return KeyCode::Digit3;
        case SDL_SCANCODE_4:
            return KeyCode::Digit4;
        case SDL_SCANCODE_5:
            return KeyCode::Digit5;
        case SDL_SCANCODE_6:
            return KeyCode::Digit6;
        case SDL_SCANCODE_7:
            return KeyCode::Digit7;
        case SDL_SCANCODE_8:
            return KeyCode::Digit8;
        case SDL_SCANCODE_9:
            return KeyCode::Digit9;
        case SDL_SCANCODE_F1:
            return KeyCode::F1;
        case SDL_SCANCODE_F2:
            return KeyCode::F2;
        case SDL_SCANCODE_F3:
            return KeyCode::F3;
        case SDL_SCANCODE_F4:
            return KeyCode::F4;
        case SDL_SCANCODE_F5:
            return KeyCode::F5;
        case SDL_SCANCODE_F6:
            return KeyCode::F6;
        case SDL_SCANCODE_F7:
            return KeyCode::F7;
        case SDL_SCANCODE_F8:
            return KeyCode::F8;
        case SDL_SCANCODE_F9:
            return KeyCode::F9;
        case SDL_SCANCODE_F10:
            return KeyCode::F10;
        case SDL_SCANCODE_F11:
            return KeyCode::F11;
        case SDL_SCANCODE_F12:
            return KeyCode::F12;
        case SDL_SCANCODE_SPACE:
            return KeyCode::Space;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
            return KeyCode::Enter;
        case SDL_SCANCODE_ESCAPE:
            return KeyCode::Escape;
        case SDL_SCANCODE_BACKSPACE:
            return KeyCode::Backspace;
        case SDL_SCANCODE_TAB:
            return KeyCode::Tab;
        case SDL_SCANCODE_LSHIFT:
            return KeyCode::LeftShift;
        case SDL_SCANCODE_RSHIFT:
            return KeyCode::RightShift;
        case SDL_SCANCODE_LCTRL:
            return KeyCode::LeftControl;
        case SDL_SCANCODE_RCTRL:
            return KeyCode::RightControl;
        case SDL_SCANCODE_LALT:
            return KeyCode::LeftAlt;
        case SDL_SCANCODE_RALT:
            return KeyCode::RightAlt;
        case SDL_SCANCODE_UP:
            return KeyCode::Up;
        case SDL_SCANCODE_DOWN:
            return KeyCode::Down;
        case SDL_SCANCODE_LEFT:
            return KeyCode::Left;
        case SDL_SCANCODE_RIGHT:
            return KeyCode::Right;
        case SDL_SCANCODE_HOME:
            return KeyCode::Home;
        case SDL_SCANCODE_END:
            return KeyCode::End;
        case SDL_SCANCODE_PAGEUP:
            return KeyCode::PageUp;
        case SDL_SCANCODE_PAGEDOWN:
            return KeyCode::PageDown;
        case SDL_SCANCODE_INSERT:
            return KeyCode::Insert;
        case SDL_SCANCODE_DELETE:
            return KeyCode::Delete;
        case SDL_SCANCODE_CAPSLOCK:
            return KeyCode::CapsLock;
        case SDL_SCANCODE_MINUS:
            return KeyCode::Minus;
        case SDL_SCANCODE_EQUALS:
            return KeyCode::Equals;
        case SDL_SCANCODE_LEFTBRACKET:
            return KeyCode::LeftBracket;
        case SDL_SCANCODE_RIGHTBRACKET:
            return KeyCode::RightBracket;
        case SDL_SCANCODE_BACKSLASH:
            return KeyCode::Backslash;
        case SDL_SCANCODE_SEMICOLON:
            return KeyCode::Semicolon;
        case SDL_SCANCODE_APOSTROPHE:
            return KeyCode::Apostrophe;
        case SDL_SCANCODE_GRAVE:
            return KeyCode::Grave;
        case SDL_SCANCODE_COMMA:
            return KeyCode::Comma;
        case SDL_SCANCODE_PERIOD:
            return KeyCode::Period;
        case SDL_SCANCODE_SLASH:
            return KeyCode::Slash;
        case SDL_SCANCODE_KP_0:
            return KeyCode::Numpad0;
        case SDL_SCANCODE_KP_1:
            return KeyCode::Numpad1;
        case SDL_SCANCODE_KP_2:
            return KeyCode::Numpad2;
        case SDL_SCANCODE_KP_3:
            return KeyCode::Numpad3;
        case SDL_SCANCODE_KP_4:
            return KeyCode::Numpad4;
        case SDL_SCANCODE_KP_5:
            return KeyCode::Numpad5;
        case SDL_SCANCODE_KP_6:
            return KeyCode::Numpad6;
        case SDL_SCANCODE_KP_7:
            return KeyCode::Numpad7;
        case SDL_SCANCODE_KP_8:
            return KeyCode::Numpad8;
        case SDL_SCANCODE_KP_9:
            return KeyCode::Numpad9;
        default:
            return KeyCode::Count;
    }
}
#endif

}  // namespace

struct Platform::ImplState {
    PlatformConfig Config{};
    bool Initialized = false;
    bool QuitRequested = false;
    bool ScreenshotKeyPressed = false;
    bool MouseLocked = false;
    u32 Width = 0;
    u32 Height = 0;
    u64 LastPolledTick = 0;
    u64 KeyboardMouseDownMask = 0;
    u64 GamepadDownMask = 0;
    u64 CurrentDownMask = 0;
    u64 PreviousDownMask = 0;
    std::array<u64, KeyBitWordCount> KeyboardMouseKeysDownMask{};
    std::array<u64, KeyBitWordCount> GamepadKeysDownMask{};
    std::array<u64, KeyBitWordCount> CurrentKeysDownMask{};
    std::array<u64, KeyBitWordCount> PreviousKeysDownMask{};
    core::Vec2 PointerPosition{0.0f, 0.0f};

    mutable std::mutex InjectedMutex;
    std::deque<InputFrame> InjectedFrames;

    Platform::NativeEventCallback EventCallback = nullptr;
    void* EventCallbackUserData = nullptr;

#if !defined(PLANA_HEADLESS_ONLY)
    SDL_Window* SdlWindow = nullptr;
    SDL_Gamepad* ActiveGamepad = nullptr;
    SDL_JoystickID ActiveGamepadId = 0;
    bool SdlInitialized = false;
    bool SdlGamepadInitialized = false;

    void TryOpenFirstAvailableGamepad() {
        if (!SdlGamepadInitialized || ActiveGamepad != nullptr) {
            return;
        }
        int Count = 0;
        SDL_JoystickID* Pads = SDL_GetGamepads(&Count);
        if (Pads != nullptr) {
            for (int Index = 0; Index < Count; ++Index) {
                SDL_Gamepad* Opened = SDL_OpenGamepad(Pads[Index]);
                if (Opened != nullptr) {
                    ActiveGamepad = Opened;
                    ActiveGamepadId = Pads[Index];
                    const char* GamepadName = SDL_GetGamepadName(Opened);
                    PLANA_LOG_INFO(
                        "Platform",
                        "Connected SDL3 Gamepad '{}'",
                        GamepadName != nullptr ? GamepadName : "Gamepad"
                    );
                    break;
                }
            }
            SDL_free(Pads);
        }
    }

    void CloseActiveGamepad() noexcept {
        if (ActiveGamepad != nullptr) {
            SDL_CloseGamepad(ActiveGamepad);
            ActiveGamepad = nullptr;
            ActiveGamepadId = 0;
            GamepadDownMask = 0;
            GamepadKeysDownMask = {};
        }
    }
#endif
};

Platform::Platform()
    : Impl(std::make_unique<ImplState>()) {}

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
    Impl->KeyboardMouseDownMask = 0;
    Impl->GamepadDownMask = 0;
    Impl->CurrentDownMask = 0;
    Impl->PreviousDownMask = 0;
    Impl->KeyboardMouseKeysDownMask = {};
    Impl->GamepadKeysDownMask = {};
    Impl->CurrentKeysDownMask = {};
    Impl->PreviousKeysDownMask = {};
    Impl->PointerPosition = core::Vec2{0.0f, 0.0f};
    {
        std::scoped_lock Lock(Impl->InjectedMutex);
        Impl->InjectedFrames.clear();
    }

    if (Config.Mode == PlatformMode::Headless) {
        Impl->Width = Config.Window.Width;
        Impl->Height = Config.Window.Height;
        Impl->Initialized = true;
        PLANA_LOG_INFO("Platform", "Initialized Headless platform ({}x{} virtual)", Impl->Width, Impl->Height);
        return true;
    }

#if defined(PLANA_HEADLESS_ONLY)
    PLANA_LOG_ERROR("Platform", "Window mode requested, but binary was built with PLANA_HEADLESS_ONLY=ON");
    return false;
#else
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        PLANA_LOG_ERROR("Platform", "SDL_Init failed: {}", SDL_GetError());
        return false;
    }
    Impl->SdlInitialized = true;

    if (SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        Impl->SdlGamepadInitialized = true;
        Impl->TryOpenFirstAvailableGamepad();
    }

    SDL_WindowFlags Flags = 0;
    if (Config.Window.Resizable) {
        Flags |= SDL_WINDOW_RESIZABLE;
    }
    if (Config.Window.Maximized && !Config.Window.Hidden) {
        Flags |= SDL_WINDOW_MAXIMIZED;
    }
    if (Config.Window.Hidden) {
        Flags |= SDL_WINDOW_HIDDEN;
    }
    if (Config.Window.VulkanSurface) {
        Flags |= SDL_WINDOW_VULKAN;
    }

    Impl->SdlWindow = SDL_CreateWindow(
        Config.Window.Title.c_str(),
        static_cast<int>(Config.Window.Width),
        static_cast<int>(Config.Window.Height),
        Flags
    );
    if (Impl->SdlWindow == nullptr) {
        PLANA_LOG_ERROR("Platform", "SDL_CreateWindow failed: {}", SDL_GetError());
        Impl->CloseActiveGamepad();
        if (Impl->SdlGamepadInitialized) {
            SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
            Impl->SdlGamepadInitialized = false;
        }
        SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
        Impl->SdlInitialized = false;
        return false;
    }

    int ActualWidth = 0;
    int ActualHeight = 0;
    SDL_GetWindowSizeInPixels(Impl->SdlWindow, &ActualWidth, &ActualHeight);
    const SDL_WindowFlags CurrentFlags = SDL_GetWindowFlags(Impl->SdlWindow);
    if ((CurrentFlags & SDL_WINDOW_MINIMIZED) != 0) {
        Impl->Width = 0;
        Impl->Height = 0;
    } else {
        Impl->Width = ActualWidth > 0 ? static_cast<u32>(ActualWidth) : Config.Window.Width;
        Impl->Height = ActualHeight > 0 ? static_cast<u32>(ActualHeight) : Config.Window.Height;
    }
    Impl->Initialized = true;

    PLANA_LOG_INFO("Platform", "Initialized SDL3 Window '{}' ({}x{})", Config.Window.Title, Impl->Width, Impl->Height);
    return true;
#endif
}

void Platform::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

#if !defined(PLANA_HEADLESS_ONLY)
    Impl->CloseActiveGamepad();
    (void)SetMouseLocked(false);
    if (Impl->SdlWindow != nullptr) {
        SDL_DestroyWindow(Impl->SdlWindow);
        Impl->SdlWindow = nullptr;
    }
    if (Impl->SdlGamepadInitialized) {
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        Impl->SdlGamepadInitialized = false;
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
    Impl->MouseLocked = false;
    Impl->Initialized = false;
}

bool Platform::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

PlatformMode Platform::GetMode() const noexcept {
    return Impl ? Impl->Config.Mode : PlatformMode::Headless;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
InputFrame Platform::PollEvents(u64 Tick, f32 DeltaSec) {
    Impl->LastPolledTick = Tick;

    // 1. Check queued synthetic input first (deterministic tests / AI agent / replay).
    {
        std::scoped_lock Lock(Impl->InjectedMutex);
        if (!Impl->InjectedFrames.empty()) {
            InputFrame Injected = Impl->InjectedFrames.front();
            Impl->InjectedFrames.pop_front();
            Injected.Tick = Tick;
            Injected.DeltaSec = DeltaSec;
            Injected.ComputeTransitions(Impl->PreviousDownMask);
            Injected.ComputeKeyTransitions(Impl->PreviousKeysDownMask);
            Impl->PreviousDownMask = Injected.DownMask;
            Impl->CurrentDownMask = Injected.DownMask;
            Impl->PreviousKeysDownMask = Injected.KeysDownMask;
            Impl->CurrentKeysDownMask = Injected.KeysDownMask;
            if (glm::dot(Injected.MoveAxis, Injected.MoveAxis) < 1e-8f) {
                const f32 MoveX = (Injected.IsDown(InputButton::MoveRight) ? 1.0f : 0.0f) -
                    (Injected.IsDown(InputButton::MoveLeft) ? 1.0f : 0.0f);
                const f32 MoveY = (Injected.IsDown(InputButton::MoveForward) ? 1.0f : 0.0f) -
                    (Injected.IsDown(InputButton::MoveBackward) ? 1.0f : 0.0f);
                Injected.MoveAxis = core::Vec2{MoveX, MoveY};
                if (glm::length(Injected.MoveAxis) > 1.0f) {
                    Injected.MoveAxis = glm::normalize(Injected.MoveAxis);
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
    Frame.DeltaSec = DeltaSec;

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
                    Impl->KeyboardMouseDownMask = 0;
                    Impl->GamepadDownMask = 0;
                    Impl->KeyboardMouseKeysDownMask = {};
                    Impl->GamepadKeysDownMask = {};
                    (void)SDL_CaptureMouse(false);
                    (void)SetMouseLocked(false);
                    break;

                case SDL_EVENT_WINDOW_MAXIMIZED:
                case SDL_EVENT_WINDOW_RESTORED:
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
                    int PixelWidth = 0;
                    int PixelHeight = 0;
                    SDL_GetWindowSizeInPixels(Impl->SdlWindow, &PixelWidth, &PixelHeight);
                    Impl->Width = PixelWidth > 0 ? static_cast<u32>(PixelWidth) : 0u;
                    Impl->Height = PixelHeight > 0 ? static_cast<u32>(PixelHeight) : 0u;
                    break;
                }

                case SDL_EVENT_WINDOW_FOCUS_LOST:
                    Impl->KeyboardMouseDownMask = 0;
                    Impl->GamepadDownMask = 0;
                    Impl->KeyboardMouseKeysDownMask = {};
                    Impl->GamepadKeysDownMask = {};
                    (void)SDL_CaptureMouse(false);
                    (void)SetMouseLocked(false);
                    break;

                case SDL_EVENT_GAMEPAD_ADDED:
                    if (Impl->ActiveGamepad == nullptr) {
                        SDL_Gamepad* Opened = SDL_OpenGamepad(Event.gdevice.which);
                        if (Opened != nullptr) {
                            Impl->ActiveGamepad = Opened;
                            Impl->ActiveGamepadId = Event.gdevice.which;
                        }
                    }
                    break;

                case SDL_EVENT_GAMEPAD_REMOVED:
                    if (Impl->ActiveGamepad != nullptr && Event.gdevice.which == Impl->ActiveGamepadId) {
                        Impl->CloseActiveGamepad();
                        Impl->TryOpenFirstAvailableGamepad();
                    }
                    break;

                case SDL_EVENT_KEY_DOWN:
                case SDL_EVENT_KEY_UP: {
                    const bool Down = (Event.type == SDL_EVENT_KEY_DOWN);
                    if (Down && !Event.key.repeat && Event.key.scancode == SDL_SCANCODE_PRINTSCREEN) {
                        Impl->ScreenshotKeyPressed = true;
                    }
                    const KeyCode MappedKey = MapSdlScancodeToKeyCode(Event.key.scancode);
                    if (MappedKey != KeyCode::Count) {
                        SetKeyBit(Impl->KeyboardMouseKeysDownMask, MappedKey, Down);
                    }
                    auto UpdateButton = [&](InputButton Button) {
                        if (Down) {
                            Impl->KeyboardMouseDownMask |= ButtonBit(Button);
                        } else {
                            Impl->KeyboardMouseDownMask &= ~ButtonBit(Button);
                        }
                    };
                    switch (Event.key.scancode) {
                        case SDL_SCANCODE_W:
                            UpdateButton(InputButton::MoveForward);
                            break;
                        case SDL_SCANCODE_S:
                            UpdateButton(InputButton::MoveBackward);
                            break;
                        case SDL_SCANCODE_A:
                            UpdateButton(InputButton::MoveLeft);
                            break;
                        case SDL_SCANCODE_D:
                            UpdateButton(InputButton::MoveRight);
                            break;
                        case SDL_SCANCODE_SPACE:
                            UpdateButton(InputButton::Jump);
                            break;
                        case SDL_SCANCODE_B:
                            UpdateButton(InputButton::AuxiliaryAction1);
                            break;
                        case SDL_SCANCODE_LSHIFT:
                        case SDL_SCANCODE_RSHIFT:
                            UpdateButton(InputButton::Sprint);
                            break;
                        case SDL_SCANCODE_LCTRL:
                        case SDL_SCANCODE_C:
                            UpdateButton(InputButton::Crouch);
                            break;
                        case SDL_SCANCODE_E:
                        case SDL_SCANCODE_F:
                            UpdateButton(InputButton::Interact);
                            break;
                        case SDL_SCANCODE_H:
                            UpdateButton(InputButton::AuxiliaryAction2);
                            break;
                        case SDL_SCANCODE_V:
                            UpdateButton(InputButton::CameraToggle);
                            break;
                        case SDL_SCANCODE_R:
                            UpdateButton(InputButton::AuxiliaryAction3);
                            break;
                        case SDL_SCANCODE_Q:
                            UpdateButton(InputButton::AuxiliaryAction4);
                            break;
                        case SDL_SCANCODE_RETURN:
                        case SDL_SCANCODE_KP_ENTER:
                            UpdateButton(InputButton::UiConfirm);
                            break;
                        case SDL_SCANCODE_BACKSPACE:
                            UpdateButton(InputButton::UiCancel);
                            break;
                        case SDL_SCANCODE_UP:
                            UpdateButton(InputButton::UiNavigationUp);
                            break;
                        case SDL_SCANCODE_DOWN:
                            UpdateButton(InputButton::UiNavigationDown);
                            break;
                        case SDL_SCANCODE_LEFT:
                            UpdateButton(InputButton::UiNavigationLeft);
                            break;
                        case SDL_SCANCODE_RIGHT:
                            UpdateButton(InputButton::UiNavigationRight);
                            break;
                        case SDL_SCANCODE_ESCAPE:
                            UpdateButton(InputButton::Pause);
                            break;
                        default:
                            break;
                    }
                    break;
                }

                case SDL_EVENT_MOUSE_MOTION:
                    Impl->PointerPosition = core::Vec2{Event.motion.x, Event.motion.y};
                    Frame.LookDelta.x += Event.motion.xrel;
                    Frame.LookDelta.y += Event.motion.yrel;
                    break;

                case SDL_EVENT_MOUSE_WHEEL:
                    Frame.ScrollDelta += Event.wheel.y;
                    break;

                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                case SDL_EVENT_MOUSE_BUTTON_UP: {
                    const bool Down = (Event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
                    auto UpdateButton = [&](InputButton Button) {
                        if (Down) {
                            Impl->KeyboardMouseDownMask |= ButtonBit(Button);
                        } else {
                            Impl->KeyboardMouseDownMask &= ~ButtonBit(Button);
                        }
                    };
                    if (Event.button.button == SDL_BUTTON_LEFT) {
                        UpdateButton(InputButton::PrimaryAction);
                        SetKeyBit(Impl->KeyboardMouseKeysDownMask, KeyCode::MouseLeft, Down);
                    } else if (Event.button.button == SDL_BUTTON_RIGHT) {
                        UpdateButton(InputButton::SecondaryAction);
                        SetKeyBit(Impl->KeyboardMouseKeysDownMask, KeyCode::MouseRight, Down);
                    } else if (Event.button.button == SDL_BUTTON_MIDDLE) {
                        SetKeyBit(Impl->KeyboardMouseKeysDownMask, KeyCode::MouseMiddle, Down);
                    } else if (Event.button.button == SDL_BUTTON_X1) {
                        SetKeyBit(Impl->KeyboardMouseKeysDownMask, KeyCode::MouseX1, Down);
                    } else if (Event.button.button == SDL_BUTTON_X2) {
                        SetKeyBit(Impl->KeyboardMouseKeysDownMask, KeyCode::MouseX2, Down);
                    }
                    const u64 MouseHeldMask =
                        ButtonBit(InputButton::PrimaryAction) | ButtonBit(InputButton::SecondaryAction);
                    (void)SDL_CaptureMouse((Impl->KeyboardMouseDownMask & MouseHeldMask) != 0);
                    break;
                }

                default:
                    break;
            }
        }

        if (Impl->ActiveGamepad != nullptr) {
            u64 GamepadMask = 0;
            std::array<u64, KeyBitWordCount> GamepadKeysMask{};
            auto MapGamepadButton = [&](SDL_GamepadButton SdlButton, InputButton EngineButton) {
                if (SDL_GetGamepadButton(Impl->ActiveGamepad, SdlButton)) {
                    GamepadMask |= ButtonBit(EngineButton);
                }
            };
            auto MapGamepadKey = [&](SDL_GamepadButton SdlButton, KeyCode Key) {
                if (SDL_GetGamepadButton(Impl->ActiveGamepad, SdlButton)) {
                    SetKeyBit(GamepadKeysMask, Key, true);
                }
            };
            MapGamepadButton(SDL_GAMEPAD_BUTTON_SOUTH, InputButton::Jump);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_SOUTH, InputButton::UiConfirm);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_EAST, InputButton::AuxiliaryAction1);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_EAST, InputButton::UiCancel);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_WEST, InputButton::Interact);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_NORTH, InputButton::CameraToggle);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_LEFT_STICK, InputButton::Crouch);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_RIGHT_STICK, InputButton::AuxiliaryAction2);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, InputButton::AuxiliaryAction4);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, InputButton::Sprint);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, InputButton::AuxiliaryAction3);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_START, InputButton::Pause);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_DPAD_UP, InputButton::UiNavigationUp);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_DPAD_DOWN, InputButton::UiNavigationDown);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_DPAD_LEFT, InputButton::UiNavigationLeft);
            MapGamepadButton(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, InputButton::UiNavigationRight);

            MapGamepadKey(SDL_GAMEPAD_BUTTON_SOUTH, KeyCode::GamepadSouth);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_EAST, KeyCode::GamepadEast);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_WEST, KeyCode::GamepadWest);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_NORTH, KeyCode::GamepadNorth);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, KeyCode::GamepadLeftShoulder);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, KeyCode::GamepadRightShoulder);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_LEFT_STICK, KeyCode::GamepadLeftStick);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_RIGHT_STICK, KeyCode::GamepadRightStick);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_START, KeyCode::GamepadStart);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_BACK, KeyCode::GamepadBack);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_DPAD_UP, KeyCode::GamepadDpadUp);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_DPAD_DOWN, KeyCode::GamepadDpadDown);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_DPAD_LEFT, KeyCode::GamepadDpadLeft);
            MapGamepadKey(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, KeyCode::GamepadDpadRight);
            Impl->GamepadDownMask = GamepadMask;
            Impl->GamepadKeysDownMask = GamepadKeysMask;

            const auto NormalizeStick = [](Sint16 Value) noexcept -> f32 {
                return std::clamp(static_cast<f32>(Value) / 32767.0f, -1.0f, 1.0f);
            };
            const auto NormalizeTrigger = [](Sint16 Value) noexcept -> f32 {
                return std::clamp(static_cast<f32>(Value) / 32767.0f, 0.0f, 1.0f);
            };

            Frame.RawLeftStick = core::Vec2{
                NormalizeStick(SDL_GetGamepadAxis(Impl->ActiveGamepad, SDL_GAMEPAD_AXIS_LEFTX)),
                -NormalizeStick(SDL_GetGamepadAxis(Impl->ActiveGamepad, SDL_GAMEPAD_AXIS_LEFTY)),
            };
            Frame.RawRightStick = core::Vec2{
                NormalizeStick(SDL_GetGamepadAxis(Impl->ActiveGamepad, SDL_GAMEPAD_AXIS_RIGHTX)),
                NormalizeStick(SDL_GetGamepadAxis(Impl->ActiveGamepad, SDL_GAMEPAD_AXIS_RIGHTY)),
            };
            Frame.RawLeftTrigger =
                NormalizeTrigger(SDL_GetGamepadAxis(Impl->ActiveGamepad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
            Frame.RawRightTrigger =
                NormalizeTrigger(SDL_GetGamepadAxis(Impl->ActiveGamepad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
            Frame.HasGamepadAnalog = true;
        }
    }
#endif

    Impl->CurrentDownMask = Impl->KeyboardMouseDownMask | Impl->GamepadDownMask;
    for (usize Word = 0; Word < KeyBitWordCount; ++Word) {
        Impl->CurrentKeysDownMask[Word] = Impl->KeyboardMouseKeysDownMask[Word] | Impl->GamepadKeysDownMask[Word];
    }
    Frame.DownMask = Impl->CurrentDownMask;
    Frame.KeysDownMask = Impl->CurrentKeysDownMask;
    Frame.ComputeTransitions(Impl->PreviousDownMask);
    Frame.ComputeKeyTransitions(Impl->PreviousKeysDownMask);
    Impl->PreviousDownMask = Frame.DownMask;
    Impl->PreviousKeysDownMask = Frame.KeysDownMask;
    Frame.PointerPosition = Impl->PointerPosition;

    const f32 MoveX =
        (Frame.IsDown(InputButton::MoveRight) ? 1.0f : 0.0f) - (Frame.IsDown(InputButton::MoveLeft) ? 1.0f : 0.0f);
    const f32 MoveY = (Frame.IsDown(InputButton::MoveForward) ? 1.0f : 0.0f) -
        (Frame.IsDown(InputButton::MoveBackward) ? 1.0f : 0.0f);
    Frame.MoveAxis = core::Vec2{MoveX, MoveY};
    if (glm::length(Frame.MoveAxis) > 1.0f) {
        Frame.MoveAxis = glm::normalize(Frame.MoveAxis);
    }

    Frame.QuitRequested = Impl->QuitRequested;

    return Frame;
}

void Platform::InjectInput(const InputFrame& Frame) {
    std::scoped_lock Lock(Impl->InjectedMutex);
    Impl->InjectedFrames.push_back(Frame);
}

bool Platform::ConsumeScreenshotKeyPress() noexcept {
    if (!Impl) {
        return false;
    }
    const bool Pressed = Impl->ScreenshotKeyPressed;
    Impl->ScreenshotKeyPressed = false;
    return Pressed;
}

#if !defined(PLANA_HEADLESS_ONLY)
namespace {

// Owned by SDL between SDL_SetClipboardData and its cleanup callback.
struct ClipboardImage {
    std::vector<u8> Bmp;
    std::vector<u8> Png;
};

const void* SDLCALL ProvideClipboardImage(void* UserData, const char* MimeType, size_t* OutSize) {
    const auto* Image = static_cast<const ClipboardImage*>(UserData);
    const std::string_view Mime = (MimeType != nullptr) ? std::string_view{MimeType} : std::string_view{};
    const std::vector<u8>* Bytes = nullptr;
    if (Mime == "image/bmp") {
        Bytes = &Image->Bmp;
    } else if (Mime == "image/png") {
        Bytes = &Image->Png;
    }
    if (Bytes == nullptr || Bytes->empty()) {
        *OutSize = 0;
        return nullptr;
    }
    *OutSize = Bytes->size();
    return Bytes->data();
}

void SDLCALL ReleaseClipboardImage(void* UserData) {
    delete static_cast<ClipboardImage*>(UserData);
}

}  // namespace
#endif

bool Platform::CopyImageToClipboard(u32 Width, u32 Height, std::span<const u8> Rgba8, std::span<const u8> Png) {
#if defined(PLANA_HEADLESS_ONLY)
    (void)Width;
    (void)Height;
    (void)Rgba8;
    (void)Png;
    return false;
#else
    if (!Impl || !Impl->SdlInitialized || Impl->Config.Mode != PlatformMode::Window) {
        return false;
    }
    auto Image = std::make_unique<ClipboardImage>();
    Image->Bmp = EncodeBmpRgb24(Width, Height, Rgba8);
    if (Image->Bmp.empty()) {
        return false;
    }
    Image->Png.assign(Png.begin(), Png.end());
    // SDL on Windows turns image/bmp into CF_DIB (what Paint, chat apps and browsers paste); other video drivers
    // also offer image/png.
    std::array<const char*, 2> MimeTypes{"image/bmp", "image/png"};
    const size_t MimeCount = Image->Png.empty() ? 1U : 2U;
    ClipboardImage* Owned = Image.release();
    if (!SDL_SetClipboardData(ProvideClipboardImage, ReleaseClipboardImage, Owned, MimeTypes.data(), MimeCount)) {
        PLANA_LOG_WARN("Platform", "Clipboard image copy failed: {}", SDL_GetError());
        return false;
    }
    return true;
#endif
}

std::vector<u8> EncodeBmpRgb24(u32 Width, u32 Height, std::span<const u8> Rgba8) {
    const u64 PixelCount = static_cast<u64>(Width) * Height;
    if (Width == 0 || Height == 0 || Rgba8.size() != PixelCount * 4ULL || Width > 32768U || Height > 32768U) {
        return {};
    }
    constexpr u32 FileHeaderBytes = 14;
    constexpr u32 InfoHeaderBytes = 40;
    const u32 RowBytes = ((Width * 3U) + 3U) & ~3U;
    const u32 PixelBytes = RowBytes * Height;
    const u32 FileBytes = FileHeaderBytes + InfoHeaderBytes + PixelBytes;

    std::vector<u8> Out(FileBytes, 0);
    const auto PutU16 = [&Out](usize Offset, u32 Value) {
        Out[Offset] = static_cast<u8>(Value & 0xFFU);
        Out[Offset + 1] = static_cast<u8>((Value >> 8U) & 0xFFU);
    };
    const auto PutU32 = [&Out](usize Offset, u32 Value) {
        for (usize Byte = 0; Byte < 4; ++Byte) {
            Out[Offset + Byte] = static_cast<u8>((Value >> (8U * Byte)) & 0xFFU);
        }
    };
    Out[0] = 'B';
    Out[1] = 'M';
    PutU32(2, FileBytes);
    PutU32(10, FileHeaderBytes + InfoHeaderBytes);
    PutU32(14, InfoHeaderBytes);
    PutU32(18, Width);
    PutU32(22, Height);  // positive height = bottom-up rows
    PutU16(26, 1);  // planes
    PutU16(28, 24);  // bits per pixel
    PutU32(30, 0);  // BI_RGB
    PutU32(34, PixelBytes);
    PutU32(38, 2835);  // 72 DPI
    PutU32(42, 2835);

    for (u32 Row = 0; Row < Height; ++Row) {
        const usize SourceRow = static_cast<usize>(Height - 1U - Row) * Width * 4ULL;
        usize Destination = FileHeaderBytes + InfoHeaderBytes + (static_cast<usize>(Row) * RowBytes);
        for (u32 Column = 0; Column < Width; ++Column) {
            const usize Source = SourceRow + (static_cast<usize>(Column) * 4ULL);
            Out[Destination++] = Rgba8[Source + 2];  // B
            Out[Destination++] = Rgba8[Source + 1];  // G
            Out[Destination++] = Rgba8[Source + 0];  // R
        }
    }
    return Out;
}

bool Platform::SetMouseLocked(bool Locked) noexcept {
    if (!Impl) {
        return false;
    }
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->Config.Mode == PlatformMode::Window && Impl->SdlWindow != nullptr) {
        if (Impl->MouseLocked == Locked) {
            return true;
        }
        if (!SDL_SetWindowRelativeMouseMode(Impl->SdlWindow, Locked)) {
            return false;
        }
        Impl->MouseLocked = Locked;
        return true;
    }
#endif
    Impl->MouseLocked = false;
    return !Locked;
}

bool Platform::IsMouseLocked() const noexcept {
    return Impl && Impl->MouseLocked;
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
    bool GamepadConnected = false;
    bool IsMaximized = Impl->Config.Window.Maximized;
#if !defined(PLANA_HEADLESS_ONLY)
    GamepadConnected = (Impl->ActiveGamepad != nullptr);
    if (Impl->SdlWindow != nullptr) {
        IsMaximized = (SDL_GetWindowFlags(Impl->SdlWindow) & SDL_WINDOW_MAXIMIZED) != 0;
    }
#endif
    return nlohmann::json{
        {"subsystem", "plana::platform::Platform"},
        {"initialized", Impl->Initialized},
        {"mode", Impl->Config.Mode == PlatformMode::Headless ? "Headless" : "Window"},
        {"window_build_supported", IsWindowBuildSupported()},
        {"gamepad_connected", GamepadConnected},
        {"width", Impl->Width},
        {"height", Impl->Height},
        {"maximized", IsMaximized},
        {"last_polled_tick", Impl->LastPolledTick},
        {"quit_requested", Impl->QuitRequested},
        {"mouse_locked", Impl->MouseLocked},
    };
}

}  // namespace plana::platform
