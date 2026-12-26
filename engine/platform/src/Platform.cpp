#include "plana/platform/Platform.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <deque>
#include <format>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/GamepadSeats.h"

#if !defined(PLANA_HEADLESS_ONLY)
#include <SDL3/SDL.h>
#endif

namespace plana::platform {

namespace {

#if !defined(PLANA_HEADLESS_ONLY)
constexpr std::array TextEditKeys = {
    KeyCode::Backspace,
    KeyCode::Insert,
    KeyCode::Delete,
    KeyCode::Left,
    KeyCode::Right,
    KeyCode::Up,
    KeyCode::Down,
    KeyCode::Home,
    KeyCode::End,
    KeyCode::Enter,
    KeyCode::Escape,
    KeyCode::Tab,
    KeyCode::KeyA,
    KeyCode::KeyC,
    KeyCode::KeyV,
    KeyCode::KeyX,
    KeyCode::KeyY,
    KeyCode::KeyZ,
};

bool IsTextEditKey(KeyCode Key) {
    return std::ranges::find(TextEditKeys, Key) != TextEditKeys.end();
}

[[nodiscard]] constexpr KeyCode MapSdlScancodeToKeyCode(SDL_Scancode Scancode) noexcept {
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
        case SDL_SCANCODE_KP_PLUS:
            return KeyCode::NumpadAdd;
        case SDL_SCANCODE_KP_MINUS:
            return KeyCode::NumpadSubtract;
        case SDL_SCANCODE_KP_MULTIPLY:
            return KeyCode::NumpadMultiply;
        case SDL_SCANCODE_KP_DIVIDE:
            return KeyCode::NumpadDivide;
        case SDL_SCANCODE_KP_PERIOD:
            return KeyCode::NumpadDecimal;
        case SDL_SCANCODE_PAUSE:
            return KeyCode::Pause;
        default:
            return KeyCode::Count;
    }
}

[[nodiscard]] KeyCode MapSdlMouseButtonToKeyCode(u8 Button) noexcept {
    switch (Button) {
        case SDL_BUTTON_LEFT:
            return KeyCode::MouseLeft;
        case SDL_BUTTON_RIGHT:
            return KeyCode::MouseRight;
        case SDL_BUTTON_MIDDLE:
            return KeyCode::MouseMiddle;
        case SDL_BUTTON_X1:
            return KeyCode::MouseX1;
        case SDL_BUTTON_X2:
            return KeyCode::MouseX2;
        default:
            return KeyCode::Count;
    }
}

// An analog control counts as a held key from Press and until it falls under Release, so a finger resting near one
// value does not press it again and again.
struct AnalogKeyThresholds {
    f32 Press = 0.0f;
    f32 Release = 0.0f;
};
constexpr AnalogKeyThresholds TriggerKey{.Press = 0.3f, .Release = 0.2f};
constexpr AnalogKeyThresholds StickKey{.Press = 0.5f, .Release = 0.4f};

[[nodiscard]] bool IsAnalogKeyHeld(const AnalogKeyThresholds& Key, f32 Value, bool WasHeld) noexcept {
    return Value > (WasHeld ? Key.Release : Key.Press);
}

// The one direction a stick is held in. It stays until the stick leaves it, so a diagonal push is one press.
[[nodiscard]] KeyCode FindStickDirectionKey(core::Vec2 Stick, KeyCode Previous) noexcept {
    struct Direction {
        KeyCode Key;
        f32 Pushed;
    };
    const std::array Directions{
        Direction{.Key = KeyCode::GamepadLeftStickUp, .Pushed = Stick.y},
        Direction{.Key = KeyCode::GamepadLeftStickDown, .Pushed = -Stick.y},
        Direction{.Key = KeyCode::GamepadLeftStickLeft, .Pushed = -Stick.x},
        Direction{.Key = KeyCode::GamepadLeftStickRight, .Pushed = Stick.x},
    };
    const auto Held = std::ranges::find(Directions, Previous, &Direction::Key);
    if (Held != Directions.end() && IsAnalogKeyHeld(StickKey, Held->Pushed, true)) {
        return Previous;
    }
    const Direction& Furthest = *std::ranges::max_element(Directions, {}, &Direction::Pushed);
    return IsAnalogKeyHeld(StickKey, Furthest.Pushed, false) ? Furthest.Key : KeyCode::Count;
}

[[nodiscard]] f32 NormalizeGamepadAxis(Sint16 Value) noexcept {
    return std::clamp(static_cast<f32>(Value) / 32767.0f, -1.0f, 1.0f);
}
#endif

}  // namespace

KeyCode ReadKeyLabel(KeyCode Place) noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Place <= KeyCode::KeyZ) {
        const auto Scancode = static_cast<SDL_Scancode>(SDL_SCANCODE_A + static_cast<i32>(Place));
        const SDL_Keycode Printed = SDL_GetKeyFromScancode(Scancode, SDL_KMOD_NONE, false);
        if (Printed >= SDLK_A && Printed <= SDLK_Z) {
            return static_cast<KeyCode>(Printed - SDLK_A);
        }
    }
#endif
    return Place;
}

namespace {

// Frames of input that code made, waiting for the frame that takes them.
class InjectedInput {
public:
    void Add(const InputFrame& Frame) {
        std::scoped_lock Lock(Mutex);
        Frames.push_back(Frame);
    }
    void Clear() {
        std::scoped_lock Lock(Mutex);
        Frames.clear();
    }
    // KeysDown is what was down before, and then what the frame holds down.
    [[nodiscard]] std::optional<InputFrame> Take(u64 Tick, f32 DeltaSec, KeySet& KeysDown) {
        std::scoped_lock Lock(Mutex);
        if (Frames.empty()) {
            return std::nullopt;
        }
        InputFrame Queued = Frames.front();
        Frames.pop_front();
        Queued.Tick = Tick;
        Queued.DeltaSec = DeltaSec;
        Queued.Injected = true;
        Queued.AddKeyDownChanges(std::exchange(KeysDown, Queued.KeysDown));
        for (u32 Player = 0; Player < MaxLocalPlayers; ++Player) {
            GamepadFrame& Gamepad = Queued.PlayerGamepads[Player];
            Gamepad.AddKeyDownChanges(std::exchange(PlayerKeysDown[Player], Gamepad.KeysDown));
        }
        return Queued;
    }

private:
    std::mutex Mutex;
    std::deque<InputFrame> Frames;
    std::array<KeySet, MaxLocalPlayers> PlayerKeysDown;
};

}  // namespace

