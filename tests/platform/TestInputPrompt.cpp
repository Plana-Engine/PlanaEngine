#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <string_view>

#include "TestPaths.h"
#include "plana/core/EnumNames.h"
#include "plana/core/StringId.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/InputPrompt.h"

using namespace plana;
using platform::GamepadFamily;
using platform::InputDeviceKind;
using platform::KeyCode;

namespace {

[[nodiscard]] platform::InputFrame Pressed(KeyCode Key) {
    platform::InputFrame Frame{};
    Frame.RecordKeyEvent(Key, true);
    return Frame;
}

[[nodiscard]] std::string ActionImage(
    const platform::InputBindingsParams& Bindings,
    const platform::InputPromptParams& Images,
    InputDeviceKind Device,
    GamepadFamily Family,
    core::StringId Action
) {
    const platform::InputNameMap<std::string> Found =
        platform::ResolveActionImages(Bindings, "Default"_id, Images, Device, Family);
    const auto It = Found.find(Action);
    return It != Found.end() ? It->second : std::string("<none>");
}

[[nodiscard]] platform::InputBindingsParams MakeGameBindings() {
    platform::InputBindingsParams Bindings{};
    Bindings.Contexts[platform::DefaultInputContext].Actions = {
        {"interact"_id, {{KeyCode::KeyE, KeyCode::KeyF, KeyCode::GamepadWest}}},
        {"jump"_id, {{KeyCode::Space, KeyCode::GamepadSouth}}},
        {"primary_action"_id, {{KeyCode::MouseLeft}}},
        {"sprint"_id, {{KeyCode::LeftShift}}},
    };
    return Bindings;
}

}  // namespace

TEST_CASE("The last used device follows gamepad and keyboard or mouse use", "[input][input_prompt]") {
    InputDeviceKind Device = InputDeviceKind::KeyboardMouse;

    Device = platform::ResolveInputDevice(Pressed(KeyCode::GamepadSouth), Device);
    CHECK(Device == InputDeviceKind::Gamepad);

    platform::InputFrame Idle{};
    Idle.HasGamepadAnalog = true;
    CHECK(platform::ResolveInputDevice(Idle, Device) == InputDeviceKind::Gamepad);

    Device = platform::ResolveInputDevice(Pressed(KeyCode::KeyE), Device);
    CHECK(Device == InputDeviceKind::KeyboardMouse);

    platform::InputFrame Stick{};
    Stick.RawLeftStick = core::Vec2{0.0f, 0.9f};
    Device = platform::ResolveInputDevice(Stick, Device);
    CHECK(Device == InputDeviceKind::Gamepad);

    platform::InputFrame Mouse{};
    Mouse.LookDelta = core::Vec2{3.0f, 0.0f};
    Device = platform::ResolveInputDevice(Mouse, Device);
    CHECK(Device == InputDeviceKind::KeyboardMouse);

    platform::InputFrame RestingStick{};
    RestingStick.RawLeftStick = core::Vec2{0.1f, 0.0f};
    CHECK(platform::ResolveInputDevice(RestingStick, Device) == InputDeviceKind::KeyboardMouse);

    platform::InputFrame Unplugged{};
    Unplugged.LastGamepadUnplugged = true;
    CHECK(platform::ResolveInputDevice(Unplugged, InputDeviceKind::Gamepad) == InputDeviceKind::KeyboardMouse);
}

TEST_CASE("Every engine input prompt image is drawn in content/ui/input_prompts", "[input][input_prompt]") {
    const platform::InputPromptParams Images{};
    for (const auto* List : {&Images.KeyboardMouse, &Images.Xbox, &Images.PlayStation, &Images.Switch}) {
        CHECK_FALSE(List->empty());
        for (const platform::InputPromptImage& Entry : *List) {
            const std::string& Key = Entry.Image.GetPath();
            REQUIRE(Key.starts_with("engine://"));
            const std::filesystem::path File =
                test::GetContentDirectory() / Key.substr(std::string_view("engine://").size());
            INFO(Key);
            CHECK(std::filesystem::exists(File));
        }
    }
    CHECK(Images.KeyboardMouse.size() + Images.Xbox.size() == core::EnumValues<KeyCode>.size());
}

TEST_CASE("Each action shows its first bound key of the device in use", "[input][input_prompt]") {
    const platform::InputBindingsParams Bindings = MakeGameBindings();
    const platform::InputPromptParams Images{};
    const core::StringId Interact = "interact"_id;

    CHECK(
        ActionImage(Bindings, Images, InputDeviceKind::KeyboardMouse, GamepadFamily::Xbox, Interact) ==
        "engine://ui/input_prompts/keyboard/e.png"
    );
    CHECK(
        ActionImage(Bindings, Images, InputDeviceKind::Gamepad, GamepadFamily::Xbox, Interact) ==
        "engine://ui/input_prompts/xbox/west.png"
    );
    CHECK(
        ActionImage(Bindings, Images, InputDeviceKind::Gamepad, GamepadFamily::PlayStation, Interact) ==
        "engine://ui/input_prompts/playstation/west.png"
    );
    CHECK(
        ActionImage(Bindings, Images, InputDeviceKind::KeyboardMouse, GamepadFamily::Xbox, "primary_action"_id) ==
        "engine://ui/input_prompts/mouse/left.png"
    );
    CHECK(
        ActionImage(Bindings, Images, InputDeviceKind::Gamepad, GamepadFamily::Xbox, "primary_action"_id) == "<none>"
    );
}

TEST_CASE("A game's prompt table picks engine and game images side by side", "[input][input_prompt]") {
    const platform::InputBindingsParams Bindings = MakeGameBindings();
    platform::InputPromptParams Images{};
    Images.KeyboardMouse = {
        {.Key = KeyCode::KeyE, .Image = core::TexturePath("game://ui/prompts/hand_e")},
        {.Key = KeyCode::Space, .Image = core::TexturePath("engine://ui/input_prompts/keyboard/space.png")},
    };

    CHECK(
        ActionImage(Bindings, Images, InputDeviceKind::KeyboardMouse, GamepadFamily::Xbox, "interact"_id) ==
        "game://ui/prompts/hand_e"
    );
    CHECK(
        ActionImage(Bindings, Images, InputDeviceKind::KeyboardMouse, GamepadFamily::Xbox, "jump"_id) ==
        "engine://ui/input_prompts/keyboard/space.png"
    );
    CHECK(ActionImage(Bindings, Images, InputDeviceKind::KeyboardMouse, GamepadFamily::Xbox, "sprint"_id) == "<none>");
}
