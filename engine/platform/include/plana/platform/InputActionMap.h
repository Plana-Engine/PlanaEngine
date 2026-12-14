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
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"

namespace plana::platform {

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

// The keys bound to one action, axis direction or move direction, written as a list of KeyCode names ("KeyW",
// "Space", "MouseRight", "GamepadSouth"). Function keys belong to the engine and DevTools and are refused.
struct InputKeyList {
    std::vector<KeyCode> Keys;

    [[nodiscard]] bool operator==(const InputKeyList&) const = default;
};

}  // namespace plana::platform

namespace plana::core {

template <>
struct FieldCodec<platform::InputKeyList> {
    static constexpr FieldKind Kind = FieldKind::Array;
    static constexpr FieldKind ElementKind = FieldKind::Enum;

    [[nodiscard]] static Json ToJson(const platform::InputKeyList& Value);
    [[nodiscard]] static Result<platform::InputKeyList> FromJson(const Json& Value);
    [[nodiscard]] static Json Schema();
};

}  // namespace plana::core

namespace plana::platform {

// A 1D axis: digital keys (PositiveKeys add +1, NegativeKeys -1) combined with analog channels (synthetic
// triggers and MoveAxis, shaped gamepad stick and trigger values); the largest magnitude wins.
struct InputAxisBinding {
    InputKeyList PositiveKeys;
    InputKeyList NegativeKeys;
    bool UseMoveAxisX = false;
    bool UseMoveAxisY = false;
    bool UseLeftTrigger = false;
    bool UseRightTrigger = false;
    bool UseLeftStickX = false;
    bool UseLeftStickY = false;
    bool UseSignedAxisCurve = false;
    // The axis value stays within [MinValue, MaxValue]; MinValue is at most 0 and MaxValue at least 0 (field ranges),
    // so the two never cross.
    f32 MinValue = -1.0f;
    f32 MaxValue = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Keys of the 2D move vector (ResolvedInputActions::MoveVector). The analog sources (InputFrame::MoveAxis, the
// shaped left stick) always count; a context without a move binding has no move vector.
struct InputMoveBinding {
    InputKeyList Forward;
    InputKeyList Backward;
    InputKeyList Left;
    InputKeyList Right;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The engine's own input contexts; games add their own ("Menu") in the input bindings file.
inline constexpr core::StringId DefaultInputContext = "Default"_id;
inline constexpr core::StringId FreeCameraInputContext = "FreeCamera"_id;
inline constexpr core::StringId UiInputContext = "Ui"_id;
// The "Ui" context's actions: UI navigation and confirm and cancel (the runtime gives them to ui::UiInput).
inline constexpr core::StringId UiUpAction = "ui_up"_id;
inline constexpr core::StringId UiDownAction = "ui_down"_id;
inline constexpr core::StringId UiLeftAction = "ui_left"_id;
inline constexpr core::StringId UiRightAction = "ui_right"_id;
inline constexpr core::StringId UiConfirmAction = "ui_confirm"_id;
inline constexpr core::StringId UiCancelAction = "ui_cancel"_id;

// A value per action, axis or context name.
template <typename ValueType>
using InputNameMap = std::unordered_map<core::StringId, ValueType, core::StringIdHasher>;

// Data-driven action/axis bindings for a named context (e.g. "Default", "Ui", "FreeCamera", or any
// game-defined context such as "Menu").
struct InputContextBindings {
    // False for a context that does not turn the camera (e.g. "Ui"): ResolvedInputActions::LookDelta stays zero.
    bool CameraLook = true;
    // Empty when the context has no move vector (e.g. "Ui").
    std::optional<InputMoveBinding> Move;
    InputNameMap<InputKeyList> Actions;
    InputNameMap<InputAxisBinding> Axes;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Every input binding of the game: a World tuning resource (world::TuningResource, content/config/input_bindings.json),
// changed only through tuning_patch. The defaults are the engine's own contexts.
struct InputBindingsParams {
    static constexpr std::string_view TuningName = "input_bindings";

    // The context gameplay input is read in; one the bindings do not define falls back to "Default".
    core::StringId ActiveContext = DefaultInputContext;
    InputNameMap<InputContextBindings> Contexts = MakeEngineInputContexts();
    GamepadCurveParams Gamepad{};

    [[nodiscard]] static InputNameMap<InputContextBindings> MakeEngineInputContexts();
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    [[nodiscard]] const InputContextBindings* FindContext(core::StringId Name) const;
    // Every context name, sorted by text (DevTools Shortcuts window).
    [[nodiscard]] std::vector<core::StringId> ListContextNames() const;
};

// Every action and axis name defined in any context of the bindings (rebuilt when they change).
struct InputNameCatalog {
    std::unordered_set<core::StringId, core::StringIdHasher> Actions;
    std::unordered_set<core::StringId, core::StringIdHasher> Axes;
};

struct ResolvedInputActions {
    // Name when declared as a World resource in a system's Reads (world::Access).
    static constexpr std::string_view ResourceName = "ResolvedInputActions";

    core::StringId ActiveContext = DefaultInputContext;
    bool UiOverlayActive = false;

    // Move vector of the active context (length <= 1) and the camera look delta (mouse + shaped right stick).
    core::Vec2 MoveVector{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};

    // Actions and 1D axes of the active context ("Ui" while the UI overlay is up), by name.
    InputNameMap<bool> ActionDown;
    InputNameMap<bool> ActionPressed;
    InputNameMap<f32> Axes;

    // Names defined in any context of the map that produced this result. An action of an inactive context reads
    // as not held; a name no context defines is a typo and fails an assert (builds with asserts) instead of
    // silently reading as released / 0. Null for a hand-built result (no check).
    std::shared_ptr<const InputNameCatalog> KnownNames;

    [[nodiscard]] bool IsActionDown(core::StringId Name) const {
        CheckKnownName(Name, false);
        const auto It = ActionDown.find(Name);
        return It != ActionDown.end() && It->second;
    }

    [[nodiscard]] bool WasActionPressed(core::StringId Name) const {
        CheckKnownName(Name, false);
        const auto It = ActionPressed.find(Name);
        return It != ActionPressed.end() && It->second;
    }

    [[nodiscard]] f32 GetAxis(core::StringId Name, f32 DefaultValue = 0.0f) const {
        CheckKnownName(Name, true);
        const auto It = Axes.find(Name);
        return (It != Axes.end()) ? It->second : DefaultValue;
    }

private:
    void CheckKnownName(core::StringId Name, bool IsAxis) const;
};

// Resolves input frames through the bindings (InputBindingsParams) with deterministic radial+axial gamepad deadzone
// and power-curve shaping. It holds no bindings of its own: every call takes them. Genre-agnostic: games define their
// own contexts in the bindings.
class InputActionMap {
public:
    // Query one context of Bindings without changing LastResolved (the runtime free camera reads "FreeCamera" while
    // the active context drives gameplay). An unknown context or action reads as released / zero.
    [[nodiscard]] static bool IsContextActionDown(
        const InputBindingsParams& Bindings,
        core::StringId ContextName,
        core::StringId ActionName,
        const InputFrame& Frame
    );
    // True when a key of the context's action went down this frame.
    [[nodiscard]] static bool WasContextActionPressed(
        const InputBindingsParams& Bindings,
        core::StringId ContextName,
        core::StringId ActionName,
        const InputFrame& Frame
    );
    // Drops this frame's presses of the keys the context's action is bound to (InputFrame::ConsumeKeyPress): input
    // the UI used does not also reach gameplay.
    static void ConsumeContextActionPress(
        const InputBindingsParams& Bindings,
        core::StringId ContextName,
        core::StringId ActionName,
        InputFrame& Frame
    );
    [[nodiscard]] static core::Vec2 EvaluateContextMoveVector(
        const InputBindingsParams& Bindings,
        core::StringId ContextName,
        const InputFrame& Frame
    );

    [[nodiscard]] static core::Vec2 ApplyStickDeadzoneAndCurve(
        core::Vec2 RawStick,
        f32 RadialDeadzone,
        f32 AxialDeadzone,
        f32 Exponent
    ) noexcept;
    [[nodiscard]] static f32 ApplyTriggerDeadzone(f32 RawTrigger, f32 Deadzone) noexcept;

    // The actions, axes, move vector and look delta of Bindings' active context for Frame. BindingsRevision changes
    // whenever Bindings do (World::GetResourceRevision), so the name catalog is rebuilt only then.
    [[nodiscard]] ResolvedInputActions Evaluate(
        const InputBindingsParams& Bindings,
        u64 BindingsRevision,
        const InputFrame& Frame
    );
    // The LookDelta Evaluate would resolve for Frame in the active context, without changing LastResolved (the
    // runtime turns the drawn first-person camera by look input no tick has taken yet).
    [[nodiscard]] static core::Vec2 ResolveLookDelta(const InputBindingsParams& Bindings, const InputFrame& Frame);

    // Synthetic input by action/axis name (agent sim_step "actions"/"axes", tests): writes into Frame the
    // binding that makes the named action report down, or the named axis report Value. Lookup order is the
    // active context, then "Default", then the remaining contexts by name, so a frame staged before a
    // context switch (e.g. "throttle" queued while still on foot) still targets the context that defines it.
    // Returns the context whose binding was used; an unknown name is NotFound. Runs only when called; Evaluate() is
    // unchanged.
    [[nodiscard]] static core::Result<core::StringId> ApplyActionToFrame(
        const InputBindingsParams& Bindings,
        core::StringId ActionName,
        InputFrame& Frame
    );
    [[nodiscard]] static core::Result<core::StringId> ApplyAxisToFrame(
        const InputBindingsParams& Bindings,
        core::StringId AxisName,
        f32 Value,
        InputFrame& Frame
    );

    // Result of the last Evaluate(): active context, held/pressed actions and axis values.
    [[nodiscard]] core::Json InspectLastResolved() const;

private:
    ResolvedInputActions LastResolved{};
    std::shared_ptr<const InputNameCatalog> NameCatalog;
    u64 NameCatalogRevision = 0;
};

}  // namespace plana::platform
