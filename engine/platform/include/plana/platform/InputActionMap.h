#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"

namespace plana::platform {

class VirtualFileSystem;

enum class InputContext : u8 {
    OnFoot = 0,
    Vehicle = 1,
    Ui = 2,
    FreeCam = 3,
    Count = 4,
};

[[nodiscard]] const char* InputContextToString(InputContext Context) noexcept;
[[nodiscard]] bool TryParseInputContext(std::string_view Name, InputContext& OutContext) noexcept;

struct GamepadCurveSettings {
    f32 RadialDeadzone = 0.14f;
    f32 AxialDeadzone = 0.04f;
    f32 TriggerDeadzone = 0.06f;
    f32 StickResponseExponent = 1.60f;
    f32 SteerResponseExponent = 1.85f;
    f32 GamepadLookSensitivity = 2.60f;
    bool InvertLookY = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ContextActionBindings {
    InputButton JumpButton = InputButton::Jump;
    InputButton SprintButton = InputButton::Sprint;
    InputButton CrouchButton = InputButton::Crouch;
    InputButton InteractButton = InputButton::Interact;
    InputButton HandbrakeButton = InputButton::Handbrake;
    InputButton HornButton = InputButton::Horn;
    InputButton CameraToggleButton = InputButton::CameraToggle;
    InputButton ShiftUpButton = InputButton::ShiftUp;
    InputButton ShiftDownButton = InputButton::ShiftDown;
    InputButton UiConfirmButton = InputButton::UiConfirm;
    InputButton UiCancelButton = InputButton::UiCancel;
    bool BlocksGameplayContexts = false;
};

struct ResolvedInputActions {
    InputContext ActiveContext = InputContext::OnFoot;
    bool UiOverlayActive = false;

    // Locomotion & Camera (OnFoot / FreeCam)
    core::Vec2 MoveVector{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};
    bool JumpPressed = false;
    bool JumpHeld = false;
    bool SprintHeld = false;
    bool CrouchPressed = false;
    bool CrouchHeld = false;

    // Shared OnFoot <-> Vehicle interaction
    bool InteractPressed = false;
    bool CameraTogglePressed = false;

    // Vehicle controls (Vehicle context)
    f32 Throttle = 0.0f;
    f32 Brake = 0.0f;
    f32 Steer = 0.0f;
    bool HandbrakeHeld = false;
    bool HornHeld = false;
    bool ShiftUpPressed = false;
    bool ShiftDownPressed = false;

    // UI navigation (Ui context)
    bool UiConfirmPressed = false;
    bool UiCancelPressed = false;
    core::IVec2 UiNavStep{0, 0};
    bool PausePressed = false;
};

// Declarative JSON-driven Input Action / Context router with deterministic radial+axial gamepad
// deadzone and power-curve shaping.
class InputActionMap {
public:
    InputActionMap();

    void ResetDefaults();

    void SetActiveContext(InputContext Context) noexcept { ActiveContext = Context; }
    [[nodiscard]] InputContext GetActiveContext() const noexcept { return ActiveContext; }

    void SetUiOverlayActive(bool Enabled) noexcept { UiOverlayActive = Enabled; }
    [[nodiscard]] bool IsUiOverlayActive() const noexcept { return UiOverlayActive; }

    [[nodiscard]] const GamepadCurveSettings& GetGamepadSettings() const noexcept {
        return GamepadSettings;
    }
    void SetGamepadSettings(const GamepadCurveSettings& Settings);

    [[nodiscard]] static core::Vec2 ApplyStickDeadzoneAndCurve(core::Vec2 RawStick,
                                                               f32 RadialDeadzone,
                                                               f32 AxialDeadzone,
                                                               f32 Exponent) noexcept;
    [[nodiscard]] static f32 ApplyTriggerDeadzone(f32 RawTrigger, f32 Deadzone) noexcept;
    [[nodiscard]] static f32 ApplySignedAxisCurve(f32 Value, f32 Exponent) noexcept;

    [[nodiscard]] ResolvedInputActions Evaluate(const InputFrame& Frame);
    [[nodiscard]] const ResolvedInputActions& GetLastResolved() const noexcept {
        return LastResolved;
    }

    [[nodiscard]] u64 GetRevision() const noexcept { return Revision; }

    [[nodiscard]] nlohmann::json ToJson() const;
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError);

    [[nodiscard]] bool LoadFromFile(const VirtualFileSystem& Vfs,
                                    std::string_view LogicalOrPhysicalPath, std::string& OutError);
    [[nodiscard]] bool SaveToFile(VirtualFileSystem& Vfs, std::string_view LogicalOrPhysicalPath,
                                  std::string& OutError) const;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    InputContext ActiveContext = InputContext::OnFoot;
    bool UiOverlayActive = false;
    GamepadCurveSettings GamepadSettings{};
    ContextActionBindings OnFootBindings{};
    ContextActionBindings VehicleBindings{};
    ContextActionBindings UiBindings{};
    ResolvedInputActions LastResolved{};
    u64 Revision = 1;
};

}  // namespace plana::platform