struct Platform::ImplState {
    // Copy and paste inside the process, where there is no system clipboard.
    std::string HeadlessClipboard;
    explicit ImplState(PlatformConfig InConfig)
        : Config(std::move(InConfig)) {}

    const PlatformConfig Config;
    bool Initialized = false;
    bool QuitRequested = false;
    bool ConfirmOnClose = false;
    bool CloseRequested = false;
    bool ScreenshotKeyPressed = false;
    bool MouseLocked = false;
    bool FullScreenKeyEnabled = true;
    u32 Width = 0;
    u32 Height = 0;
    u64 LastPolledTick = 0;
    KeySet KeyboardMouseKeysDown;
    KeySet GamepadKeysDown;
    KeySet PreviousKeysDown;
    std::optional<core::Vec2> PointerPosition;
    u32 LocalPlayerCount = 1;

    InjectedInput Devices;
    InjectedInput Game;
    // What the last injected game frame held down, until the devices play again.
    std::optional<KeySet> GameKeysDown;

    TextInputFrame Text;
    bool TextInputOn = false;

    std::mutex OpenedFilesMutex;
    std::vector<std::string> OpenedFiles;
    std::vector<std::string> PickedFiles;
    std::optional<std::string> OpenDialogError;
    std::string OpenDialogFilterName;
    std::string OpenDialogExtensions;

    void RequestClose() noexcept {
        if (ConfirmOnClose) {
            CloseRequested = true;
        } else {
            QuitRequested = true;
        }
    }

    void AddOpenedFile(std::string_view Path) {
        std::scoped_lock Lock(OpenedFilesMutex);
        OpenedFiles.emplace_back(Path);
    }

    [[nodiscard]] std::optional<InputFrame> TakeInjectedFrame(u64 Tick, f32 DeltaSec) {
        std::optional<InputFrame> Queued = Devices.Take(Tick, DeltaSec, PreviousKeysDown);
        if (Queued.has_value() && Queued->QuitRequested) {
            RequestClose();
            Queued->QuitRequested = QuitRequested;
        }
        return Queued;
    }

    void FinishFrame(InputFrame& Frame) {
        Frame.KeysDown = KeyboardMouseKeysDown;
        Frame.KeysDown.AddAll(GamepadKeysDown);
        Frame.AddKeyDownChanges(PreviousKeysDown);
        PreviousKeysDown = Frame.KeysDown;
        Frame.PointerPosition = PointerPosition;
        Frame.QuitRequested = QuitRequested;
    }

#if !defined(PLANA_HEADLESS_ONLY)
    SDL_Window* SdlWindow = nullptr;
    // Where the window goes when it leaves the maximized state.
    WindowPlacement UnmaximizedPlacement{};
    SDL_DialogFileFilter OpenDialogFilter{};
    struct OpenedGamepad {
        SDL_Gamepad* Handle = nullptr;
        GamepadFrame Frame{};
        KeyCode StickDirectionKey = KeyCode::Count;
    };
    // Every connected gamepad is open and read. Menus and a single player take the one used last; with more local
    // players each also has their own (Seats).
    std::vector<std::unique_ptr<OpenedGamepad>> Gamepads;
    OpenedGamepad* ActiveGamepad = nullptr;
    GamepadSeats Seats;
    bool SdlInitialized = false;
    bool SdlGamepadInitialized = false;

    [[nodiscard]] OpenedGamepad* FindGamepad(SDL_JoystickID Id) const {
        const auto Found = std::ranges::find(Gamepads, Id, [](const std::unique_ptr<OpenedGamepad>& Gamepad) {
            return SDL_GetGamepadID(Gamepad->Handle);
        });
        return Found != Gamepads.end() ? Found->get() : nullptr;
    }

    void OpenGamepad(SDL_JoystickID Id) {
        if (FindGamepad(Id) != nullptr) {
            return;
        }
        SDL_Gamepad* Opened = SDL_OpenGamepad(Id);
        if (Opened == nullptr) {
            PLANA_LOG_WARN("A gamepad was connected but could not be opened: {}", SDL_GetError());
            return;
        }
        Gamepads.push_back(std::make_unique<OpenedGamepad>(OpenedGamepad{.Handle = Opened}));
        Seats.Connect(Id);
        if (ActiveGamepad == nullptr) {
            ActiveGamepad = Gamepads.back().get();
        }
        const char* Name = SDL_GetGamepadName(Opened);
        PLANA_LOG_INFO("Connected gamepad '{}'", Name != nullptr ? Name : "Gamepad");
    }

    void CloseGamepad(SDL_JoystickID Id, InputFrame& Frame) {
        const OpenedGamepad* const Closed = FindGamepad(Id);
        if (Closed == nullptr) {
            return;
        }
        SDL_CloseGamepad(Closed->Handle);
        const bool WasActive = Closed == ActiveGamepad;
        std::erase_if(Gamepads, [Closed](const std::unique_ptr<OpenedGamepad>& Gamepad) {
            return Gamepad.get() == Closed;
        });
        Seats.Disconnect(Id);
        if (WasActive) {
            ActiveGamepad = Gamepads.empty() ? nullptr : Gamepads.back().get();
        }
        Frame.LastGamepadUnplugged = Gamepads.empty();
        PLANA_LOG_INFO("Disconnected a gamepad ({} left)", Gamepads.size());
    }

