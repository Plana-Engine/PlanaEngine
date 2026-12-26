#if !defined(PLANA_HEADLESS_ONLY)

#include <SDL3/SDL.h>

#include <catch2/catch_test_macros.hpp>

#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/InputPrompt.h"
#include "plana/platform/Platform.h"

using namespace plana;
using platform::GamepadFamily;
using platform::InputFrame;
using platform::KeyCode;

namespace {

struct GamepadModel {
    u16 Vendor;
    u16 Product;
};
constexpr GamepadModel XboxOne{.Vendor = 0x045e, .Product = 0x02ea};
constexpr GamepadModel DualSense{.Vendor = 0x054c, .Product = 0x0ce6};
constexpr GamepadModel SwitchPro{.Vendor = 0x057e, .Product = 0x2009};

// A gamepad SDL itself simulates: everything after the driver runs as with a real one.
class VirtualGamepad {
public:
    explicit VirtualGamepad(const GamepadModel& Model) {
        SDL_VirtualJoystickDesc Description{};
        SDL_INIT_INTERFACE(&Description);
        Description.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        Description.vendor_id = Model.Vendor;
        Description.product_id = Model.Product;
        Description.naxes = SDL_GAMEPAD_AXIS_COUNT;
        Description.nbuttons = SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1;
        Id = SDL_AttachVirtualJoystick(&Description);
        INFO(SDL_GetError());
        REQUIRE(Id != 0);
        Joystick = SDL_OpenJoystick(Id);
        REQUIRE(Joystick != nullptr);
    }

    ~VirtualGamepad() {
        Unplug();
    }

    VirtualGamepad(const VirtualGamepad&) = delete;
    VirtualGamepad& operator=(const VirtualGamepad&) = delete;

    void Button(SDL_GamepadButton Button, bool Down) {
        REQUIRE(SDL_SetJoystickVirtualButton(Joystick, Button, Down));
    }

    void Stick(SDL_GamepadAxis Axis, f32 Value) {
        REQUIRE(SDL_SetJoystickVirtualAxis(Joystick, Axis, static_cast<Sint16>(Value * 32767.0f)));
    }

    // A trigger rests at the lowest axis value.
    void Trigger(SDL_GamepadAxis Axis, f32 Pull) {
        Stick(Axis, (Pull * 2.0f) - 1.0f);
    }

    void Unplug() {
        if (Joystick != nullptr) {
            SDL_CloseJoystick(Joystick);
            SDL_DetachVirtualJoystick(Id);
            Joystick = nullptr;
        }
    }

private:
    SDL_JoystickID Id = 0;
    SDL_Joystick* Joystick = nullptr;
};

// A window on SDL's dummy video driver that sees only the simulated gamepads, not one plugged into this computer.
class GamepadWindow {
public:
    GamepadWindow() {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
        SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0x045e/0x02ea,0x054c/0x0ce6,0x057e/0x2009");
        REQUIRE(Window.Initialize(platform::PlatformConfig{.Mode = platform::PlatformMode::Window}));
        Poll();
        REQUIRE(Window.HasWindowFocus());
    }

    ~GamepadWindow() {
        Window.Shutdown();
        SDL_ResetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT);
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    }

    GamepadWindow(const GamepadWindow&) = delete;
    GamepadWindow& operator=(const GamepadWindow&) = delete;

    InputFrame Poll() {
        return Window.PollEvents(++Tick, 1.0f / 60.0f);
    }

    void SetLocalPlayerCount(u32 Count) {
        Window.SetLocalPlayerCount(Count);
    }

    [[nodiscard]] GamepadFamily Family() const {
        return Window.GetGamepadFamily();
    }

private:
    platform::Platform Window;
    u64 Tick = 0;
};

}  // namespace

TEST_CASE("The gamepad used last drives the game when several are connected", "[input][gamepad]") {
    GamepadWindow Window;
    VirtualGamepad Xbox(XboxOne);
    VirtualGamepad PlayStation(DualSense);
    CHECK(Window.Poll().HasGamepadAnalog);
    CHECK(Window.Family() == GamepadFamily::Xbox);

    Xbox.Button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    CHECK(Window.Poll().WasKeyPressed(KeyCode::GamepadSouth));

    PlayStation.Button(SDL_GAMEPAD_BUTTON_WEST, true);
    const InputFrame Switched = Window.Poll();
    CHECK(Switched.WasKeyPressed(KeyCode::GamepadWest));
    CHECK(Switched.WasKeyReleased(KeyCode::GamepadSouth));
    CHECK(Window.Family() == GamepadFamily::PlayStation);

    Xbox.Stick(SDL_GAMEPAD_AXIS_LEFTY, -1.0f);
    CHECK(Window.Poll().RawLeftStick.y > 0.9f);
    CHECK(Window.Family() == GamepadFamily::Xbox);
}

