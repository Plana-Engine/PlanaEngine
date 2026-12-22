#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/core/StringId.h"
#include "plana/platform/InputPrompt.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime

namespace plana::world {

// The image each input action shows for the device the player used last. The runtime rebuilds it from the
// input_bindings and input_prompts tuning when the device, gamepad family or either tuning changes; UI InputPrompt
// nodes show it.
struct InputPrompts {
    static constexpr std::string_view ResourceName = "InputPrompts";
    using WriteKey = runtime::RuntimeWriteKey;

    platform::InputDeviceKind Device = platform::InputDeviceKind::KeyboardMouse;
    platform::GamepadFamily Family = platform::GamepadFamily::Generic;
    std::unordered_map<core::StringId, std::string, core::StringIdHasher> ActionImages;

    [[nodiscard]] const std::string* FindActionImage(core::StringId Action) const {
        const auto Found = ActionImages.find(Action);
        return Found != ActionImages.end() ? &Found->second : nullptr;
    }
};

}  // namespace plana::world
