#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"

namespace plana::platform {

class VirtualFileSystem;

struct GamepadCurveParams {
    f32 RadialDeadzone = 0.14f;
    f32 AxialDeadzone = 0.04f;
    f32 TriggerDeadzone = 0.06f;
    f32 StickResponseExponent = 1.60f;
    f32 SignedAxisResponseExponent = 1.85f;
    f32 GamepadLookSensitivity = 2.60f;
    bool InvertLookY = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A 1D axis: digital keys (PositiveKeys add +1, NegativeKeys -1) combined with analog channels (synthetic
// triggers and MoveAxis, shaped gamepad stick and trigger values); the largest magnitude wins.
struct InputAxisBinding {
    std::vector<KeyCode> PositiveKeys;
    std::vector<KeyCode> NegativeKeys;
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

// Keys of the 2D move vector (ResolvedInputActions::MoveVector). The analog sources (InputFrame::MoveAxis, the
// shaped left stick) always count; a context without a move binding has no move vector.
struct InputMoveBinding {
    std::vector<KeyCode> Forward;
    std::vector<KeyCode> Backward;
    std::vector<KeyCode> Left;
    std::vector<KeyCode> Right;
};

// Data-driven action/axis bindings for a named context (e.g. "Default", "Ui", "FreeCamera", or any
// game-defined context such as "Menu").
struct InputContextBindings {
    // False for a context that does not turn the camera (e.g. "Ui"): ResolvedInputActions::LookDelta stays zero.
    bool CameraLook = true;
    // Empty when the context has no move vector (e.g. "Ui").
    std::optional<InputMoveBinding> Move;
    std::unordered_map<std::string, std::vector<KeyCode>> Actions;
    std::unordered_map<std::string, InputAxisBinding> Axes;
};

// Every action and axis name defined in any context of an InputActionMap (rebuilt when its bindings change).
struct InputNameCatalog {
    std::unordered_set<std::string> Actions;
    std::unordered_set<std::string> Axes;
};

struct ResolvedInputActions {
    // Name when declared as a World resource in a system's Reads (world::Access).
    static constexpr std::string_view ResourceName = "ResolvedInputActions";

    std::string ActiveContext = "Default";
    bool UiOverlayActive = false;

    // Move vector of the active context (length <= 1) and the camera look delta (mouse + shaped right stick).
    core::Vec2 MoveVector{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};

    // Actions and 1D axes of the active context ("Ui" while the UI overlay is up), by name.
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
    // Every context name, sorted (DevTools Shortcuts window).
    [[nodiscard]] std::vector<std::string> ListContextNames() const;
    // Query one context without changing the active context or LastResolved (the runtime free camera reads
    // "FreeCamera" while "Default" drives gameplay). An unknown context or action reads as released / zero.
    [[nodiscard]] bool IsContextActionDown(
        std::string_view ContextName,
        std::string_view ActionName,
        const InputFrame& Frame
    ) const;
    [[nodiscard]] core::Vec2 EvaluateContextMoveVector(std::string_view ContextName, const InputFrame& Frame) const;

    [[nodiscard]] const GamepadCurveParams& GetGamepadCurve() const noexcept {
        return GamepadCurve;
    }

    [[nodiscard]] static core::Vec2 ApplyStickDeadzoneAndCurve(
        core::Vec2 RawStick,
        f32 RadialDeadzone,
        f32 AxialDeadzone,
        f32 Exponent
    ) noexcept;
    [[nodiscard]] static f32 ApplyTriggerDeadzone(f32 RawTrigger, f32 Deadzone) noexcept;
    [[nodiscard]] static f32 ApplySignedAxisCurve(f32 Value, f32 Exponent) noexcept;

    [[nodiscard]] ResolvedInputActions Evaluate(const InputFrame& Frame);
    // The LookDelta Evaluate would resolve for Frame in the active context, without changing LastResolved (the
    // runtime turns the drawn first-person camera by look input no tick has taken yet).
    [[nodiscard]] core::Vec2 ResolveLookDelta(const InputFrame& Frame) const;
    [[nodiscard]] const ResolvedInputActions& GetLastResolved() const noexcept {
        return LastResolved;
    }

    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    [[nodiscard]] core::Json ToJson() const;
    [[nodiscard]] bool LoadFromJson(const core::Json& RootJson, std::string& OutError);
    [[nodiscard]] bool PatchFromJson(const core::Json& PatchJson, std::string& OutError);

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

    // Synthetic input by action/axis name (agent sim_step "actions"/"axes", tests): writes into Frame the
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
    [[nodiscard]] core::Json InspectLastResolved() const;

    [[nodiscard]] core::Json Inspect() const;

private:
    [[nodiscard]] std::vector<const InputContextBindings*> ContextsInLookupOrder(
        std::vector<std::string>& OutNames
    ) const;
    [[nodiscard]] std::string ListNamesForError(bool Axes) const;
    // Mouse look plus the shaped right stick scaled to Frame.DeltaSec, Y flipped by InvertLookY; zero when Bindings
    // does not turn the camera.
    [[nodiscard]] core::Vec2 CombineLook(
        const InputContextBindings& Bindings,
        const InputFrame& Frame,
        core::Vec2 ShapedRightStick
    ) const noexcept;

    std::string ActiveContext = "Default";
    bool UiOverlayActive = false;
    GamepadCurveParams GamepadCurve{};
    std::unordered_map<std::string, InputContextBindings> Contexts;
    // Contexts registered from code (game modules). LoadFromJson keeps them unless the JSON defines the same name,
    // so a hot reload of input_actions.json never drops a game's context.
    std::unordered_map<std::string, InputContextBindings> CodeContexts;
    ResolvedInputActions LastResolved{};
    u64 Revision = 1;
    std::shared_ptr<const InputNameCatalog> NameCatalog;
    u64 NameCatalogRevision = 0;
};

}  // namespace plana::platform