    void CloseAllGamepads() noexcept {
        for (const std::unique_ptr<OpenedGamepad>& Gamepad : Gamepads) {
            SDL_CloseGamepad(Gamepad->Handle);
        }
        Gamepads.clear();
        Seats = {};
        Seats.SetPlayers(LocalPlayerCount);
        ActiveGamepad = nullptr;
    }

    static void LogIfNotGamepad(SDL_JoystickID Id) {
        if (!SDL_IsGamepad(Id)) {
            const char* Name = SDL_GetJoystickNameForID(Id);
            PLANA_LOG_INFO(
                "'{}' is connected, but SDL has no gamepad layout for it, so its input is not read",
                Name != nullptr ? Name : "Unknown device"
            );
        }
    }

    void ReadUnmaximizedPlacement() {
        WindowPlacement& Read = UnmaximizedPlacement;
        SDL_GetWindowPosition(SdlWindow, &Read.X, &Read.Y);
        SDL_GetWindowSize(SdlWindow, &Read.Width, &Read.Height);
    }

    void PlaceWindow(const WindowPlacement& Asked) {
        const SDL_Rect Rect{.x = Asked.X, .y = Asked.Y, .w = Asked.Width, .h = Asked.Height};
        SDL_Rect Room{};
        if (!SDL_GetDisplayUsableBounds(SDL_GetDisplayForRect(&Rect), &Room)) {
            return;
        }
        i32 Top = 0;
        i32 Left = 0;
        i32 Bottom = 0;
        i32 Right = 0;
        SDL_GetWindowBordersSize(SdlWindow, &Top, &Left, &Bottom, &Right);
        UnmaximizedPlacement.Width = std::min(Asked.Width, Room.w - Left - Right);
        UnmaximizedPlacement.Height = std::min(Asked.Height, Room.h - Top - Bottom);
        const i32 LastX = Room.x + Room.w - Right - UnmaximizedPlacement.Width;
        const i32 LastY = Room.y + Room.h - Bottom - UnmaximizedPlacement.Height;
        UnmaximizedPlacement.X = std::clamp(Asked.X, Room.x + Left, LastX);
        UnmaximizedPlacement.Y = std::clamp(Asked.Y, Room.y + Top, LastY);
        SDL_SetWindowSize(SdlWindow, UnmaximizedPlacement.Width, UnmaximizedPlacement.Height);
        SDL_SetWindowPosition(SdlWindow, UnmaximizedPlacement.X, UnmaximizedPlacement.Y);
    }

    void RefreshPixelSize() {
        i32 PixelWidth = 0;
        i32 PixelHeight = 0;
        SDL_GetWindowSizeInPixels(SdlWindow, &PixelWidth, &PixelHeight);
        Width = PixelWidth > 0 ? static_cast<u32>(PixelWidth) : 0u;
        Height = PixelHeight > 0 ? static_cast<u32>(PixelHeight) : 0u;
    }

    void SetKeyboardMouseKey(KeyCode Key, bool Down) noexcept {
        if (Down) {
            KeyboardMouseKeysDown.Add(Key);
        } else {
            KeyboardMouseKeysDown.Remove(Key);
        }
    }

