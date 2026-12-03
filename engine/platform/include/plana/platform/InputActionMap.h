#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"

namespace plana::platform {

class VirtualFileSystem;

struct GamepadCurveSettings {
    f32 RadialDeadzone = 0.14f;
    f32 AxialDeadzone = 0.04f;
    f32 TriggerDeadzone = 0.06f;
    f32 StickResponseExponent = 1.60f;
    f32 SignedAxisResponseExponent = 1.85f;
    f32 GamepadLookSensitivity = 2.60f;
    bool InvertLookY = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Unified input binding referencing either a legacy generic InputButton or a raw physical KeyCode.
struct InputBinding {
    InputButton Button = InputButton::Count;
    KeyCode Key = KeyCode::Count;

    constexpr InputBinding() noexcept = default;
    // NOLINTNEXTLINE(google-explicit-constructor)
    constexpr InputBinding(InputButton InButton) noexcept
        : Button(InButton) {}
    // NOLINTNEXTLINE(google-explicit-constructor)
    constexpr InputBinding(KeyCode InKey) noexcept
        : Key(InKey) {}

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Button != InputButton::Count || Key != KeyCode::Count;
    }

    [[nodiscard]] constexpr bool IsDown(const InputFrame& Frame) const noexcept {
        return (Button != InputButton::Count && Frame.IsDown(Button)) ||
            (Key != KeyCode::Count && Frame.IsKeyDown(Key));
    }

    [[nodiscard]] constexpr bool WasPressed(const InputFrame& Frame) const noexcept {
        return (Button != InputButton::Count && Frame.WasPressed(Button)) ||
            (Key != KeyCode::Count && Frame.WasKeyPressed(Key));
    }

    [[nodiscard]] constexpr const char* ToString() const noexcept {
        if (Button != InputButton::Count) {
            return InputButtonToString(Button);
        }
        if (Key != KeyCode::Count) {
            return KeyCodeToString(Key);
        }
        return "Unknown";
    }
};

// Declarative 1D axis binding combining optional digital buttons/keys, synthetic triggers/MoveAxis,
// and shaped gamepad analog channels.
struct InputAxisBinding {
    InputBinding PositiveButton{};
    InputBinding NegativeButton{};
    bool UseMoveAxisX = false;
    bool UseMoveAxisY = false;
    bool UseLeftTrigger = false;
    bool UseRightTrigger = false;
    bool UseLeftStickX = false;
    bool UseLeftStickY = false;
    bool UseSignedAxisCurve = false;
    f32 MinValue = -1.0f;
    f32 MaxValue = 1.0f;
};

// Data-driven action/axis bindings for a named context (e.g. "Default", "Ui", "FreeCam", or any
// game-defined context such as "Vehicle").
struct InputContextBindings {
    bool BlocksGameplayContexts = false;
    bool EvaluateMoveVector = true;
    std::unordered_map<std::string, std::vector<InputBinding>> Actions;
    std::unordered_map<std::string, InputAxisBinding> Axes;
};

// Every action and axis name defined in any context of an InputActionMap (rebuilt when its bindings change).
struct InputNameCatalog {
    std::unordered_set<std::string> Actions;
    std::unordered_set<std::string> Axes;
};

struct ResolvedInputActions {
    std::string ActiveContext = "Default";
    bool UiOverlayActive = false;

    // Generic movement, camera, and UI controls
    core::Vec2 MoveVector{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};
    bool JumpPressed = false;
    bool JumpHeld = false;
    bool SprintHeld = false;
    bool CrouchPressed = false;
    bool CrouchHeld = false;
    bool InteractPressed = false;
    bool CameraTogglePressed = false;

    // UI navigation ("Ui" context / overlay)
    bool UiConfirmPressed = false;
    bool UiCancelPressed = false;
    core::IVec2 UiNavStep{0, 0};
    bool PausePressed = false;

    // Dynamic context-evaluated actions and 1D axes
    std::unordered_map<std::string, bool> ActionDown;
    std::unordered_map<std::string, bool> ActionPressed;
    std::unordered_map<std::string, f32> Axes;

    // Names defined in any context of the map that produced this result. An action of an inactive context reads
    // as not held; a name no context defines is a typo and fails an assert (builds with asserts) instead of
    // silently reading as released / 0. Null for a hand-built result (no check).
    std::shared_ptr<const InputNameCatalog> KnownNames;

    [[nodiscard]] bool IsActionDown(std::string_view Name) const {
        CheckKnownName(Name, false);
        const auto It = ActionDown.find(std::string(Name));
        return It != ActionDown.end() && It->second;
    }

    [[nodiscard]] bool WasActionPressed(std::string_view Name) const {
        CheckKnownName(Name, false);
        const auto It = ActionPressed.find(std::string(Name));
        return It != ActionPressed.end() && It->second;
    }

