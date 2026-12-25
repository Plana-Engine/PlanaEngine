#include "plana/platform/InputPrompt.h"

#include <algorithm>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/EngineAssets.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Math.h"
#include "plana/core/PathText.h"
#include "plana/core/Reflection.h"

namespace plana::platform {

namespace {

constexpr f32 AnalogUsedThreshold = 0.5f;

[[nodiscard]] std::string WithoutPrefix(const std::string& Text, std::string_view Prefix) {
    return Text.starts_with(Prefix) ? Text.substr(Prefix.size()) : Text;
}

[[nodiscard]] bool IsMouseKey(KeyCode Key) noexcept {
    return Key >= KeyCode::MouseLeft && Key <= KeyCode::MouseX2;
}

[[nodiscard]] std::string_view GamepadFolder(GamepadFamily Family) noexcept {
    switch (Family) {
        case GamepadFamily::Xbox:
            return "xbox";
        case GamepadFamily::PlayStation:
            return "playstation";
        case GamepadFamily::Switch:
            return "switch";
    }
    return "xbox";
}

[[nodiscard]] InputPromptImage EngineImage(KeyCode Key, std::string_view Folder, std::string_view Prefix) {
    // The file stems that scripts/content/generate_input_prompt_icons.py writes.
    const std::string Stem = WithoutPrefix(core::JsonKeyFromCppName(core::EnumName(Key)), Prefix);
    const std::string Path = std::string(core::InputPromptImageFolder) + std::string(Folder) + "/" + Stem + ".png";
    return InputPromptImage{
        .Key = Key,
        .Image = core::TexturePath(core::PathText{Path}),
    };
}

[[nodiscard]] bool AnyPressedOn(InputDeviceKind Device, const KeySet& Pressed) noexcept {
    return std::ranges::any_of(core::EnumValues<KeyCode>, [&](KeyCode Key) {
        return Pressed.Contains(Key) && IsGamepadKey(Key) == (Device == InputDeviceKind::Gamepad);
    });
}

}  // namespace

bool IsGamepadKey(KeyCode Key) noexcept {
    return Key >= KeyCode::GamepadSouth && Key <= KeyCode::GamepadDpadRight;
}

InputDeviceKind ResolveInputDevice(const InputFrame& Frame, InputDeviceKind Previous) noexcept {
    const f32 StrongestAnalog = std::max(
        {glm::length(Frame.RawLeftStick), glm::length(Frame.RawRightStick), Frame.RawLeftTrigger, Frame.RawRightTrigger}
    );
    if (AnyPressedOn(InputDeviceKind::Gamepad, Frame.KeysPressed) || StrongestAnalog > AnalogUsedThreshold) {
        return InputDeviceKind::Gamepad;
    }
    const bool MouseMoved = Frame.LookDelta.x != 0.0f || Frame.LookDelta.y != 0.0f || Frame.ScrollDelta != 0.0f;
    if (AnyPressedOn(InputDeviceKind::KeyboardMouse, Frame.KeysPressed) || MouseMoved || Frame.LastGamepadUnplugged) {
        return InputDeviceKind::KeyboardMouse;
    }
    return Previous;
}

const core::TypeDescriptor& InputPromptImage::DescribeType() {
    using Self = InputPromptImage;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>("The image one key or button shows in prompts")
            .Field("Key", &Self::Key)
            .Field("Image", &Self::Image)
            .Describe("Cooked image key (engine:// or game://)")
            .Build();
    return Descriptor;
}

std::vector<InputPromptImage> InputPromptParams::MakeEngineKeyboardMouseImages() {
    std::vector<InputPromptImage> Images;
    for (const KeyCode Key : core::EnumValues<KeyCode>) {
        if (IsGamepadKey(Key)) {
            continue;
        }
        Images.push_back(IsMouseKey(Key) ? EngineImage(Key, "mouse", "mouse_") : EngineImage(Key, "keyboard", "key_"));
    }
    return Images;
}

std::vector<InputPromptImage> InputPromptParams::MakeEngineGamepadImages(GamepadFamily Family) {
    std::vector<InputPromptImage> Images;
    for (const KeyCode Key : core::EnumValues<KeyCode>) {
        if (IsGamepadKey(Key)) {
            Images.push_back(EngineImage(Key, GamepadFolder(Family), "gamepad_"));
        }
    }
    return Images;
}

const core::TypeDescriptor& InputPromptParams::DescribeType() {
    using Self = InputPromptParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>("The image of each key and gamepad button in on-screen input prompts, per device")
            .Field("KeyboardMouse", &Self::KeyboardMouse)
            .Describe("Keyboard keys and mouse buttons")
            .Field("Xbox", &Self::Xbox)
            .Describe("Xbox gamepads and every gamepad of an unknown family")
            .Field("PlayStation", &Self::PlayStation)
            .Describe("PlayStation gamepads")
            .Field("Switch", &Self::Switch)
            .Describe("Nintendo Switch gamepads")
            .Build();
    return Descriptor;
}

const core::TexturePath* InputPromptParams::FindImage(InputDeviceKind Device, GamepadFamily Family, KeyCode Key) const {
    const std::vector<InputPromptImage>* Images = &KeyboardMouse;
    if (Device == InputDeviceKind::Gamepad) {
        switch (Family) {
            case GamepadFamily::Xbox:
                Images = &Xbox;
                break;
            case GamepadFamily::PlayStation:
                Images = &PlayStation;
                break;
            case GamepadFamily::Switch:
                Images = &Switch;
                break;
        }
    }
    const auto Found = std::ranges::find(*Images, Key, &InputPromptImage::Key);
    return Found != Images->end() ? &Found->Image : nullptr;
}

InputNameMap<std::string> ResolveActionImages(
    const InputBindingsParams& Bindings,
    core::StringId ContextName,
    const InputPromptParams& Images,
    InputDeviceKind Device,
    GamepadFamily Family
) {
    InputNameMap<std::string> ActionImages;
    const bool WantGamepad = Device == InputDeviceKind::Gamepad;
    for (const InputContextBindings& Context : Bindings.Contexts | std::views::values) {
        for (const core::StringId Action : Context.Actions | std::views::keys) {
            if (ActionImages.contains(Action)) {
                continue;
            }
            for (const KeyCode Key : Bindings.ListActionKeys(ContextName, Action)) {
                if (IsGamepadKey(Key) != WantGamepad) {
                    continue;
                }
                if (const core::TexturePath* Image = Images.FindImage(Device, Family, Key); Image != nullptr) {
                    ActionImages.emplace(Action, Image->GetPath());
                    break;
                }
            }
        }
    }
    return ActionImages;
}

}  // namespace plana::platform