    void RecordKeyEvent(const SDL_KeyboardEvent& Key, bool Down, InputFrame& Frame) {
        const KeyCode MappedKey = MapSdlScancodeToKeyCode(Key.scancode);
        if (const KeyCode Label = ReadKeyLabel(MappedKey); Down && TextInputOn && IsTextEditKey(Label)) {
            Text.Edits.push_back(
                TextEdit{
                    .Key = Label,
                    .Shift = (Key.mod & SDL_KMOD_SHIFT) != 0,
                    .Control = (Key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0,
                    .Alt = (Key.mod & SDL_KMOD_ALT) != 0,
                }
            );
        }
        if (MappedKey != KeyCode::Count) {
            SetKeyboardMouseKey(MappedKey, Down);
            if (!Key.repeat) {
                Frame.RecordKeyEvent(MappedKey, Down);
                if (Down && !IsModifierKey(MappedKey)) {
                    Frame.KeysDownAtPress = KeyboardMouseKeysDown;
                }
            }
        }
    }

    void RecordMouseButton(const SDL_MouseButtonEvent& Event, bool Down, InputFrame& Frame) {
        const KeyCode Button = MapSdlMouseButtonToKeyCode(Event.button);
        if (Button != KeyCode::Count) {
            SetKeyboardMouseKey(Button, Down);
            Frame.RecordKeyEvent(Button, Down);
        }
        SDL_CaptureMouse(
            KeyboardMouseKeysDown.Contains(KeyCode::MouseLeft) || KeyboardMouseKeysDown.Contains(KeyCode::MouseRight)
        );
    }

    struct GamepadButtonKey {
        SDL_GamepadButton Button;
        KeyCode Key;
    };
    static constexpr std::array GamepadButtonKeys{
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_SOUTH, .Key = KeyCode::GamepadSouth},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_EAST, .Key = KeyCode::GamepadEast},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_WEST, .Key = KeyCode::GamepadWest},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_NORTH, .Key = KeyCode::GamepadNorth},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, .Key = KeyCode::GamepadLeftShoulder},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, .Key = KeyCode::GamepadRightShoulder},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_LEFT_STICK, .Key = KeyCode::GamepadLeftStick},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_RIGHT_STICK, .Key = KeyCode::GamepadRightStick},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_START, .Key = KeyCode::GamepadStart},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_BACK, .Key = KeyCode::GamepadBack},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_DPAD_UP, .Key = KeyCode::GamepadDpadUp},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_DPAD_DOWN, .Key = KeyCode::GamepadDpadDown},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_DPAD_LEFT, .Key = KeyCode::GamepadDpadLeft},
        GamepadButtonKey{.Button = SDL_GAMEPAD_BUTTON_DPAD_RIGHT, .Key = KeyCode::GamepadDpadRight},
    };

    // ReadGamepad sees only what is held at the end of the poll; a tap within one frame is seen only here.
    void RecordGamepadButton(const SDL_GamepadButtonEvent& Event, bool Down, InputFrame& Frame) {
        OpenedGamepad* const Gamepad = FindGamepad(Event.which);
        if (Gamepad == nullptr) {
            return;
        }
        if (Down) {
            ActiveGamepad = Gamepad;
        }
        for (const GamepadButtonKey& Mapping : GamepadButtonKeys) {
            if (Mapping.Button != static_cast<SDL_GamepadButton>(Event.button)) {
                continue;
            }
            (Down ? Gamepad->Frame.KeysPressed : Gamepad->Frame.KeysReleased).Add(Mapping.Key);
            if (Gamepad == ActiveGamepad) {
                Frame.RecordKeyEvent(Mapping.Key, Down);
            }
        }
    }

    void RecordGamepadAxis(const SDL_GamepadAxisEvent& Event) {
        if (OpenedGamepad* const Gamepad = FindGamepad(Event.which);
            Gamepad != nullptr && std::abs(NormalizeGamepadAxis(Event.value)) > StickKey.Press) {
            ActiveGamepad = Gamepad;
        }
    }

    static void ReadGamepad(OpenedGamepad& Gamepad) {
        GamepadFrame& Frame = Gamepad.Frame;
        const auto ReadAxis = [&Gamepad](SDL_GamepadAxis Axis) {
            return NormalizeGamepadAxis(SDL_GetGamepadAxis(Gamepad.Handle, Axis));
        };
        Frame.Connected = true;
        // SDL's stick Y grows downwards. The move stick is up-positive; the look stick matches the mouse.
        Frame.RawLeftStick = {ReadAxis(SDL_GAMEPAD_AXIS_LEFTX), -ReadAxis(SDL_GAMEPAD_AXIS_LEFTY)};
        Frame.RawRightStick = {ReadAxis(SDL_GAMEPAD_AXIS_RIGHTX), ReadAxis(SDL_GAMEPAD_AXIS_RIGHTY)};
        Frame.RawLeftTrigger = std::max(0.0f, ReadAxis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
        Frame.RawRightTrigger = std::max(0.0f, ReadAxis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));

        KeySet KeysDown;
        for (const GamepadButtonKey& Mapping : GamepadButtonKeys) {
            if (SDL_GetGamepadButton(Gamepad.Handle, Mapping.Button)) {
                KeysDown.Add(Mapping.Key);
            }
        }
        const auto AddTrigger = [&](KeyCode Key, f32 Value) {
            if (IsAnalogKeyHeld(TriggerKey, Value, Frame.KeysDown.Contains(Key))) {
                KeysDown.Add(Key);
            }
        };
        AddTrigger(KeyCode::GamepadLeftTrigger, Frame.RawLeftTrigger);
        AddTrigger(KeyCode::GamepadRightTrigger, Frame.RawRightTrigger);
        Gamepad.StickDirectionKey = FindStickDirectionKey(Frame.RawLeftStick, Gamepad.StickDirectionKey);
        KeysDown.Add(Gamepad.StickDirectionKey);
        const KeySet PreviousKeysDown = std::exchange(Frame.KeysDown, KeysDown);
        Frame.AddKeyDownChanges(PreviousKeysDown);
    }

    static void ReleaseGamepad(OpenedGamepad& Gamepad) noexcept {
        GamepadFrame Released{.Connected = true};
        Released.AddKeyTransitions(Gamepad.Frame);
        Released.AddKeyDownChanges(Gamepad.Frame.KeysDown);
        Gamepad.Frame = Released;
        Gamepad.StickDirectionKey = KeyCode::Count;
    }

    void ReadGamepads(InputFrame& Frame, bool HasFocus) {
        for (const std::unique_ptr<OpenedGamepad>& Gamepad : Gamepads) {
            if (HasFocus) {
                ReadGamepad(*Gamepad);
            } else {
                ReleaseGamepad(*Gamepad);
            }
            const std::optional<u32> Player = Seats.FindPlayer(SDL_GetGamepadID(Gamepad->Handle));
            if (LocalPlayerCount > 1u && Player.has_value()) {
                Frame.PlayerGamepads[*Player] = Gamepad->Frame;
            }
        }
        GamepadKeysDown = {};
        if (ActiveGamepad == nullptr) {
            return;
        }
        const GamepadFrame& Active = ActiveGamepad->Frame;
        GamepadKeysDown = Active.KeysDown;
        Frame.HasGamepadAnalog = HasFocus;
        Frame.RawLeftStick = Active.RawLeftStick;
        Frame.RawRightStick = Active.RawRightStick;
        Frame.RawLeftTrigger = Active.RawLeftTrigger;
        Frame.RawRightTrigger = Active.RawRightTrigger;
    }
#endif
};

Platform::Platform()
    : Impl(std::make_unique<ImplState>(PlatformConfig{})) {}

Platform::~Platform() {
    Shutdown();
}

