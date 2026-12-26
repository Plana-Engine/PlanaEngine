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
#include "plana/platform/ResolvedInputActions.h"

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

inline constexpr core::StringId FreeCameraInputContext = "FreeCamera"_id;
inline constexpr core::StringId UiInputContext = "Ui"_id;
inline constexpr core::StringId UiUpAction = "ui_up"_id;
inline constexpr core::StringId UiDownAction = "ui_down"_id;
inline constexpr core::StringId UiLeftAction = "ui_left"_id;
inline constexpr core::StringId UiRightAction = "ui_right"_id;
inline constexpr core::StringId UiConfirmAction = "ui_confirm"_id;
inline constexpr core::StringId UiCancelAction = "ui_cancel"_id;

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
