#include <catch2/catch_test_macros.hpp>
#include <optional>

#include "plana/core/Types.h"
#include "plana/platform/GamepadSeats.h"
#include "plana/platform/InputFrame.h"

using namespace plana;
using platform::GamepadSeats;
using platform::InputFrame;
using platform::KeyCode;

TEST_CASE("Later players get the gamepads first, because player 0 has the keyboard", "[input][gamepad]") {
    GamepadSeats Seats;
    Seats.Connect(10u);
    CHECK(Seats.FindPlayer(10u) == std::optional(0u));

    Seats.SetPlayers(2u);
    CHECK(Seats.FindPlayer(10u) == std::optional(1u));
    Seats.Connect(11u);
    CHECK(Seats.FindPlayer(10u) == std::optional(1u));
    CHECK(Seats.FindPlayer(11u) == std::optional(0u));

    Seats.Connect(12u);
    CHECK_FALSE(Seats.FindPlayer(12u).has_value());
    Seats.Disconnect(10u);
    CHECK(Seats.FindPlayer(12u) == std::optional(1u));
    CHECK(Seats.FindPlayer(11u) == std::optional(0u));

    Seats.Disconnect(12u);
    CHECK_FALSE(Seats.FindPlayer(12u).has_value());
    Seats.Connect(13u);
    CHECK(Seats.FindPlayer(13u) == std::optional(1u));
}

TEST_CASE("A local player's input holds their own gamepad, and the keyboard only for player 0", "[input][gamepad]") {
    InputFrame All{};
    All.SetKeyDown(KeyCode::KeyW, true);
    All.InjectedMove = core::Vec2{0.0f, 1.0f};
    // What the gamepads do together: player 1 pressed South.
    All.SetKeyDown(KeyCode::GamepadSouth, true);
    All.HasGamepadAnalog = true;
    All.RawLeftStick = core::Vec2{1.0f, 0.0f};
    platform::GamepadFrame& Second = All.PlayerGamepads[1];
    Second.Connected = true;
    Second.KeysDown.Add(KeyCode::GamepadSouth);
    Second.KeysPressed.Add(KeyCode::GamepadSouth);
    Second.RawLeftStick = core::Vec2{1.0f, 0.0f};

    const InputFrame Player0 = All.ForLocalPlayer(0u);
    CHECK(Player0.IsKeyDown(KeyCode::KeyW));
    CHECK(Player0.InjectedMove.y == 1.0f);
    CHECK_FALSE(Player0.IsKeyDown(KeyCode::GamepadSouth));
    CHECK_FALSE(Player0.HasGamepadAnalog);
    CHECK(Player0.RawLeftStick.x == 0.0f);

    const InputFrame Player1 = All.ForLocalPlayer(1u);
    CHECK_FALSE(Player1.IsKeyDown(KeyCode::KeyW));
    CHECK(Player1.InjectedMove.y == 0.0f);
    CHECK(Player1.WasKeyPressed(KeyCode::GamepadSouth));
    CHECK(Player1.HasGamepadAnalog);
    CHECK(Player1.RawLeftStick.x == 1.0f);

    const InputFrame Player2 = All.ForLocalPlayer(2u);
    CHECK_FALSE(Player2.IsKeyDown(KeyCode::GamepadSouth));
    CHECK_FALSE(Player2.HasGamepadAnalog);
}