core::Result<void> Platform::Initialize(const PlatformConfig& Config) {
    if (Impl->Initialized) {
        return {};
    }

    Impl = std::make_unique<ImplState>(Config);

    if (Config.Mode == PlatformMode::Headless) {
        Impl->Width = Config.Window.Width;
        Impl->Height = Config.Window.Height;
        Impl->Initialized = true;
        PLANA_LOG_INFO("Initialized Headless platform ({}x{} virtual)", Impl->Width, Impl->Height);
        return {};
    }

#if defined(PLANA_HEADLESS_ONLY)
    return core::Fail(core::ErrorCode::Unsupported, "window mode needs a build with PLANA_HEADLESS_ONLY=OFF");
#else
    // Without this Windows draws the unfinished Hangul in its own box and sends no SDL_EVENT_TEXT_EDITING.
    SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
    // The click that brings the window to the front also does what it points at.
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        return core::Fail(core::ErrorCode::DeviceLost, std::format("SDL video did not start: {}", SDL_GetError()));
    }
    Impl->SdlInitialized = true;

    if (SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        Impl->SdlGamepadInitialized = true;
    } else {
        PLANA_LOG_WARN("Gamepads are not available: {}", SDL_GetError());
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
        static_cast<i32>(Config.Window.Width),
        static_cast<i32>(Config.Window.Height),
        Flags
    );
    if (Impl->SdlWindow == nullptr) {
        const std::string Reason = std::format("the window cannot be created: {}", SDL_GetError());
        Impl->CloseAllGamepads();
        if (Impl->SdlGamepadInitialized) {
            SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
            Impl->SdlGamepadInitialized = false;
        }
        SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
        Impl->SdlInitialized = false;
        return core::Fail(core::ErrorCode::DeviceLost, Reason);
    }

    Impl->ReadUnmaximizedPlacement();

    i32 ActualWidth = 0;
    i32 ActualHeight = 0;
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

    PLANA_LOG_INFO("Initialized SDL3 Window '{}' ({}x{})", Config.Window.Title, Impl->Width, Impl->Height);
    return {};
#endif
}

void Platform::Shutdown() {
    if (!Impl->Initialized) {
        return;
    }

#if !defined(PLANA_HEADLESS_ONLY)
    Impl->CloseAllGamepads();
    UnlockMouse();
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

    Impl->Devices.Clear();
    Impl->Game.Clear();
    Impl->MouseLocked = false;
    Impl->Initialized = false;
}

bool Platform::IsInitialized() const noexcept {
    return Impl->Initialized;
}

InputFrame Platform::PollEvents(u64 Tick, f32 DeltaSec) {
    Impl->LastPolledTick = Tick;
    if (std::optional<InputFrame> Queued = Impl->TakeInjectedFrame(Tick, DeltaSec)) {
        return *Queued;
    }

    InputFrame Frame{};
    Frame.Tick = Tick;
    Frame.DeltaSec = DeltaSec;

#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->Config.Mode == PlatformMode::Window && Impl->SdlWindow != nullptr) {
        const auto ReleaseHeldInput = [this] {
            Impl->KeyboardMouseKeysDown = {};
            for (const std::unique_ptr<ImplState::OpenedGamepad>& Gamepad : Impl->Gamepads) {
                ImplState::ReleaseGamepad(*Gamepad);
            }
            SDL_CaptureMouse(false);
            UnlockMouse();
        };
        for (const std::unique_ptr<ImplState::OpenedGamepad>& Gamepad : Impl->Gamepads) {
            Gamepad->Frame.ClearKeyTransitions();
        }
        SDL_Event Event{};
        while (SDL_PollEvent(&Event)) {
            switch (Event.type) {
                case SDL_EVENT_QUIT:
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                    Impl->RequestClose();
                    break;

                case SDL_EVENT_WINDOW_MINIMIZED:
                    Impl->Width = 0;
                    Impl->Height = 0;
                    ReleaseHeldInput();
                    break;

                case SDL_EVENT_WINDOW_MAXIMIZED:
                case SDL_EVENT_WINDOW_RESTORED:
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                    Impl->RefreshPixelSize();
                    break;

                case SDL_EVENT_WINDOW_FOCUS_LOST:
                    ReleaseHeldInput();
                    Frame.FocusLost = true;
                    break;

                // SDL also sends these for what was already connected at start.
                case SDL_EVENT_GAMEPAD_ADDED:
                    Impl->OpenGamepad(Event.gdevice.which);
                    break;

                case SDL_EVENT_GAMEPAD_REMOVED:
                    Impl->CloseGamepad(Event.gdevice.which, Frame);
                    break;

                case SDL_EVENT_JOYSTICK_ADDED:
                    ImplState::LogIfNotGamepad(Event.jdevice.which);
                    break;

                case SDL_EVENT_KEY_DOWN:
                case SDL_EVENT_KEY_UP: {
                    const bool Down = (Event.type == SDL_EVENT_KEY_DOWN);
                    const bool Pressed = Down && !Event.key.repeat;
                    if (Pressed && Event.key.scancode == SDL_SCANCODE_PRINTSCREEN) {
                        Impl->ScreenshotKeyPressed = true;
                    }
                    if (Down && Event.key.scancode == SDL_SCANCODE_RETURN && (Event.key.mod & SDL_KMOD_ALT) != 0 &&
                        Impl->FullScreenKeyEnabled) {
                        if (Pressed) {
                            SetWindowFullScreen(!IsWindowFullScreen());
                        }
                        break;
                    }
                    Impl->RecordKeyEvent(Event.key, Down, Frame);
                    break;
                }

                case SDL_EVENT_MOUSE_MOTION:
                    Impl->PointerPosition = core::Vec2{Event.motion.x, Event.motion.y};
                    Frame.LookDelta.x += Event.motion.xrel;
                    Frame.LookDelta.y += Event.motion.yrel;
                    break;

                case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                    Impl->PointerPosition.reset();
                    break;

                case SDL_EVENT_MOUSE_WHEEL:
                    Frame.ScrollDelta += Event.wheel.y;
                    break;

                case SDL_EVENT_TEXT_INPUT:
                    if (Impl->TextInputOn && Event.text.text != nullptr) {
                        Impl->Text.Type(Event.text.text);
                    }
                    break;

                case SDL_EVENT_TEXT_EDITING:
                    if (Impl->TextInputOn) {
                        Impl->Text.Composition = Event.edit.text != nullptr ? Event.edit.text : "";
                    }
                    break;

                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                case SDL_EVENT_MOUSE_BUTTON_UP:
                    Impl->RecordMouseButton(Event.button, Event.type == SDL_EVENT_MOUSE_BUTTON_DOWN, Frame);
                    break;

                case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                case SDL_EVENT_GAMEPAD_BUTTON_UP:
                    Impl->RecordGamepadButton(Event.gbutton, Event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, Frame);
                    break;

                case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                    Impl->RecordGamepadAxis(Event.gaxis);
                    break;

                case SDL_EVENT_DROP_FILE:
                    if (Event.drop.data != nullptr) {
                        // The system holds back the motion while a file is dragged.
                        Impl->PointerPosition = core::Vec2{Event.drop.x, Event.drop.y};
                        Impl->AddOpenedFile(Event.drop.data);
                    }
                    break;

                default:
                    break;
            }
        }
        Frame.WindowFocused = HasWindowFocus();
        Impl->ReadGamepads(Frame, Frame.WindowFocused);
    }
