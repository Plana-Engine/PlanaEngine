#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"

namespace plana::platform {

enum class InputDeviceKind : u8 {
    KeyboardMouse,
    Gamepad,
};

// Gamepads SDL cannot name show Xbox images: the Xbox layout is the common PC gamepad layout.
enum class GamepadFamily : u8 {
    Xbox,
    PlayStation,
    Switch,
};

[[nodiscard]] bool IsGamepadKey(KeyCode Key) noexcept;

// The device the player used last: a gamepad button, stick or trigger push picks Gamepad; a key, mouse button, mouse
// move or wheel picks KeyboardMouse, and so does unplugging the last gamepad; a frame with none of these keeps
// Previous.
[[nodiscard]] InputDeviceKind ResolveInputDevice(const InputFrame& Frame, InputDeviceKind Previous) noexcept;

struct InputPromptImage {
    KeyCode Key = KeyCode::KeyA;
    core::TexturePath Image;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Which image shows each key or button in on-screen prompts, per device. Each entry names its image by full path, so a
// game's config/input_prompts.json lists engine:// and game:// images side by side.
struct InputPromptParams {
    static constexpr std::string_view TuningName = "input_prompts";

    std::vector<InputPromptImage> KeyboardMouse = MakeEngineKeyboardMouseImages();
    std::vector<InputPromptImage> Xbox = MakeEngineGamepadImages(GamepadFamily::Xbox);
    std::vector<InputPromptImage> PlayStation = MakeEngineGamepadImages(GamepadFamily::PlayStation);
    std::vector<InputPromptImage> Switch = MakeEngineGamepadImages(GamepadFamily::Switch);

    [[nodiscard]] static std::vector<InputPromptImage> MakeEngineKeyboardMouseImages();
    [[nodiscard]] static std::vector<InputPromptImage> MakeEngineGamepadImages(GamepadFamily Family);
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    [[nodiscard]] const core::TexturePath* FindImage(InputDeviceKind Device, GamepadFamily Family, KeyCode Key) const;
};

// The image of every bound action for one device: each action shows its first bound key of that device
// (InputBindingsParams::ListActionKeys order) that has an image. Actions with no such key are left out.
[[nodiscard]] InputNameMap<std::string> ResolveActionImages(
    const InputBindingsParams& Bindings,
    core::StringId ContextName,
    const InputPromptParams& Images,
    InputDeviceKind Device,
    GamepadFamily Family
);

}  // namespace plana::platform
