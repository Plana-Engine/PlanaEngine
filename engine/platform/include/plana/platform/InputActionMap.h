#pragma once

#include <array>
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
inline constexpr core::StringId FreeCameraInputContext = "FreeCamera"_id;
inline constexpr core::StringId UiInputContext = "Ui"_id;
inline constexpr core::StringId UiUpAction = "ui_up"_id;
inline constexpr core::StringId UiDownAction = "ui_down"_id;
inline constexpr core::StringId UiLeftAction = "ui_left"_id;
inline constexpr core::StringId UiRightAction = "ui_right"_id;
inline constexpr core::StringId UiConfirmAction = "ui_confirm"_id;
inline constexpr core::StringId UiCancelAction = "ui_cancel"_id;
inline constexpr core::StringId JumpAction = "jump"_id;
inline constexpr core::StringId SprintAction = "sprint"_id;
inline constexpr core::StringId CrouchAction = "crouch"_id;
// The engine reads these for the player's character; a game binds only the moves it has.
inline constexpr std::array OptionalCharacterActions = {JumpAction, SprintAction, CrouchAction};

template <typename ValueType>
using InputNameMap = std::unordered_map<core::StringId, ValueType, core::StringIdHasher>;

struct InputContextBindings {
    bool CameraLook = true;
    std::optional<InputMoveBinding> Move;
    InputNameMap<InputKeyList> Actions;
    InputNameMap<InputAxisBinding> Axes;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InputBindingsParams {
    static constexpr std::string_view TuningName = "input_bindings";

    core::StringId ActiveContext = DefaultInputContext;
    InputNameMap<InputContextBindings> Contexts = MakeEngineInputContexts();
    GamepadCurveParams Gamepad{};

    [[nodiscard]] static InputNameMap<InputContextBindings> MakeEngineInputContexts();
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    [[nodiscard]] const InputContextBindings* FindContext(core::StringId Name) const;
    [[nodiscard]] const InputKeyList* FindActionKeys(core::StringId ContextName, core::StringId Action) const;
    [[nodiscard]] std::vector<core::StringId> ListContextNames() const;
    [[nodiscard]] std::vector<KeyCode> ListActionKeys(core::StringId Action) const;
};

struct InputNameCatalog {
    std::unordered_set<core::StringId, core::StringIdHasher> Actions;
    std::unordered_set<core::StringId, core::StringIdHasher> Axes;
};

struct ResolvedInputActions {
    static constexpr std::string_view ResourceName = "ResolvedInputActions";

    core::StringId ActiveContext = DefaultInputContext;
    bool UiOverlayActive = false;

    core::Vec2 MoveVector{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};

    InputNameMap<bool> ActionDown;
    InputNameMap<bool> ActionPressed;
    InputNameMap<f32> Axes;

    std::shared_ptr<const InputNameCatalog> KnownNames;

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
        const InputFrame& Frame
    );
    [[nodiscard]] static core::Vec2 ResolveLookDelta(const InputBindingsParams& Bindings, const InputFrame& Frame);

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

    [[nodiscard]] core::Json InspectLastResolved() const;

private:
    ResolvedInputActions LastResolved{};
    std::shared_ptr<const InputNameCatalog> NameCatalog;
    u64 NameCatalogRevision = 0;
};

}  // namespace plana::platform