#endif

    Impl->FinishFrame(Frame);
    return Frame;
}

void Platform::InjectInput(const InputFrame& Frame) {
    Impl->Devices.Add(Frame);
}

void Platform::InjectGameInput(const InputFrame& Frame) {
    Impl->Game.Add(Frame);
}

InputFrame Platform::TakeGameInput(const InputFrame& Devices) {
    KeySet KeysDown = Impl->GameKeysDown.value_or(Devices.KeysDown.Without(Devices.KeysPressed));
    if (std::optional<InputFrame> Injected = Impl->Game.Take(Devices.Tick, Devices.DeltaSec, KeysDown)) {
        Injected->ForGame = true;
        Injected->QuitRequested = Devices.QuitRequested;
        Impl->GameKeysDown = KeysDown;
        return *std::move(Injected);
    }
    InputFrame Own = Devices;
    if (const std::optional<KeySet> Before = std::exchange(Impl->GameKeysDown, std::nullopt)) {
        Own.AddKeyDownChanges(*Before);
    }
    return Own;
}

void Platform::SetLocalPlayerCount(u32 Count) {
    Impl->LocalPlayerCount = Count;
#if !defined(PLANA_HEADLESS_ONLY)
    Impl->Seats.SetPlayers(Count);
#endif
}

bool Platform::ConsumeScreenshotKeyPress() noexcept {
    return std::exchange(Impl->ScreenshotKeyPressed, false);
}

#if !defined(PLANA_HEADLESS_ONLY)
namespace {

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

core::Result<void> Platform::CopyImageToClipboard(
    [[maybe_unused]] u32 Width,
    [[maybe_unused]] u32 Height,
    [[maybe_unused]] std::span<const u8> Rgba8,
    [[maybe_unused]] std::span<const u8> Png
) {
#if defined(PLANA_HEADLESS_ONLY)
    return core::Fail(core::ErrorCode::Unsupported, "this build has no window or clipboard");
#else
    if (!Impl->SdlInitialized || Impl->Config.Mode != PlatformMode::Window) {
        return core::Fail(core::ErrorCode::Refused, "the clipboard is reached only in window mode");
    }
    auto Image = std::make_unique<ClipboardImage>();
    Image->Bmp = EncodeBmpRgb24(Width, Height, Rgba8);
    if (Image->Bmp.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} RGBA bytes are not a {}x{} image", Rgba8.size(), Width, Height)
        );
    }
    Image->Png.assign(Png.begin(), Png.end());
    std::array<const char*, 2> MimeTypes{"image/bmp", "image/png"};
    const size_t MimeCount = Image->Png.empty() ? 1U : 2U;
    ClipboardImage* Owned = Image.release();
    if (!SDL_SetClipboardData(ProvideClipboardImage, ReleaseClipboardImage, Owned, MimeTypes.data(), MimeCount)) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("SDL_SetClipboardData failed: {}", SDL_GetError()));
    }
    return {};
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
    PutU32(22, Height);
    PutU16(26, 1);
    PutU16(28, 24);
    PutU32(30, 0);
    PutU32(34, PixelBytes);
    PutU32(38, 2835);
    PutU32(42, 2835);

    for (u32 Row = 0; Row < Height; ++Row) {
        const usize SourceRow = static_cast<usize>(Height - 1U - Row) * Width * 4ULL;
        usize Destination = FileHeaderBytes + InfoHeaderBytes + (static_cast<usize>(Row) * RowBytes);
        for (u32 Column = 0; Column < Width; ++Column) {
            const usize Source = SourceRow + (static_cast<usize>(Column) * 4ULL);
            Out[Destination++] = Rgba8[Source + 2];
            Out[Destination++] = Rgba8[Source + 1];
            Out[Destination++] = Rgba8[Source + 0];
        }
    }
    return Out;
}

bool Platform::LockMouse() noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow != nullptr && SDL_SetWindowRelativeMouseMode(Impl->SdlWindow, true)) {
        Impl->MouseLocked = true;
    }
#endif
    return Impl->MouseLocked;
}

void Platform::UnlockMouse() noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->MouseLocked && !SDL_SetWindowRelativeMouseMode(Impl->SdlWindow, false)) {
        PLANA_LOG_WARN("The window keeps the mouse: {}", SDL_GetError());
        return;
    }
#endif
    Impl->MouseLocked = false;
}

bool Platform::IsMouseLocked() const noexcept {
    return Impl->MouseLocked;
}

GamepadFamily Platform::GetGamepadFamily() const noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->ActiveGamepad != nullptr) {
        switch (SDL_GetGamepadType(Impl->ActiveGamepad->Handle)) {
            case SDL_GAMEPAD_TYPE_PS3:
            case SDL_GAMEPAD_TYPE_PS4:
            case SDL_GAMEPAD_TYPE_PS5:
                return GamepadFamily::PlayStation;
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
                return GamepadFamily::Switch;
            default:
                return GamepadFamily::Xbox;
        }
    }
#endif
    return GamepadFamily::Xbox;
}

void Platform::RaiseWindow() noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow == nullptr) {
        return;
    }
    if ((SDL_GetWindowFlags(Impl->SdlWindow) & SDL_WINDOW_MINIMIZED) != 0) {
        SDL_RestoreWindow(Impl->SdlWindow);
    }
    SDL_RaiseWindow(Impl->SdlWindow);
