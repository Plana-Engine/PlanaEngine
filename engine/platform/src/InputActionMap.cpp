#include "plana/platform/InputActionMap.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"

namespace plana::platform {

namespace {

// Names sorted by their text, so files and messages list them the same way in every run.
void SortByText(std::vector<core::StringId>& Names) {
    std::ranges::sort(Names, {}, &core::StringId::GetText);
}

[[nodiscard]] bool AnyKeyDown(const InputFrame& Frame, const InputKeyList& Keys) noexcept {
    return std::ranges::any_of(Keys.Keys, [&Frame](KeyCode Key) {
        return Frame.IsKeyDown(Key);
    });
}

[[nodiscard]] bool AnyKeyPressed(const InputFrame& Frame, const InputKeyList& Keys) noexcept {
    return std::ranges::any_of(Keys.Keys, [&Frame](KeyCode Key) {
        return Frame.WasKeyPressed(Key);
    });
}

[[nodiscard]] core::Vec2 MoveVectorFromKeys(const InputMoveBinding& Move, const InputFrame& Frame) noexcept {
    const auto Held = [&Frame](const InputKeyList& Keys) {
        return AnyKeyDown(Frame, Keys) ? 1.0f : 0.0f;
    };
    return core::Vec2{Held(Move.Right) - Held(Move.Left), Held(Move.Forward) - Held(Move.Backward)};
}

// Analog move (synthetic MoveAxis or the shaped left stick, the larger one), else the move keys; length <= 1.
[[nodiscard]] core::Vec2 CombineMoveVector(
    const InputMoveBinding& Move,
    const InputFrame& Frame,
    const core::Vec2& ShapedLeftStick
) noexcept {
    core::Vec2 Vector = Frame.MoveAxis;
    if (glm::length(ShapedLeftStick) > glm::length(Vector)) {
        Vector = ShapedLeftStick;
    }
    if (glm::dot(Vector, Vector) < 1e-8f) {
        Vector = MoveVectorFromKeys(Move, Frame);
    }
    if (glm::length(Vector) > 1.0f) {
        Vector = glm::normalize(Vector);
    }
    return Vector;
}

[[nodiscard]] core::Vec2 ShapeStick(const GamepadCurveParams& Curve, core::Vec2 RawStick) noexcept {
    return InputActionMap::ApplyStickDeadzoneAndCurve(
        RawStick,
        Curve.RadialDeadzone,
        Curve.AxialDeadzone,
        Curve.StickResponseExponent
    );
}

// Mouse look plus the shaped right stick scaled to Frame.DeltaSec, Y flipped by InvertLookY; zero when Bindings does
// not turn the camera.
[[nodiscard]] core::Vec2 CombineLook(
    const GamepadCurveParams& Curve,
    const InputContextBindings& Bindings,
    const InputFrame& Frame,
    core::Vec2 ShapedRightStick
) noexcept {
    if (!Bindings.CameraLook) {
        return core::Vec2{0.0f, 0.0f};
    }
    // GamepadLookSensitivity is the look a full stick gives per 1/LookReferenceHz s, so it turns as fast at any rate.
    constexpr f32 LookReferenceHz = 60.0f;
    const f32 DeltaScale = (Frame.DeltaSec > 0.0f) ? (Frame.DeltaSec * LookReferenceHz) : 1.0f;
    core::Vec2 CombinedLook = Frame.LookDelta + ShapedRightStick * (Curve.GamepadLookSensitivity * 12.0f * DeltaScale);
    if (Curve.InvertLookY) {
        CombinedLook.y = -CombinedLook.y;
    }
    return CombinedLook;
}

// The active context of Bindings, else "Default" (OutName says which); null when neither exists.
[[nodiscard]] const InputContextBindings* FindActiveContext(
    const InputBindingsParams& Bindings,
    core::StringId& OutName
) {
    OutName = Bindings.ActiveContext;
    if (const InputContextBindings* Active = Bindings.FindContext(OutName); Active != nullptr) {
        return Active;
    }
    OutName = DefaultInputContext;
    return Bindings.FindContext(OutName);
}

// Context names in synthetic-input lookup order: the active context, "Default", then the rest by name.
[[nodiscard]] std::vector<core::StringId> ContextsInLookupOrder(const InputBindingsParams& Bindings) {
    std::vector<core::StringId> Names{Bindings.ActiveContext};
    if (Bindings.ActiveContext != DefaultInputContext) {
        Names.push_back(DefaultInputContext);
    }
    for (const core::StringId Name : Bindings.ListContextNames()) {
        if (Name != Bindings.ActiveContext && Name != DefaultInputContext) {
            Names.push_back(Name);
        }
    }
    return Names;
}

[[nodiscard]] std::string ListNamesForError(const InputBindingsParams& Bindings, bool Axes) {
    std::vector<std::string> Names;
    for (const auto& [ContextName, Context] : Bindings.Contexts) {
        if (Axes) {
            for (const auto& [Name, _] : Context.Axes) {
                Names.push_back(std::format("{}:{}", ContextName.GetText(), Name.GetText()));
            }
        } else {
            for (const auto& [Name, _] : Context.Actions) {
                Names.push_back(std::format("{}:{}", ContextName.GetText(), Name.GetText()));
            }
        }
    }
    std::ranges::sort(Names);
    std::string Joined;
    for (const std::string& Name : Names) {
        if (!Joined.empty()) {
            Joined += ", ";
        }
        Joined += Name;
    }
    return Joined;
}

}  // namespace

const core::TypeDescriptor& GamepadCurveParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GamepadCurveParams>(
            "GamepadCurveParams",
            "Analog stick deadzones, trigger deadzone, and non-linear response curves"
        )
            .Field(
                "RadialDeadzone",
                &GamepadCurveParams::RadialDeadzone,
                core::FieldFlags::Default,
                "Radial analog stick inner deadzone [0..0.85]"
            )
            .Range(0.0, 0.85)
            .Field(
                "AxialDeadzone",
                &GamepadCurveParams::AxialDeadzone,
                core::FieldFlags::Default,
                "Per-axis cardinal snap deadzone [0..0.5]"
            )
            .Range(0.0, 0.5)
            .Field(
                "TriggerDeadzone",
                &GamepadCurveParams::TriggerDeadzone,
                core::FieldFlags::Default,
                "Analog L2/R2 trigger deadzone [0..0.85]"
            )
            .Range(0.0, 0.85)
            .Field(
                "StickResponseExponent",
                &GamepadCurveParams::StickResponseExponent,
                core::FieldFlags::Default,
                "Movement/look stick power curve exponent (1.0 = linear)"
            )
            .Range(0.25, 4.0)
            .Field(
                "SignedAxisResponseExponent",
                &GamepadCurveParams::SignedAxisResponseExponent,
                core::FieldFlags::Default,
                "Non-linear response curve exponent for signed 1D analog axes"
            )
            .Range(0.25, 4.0)
            .Field(
                "GamepadLookSensitivity",
                &GamepadCurveParams::GamepadLookSensitivity,
                core::FieldFlags::Default,
                "Right-stick camera look speed multiplier"
            )
            .Range(0.05, 20.0)
            .Field(
                "InvertLookY",
                &GamepadCurveParams::InvertLookY,
                core::FieldFlags::Default,
                "Invert vertical camera look axis"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InputAxisBinding::DescribeType() {
    using Self = InputAxisBinding;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "InputAxisBinding",
            "A 1D axis: digital keys combined with analog channels; the largest magnitude wins"
        )
            .Field("PositiveKeys", &Self::PositiveKeys, core::FieldFlags::Default, "Keys that add +1")
            .Field("NegativeKeys", &Self::NegativeKeys, core::FieldFlags::Default, "Keys that add -1")
            .Field("UseMoveAxisX", &Self::UseMoveAxisX, core::FieldFlags::Default, "Reads synthetic MoveAxis.x")
            .Field("UseMoveAxisY", &Self::UseMoveAxisY, core::FieldFlags::Default, "Reads synthetic MoveAxis.y")
            .Field("UseLeftTrigger", &Self::UseLeftTrigger, core::FieldFlags::Default, "Reads the left trigger")
            .Field("UseRightTrigger", &Self::UseRightTrigger, core::FieldFlags::Default, "Reads the right trigger")
            .Field("UseLeftStickX", &Self::UseLeftStickX, core::FieldFlags::Default, "Reads the left stick X")
            .Field("UseLeftStickY", &Self::UseLeftStickY, core::FieldFlags::Default, "Reads the left stick Y")
            .Field(
                "UseSignedAxisCurve",
                &Self::UseSignedAxisCurve,
                core::FieldFlags::Default,
                "Shapes stick input with the signed-axis response exponent"
            )
            .Field("MinValue", &Self::MinValue, core::FieldFlags::Default, "Lowest axis value (0 or less)")
            .AtMost(0.0)
            .Field("MaxValue", &Self::MaxValue, core::FieldFlags::Default, "Highest axis value (0 or more)")
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InputMoveBinding::DescribeType() {
    using Self = InputMoveBinding;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>("InputMoveBinding", "Keys of the 2D move vector")
            .Field("Forward", &Self::Forward)
            .Field("Backward", &Self::Backward)
            .Field("Left", &Self::Left)
            .Field("Right", &Self::Right)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InputContextBindings::DescribeType() {
    using Self = InputContextBindings;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>("InputContextBindings", "The actions, axes and move keys of one input context")
            .Field(
                "CameraLook",
                &Self::CameraLook,
                core::FieldFlags::Default,
                "Whether this context turns the camera (mouse look and right stick)"
            )
            .Field("Move", &Self::Move, core::FieldFlags::Default, "Move keys; null = no move vector")
            .Field("Actions", &Self::Actions, core::FieldFlags::Default, "Keys of each named action")
            .Field("Axes", &Self::Axes, core::FieldFlags::Default, "Each named 1D axis")
            .Build();
    return Descriptor;
}

InputNameMap<InputContextBindings> InputBindingsParams::MakeEngineInputContexts() {
    const InputMoveBinding WasdMove{
        .Forward = {{KeyCode::KeyW}},
        .Backward = {{KeyCode::KeyS}},
        .Left = {{KeyCode::KeyA}},
        .Right = {{KeyCode::KeyD}},
    };
    const InputKeyList SprintKeys{{KeyCode::LeftShift, KeyCode::RightShift, KeyCode::GamepadRightShoulder}};

    InputNameMap<InputContextBindings> Contexts;

    InputContextBindings& DefaultContext = Contexts[DefaultInputContext];
    DefaultContext.Move = WasdMove;
    DefaultContext.Actions["jump"_id] = {{KeyCode::Space, KeyCode::GamepadSouth}};
    DefaultContext.Actions["sprint"_id] = SprintKeys;
    DefaultContext.Actions["crouch"_id] = {{KeyCode::LeftControl, KeyCode::KeyC, KeyCode::GamepadLeftStick}};
    DefaultContext.Actions["interact"_id] = {{KeyCode::KeyE, KeyCode::KeyF, KeyCode::GamepadWest}};
    DefaultContext.Actions["primary_action"_id] = {{KeyCode::MouseLeft}};

    InputContextBindings& FreeCameraContext = Contexts[FreeCameraInputContext];
    FreeCameraContext.Move = WasdMove;
    FreeCameraContext.Actions["sprint"_id] = SprintKeys;
    // Unreal-style viewport fly: the camera moves and turns only while "look" is held.
    FreeCameraContext.Actions["look"_id] = {{KeyCode::MouseRight}};
    FreeCameraContext.Actions["fly_up"_id] = {{KeyCode::KeyE}};
    FreeCameraContext.Actions["fly_down"_id] = {{KeyCode::KeyQ}};

    InputContextBindings& UiContext = Contexts[UiInputContext];
    UiContext.CameraLook = false;
    // The mouse is the UI pointer (ui::UiInput), not a confirm key.
    UiContext.Actions[UiConfirmAction] = {{KeyCode::Enter, KeyCode::Space, KeyCode::GamepadSouth}};
    UiContext.Actions[UiCancelAction] = {
        {KeyCode::Backspace, KeyCode::Escape, KeyCode::GamepadEast, KeyCode::GamepadStart}
    };
    UiContext.Actions[UiUpAction] = {{KeyCode::Up, KeyCode::GamepadDpadUp}};
    UiContext.Actions[UiDownAction] = {{KeyCode::Down, KeyCode::GamepadDpadDown}};
    UiContext.Actions[UiLeftAction] = {{KeyCode::Left, KeyCode::GamepadDpadLeft}};
    UiContext.Actions[UiRightAction] = {{KeyCode::Right, KeyCode::GamepadDpadRight}};
    return Contexts;
}

const core::TypeDescriptor& InputBindingsParams::DescribeType() {
    using Self = InputBindingsParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "InputBindingsParams",
            "Input contexts (named actions, axes and move keys bound to keys and gamepad channels) and gamepad shaping"
        )
            .Field(
                "ActiveContext",
                &Self::ActiveContext,
                core::FieldFlags::Default,
                "Context gameplay input is read in (unknown = Default)"
            )
            .Field("Contexts", &Self::Contexts, core::FieldFlags::Default, "Every input context by name")
            .Field("Gamepad", &Self::Gamepad, core::FieldFlags::Default, "Stick and trigger deadzones and curves")
            .Build();
    return Descriptor;
}

const InputContextBindings* InputBindingsParams::FindContext(core::StringId Name) const {
    const auto It = Contexts.find(Name);
    return (It != Contexts.end()) ? &It->second : nullptr;
}

std::vector<core::StringId> InputBindingsParams::ListContextNames() const {
    std::vector<core::StringId> Names;
    Names.reserve(Contexts.size());
    for (const auto& [Name, Context] : Contexts) {
        Names.push_back(Name);
    }
    SortByText(Names);
    return Names;
}

bool InputActionMap::IsContextActionDown(
    const InputBindingsParams& Bindings,
    core::StringId ContextName,
    core::StringId ActionName,
    const InputFrame& Frame
) {
    const InputContextBindings* Context = Bindings.FindContext(ContextName);
    if (Context == nullptr) {
        return false;
    }
    const auto It = Context->Actions.find(ActionName);
    return It != Context->Actions.end() && AnyKeyDown(Frame, It->second);
}

bool InputActionMap::WasContextActionPressed(
    const InputBindingsParams& Bindings,
    core::StringId ContextName,
    core::StringId ActionName,
    const InputFrame& Frame
) {
    const InputContextBindings* Context = Bindings.FindContext(ContextName);
    if (Context == nullptr) {
        return false;
    }
    const auto It = Context->Actions.find(ActionName);
    return It != Context->Actions.end() && AnyKeyPressed(Frame, It->second);
}

void InputActionMap::ConsumeContextActionPress(
    const InputBindingsParams& Bindings,
    core::StringId ContextName,
    core::StringId ActionName,
    InputFrame& Frame
) {
    const InputContextBindings* Context = Bindings.FindContext(ContextName);
    if (Context == nullptr) {
        return;
    }
    if (const auto It = Context->Actions.find(ActionName); It != Context->Actions.end()) {
        for (const KeyCode Key : It->second.Keys) {
            Frame.ConsumeKeyPress(Key);
        }
    }
}

core::Vec2 InputActionMap::EvaluateContextMoveVector(
    const InputBindingsParams& Bindings,
    core::StringId ContextName,
    const InputFrame& Frame
) {
    const InputContextBindings* Context = Bindings.FindContext(ContextName);
    if (Context == nullptr || !Context->Move.has_value()) {
        return core::Vec2{0.0f, 0.0f};
    }
    const core::Vec2 ShapedLeftStick =
        Frame.HasGamepadAnalog ? ShapeStick(Bindings.Gamepad, Frame.RawLeftStick) : core::Vec2{0.0f, 0.0f};
    return CombineMoveVector(*Context->Move, Frame, ShapedLeftStick);
}

core::Vec2 InputActionMap::ApplyStickDeadzoneAndCurve(
    core::Vec2 RawStick,
    f32 RadialDeadzone,
    f32 AxialDeadzone,
    f32 Exponent
) noexcept {
    RawStick.x = std::clamp(RawStick.x, -1.0f, 1.0f);
    RawStick.y = std::clamp(RawStick.y, -1.0f, 1.0f);

    const f32 SafeAxial = std::clamp(AxialDeadzone, 0.0f, 0.50f);
    if (std::abs(RawStick.x) <= SafeAxial) {
        RawStick.x = 0.0f;
    } else {
        const f32 SignX = (RawStick.x >= 0.0f) ? 1.0f : -1.0f;
        RawStick.x = SignX * (std::abs(RawStick.x) - SafeAxial) / (1.0f - SafeAxial);
    }

    if (std::abs(RawStick.y) <= SafeAxial) {
        RawStick.y = 0.0f;
    } else {
        const f32 SignY = (RawStick.y >= 0.0f) ? 1.0f : -1.0f;
        RawStick.y = SignY * (std::abs(RawStick.y) - SafeAxial) / (1.0f - SafeAxial);
    }

    const f32 Magnitude = glm::length(RawStick);
    const f32 SafeRadial = std::clamp(RadialDeadzone, 0.0f, 0.85f);
    if (Magnitude <= SafeRadial || Magnitude <= 1e-6f) {
        return core::Vec2{0.0f, 0.0f};
    }

    const core::Vec2 Direction = RawStick / Magnitude;
    const f32 Rescaled = std::clamp((Magnitude - SafeRadial) / (1.0f - SafeRadial), 0.0f, 1.0f);
    const f32 SafeExponent = std::clamp(Exponent, 0.25f, 4.0f);
    const f32 CurvedMagnitude = std::pow(Rescaled, SafeExponent);
    return Direction * CurvedMagnitude;
}

f32 InputActionMap::ApplyTriggerDeadzone(f32 RawTrigger, f32 Deadzone) noexcept {
    const f32 Clamped = std::clamp(RawTrigger, 0.0f, 1.0f);
    const f32 SafeDz = std::clamp(Deadzone, 0.0f, 0.85f);
    if (Clamped <= SafeDz) {
        return 0.0f;
    }
    return std::clamp((Clamped - SafeDz) / (1.0f - SafeDz), 0.0f, 1.0f);
}

void ResolvedInputActions::CheckKnownName(core::StringId Name, bool IsAxis) const {
    if (KnownNames == nullptr) {
        return;
    }
    const std::unordered_set<core::StringId, core::StringIdHasher>& Known =
        IsAxis ? KnownNames->Axes : KnownNames->Actions;
    PLANA_ASSERT(
        Known.contains(Name),
        "input {} '{}' is not defined in any input context (typo, or a context that was never registered)",
        IsAxis ? "axis" : "action",
        Name.GetText()
    );
}

core::Vec2 InputActionMap::ResolveLookDelta(const InputBindingsParams& Bindings, const InputFrame& Frame) {
    core::StringId ContextName;
    const InputContextBindings* Context = FindActiveContext(Bindings, ContextName);
    if (Context == nullptr) {
        return core::Vec2{0.0f, 0.0f};
    }
    const core::Vec2 ShapedRightStick =
        Frame.HasGamepadAnalog ? ShapeStick(Bindings.Gamepad, Frame.RawRightStick) : core::Vec2{0.0f, 0.0f};
    return CombineLook(Bindings.Gamepad, *Context, Frame, ShapedRightStick);
}

ResolvedInputActions InputActionMap::Evaluate(
    const InputBindingsParams& Bindings,
    u64 BindingsRevision,
    const InputFrame& Frame
) {
    if (NameCatalog == nullptr || NameCatalogRevision != BindingsRevision) {
        auto Catalog = std::make_shared<InputNameCatalog>();
        for (const auto& [ContextName, Context] : Bindings.Contexts) {
            (void)ContextName;
            for (const auto& [ActionName, Keys] : Context.Actions) {
                (void)Keys;
                Catalog->Actions.insert(ActionName);
            }
            for (const auto& [AxisName, AxisDefinition] : Context.Axes) {
                (void)AxisDefinition;
                Catalog->Axes.insert(AxisName);
            }
        }
        NameCatalog = std::move(Catalog);
        NameCatalogRevision = BindingsRevision;
    }

    ResolvedInputActions Out{};
    Out.KnownNames = NameCatalog;
    Out.UiOverlayActive = Bindings.ActiveContext == UiInputContext;
    core::StringId EffectiveContextName;
    const InputContextBindings* ActiveBindings = FindActiveContext(Bindings, EffectiveContextName);
    Out.ActiveContext = EffectiveContextName;
    if (ActiveBindings == nullptr) {
        LastResolved = Out;
        return Out;
    }

    core::Vec2 ShapedLeftStick{0.0f, 0.0f};
    core::Vec2 ShapedRightStick{0.0f, 0.0f};
    f32 ShapedLeftTrigger = 0.0f;
    f32 ShapedRightTrigger = 0.0f;
    const GamepadCurveParams& GamepadCurve = Bindings.Gamepad;
    if (Frame.HasGamepadAnalog) {
        ShapedLeftStick = ShapeStick(GamepadCurve, Frame.RawLeftStick);
        ShapedRightStick = ShapeStick(GamepadCurve, Frame.RawRightStick);
        ShapedLeftTrigger = ApplyTriggerDeadzone(Frame.RawLeftTrigger, GamepadCurve.TriggerDeadzone);
        ShapedRightTrigger = ApplyTriggerDeadzone(Frame.RawRightTrigger, GamepadCurve.TriggerDeadzone);
    }

    Out.LookDelta = CombineLook(GamepadCurve, *ActiveBindings, Frame, ShapedRightStick);

    if (ActiveBindings->Move.has_value()) {
        Out.MoveVector = CombineMoveVector(*ActiveBindings->Move, Frame, ShapedLeftStick);
    }

    for (const auto& [ActionName, Keys] : ActiveBindings->Actions) {
        Out.ActionDown[ActionName] = AnyKeyDown(Frame, Keys);
        Out.ActionPressed[ActionName] = AnyKeyPressed(Frame, Keys);
    }

    for (const auto& [AxisName, AxisDefinition] : ActiveBindings->Axes) {
        f32 Value = 0.0f;
        auto AccumulateMaxAbsolute = [&](f32 Candidate) {
            if (std::abs(Candidate) > std::abs(Value)) {
                Value = Candidate;
            }
        };

        if (AxisDefinition.UseRightTrigger) {
            AccumulateMaxAbsolute(std::max(Frame.RightTrigger, ShapedRightTrigger));
        }
        if (AxisDefinition.UseLeftTrigger) {
            AccumulateMaxAbsolute(std::max(Frame.LeftTrigger, ShapedLeftTrigger));
        }
        if (AxisDefinition.UseMoveAxisX) {
            AccumulateMaxAbsolute(Frame.MoveAxis.x);
        }
        if (AxisDefinition.UseMoveAxisY) {
            AccumulateMaxAbsolute(Frame.MoveAxis.y);
        }
        if (AxisDefinition.UseLeftStickX && Frame.HasGamepadAnalog && std::abs(Frame.RawLeftStick.x) > 1e-5f) {
            const f32 Exponent = AxisDefinition.UseSignedAxisCurve ? GamepadCurve.SignedAxisResponseExponent
                                                                   : GamepadCurve.StickResponseExponent;
            const core::Vec2 Curved = ApplyStickDeadzoneAndCurve(
                core::Vec2{Frame.RawLeftStick.x, 0.0f},
                GamepadCurve.RadialDeadzone,
                GamepadCurve.AxialDeadzone,
                Exponent
            );
            AccumulateMaxAbsolute(Curved.x);
        }
        if (AxisDefinition.UseLeftStickY && Frame.HasGamepadAnalog && std::abs(Frame.RawLeftStick.y) > 1e-5f) {
            const f32 Exponent = AxisDefinition.UseSignedAxisCurve ? GamepadCurve.SignedAxisResponseExponent
                                                                   : GamepadCurve.StickResponseExponent;
            const core::Vec2 Curved = ApplyStickDeadzoneAndCurve(
                core::Vec2{0.0f, Frame.RawLeftStick.y},
                GamepadCurve.RadialDeadzone,
                GamepadCurve.AxialDeadzone,
                Exponent
            );
            AccumulateMaxAbsolute(Curved.y);
        }

        f32 Digital = 0.0f;
        if (AnyKeyDown(Frame, AxisDefinition.PositiveKeys)) {
            Digital += 1.0f;
        }
        if (AnyKeyDown(Frame, AxisDefinition.NegativeKeys)) {
            Digital -= 1.0f;
        }
        if (std::abs(Digital) > 0.0f && std::abs(Value) < 1e-5f) {
            Value = Digital;
        } else if (AxisDefinition.MinValue >= 0.0f) {
            Value = std::max(Value, Digital);
        }

        Out.Axes[AxisName] = std::clamp(Value, AxisDefinition.MinValue, AxisDefinition.MaxValue);
    }

    LastResolved = Out;
    return Out;
}

core::Result<core::StringId> InputActionMap::ApplyActionToFrame(
    const InputBindingsParams& Bindings,
    core::StringId ActionName,
    InputFrame& Frame
) {
    for (const core::StringId ContextName : ContextsInLookupOrder(Bindings)) {
        const InputContextBindings* Context = Bindings.FindContext(ContextName);
        if (Context == nullptr) {
            continue;
        }
        const auto It = Context->Actions.find(ActionName);
        if (It == Context->Actions.end()) {
            continue;
        }
        if (It->second.Keys.empty()) {
            continue;
        }
        Frame.SetKeyDown(It->second.Keys.front(), true);
        return ContextName;
    }
    return core::Fail(
        core::ErrorCode::NotFound,
        std::format(
            "unknown input action '{}' (available: {})",
            ActionName.GetText(),
            ListNamesForError(Bindings, false)
        )
    );
}

core::Result<core::StringId> InputActionMap::ApplyAxisToFrame(
    const InputBindingsParams& Bindings,
    core::StringId AxisName,
    f32 Value,
    InputFrame& Frame
) {
    if (!std::isfinite(Value)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("axis '{}' value must be finite", AxisName.GetText())
        );
    }
    for (const core::StringId ContextName : ContextsInLookupOrder(Bindings)) {
        const InputContextBindings* Context = Bindings.FindContext(ContextName);
        if (Context == nullptr) {
            continue;
        }
        const auto It = Context->Axes.find(AxisName);
        if (It == Context->Axes.end()) {
            continue;
        }
        const InputAxisBinding& Axis = It->second;
        const f32 Clamped = std::clamp(Value, Axis.MinValue, Axis.MaxValue);
        if (std::abs(Clamped) < 1e-6f) {
            return ContextName;
        }
        // Prefer an analog channel so fractional values survive; fall back to the digital buttons.
        if (Clamped > 0.0f && Axis.UseRightTrigger) {
            Frame.RightTrigger = Clamped;
            return ContextName;
        }
        if (Clamped > 0.0f && Axis.UseLeftTrigger) {
            Frame.LeftTrigger = Clamped;
            return ContextName;
        }
        if (Axis.UseMoveAxisX) {
            Frame.MoveAxis.x = Clamped;
            return ContextName;
        }
        if (Axis.UseMoveAxisY) {
            Frame.MoveAxis.y = Clamped;
            return ContextName;
        }
        const std::vector<KeyCode>& DigitalKeys = ((Clamped > 0.0f) ? Axis.PositiveKeys : Axis.NegativeKeys).Keys;
        if (DigitalKeys.empty()) {
            return core::Fail(
                core::ErrorCode::Unsupported,
                std::format(
                    "axis '{}' in context '{}' has no binding that can produce {}",
                    AxisName.GetText(),
                    ContextName.GetText(),
                    Clamped
                )
            );
        }
        Frame.SetKeyDown(DigitalKeys.front(), true);
        return ContextName;
    }
    return core::Fail(
        core::ErrorCode::NotFound,
        std::format("unknown input axis '{}' (available: {})", AxisName.GetText(), ListNamesForError(Bindings, true))
    );
}

core::Json InputActionMap::InspectLastResolved() const {
    std::vector<core::StringId> Down;
    std::vector<core::StringId> Pressed;
    for (const auto& [Name, IsDown] : LastResolved.ActionDown) {
        if (IsDown) {
            Down.push_back(Name);
        }
    }
    for (const auto& [Name, WasPressed] : LastResolved.ActionPressed) {
        if (WasPressed) {
            Pressed.push_back(Name);
        }
    }
    SortByText(Down);
    SortByText(Pressed);
    const auto NamesJson = [](const std::vector<core::StringId>& Names) {
        core::Json Array = core::Json::MakeArray();
        for (const core::StringId Name : Names) {
            Array.PushBack(Name.GetText());
        }
        return Array;
    };
    core::Json AxesJson = core::Json::MakeObject();
    for (const auto& [Name, AxisValue] : LastResolved.Axes) {
        AxesJson[Name.GetText()] = AxisValue;
    }
    return core::Json{
        {"active_context", LastResolved.ActiveContext.GetText()},
        {"ui_overlay_active", LastResolved.UiOverlayActive},
        {"move_vector", {LastResolved.MoveVector.x, LastResolved.MoveVector.y}},
        {"look_delta", {LastResolved.LookDelta.x, LastResolved.LookDelta.y}},
        {"actions_down", NamesJson(Down)},
        {"actions_pressed", NamesJson(Pressed)},
        {"axes", std::move(AxesJson)},
    };
}

}  // namespace plana::platform