    [[nodiscard]] f32 GetAxis(std::string_view Name, f32 DefaultValue = 0.0f) const {
        CheckKnownName(Name, true);
        const auto It = Axes.find(std::string(Name));
        return (It != Axes.end()) ? It->second : DefaultValue;
    }

private:
    void CheckKnownName(std::string_view Name, bool IsAxis) const;
};

// Declarative JSON-driven Input Action / Context router with deterministic radial+axial gamepad
// deadzone and power-curve shaping. Genre-agnostic: games register custom contexts freely.
class InputActionMap {
public:
    InputActionMap();

    void ResetDefaults();

    void SetActiveContext(std::string_view ContextName) {
        ActiveContext = std::string(ContextName);
    }
    [[nodiscard]] const std::string& GetActiveContext() const noexcept {
        return ActiveContext;
    }

    void SetUiOverlayActive(bool Enabled) noexcept {
        UiOverlayActive = Enabled;
    }
    [[nodiscard]] bool IsUiOverlayActive() const noexcept {
        return UiOverlayActive;
    }

    // Adds or replaces a context from code. It survives LoadFromJson (Hot Reload of the bindings file) unless the
    // file defines a context with the same name; ResetDefaults removes it.
    void RegisterContext(std::string Name, InputContextBindings Bindings);
    [[nodiscard]] bool HasContext(std::string_view Name) const;
    [[nodiscard]] const InputContextBindings* FindContext(std::string_view Name) const;
    // Queries one action of a specific context without changing the active context or LastResolved
    // (e.g. the runtime free camera reads "FreeCam" fly_up/fly_down while "Default" drives gameplay).
    [[nodiscard]] bool IsContextActionDown(
        std::string_view ContextName,
        std::string_view ActionName,
        const InputFrame& Frame
    ) const;

    [[nodiscard]] const GamepadCurveSettings& GetGamepadSettings() const noexcept {
        return GamepadSettings;
    }
    void SetGamepadSettings(const GamepadCurveSettings& Settings);

    [[nodiscard]] static core::Vec2 ApplyStickDeadzoneAndCurve(
        core::Vec2 RawStick,
        f32 RadialDeadzone,
        f32 AxialDeadzone,
        f32 Exponent
    ) noexcept;
    [[nodiscard]] static f32 ApplyTriggerDeadzone(f32 RawTrigger, f32 Deadzone) noexcept;
    [[nodiscard]] static f32 ApplySignedAxisCurve(f32 Value, f32 Exponent) noexcept;

    [[nodiscard]] ResolvedInputActions Evaluate(const InputFrame& Frame);
    [[nodiscard]] const ResolvedInputActions& GetLastResolved() const noexcept {
        return LastResolved;
    }

    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    [[nodiscard]] nlohmann::json ToJson() const;
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError);

    [[nodiscard]] bool LoadFromFile(
        const VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );
    [[nodiscard]] bool SaveToFile(
        VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    ) const;

    // Synthetic input by action/axis name (agent sim.step "actions"/"axes", tests): writes into Frame the
    // binding that makes the named action report down, or the named axis report Value. Lookup order is the
    // active context, then "Default", then the remaining contexts by name, so a frame staged before a
    // context switch (e.g. "throttle" queued while still on foot) still targets the context that defines it.
    // OutContext receives the context whose binding was used. Runs only when called; Evaluate() is unchanged.
    [[nodiscard]] bool ApplyActionToFrame(
        std::string_view ActionName,
        InputFrame& Frame,
        std::string& OutContext,
        std::string& OutError
    ) const;
    [[nodiscard]] bool ApplyAxisToFrame(
        std::string_view AxisName,
        f32 Value,
        InputFrame& Frame,
        std::string& OutContext,
        std::string& OutError
    ) const;

    // Result of the last Evaluate(): active context, held/pressed actions and axis values.
    [[nodiscard]] nlohmann::json InspectLastResolved() const;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    [[nodiscard]] std::vector<const InputContextBindings*> ContextsInLookupOrder(
        std::vector<std::string>& OutNames
    ) const;
    [[nodiscard]] std::string ListNamesForError(bool Axes) const;

    std::string ActiveContext = "Default";
    bool UiOverlayActive = false;
    GamepadCurveSettings GamepadSettings{};
    std::unordered_map<std::string, InputContextBindings> Contexts;
    // Contexts registered from code (game modules). LoadFromJson keeps them unless the JSON defines the same name,
    // so a hot reload of input_bindings.json never drops a game's context.
    std::unordered_map<std::string, InputContextBindings> CodeContexts;
    ResolvedInputActions LastResolved{};
    u64 Revision = 1;
    std::shared_ptr<const InputNameCatalog> NameCatalog;
    u64 NameCatalogRevision = 0;
};

}  // namespace plana::platform
