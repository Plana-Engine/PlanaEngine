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
    f32 GamepadLookSensitivityScale = 2.60f;
    bool InvertLookY = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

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

enum class InputAxisSource : u8 {
    MoveAxisX,
    MoveAxisY,
    LeftTrigger,
    RightTrigger,
    LeftStickX,
    LeftStickY,
    RightStickX,
    RightStickY,
    MouseWheel,
};

struct InputAxisBinding {
    InputKeyList PositiveKeys;
    InputKeyList NegativeKeys;
    std::vector<InputAxisSource> Sources;
    bool UseSignedAxisCurve = false;
    f32 MinValue = -1.0f;
    f32 MaxValue = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InputMoveBinding {
    InputKeyList Forward;
    InputKeyList Backward;
    InputKeyList Left;
    InputKeyList Right;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

inline constexpr core::StringId DefaultInputContext = "Default"_id;
inline constexpr core::StringId FreeFlyCameraInputContext = "FreeCamera"_id;
inline constexpr core::StringId UiInputContext = "Ui"_id;
inline constexpr core::StringId UiUpAction = "ui_up"_id;
inline constexpr core::StringId UiDownAction = "ui_down"_id;
inline constexpr core::StringId UiLeftAction = "ui_left"_id;
inline constexpr core::StringId UiRightAction = "ui_right"_id;
inline constexpr core::StringId UiConfirmAction = "ui_confirm"_id;
inline constexpr core::StringId UiCancelAction = "ui_cancel"_id;

template <typename ValueType>
using InputNameMap = std::unordered_map<core::StringId, ValueType, core::StringIdHasher>;

enum class InputMouseMode : u8 {
    FollowsCamera,
    Locked,
    Free,
};

struct InputContextBindings {
    bool CameraLook = true;
    InputMouseMode MouseMode = InputMouseMode::FollowsCamera;
    std::optional<InputMoveBinding> Move;
    InputNameMap<InputKeyList> Actions;
    InputNameMap<InputAxisBinding> Axes;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InputBindingsParams {
    static constexpr std::string_view TuningName = "input_bindings";

    InputNameMap<InputContextBindings> Contexts = MakeEngineInputContexts();
    GamepadCurveParams Gamepad{};

    [[nodiscard]] static InputNameMap<InputContextBindings> MakeEngineInputContexts();
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    [[nodiscard]] const InputContextBindings* FindContext(core::StringId Name) const;
    [[nodiscard]] const InputKeyList* FindActionKeys(core::StringId ContextName, core::StringId Action) const;
    [[nodiscard]] std::vector<core::StringId> ListContextNames() const;
    // The keys of Action in ContextName, or in the first other context that has it.
    [[nodiscard]] std::vector<KeyCode> ListActionKeys(core::StringId ContextName, core::StringId Action) const;
    // Fails with the actions there are when no context has Action.
    [[nodiscard]] core::Result<void> CheckActionName(core::StringId Action) const;
};

struct InputNameCatalog {
    std::unordered_set<core::StringId, core::StringIdHasher> Actions;
    std::unordered_set<core::StringId, core::StringIdHasher> Axes;
};

struct PointerState {
    core::Vec2 Pixels{0.0f, 0.0f};
    core::WorldPosition64 RayOrigin;
    core::Vec3 RayDirection = core::Axis::Forward;
    bool OverUi = false;

    [[nodiscard]] bool operator==(const PointerState&) const = default;
};

struct ResolvedInputActions {
    static constexpr std::string_view ResourceName = "ResolvedInputActions";

    core::StringId ActiveContext = DefaultInputContext;
    bool UiOverlayActive = false;
    // False while the player is in another program or the window is minimized: a game that should wait pauses itself.
    bool WindowFocused = true;

    core::Vec2 MoveVector{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};

    InputNameMap<bool> ActionDown;
    InputNameMap<bool> ActionPressed;
    InputNameMap<bool> ActionReleased;
    InputNameMap<f32> Axes;

    // Empty while the mouse is locked or outside the game's view, and for every player but the first.
    std::optional<PointerState> Pointer;

    std::shared_ptr<const InputNameCatalog> KnownNames;

    // Whether any input context of the game defines the action; the reads below take a name none defines for a typo.
    [[nodiscard]] bool HasAction(core::StringId Name) const {
        return KnownNames != nullptr && KnownNames->Actions.contains(Name);
    }

    [[nodiscard]] bool IsActionDown(core::StringId Name) const {
        CheckKnownAction(Name);
        const auto It = ActionDown.find(Name);
        return It != ActionDown.end() && It->second;
    }

    [[nodiscard]] bool WasActionPressed(core::StringId Name) const {
        CheckKnownAction(Name);
        const auto It = ActionPressed.find(Name);
        return It != ActionPressed.end() && It->second;
    }

    [[nodiscard]] bool WasActionReleased(core::StringId Name) const {
        CheckKnownAction(Name);
        const auto It = ActionReleased.find(Name);
        return It != ActionReleased.end() && It->second;
    }

    [[nodiscard]] f32 GetAxis(core::StringId Name, f32 DefaultValue = 0.0f) const {
        CheckKnownAxis(Name);
        const auto It = Axes.find(Name);
        return (It != Axes.end()) ? It->second : DefaultValue;
    }

private:
    void CheckKnownAction(core::StringId Name) const;
    void CheckKnownAxis(core::StringId Name) const;
};

class InputActionMap {
public:
    [[nodiscard]] static bool IsContextActionDown(
        const InputBindingsParams& Bindings,
        core::StringId ContextName,
        core::StringId ActionName,
        const InputFrame& Frame
    );
    [[nodiscard]] static bool WasContextActionPressed(
        const InputBindingsParams& Bindings,
        core::StringId ContextName,
        core::StringId ActionName,
        const InputFrame& Frame
    );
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

    [[nodiscard]] ResolvedInputActions Evaluate(
        const InputBindingsParams& Bindings,
        u64 BindingsRevision,
        core::StringId ContextName,
        const InputFrame& Frame,
        const std::optional<PointerState>& Pointer = std::nullopt
    );
    [[nodiscard]] static core::Vec2 ResolveLookDelta(
        const InputBindingsParams& Bindings,
        core::StringId ContextName,
        const InputFrame& Frame
    );

    [[nodiscard]] static core::Result<core::StringId> ApplyActionToFrame(
        const InputBindingsParams& Bindings,
        core::StringId ContextName,
        core::StringId ActionName,
        InputFrame& Frame
    );
    [[nodiscard]] static core::Result<core::StringId> ApplyAxisToFrame(
        const InputBindingsParams& Bindings,
        core::StringId ContextName,
        core::StringId AxisName,
        f32 Value,
        InputFrame& Frame
    );

    [[nodiscard]] core::Json InspectLastResolved() const;

private:
    ResolvedInputActions LastResolved{};
    std::shared_ptr<const InputNameCatalog> NameCatalog;
    u64 NameCatalogRevision = 0;
    core::StringId ReportedMissingContext;
};

}  // namespace plana::platform