namespace plana::core {

Json FieldCodec<platform::InputKeyList>::ToJson(const platform::InputKeyList& Value) {
    Json Names = Json::MakeArray();
    for (const platform::KeyCode Key : Value.Keys) {
        Names.PushBack(EnumName(Key));
    }
    return Names;
}

Result<platform::InputKeyList> FieldCodec<platform::InputKeyList>::FromJson(const Json& Value) {
    if (!Value.IsArray()) {
        return Fail(ErrorCode::InvalidData, "expected an array of KeyCode names");
    }
    platform::InputKeyList Parsed;
    for (const Json& Element : Value.Elements()) {
        const std::string* Name = Element.AsString();
        const std::optional<platform::KeyCode> Key =
            Name != nullptr ? EnumFromName<platform::KeyCode>(*Name) : std::nullopt;
        if (!Key.has_value()) {
            return Fail(
                ErrorCode::InvalidData,
                std::format(
                    "unknown KeyCode {} (e.g. KeyW, Space, MouseRight, GamepadSouth)",
                    ToCompactJsonText(Element)
                )
            );
        }
        if (*Key >= platform::KeyCode::F1 && *Key <= platform::KeyCode::F12) {
            return Fail(
                ErrorCode::InvalidData,
                std::format("'{}' is an engine and DevTools key; games do not bind function keys", *Name)
            );
        }
        Parsed.Keys.push_back(*Key);
    }
    return Parsed;
}

Json FieldCodec<platform::InputKeyList>::Schema() {
    Json Names = Json::MakeArray();
    for (const platform::KeyCode Key : EnumValues<platform::KeyCode>) {
        if (Key < platform::KeyCode::F1 || Key > platform::KeyCode::F12) {
            Names.PushBack(EnumName(Key));
        }
    }
    return Json{{"type", "array"}, {"items", Json{{"type", "string"}, {"enum", std::move(Names)}}}};
}

}  // namespace plana::core