#endif
}

void Platform::FlashWindow() noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow != nullptr) {
        SDL_FlashWindow(Impl->SdlWindow, SDL_FLASH_UNTIL_FOCUSED);
    }
#endif
}

bool Platform::HasWindowFocus() const noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow != nullptr) {
        return (SDL_GetWindowFlags(Impl->SdlWindow) & SDL_WINDOW_INPUT_FOCUS) != 0;
    }
#endif
    return true;
}

void Platform::SetWindowTitle([[maybe_unused]] const std::string& Title) noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow != nullptr) {
        SDL_SetWindowTitle(Impl->SdlWindow, Title.c_str());
    }
#endif
}

std::optional<WindowPlacement> Platform::GetWindowPlacement() const noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow == nullptr) {
        return std::nullopt;
    }
    const SDL_WindowFlags Flags = SDL_GetWindowFlags(Impl->SdlWindow);
    if ((Flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_HIDDEN)) != 0) {
        return std::nullopt;
    }
    const bool Maximized = (Flags & SDL_WINDOW_MAXIMIZED) != 0;
    if (!Maximized) {
        Impl->ReadUnmaximizedPlacement();
    }
    WindowPlacement Placement = Impl->UnmaximizedPlacement;
    Placement.Maximized = Maximized;
    return Placement;
#else
    return std::nullopt;
#endif
}

void Platform::SetWindowPlacement([[maybe_unused]] const WindowPlacement& Placement) noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow == nullptr) {
        return;
    }
    if (Placement.Maximized && (SDL_GetWindowFlags(Impl->SdlWindow) & SDL_WINDOW_MAXIMIZED) != 0) {
        Impl->UnmaximizedPlacement = Placement;
        return;
    }
    SDL_RestoreWindow(Impl->SdlWindow);
    Impl->PlaceWindow(Placement);
    if (Placement.Maximized) {
        SDL_MaximizeWindow(Impl->SdlWindow);
    }
#endif
}

void Platform::SetSmallestWindowSize([[maybe_unused]] u32 Width, [[maybe_unused]] u32 Height) noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow != nullptr) {
        SDL_SetWindowMinimumSize(Impl->SdlWindow, static_cast<i32>(Width), static_cast<i32>(Height));
    }
#endif
}

f32 Platform::GetDisplayScale() const noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    // 0 when SDL cannot tell.
    if (const f32 Scale = Impl->SdlWindow != nullptr ? SDL_GetWindowDisplayScale(Impl->SdlWindow) : 0.0f;
        Scale > 0.0f) {
        return Scale;
    }
#endif
    return 1.0f;
}

void Platform::SetWindowFullScreen([[maybe_unused]] bool FullScreen) noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow != nullptr && !SDL_SetWindowFullscreen(Impl->SdlWindow, FullScreen)) {
        PLANA_LOG_WARN("The window could not {} full screen: {}", FullScreen ? "enter" : "leave", SDL_GetError());
    }
#endif
}

bool Platform::IsWindowFullScreen() const noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow != nullptr) {
        return (SDL_GetWindowFlags(Impl->SdlWindow) & SDL_WINDOW_FULLSCREEN) != 0;
    }
#endif
    return false;
}

void Platform::SetFullScreenKeyEnabled(bool Enabled) noexcept {
    Impl->FullScreenKeyEnabled = Enabled;
}

void Platform::SetConfirmOnClose(bool Asks) noexcept {
    Impl->ConfirmOnClose = Asks;
}

bool Platform::TakeCloseRequest() noexcept {
    return std::exchange(Impl->CloseRequested, false);
}

void Platform::RequestQuit() noexcept {
    Impl->QuitRequested = true;
}

bool Platform::ShouldQuit() const noexcept {
    return Impl->QuitRequested;
}

u32 Platform::GetWindowWidth() const noexcept {
    return Impl->Width;
}

u32 Platform::GetWindowHeight() const noexcept {
    return Impl->Height;
}

WindowSafeArea Platform::GetWindowSafeArea() const noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    SDL_Rect Safe{};
    if (Impl->SdlWindow != nullptr) {
        if (!SDL_GetWindowSafeArea(Impl->SdlWindow, &Safe)) {
            return WindowSafeArea{};
        }
        const f32 Density = SDL_GetWindowPixelDensity(Impl->SdlWindow);
        const auto ToPixels = [Density](i32 Value) {
            return static_cast<u32>(std::max(0.0f, std::round(static_cast<f32>(Value) * Density)));
        };
        const u32 Left = ToPixels(Safe.x);
        const u32 Top = ToPixels(Safe.y);
        const u32 Right = ToPixels(Safe.x + Safe.w);
        const u32 Bottom = ToPixels(Safe.y + Safe.h);
        return WindowSafeArea{
            .LeftPixels = Left,
            .TopPixels = Top,
            .RightPixels = Impl->Width > Right ? Impl->Width - Right : 0u,
            .BottomPixels = Impl->Height > Bottom ? Impl->Height - Bottom : 0u,
        };
    }
#endif
    return Impl->Config.Window.HeadlessSafeArea;
}

std::vector<std::string> Platform::GetPreferredLanguages() const {
    std::vector<std::string> Languages;
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow == nullptr) {
        return Languages;
    }
    i32 Count = 0;
    SDL_Locale** Locales = SDL_GetPreferredLocales(&Count);
    if (Locales == nullptr) {
        return Languages;
    }
    for (i32 Index = 0; Index < Count; ++Index) {
        const SDL_Locale* Locale = Locales[Index];
        if (Locale == nullptr || Locale->language == nullptr) {
            continue;
        }
        std::string Code = Locale->language;
        if (Locale->country != nullptr && Locale->country[0] != '\0') {
            Code = std::format("{}-{}", Code, Locale->country);
        }
        std::ranges::transform(Code, Code.begin(), [](char Character) {
            return static_cast<char>(std::tolower(static_cast<u8>(Character)));
        });
        Languages.push_back(std::move(Code));
    }
    SDL_free(static_cast<void*>(Locales));