TEST_CASE("A gamepad can be unplugged and plugged in while the game runs", "[input][gamepad]") {
    GamepadWindow Window;
    VirtualGamepad PlayStation(DualSense);
    VirtualGamepad Switch(SwitchPro);
    PlayStation.Button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    REQUIRE(Window.Poll().IsKeyDown(KeyCode::GamepadSouth));

    PlayStation.Unplug();
    const InputFrame OneLeft = Window.Poll();
    CHECK(OneLeft.WasKeyReleased(KeyCode::GamepadSouth));
    CHECK_FALSE(OneLeft.LastGamepadUnplugged);
    CHECK(Window.Family() == GamepadFamily::Switch);

    Switch.Unplug();
    const InputFrame NoneLeft = Window.Poll();
    CHECK(NoneLeft.LastGamepadUnplugged);
    CHECK_FALSE(NoneLeft.HasGamepadAnalog);
    CHECK_FALSE(Window.Poll().LastGamepadUnplugged);

    VirtualGamepad Again(DualSense);
    Again.Button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    CHECK(Window.Poll().WasKeyPressed(KeyCode::GamepadSouth));
    CHECK(Window.Family() == GamepadFamily::PlayStation);
}

TEST_CASE("A trigger pull is one key press", "[input][gamepad]") {
    GamepadWindow Window;
    VirtualGamepad Gamepad(XboxOne);
    CHECK_FALSE(Window.Poll().IsKeyDown(KeyCode::GamepadRightTrigger));

    Gamepad.Trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0.35f);
    CHECK(Window.Poll().WasKeyPressed(KeyCode::GamepadRightTrigger));
    Gamepad.Trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0.25f);
    const InputFrame Trembling = Window.Poll();
    CHECK(Trembling.IsKeyDown(KeyCode::GamepadRightTrigger));
    CHECK_FALSE(Trembling.IsKeyDown(KeyCode::GamepadLeftTrigger));
    Gamepad.Trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0.1f);
    CHECK(Window.Poll().WasKeyReleased(KeyCode::GamepadRightTrigger));
}

TEST_CASE("A left stick push moves a menu by one step", "[input][gamepad]") {
    GamepadWindow Window;
    VirtualGamepad Gamepad(XboxOne);
    const platform::InputBindingsParams Bindings{};
    const auto Moved = [&](core::StringId Action, const InputFrame& Frame) {
        return platform::InputActionMap::WasContextActionPressed(Bindings, platform::UiInputContext, Action, Frame);
    };

    Gamepad.Stick(SDL_GAMEPAD_AXIS_LEFTY, 0.8f);
    CHECK(Moved(platform::UiDownAction, Window.Poll()));

    Gamepad.Stick(SDL_GAMEPAD_AXIS_LEFTX, 0.9f);
    const InputFrame Diagonal = Window.Poll();
    CHECK_FALSE(Moved(platform::UiDownAction, Diagonal));
    CHECK_FALSE(Moved(platform::UiRightAction, Diagonal));

    Gamepad.Stick(SDL_GAMEPAD_AXIS_LEFTY, 0.0f);
    CHECK(Moved(platform::UiRightAction, Window.Poll()));
}

TEST_CASE("Two local players each play with their own gamepad", "[input][gamepad]") {
    GamepadWindow Window;
    VirtualGamepad First(XboxOne);
    VirtualGamepad Second(DualSense);
    Window.Poll();
    First.Button(SDL_GAMEPAD_BUTTON_WEST, true);
    CHECK_FALSE(Window.Poll().PlayerGamepads[0].Connected);

    Window.SetLocalPlayerCount(2u);
    First.Button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    Second.Stick(SDL_GAMEPAD_AXIS_LEFTY, -1.0f);
    const InputFrame Both = Window.Poll();
    const bool FirstIsPlayer0 = Both.ForLocalPlayer(0u).WasKeyPressed(KeyCode::GamepadSouth);
    const u32 FirstPlayer = FirstIsPlayer0 ? 0u : 1u;
    const u32 SecondPlayer = 1u - FirstPlayer;
    CHECK(Both.ForLocalPlayer(FirstPlayer).WasKeyPressed(KeyCode::GamepadSouth));
    CHECK(Both.ForLocalPlayer(FirstPlayer).RawLeftStick.y == 0.0f);
    CHECK_FALSE(Both.ForLocalPlayer(SecondPlayer).IsKeyDown(KeyCode::GamepadSouth));
    CHECK(Both.ForLocalPlayer(SecondPlayer).RawLeftStick.y > 0.9f);

    First.Button(SDL_GAMEPAD_BUTTON_SOUTH, false);
    CHECK(Window.Poll().ForLocalPlayer(FirstPlayer).WasKeyReleased(KeyCode::GamepadSouth));

    First.Unplug();
    const InputFrame Unplugged = Window.Poll();
    CHECK_FALSE(Unplugged.ForLocalPlayer(FirstPlayer).HasGamepadAnalog);
    CHECK(Unplugged.ForLocalPlayer(SecondPlayer).HasGamepadAnalog);
}

#endif
