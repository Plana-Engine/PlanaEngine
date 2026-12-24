#include "plana/platform/InputActionMap.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"

namespace plana::platform {

namespace {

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

[[nodiscard]] core::Vec2 ShapeStick(
    const GamepadCurveParams& Curve,
    const InputFrame& Frame,
    core::Vec2 RawStick
) noexcept {
    if (!Frame.HasGamepadAnalog) {
        return core::Vec2{0.0f, 0.0f};
    }
    return InputActionMap::ApplyStickDeadzoneAndCurve(
        RawStick,
        Curve.RadialDeadzone,
        Curve.AxialDeadzone,
        Curve.StickResponseExponent
    );
}

[[nodiscard]] f32 ShapeTrigger(const GamepadCurveParams& Curve, const InputFrame& Frame, f32 RawTrigger) noexcept {
    return Frame.HasGamepadAnalog ? InputActionMap::ApplyTriggerDeadzone(RawTrigger, Curve.TriggerDeadzone) : 0.0f;
}

[[nodiscard]] core::Vec2 CombineMoveVector(
    const GamepadCurveParams& Curve,
    const InputMoveBinding& Move,
    const InputFrame& Frame
) noexcept {
    const core::Vec2 LeftStick = ShapeStick(Curve, Frame, Frame.RawLeftStick);
    core::Vec2 Vector = Frame.MoveAxis;
    if (glm::length(LeftStick) > glm::length(Vector)) {
        Vector = LeftStick;
    }
    if (glm::dot(Vector, Vector) < 1e-8f) {
        Vector = MoveVectorFromKeys(Move, Frame);
    }
    if (glm::length(Vector) > 1.0f) {
        Vector = glm::normalize(Vector);
    }
    return Vector;
}

[[nodiscard]] core::Vec2 CombineLook(
    const GamepadCurveParams& Curve,
    const InputContextBindings& Bindings,
    const InputFrame& Frame
) noexcept {
    if (!Bindings.CameraLook) {
        return core::Vec2{0.0f, 0.0f};
    }
    constexpr f32 LookReferenceHz = 60.0f;
    constexpr f32 FullStickMousePixelsPerReferenceFrame = 12.0f;
    const f32 ReferenceFrames = (Frame.DeltaSec > 0.0f) ? (Frame.DeltaSec * LookReferenceHz) : 1.0f;
    const core::Vec2 RightStick = ShapeStick(Curve, Frame, Frame.RawRightStick);
    core::Vec2 CombinedLook = Frame.LookDelta +
        RightStick * (Curve.GamepadLookSensitivityScale * FullStickMousePixelsPerReferenceFrame * ReferenceFrames);
    if (Curve.InvertLookY) {
        CombinedLook.y = -CombinedLook.y;
    }
    return CombinedLook;
}

[[nodiscard]] core::StringId ActiveOrDefaultContext(const InputBindingsParams& Bindings) {
    return Bindings.FindContext(Bindings.ActiveContext) != nullptr ? Bindings.ActiveContext : DefaultInputContext;
}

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

template <typename BoundType>
[[nodiscard]] std::string ListNamesForError(
    const InputBindingsParams& Bindings,
    InputNameMap<BoundType> InputContextBindings::* NamedBindings
) {
    std::vector<std::string> Names;
    for (const auto& [ContextName, Context] : Bindings.Contexts) {
        for (const core::StringId Name : Context.*NamedBindings | std::views::keys) {
            Names.push_back(std::format("{}:{}", ContextName.GetText(), Name.GetText()));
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
            "Analog stick deadzones, trigger deadzone, and non-linear response curves"
        )
            .Field("RadialDeadzone", &GamepadCurveParams::RadialDeadzone)
            .Describe("Radial analog stick inner deadzone [0..0.85]")
            .Range(0.0, 0.85)
            .Field("AxialDeadzone", &GamepadCurveParams::AxialDeadzone)
            .Describe("Per-axis cardinal snap deadzone [0..0.5]")
            .Range(0.0, 0.5)
            .Field("TriggerDeadzone", &GamepadCurveParams::TriggerDeadzone)
            .Describe("Analog L2/R2 trigger deadzone [0..0.85]")
            .Range(0.0, 0.85)
            .Field("StickResponseExponent", &GamepadCurveParams::StickResponseExponent)
            .Describe("Movement/look stick power curve exponent (1.0 = linear)")
            .Range(0.25, 4.0)
            .Field("SignedAxisResponseExponent", &GamepadCurveParams::SignedAxisResponseExponent)
            .Describe("Non-linear response curve exponent for signed 1D analog axes")
            .Range(0.25, 4.0)
            .Field("GamepadLookSensitivityScale", &GamepadCurveParams::GamepadLookSensitivityScale)
            .Describe("Right-stick camera look speed multiplier")
            .Range(0.05, 20.0)
            .Field("InvertLookY", &GamepadCurveParams::InvertLookY)
            .Describe("Invert vertical camera look axis")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InputAxisBinding::DescribeType() {
    using Self = InputAxisBinding;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>("A 1D axis: digital keys combined with analog channels; the largest magnitude wins")
            .Field("PositiveKeys", &Self::PositiveKeys)
            .Describe("Keys that add +1")
            .Field("NegativeKeys", &Self::NegativeKeys)
            .Describe("Keys that add -1")
            .Field("UseMoveAxisX", &Self::UseMoveAxisX)
            .Describe("Reads synthetic MoveAxis.x")
            .Field("UseMoveAxisY", &Self::UseMoveAxisY)
            .Describe("Reads synthetic MoveAxis.y")
            .Field("UseLeftTrigger", &Self::UseLeftTrigger)
            .Describe("Reads the left trigger")
            .Field("UseRightTrigger", &Self::UseRightTrigger)
            .Describe("Reads the right trigger")
            .Field("UseLeftStickX", &Self::UseLeftStickX)
            .Describe("Reads the left stick X")
            .Field("UseLeftStickY", &Self::UseLeftStickY)
            .Describe("Reads the left stick Y")
            .Field("UseSignedAxisCurve", &Self::UseSignedAxisCurve)
            .Describe("Shapes stick input with the signed-axis response exponent")
            .Field("MinValue", &Self::MinValue)
            .Describe("Lowest axis value (0 or less)")
            .AtMost(0.0)
            .Field("MaxValue", &Self::MaxValue)
            .Describe("Highest axis value (0 or more)")
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& InputMoveBinding::DescribeType() {
    using Self = InputMoveBinding;
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<Self>("Keys of the 2D move vector")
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
        core::TypeBuilder<Self>("The actions, axes and move keys of one input context")
            .Field("CameraLook", &Self::CameraLook)
            .Describe("Whether this context turns the camera (mouse look and right stick)")
            .Field("Move", &Self::Move)
            .Describe("Move keys; null = no move vector")
            .Field("Actions", &Self::Actions)
            .Describe("Keys of each named action")
            .Field("Axes", &Self::Axes)
            .Describe("Each named 1D axis")
            .Build();
    return Descriptor;
}

InputNameMap<InputContextBindings> InputBindingsParams::MakeEngineInputContexts() {
    InputNameMap<InputContextBindings> Contexts;

    Contexts[DefaultInputContext] = {};

    InputContextBindings& FreeCameraContext = Contexts[FreeCameraInputContext];
    FreeCameraContext.Move = InputMoveBinding{
        .Forward = {{KeyCode::KeyW}},
        .Backward = {{KeyCode::KeyS}},
        .Left = {{KeyCode::KeyA}},
        .Right = {{KeyCode::KeyD}},
    };
    FreeCameraContext.Actions["fly_fast"_id] = {
        {KeyCode::LeftShift, KeyCode::RightShift, KeyCode::GamepadRightShoulder}
    };
    FreeCameraContext.Actions["fly_look"_id] = {{KeyCode::MouseRight}};
    FreeCameraContext.Actions["fly_up"_id] = {{KeyCode::KeyE}};
    FreeCameraContext.Actions["fly_down"_id] = {{KeyCode::KeyQ}};

    InputContextBindings& UiContext = Contexts[UiInputContext];
    UiContext.CameraLook = false;
    UiContext.Actions[UiConfirmAction] = {{KeyCode::Enter, KeyCode::Space, KeyCode::GamepadSouth}};
    UiContext.Actions[UiCancelAction] = {
        {KeyCode::Backspace, KeyCode::Escape, KeyCode::GamepadEast, KeyCode::GamepadStart}
    };
    UiContext.Actions[UiUpAction] = {{KeyCode::Up, KeyCode::GamepadDpadUp, KeyCode::GamepadLeftStickUp}};
    UiContext.Actions[UiDownAction] = {{KeyCode::Down, KeyCode::GamepadDpadDown, KeyCode::GamepadLeftStickDown}};
    UiContext.Actions[UiLeftAction] = {{KeyCode::Left, KeyCode::GamepadDpadLeft, KeyCode::GamepadLeftStickLeft}};
    UiContext.Actions[UiRightAction] = {{KeyCode::Right, KeyCode::GamepadDpadRight, KeyCode::GamepadLeftStickRight}};
    return Contexts;
}

const core::TypeDescriptor& InputBindingsParams::DescribeType() {
    using Self = InputBindingsParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "Input contexts (named actions, axes and move keys bound to keys and gamepad channels) and gamepad shaping"
        )
            .Field("ActiveContext", &Self::ActiveContext)
            .Describe("Context gameplay input is read in (unknown = Default)")
            .Field("Contexts", &Self::Contexts)
            .KeepsUnnamedEntries()
            .Describe("Every input context by name")
            .Field("Gamepad", &Self::Gamepad)
            .Describe("Stick and trigger deadzones and curves")
            .Build();
    return Descriptor;
}

const InputContextBindings* InputBindingsParams::FindContext(core::StringId Name) const {
    const auto It = Contexts.find(Name);
    return (It != Contexts.end()) ? &It->second : nullptr;
}

const InputKeyList* InputBindingsParams::FindActionKeys(core::StringId ContextName, core::StringId Action) const {
    const InputContextBindings* Context = FindContext(ContextName);
    if (Context == nullptr) {
        return nullptr;
    }
    const auto Found = Context->Actions.find(Action);
    return Found != Context->Actions.end() ? &Found->second : nullptr;
}

std::vector<KeyCode> InputBindingsParams::ListActionKeys(core::StringId Action) const {
    for (const core::StringId ContextName : ContextsInLookupOrder(*this)) {
        if (const InputKeyList* Keys = FindActionKeys(ContextName, Action); Keys != nullptr) {
            return Keys->Keys;
        }
    }
    return {};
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
    const InputKeyList* Keys = Bindings.FindActionKeys(ContextName, ActionName);
    return Keys != nullptr && AnyKeyDown(Frame, *Keys);
}

bool InputActionMap::WasContextActionPressed(
    const InputBindingsParams& Bindings,
    core::StringId ContextName,
    core::StringId ActionName,
    const InputFrame& Frame
) {
    const InputKeyList* Keys = Bindings.FindActionKeys(ContextName, ActionName);
    return Keys != nullptr && AnyKeyPressed(Frame, *Keys);
}

void InputActionMap::ConsumeContextActionPress(
    const InputBindingsParams& Bindings,
    core::StringId ContextName,
    core::StringId ActionName,
    InputFrame& Frame
) {
    if (const InputKeyList* Keys = Bindings.FindActionKeys(ContextName, ActionName); Keys != nullptr) {
        for (const KeyCode Key : Keys->Keys) {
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
    return CombineMoveVector(Bindings.Gamepad, *Context->Move, Frame);
}

core::Vec2 InputActionMap::ApplyStickDeadzoneAndCurve(
    core::Vec2 RawStick,
    f32 RadialDeadzone,
    f32 AxialDeadzone,
    f32 Exponent
) noexcept {
    const f32 SafeAxial = std::clamp(AxialDeadzone, 0.0f, 0.50f);
    const auto WithoutAxialDeadzone = [SafeAxial](f32 Raw) {
        const f32 Pushed = std::min(std::abs(Raw), 1.0f);
        return Pushed <= SafeAxial ? 0.0f : std::copysign((Pushed - SafeAxial) / (1.0f - SafeAxial), Raw);
    };
    RawStick = core::Vec2{WithoutAxialDeadzone(RawStick.x), WithoutAxialDeadzone(RawStick.y)};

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

void ResolvedInputActions::CheckKnownAction(core::StringId Name) const {
    PLANA_ASSERT(
        KnownNames == nullptr || KnownNames->Actions.contains(Name),
        "input action '{}' is not defined in any input context (typo, or a context that was never registered)",
        Name.GetText()
    );
}

void ResolvedInputActions::CheckKnownAxis(core::StringId Name) const {
    PLANA_ASSERT(
        KnownNames == nullptr || KnownNames->Axes.contains(Name),
        "input axis '{}' is not defined in any input context (typo, or a context that was never registered)",
        Name.GetText()
    );
}

core::Vec2 InputActionMap::ResolveLookDelta(const InputBindingsParams& Bindings, const InputFrame& Frame) {
    const InputContextBindings* Context = Bindings.FindContext(ActiveOrDefaultContext(Bindings));
    return Context != nullptr ? CombineLook(Bindings.Gamepad, *Context, Frame) : core::Vec2{0.0f, 0.0f};
}

namespace {

[[nodiscard]] std::shared_ptr<const InputNameCatalog> MakeNameCatalog(const InputBindingsParams& Bindings) {
    auto Catalog = std::make_shared<InputNameCatalog>();
    Catalog->Actions.insert(OptionalCharacterActions.begin(), OptionalCharacterActions.end());
    for (const InputContextBindings& Context : Bindings.Contexts | std::views::values) {
        for (const core::StringId ActionName : Context.Actions | std::views::keys) {
            Catalog->Actions.insert(ActionName);
        }
        for (const core::StringId AxisName : Context.Axes | std::views::keys) {
            Catalog->Axes.insert(AxisName);
        }
    }
    return Catalog;
}

// Every source of an axis competes and the one pushed furthest wins.
[[nodiscard]] f32 ResolveAxis(const InputAxisBinding& Axis, const GamepadCurveParams& Curve, const InputFrame& Frame) {
    f32 Value = 0.0f;
    const auto Offer = [&](f32 Candidate) {
        const f32 InRange = std::clamp(Candidate, Axis.MinValue, Axis.MaxValue);
        if (std::abs(InRange) > std::abs(Value)) {
            Value = InRange;
        }
    };
    const auto ShapeStickAxis = [&](f32 Raw) {
        const f32 Exponent = Axis.UseSignedAxisCurve ? Curve.SignedAxisResponseExponent : Curve.StickResponseExponent;
        return InputActionMap::ApplyStickDeadzoneAndCurve(
                   core::Vec2{Raw, 0.0f},
                   Curve.RadialDeadzone,
                   Curve.AxialDeadzone,
                   Exponent
        )
            .x;
    };
    if (Axis.UseRightTrigger) {
        Offer(Frame.RightTrigger);
        Offer(ShapeTrigger(Curve, Frame, Frame.RawRightTrigger));
    }
    if (Axis.UseLeftTrigger) {
        Offer(Frame.LeftTrigger);
        Offer(ShapeTrigger(Curve, Frame, Frame.RawLeftTrigger));
    }
    if (Axis.UseMoveAxisX) {
        Offer(Frame.MoveAxis.x);
    }
    if (Axis.UseMoveAxisY) {
        Offer(Frame.MoveAxis.y);
    }
    if (Axis.UseLeftStickX && Frame.HasGamepadAnalog) {
        Offer(ShapeStickAxis(Frame.RawLeftStick.x));
    }
    if (Axis.UseLeftStickY && Frame.HasGamepadAnalog) {
        Offer(ShapeStickAxis(Frame.RawLeftStick.y));
    }
    Offer((AnyKeyDown(Frame, Axis.PositiveKeys) ? 1.0f : 0.0f) - (AnyKeyDown(Frame, Axis.NegativeKeys) ? 1.0f : 0.0f));
    return Value;
}

}  // namespace

ResolvedInputActions InputActionMap::Evaluate(
    const InputBindingsParams& Bindings,
    u64 BindingsRevision,
    const InputFrame& Frame
) {
    if (NameCatalog == nullptr || NameCatalogRevision != BindingsRevision) {
        NameCatalog = MakeNameCatalog(Bindings);
        NameCatalogRevision = BindingsRevision;
    }

    ResolvedInputActions Out{};
    Out.KnownNames = NameCatalog;
    Out.UiOverlayActive = Bindings.ActiveContext == UiInputContext;
    Out.ActiveContext = ActiveOrDefaultContext(Bindings);
    const InputContextBindings* Context = Bindings.FindContext(Out.ActiveContext);
    if (Context == nullptr) {
        LastResolved = Out;
        return Out;
    }

    Out.LookDelta = CombineLook(Bindings.Gamepad, *Context, Frame);
    if (Context->Move.has_value()) {
        Out.MoveVector = CombineMoveVector(Bindings.Gamepad, *Context->Move, Frame);
    }
    for (const auto& [ActionName, Keys] : Context->Actions) {
        Out.ActionDown[ActionName] = AnyKeyDown(Frame, Keys);
        Out.ActionPressed[ActionName] = AnyKeyPressed(Frame, Keys);
    }
    for (const auto& [AxisName, Axis] : Context->Axes) {
        Out.Axes[AxisName] = ResolveAxis(Axis, Bindings.Gamepad, Frame);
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
        const InputKeyList* Keys = Bindings.FindActionKeys(ContextName, ActionName);
        if (Keys != nullptr && !Keys->Keys.empty()) {
            Frame.SetKeyDown(Keys->Keys.front(), true);
            return ContextName;
        }
    }
    return core::Fail(
        core::ErrorCode::NotFound,
        std::format(
            "unknown input action '{}' (available: {})",
            ActionName.GetText(),
            ListNamesForError(Bindings, &InputContextBindings::Actions)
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
        std::format(
            "unknown input axis '{}' (available: {})",
            AxisName.GetText(),
            ListNamesForError(Bindings, &InputContextBindings::Axes)
        )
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
        Parsed.Keys.push_back(*Key);
    }
    return Parsed;
}

Json FieldCodec<platform::InputKeyList>::Schema() {
    Json Names = Json::MakeArray();
    for (const platform::KeyCode Key : EnumValues<platform::KeyCode>) {
        Names.PushBack(EnumName(Key));
    }
    return Json{{"type", "array"}, {"items", Json{{"type", "string"}, {"enum", std::move(Names)}}}};
}

}  // namespace plana::core