#endif
    return Languages;
}

void* Platform::GetNativeWindowHandle() const noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    return Impl->SdlWindow;
#else
    return nullptr;
#endif
}

TextInputFrame Platform::TakeTextInput() {
    std::vector<TextEdit>& Edits = Impl->Text.Edits;
    // Enter, Tab and Escape may end the typing or go on in another field: what follows waits for the next frame.
    const auto Leaves = [](const TextEdit& Edit) {
        return Edit.Key == KeyCode::Enter || Edit.Key == KeyCode::Tab || Edit.Key == KeyCode::Escape;
    };
    const auto Leaving = std::ranges::find_if(Edits, Leaves);
    const auto End = Leaving == Edits.end() ? Leaving : std::next(Leaving);
    TextInputFrame Taken{
        .Composition = End == Edits.end() ? Impl->Text.Composition : std::string(),
        .Edits = {std::make_move_iterator(Edits.begin()), std::make_move_iterator(End)},
    };
    Edits.erase(Edits.begin(), End);
    return Taken;
}

void Platform::InjectTextInput(std::string_view Typed) {
    if (Impl->TextInputOn) {
        Impl->Text.Type(Typed);
    }
}

void Platform::InjectTextEditKey(KeyCode Key, bool Shift) {
    if (Impl->TextInputOn) {
        Impl->Text.Edits.push_back(TextEdit{.Key = Key, .Shift = Shift});
    }
}

std::vector<std::string> Platform::TakeOpenedFiles() {
    std::scoped_lock Lock(Impl->OpenedFilesMutex);
    return std::exchange(Impl->OpenedFiles, {});
}

std::vector<std::string> Platform::TakePickedFiles() {
    std::scoped_lock Lock(Impl->OpenedFilesMutex);
    return std::exchange(Impl->PickedFiles, {});
}

std::optional<std::string> Platform::TakeOpenFileDialogError() {
    std::scoped_lock Lock(Impl->OpenedFilesMutex);
    return std::exchange(Impl->OpenDialogError, std::nullopt);
}

void Platform::InjectOpenedFile(std::string_view Path) {
    Impl->AddOpenedFile(Path);
}

bool Platform::ShowOpenFileDialog(
    [[maybe_unused]] std::string_view FilterName,
    [[maybe_unused]] std::string_view Extensions
) {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow == nullptr) {
        return false;
    }
    Impl->OpenDialogFilterName = FilterName;
    Impl->OpenDialogExtensions = Extensions;
    const auto OnPicked = [](void* UserData, const char* const* Files, i32) {
        auto* const Self = static_cast<ImplState*>(UserData);
        if (Files == nullptr) {
            std::scoped_lock Lock(Self->OpenedFilesMutex);
            Self->OpenDialogError = SDL_GetError();
            return;
        }
        for (const char* const* File = Files; *File != nullptr; ++File) {
            std::scoped_lock Lock(Self->OpenedFilesMutex);
            Self->PickedFiles.emplace_back(*File);
        }
    };
    Impl->OpenDialogFilter = SDL_DialogFileFilter{
        .name = Impl->OpenDialogFilterName.c_str(),
        .pattern = Impl->OpenDialogExtensions.c_str(),
    };
    SDL_ShowOpenFileDialog(OnPicked, Impl.get(), Impl->SdlWindow, &Impl->OpenDialogFilter, 1, nullptr, true);
    return true;
#else
    return false;
#endif
}

void Platform::SetTextInput(const TextInputRequest& Request) noexcept {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlWindow != nullptr) {
        if (Request.On) {
            const SDL_Rect Area{
                .x = static_cast<i32>(Request.AreaMinPixels.x),
                .y = static_cast<i32>(Request.AreaMinPixels.y),
                .w = static_cast<i32>(Request.AreaSizePixels.x),
                .h = static_cast<i32>(Request.AreaSizePixels.y),
            };
            SDL_SetTextInputArea(Impl->SdlWindow, &Area, static_cast<i32>(Request.CaretOffsetPixels));
        }
        if (Request.DropComposition) {
            SDL_ClearComposition(Impl->SdlWindow);
        }
        if (Request.On && !Impl->TextInputOn) {
            SDL_StartTextInput(Impl->SdlWindow);
        } else if (!Request.On && Impl->TextInputOn) {
            SDL_StopTextInput(Impl->SdlWindow);
        }
    }
#endif
    if (!Request.On || Request.DropComposition) {
        Impl->Text = TextInputFrame{};
    }
    Impl->TextInputOn = Request.On;
}

std::string Platform::GetClipboardText() const {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlInitialized) {
        char* Text = SDL_GetClipboardText();
        std::string Copied = Text != nullptr ? Text : "";
        SDL_free(Text);
        return Copied;
    }
#endif
    return Impl->HeadlessClipboard;
}

void Platform::SetClipboardText(const std::string& Text) {
#if !defined(PLANA_HEADLESS_ONLY)
    if (Impl->SdlInitialized) {
        SDL_SetClipboardText(Text.c_str());
        return;
    }
#endif
    Impl->HeadlessClipboard = Text;
}

core::Json Platform::Inspect() const {
    bool GamepadConnected = false;
    bool IsMaximized = Impl->Config.Window.Maximized;
#if !defined(PLANA_HEADLESS_ONLY)
    GamepadConnected = (Impl->ActiveGamepad != nullptr);
    if (Impl->SdlWindow != nullptr) {
        IsMaximized = (SDL_GetWindowFlags(Impl->SdlWindow) & SDL_WINDOW_MAXIMIZED) != 0;
    }
#endif
    return core::Json{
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
