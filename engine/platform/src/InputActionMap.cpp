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
#include "plana/core/JsonObjectReader.h"
#include "plana/platform/FileSystem.h"

namespace plana::platform {

namespace {

inline constexpr i32 InputBindingsSchemaVersion = 3;

// Reads Key as an array of KeyCode names ("KeyW", "Space", "MouseRight", "GamepadSouth"); absent keys leave OutKeys
// unchanged.
void ReadKeyList(core::JsonObjectReader& Reader, std::string_view Key, std::vector<KeyCode>& OutKeys) {
    if (!Reader.Has(Key)) {
        return;
    }
    std::vector<std::string> Names;
    Reader.Read(Key, Names);
    std::vector<KeyCode> Keys;
    for (const std::string& Name : Names) {
        const std::optional<KeyCode> Parsed = core::EnumFromName<KeyCode>(Name);
        if (!Parsed) {
            Reader.Fail(Key, std::format("unknown KeyCode '{}' (e.g. KeyW, Space, MouseRight, GamepadSouth)", Name));
            return;
        }
        if (*Parsed >= KeyCode::F1 && *Parsed <= KeyCode::F12) {
            Reader.Fail(Key, std::format("'{}' is an engine and DevTools key; games do not bind function keys", Name));
            return;
        }
        Keys.push_back(*Parsed);
    }
    OutKeys = std::move(Keys);
}

// Names sorted by their text, so files and messages list them the same way in every run.
void SortByText(std::vector<core::StringId>& Names) {
    std::ranges::sort(Names, {}, &core::StringId::GetText);
}

template <typename ValueType>
[[nodiscard]] std::vector<core::StringId> SortedNames(const InputNameMap<ValueType>& Map) {
    std::vector<core::StringId> Names;
    Names.reserve(Map.size());
    for (const auto& [Name, Value] : Map) {
        Names.push_back(Name);
    }
    SortByText(Names);
    return Names;
}

[[nodiscard]] core::Json SerializeKeyList(const std::vector<KeyCode>& Keys) {
    core::Json Array = core::Json::MakeArray();
    for (const KeyCode Key : Keys) {
        Array.PushBack(core::EnumName(Key));
    }
    return Array;
}

[[nodiscard]] bool AnyKeyDown(const InputFrame& Frame, const std::vector<KeyCode>& Keys) noexcept {
    return std::ranges::any_of(Keys, [&Frame](KeyCode Key) {
        return Frame.IsKeyDown(Key);
    });
}

[[nodiscard]] bool AnyKeyPressed(const InputFrame& Frame, const std::vector<KeyCode>& Keys) noexcept {
    return std::ranges::any_of(Keys, [&Frame](KeyCode Key) {
        return Frame.WasKeyPressed(Key);
    });
}

[[nodiscard]] core::Json SerializeAxisBinding(const InputAxisBinding& Axis) {
    core::Json Object = core::Json::MakeObject();
    if (!Axis.PositiveKeys.empty()) {
        Object["positive_keys"] = SerializeKeyList(Axis.PositiveKeys);
    }
    if (!Axis.NegativeKeys.empty()) {
        Object["negative_keys"] = SerializeKeyList(Axis.NegativeKeys);
    }
    if (Axis.UseMoveAxisX) {
        Object["use_move_axis_x"] = true;
    }
    if (Axis.UseMoveAxisY) {
        Object["use_move_axis_y"] = true;
    }
    if (Axis.UseLeftTrigger) {
        Object["use_left_trigger"] = true;
    }
    if (Axis.UseRightTrigger) {
        Object["use_right_trigger"] = true;
    }
    if (Axis.UseLeftStickX) {
        Object["use_left_stick_x"] = true;
    }
    if (Axis.UseLeftStickY) {
        Object["use_left_stick_y"] = true;
    }
    if (Axis.UseSignedAxisCurve) {
        Object["use_signed_axis_curve"] = true;
    }
    Object["min_value"] = Axis.MinValue;
    Object["max_value"] = Axis.MaxValue;
    return Object;
}

[[nodiscard]] InputAxisBinding ReadAxisBinding(core::JsonObjectReader& Reader) {
    InputAxisBinding Axis{};
    ReadKeyList(Reader, "positive_keys", Axis.PositiveKeys);
    ReadKeyList(Reader, "negative_keys", Axis.NegativeKeys);
    Reader.Read("use_move_axis_x", Axis.UseMoveAxisX);
    Reader.Read("use_move_axis_y", Axis.UseMoveAxisY);
    Reader.Read("use_left_trigger", Axis.UseLeftTrigger);
    Reader.Read("use_right_trigger", Axis.UseRightTrigger);
    Reader.Read("use_left_stick_x", Axis.UseLeftStickX);
    Reader.Read("use_left_stick_y", Axis.UseLeftStickY);
    Reader.Read("use_signed_axis_curve", Axis.UseSignedAxisCurve);
    Reader.Read("min_value", Axis.MinValue);
    Reader.Read("max_value", Axis.MaxValue);
    if (Axis.MaxValue < Axis.MinValue) {
        Reader.Fail("max_value", "must be >= min_value");
    }
    return Axis;
}

[[nodiscard]] core::Json SerializeMoveBinding(const InputMoveBinding& Move) {
    return core::Json{
        {"forward", SerializeKeyList(Move.Forward)},
        {"backward", SerializeKeyList(Move.Backward)},
        {"left", SerializeKeyList(Move.Left)},
        {"right", SerializeKeyList(Move.Right)},
    };
}

[[nodiscard]] InputMoveBinding ReadMoveBinding(core::JsonObjectReader& Reader) {
    InputMoveBinding Move{};
    ReadKeyList(Reader, "forward", Move.Forward);
    ReadKeyList(Reader, "backward", Move.Backward);
    ReadKeyList(Reader, "left", Move.Left);
    ReadKeyList(Reader, "right", Move.Right);
    return Move;
}

[[nodiscard]] core::Json SerializeContextBindings(const InputContextBindings& Bindings) {
    core::Json ActionsJson = core::Json::MakeObject();
    for (const auto& [Name, Keys] : Bindings.Actions) {
        ActionsJson[Name.GetText()] = SerializeKeyList(Keys);
    }
    core::Json AxesJson = core::Json::MakeObject();
    for (const auto& [Name, Axis] : Bindings.Axes) {
        AxesJson[Name.GetText()] = SerializeAxisBinding(Axis);
    }
    core::Json Object{
        {"camera_look", Bindings.CameraLook},
        {"actions", std::move(ActionsJson)},
        {"axes", std::move(AxesJson)},
    };
    if (Bindings.Move.has_value()) {
        Object["move"] = SerializeMoveBinding(*Bindings.Move);
    }
    return Object;
}

// Patches InOutBindings with the keys present; "move": null removes the move binding. Actions and axes named in the
// patch are replaced whole, the others stay.
void PatchContextBindings(core::JsonObjectReader& Reader, InputContextBindings& InOutBindings) {
    Reader.Read("camera_look", InOutBindings.CameraLook);
    if (const core::Json* Move = Reader.Find("move"); Move != nullptr && Move->IsNull()) {
        InOutBindings.Move.reset();
    } else {
        Reader.ReadObject("move", [&InOutBindings](core::JsonObjectReader& MoveReader) {
            InOutBindings.Move = ReadMoveBinding(MoveReader);
        });
    }
    Reader.ReadObject("actions", [&InOutBindings](core::JsonObjectReader& Actions) {
        for (const std::string& ActionName : Actions.Keys()) {
            ReadKeyList(Actions, ActionName, InOutBindings.Actions[core::StringId::FromText(ActionName)]);
        }
    });
    Reader.ReadObject("axes", [&InOutBindings](core::JsonObjectReader& Axes) {
        for (const std::string& AxisName : Axes.Keys()) {
            Axes.ReadObject(AxisName, [&InOutBindings, &AxisName](core::JsonObjectReader& Axis) {
                InOutBindings.Axes[core::StringId::FromText(AxisName)] = ReadAxisBinding(Axis);
            });
        }
    });
}

[[nodiscard]] core::Vec2 MoveVectorFromKeys(const InputMoveBinding& Move, const InputFrame& Frame) noexcept {
    const auto Held = [&Frame](const std::vector<KeyCode>& Keys) {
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

InputActionMap::InputActionMap() {
    ResetDefaults();
}

void InputActionMap::ResetDefaults() {
    ActiveContext = DefaultInputContext;
    GamepadCurve = GamepadCurveParams{};
    Contexts.clear();
    CodeContexts.clear();

    const InputMoveBinding WasdMove{
        .Forward = {KeyCode::KeyW},
        .Backward = {KeyCode::KeyS},
        .Left = {KeyCode::KeyA},
        .Right = {KeyCode::KeyD},
    };
    const std::vector<KeyCode> SprintKeys{KeyCode::LeftShift, KeyCode::RightShift, KeyCode::GamepadRightShoulder};

    InputContextBindings DefaultContext{};
    DefaultContext.Move = WasdMove;
    DefaultContext.Actions["jump"_id] = {KeyCode::Space, KeyCode::GamepadSouth};
    DefaultContext.Actions["sprint"_id] = SprintKeys;
    DefaultContext.Actions["crouch"_id] = {KeyCode::LeftControl, KeyCode::KeyC, KeyCode::GamepadLeftStick};
    DefaultContext.Actions["interact"_id] = {KeyCode::KeyE, KeyCode::KeyF, KeyCode::GamepadWest};
    DefaultContext.Actions["primary_action"_id] = {KeyCode::MouseLeft};
    Contexts.emplace(DefaultInputContext, std::move(DefaultContext));

    InputContextBindings FreeCameraContext{};
    FreeCameraContext.Move = WasdMove;
    FreeCameraContext.Actions["sprint"_id] = SprintKeys;
    // Unreal-style viewport fly: the camera moves and turns only while "look" is held.
    FreeCameraContext.Actions["look"_id] = {KeyCode::MouseRight};
    FreeCameraContext.Actions["fly_up"_id] = {KeyCode::KeyE};
    FreeCameraContext.Actions["fly_down"_id] = {KeyCode::KeyQ};
    Contexts.emplace(FreeCameraInputContext, std::move(FreeCameraContext));

    InputContextBindings UiContext{};
    UiContext.CameraLook = false;
    UiContext.Actions["ui_confirm"_id] = {KeyCode::Enter, KeyCode::Space, KeyCode::MouseLeft, KeyCode::GamepadSouth};
    UiContext
        .Actions["ui_cancel"_id] = {KeyCode::Backspace, KeyCode::Escape, KeyCode::GamepadEast, KeyCode::GamepadStart};
    Contexts.emplace(UiInputContext, std::move(UiContext));

    LastResolved = ResolvedInputActions{};
    ++Revision;
}

void InputActionMap::RegisterContext(core::StringId Name, InputContextBindings Bindings) {
    if (Name.IsEmpty()) {
        return;
    }
    CodeContexts[Name] = Bindings;
    Contexts[Name] = std::move(Bindings);
    ++Revision;
}

bool InputActionMap::HasContext(core::StringId Name) const {
    return Contexts.contains(Name);
}

const InputContextBindings* InputActionMap::FindContext(core::StringId Name) const {
    const auto It = Contexts.find(Name);
    return (It != Contexts.end()) ? &It->second : nullptr;
}

bool InputActionMap::IsContextActionDown(
    core::StringId ContextName,
    core::StringId ActionName,
    const InputFrame& Frame
) const {
    const InputContextBindings* Context = FindContext(ContextName);
    if (Context == nullptr) {
        return false;
    }
    const auto It = Context->Actions.find(ActionName);
    return It != Context->Actions.end() && AnyKeyDown(Frame, It->second);
}

core::Vec2 InputActionMap::EvaluateContextMoveVector(core::StringId ContextName, const InputFrame& Frame) const {
    const InputContextBindings* Context = FindContext(ContextName);
    if (Context == nullptr || !Context->Move.has_value()) {
        return core::Vec2{0.0f, 0.0f};
    }
    core::Vec2 ShapedLeftStick{0.0f, 0.0f};
    if (Frame.HasGamepadAnalog) {
        ShapedLeftStick = ApplyStickDeadzoneAndCurve(
            Frame.RawLeftStick,
            GamepadCurve.RadialDeadzone,
            GamepadCurve.AxialDeadzone,
            GamepadCurve.StickResponseExponent
        );
    }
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

core::Vec2 InputActionMap::CombineLook(
    const InputContextBindings& Bindings,
    const InputFrame& Frame,
    core::Vec2 ShapedRightStick
) const noexcept {
    if (!Bindings.CameraLook) {
        return core::Vec2{0.0f, 0.0f};
    }
    // GamepadLookSensitivity is the look a full stick gives per 1/LookReferenceHz s, so it turns as fast at any rate.
    constexpr f32 LookReferenceHz = 60.0f;
    const f32 DeltaScale = (Frame.DeltaSec > 0.0f) ? (Frame.DeltaSec * LookReferenceHz) : 1.0f;
    core::Vec2 CombinedLook =
        Frame.LookDelta + ShapedRightStick * (GamepadCurve.GamepadLookSensitivity * 12.0f * DeltaScale);
    if (GamepadCurve.InvertLookY) {
        CombinedLook.y = -CombinedLook.y;
    }
    return CombinedLook;
}

core::Vec2 InputActionMap::ResolveLookDelta(const InputFrame& Frame) const {
    const InputContextBindings* Bindings = FindContext(ActiveContext);
    if (Bindings == nullptr) {
        Bindings = FindContext(DefaultInputContext);
    }
    if (Bindings == nullptr) {
        return core::Vec2{0.0f, 0.0f};
    }
    const core::Vec2 ShapedRightStick = Frame.HasGamepadAnalog ? ApplyStickDeadzoneAndCurve(
                                                                     Frame.RawRightStick,
                                                                     GamepadCurve.RadialDeadzone,
                                                                     GamepadCurve.AxialDeadzone,
                                                                     GamepadCurve.StickResponseExponent
                                                                 )
                                                               : core::Vec2{0.0f, 0.0f};
    return CombineLook(*Bindings, Frame, ShapedRightStick);
}

ResolvedInputActions InputActionMap::Evaluate(const InputFrame& Frame) {
    if (NameCatalog == nullptr || NameCatalogRevision != Revision) {
        auto Catalog = std::make_shared<InputNameCatalog>();
        for (const auto& [ContextName, Bindings] : Contexts) {
            (void)ContextName;
            for (const auto& [ActionName, Keys] : Bindings.Actions) {
                (void)Keys;
                Catalog->Actions.insert(ActionName);
            }
            for (const auto& [AxisName, AxisDefinition] : Bindings.Axes) {
                (void)AxisDefinition;
                Catalog->Axes.insert(AxisName);
            }
        }
        NameCatalog = std::move(Catalog);
        NameCatalogRevision = Revision;
    }

    ResolvedInputActions Out{};
    Out.KnownNames = NameCatalog;
    Out.UiOverlayActive = ActiveContext == UiInputContext;
    core::StringId EffectiveContextName = ActiveContext;
    const InputContextBindings* ActiveBindings = FindContext(EffectiveContextName);
    if (ActiveBindings == nullptr) {
        EffectiveContextName = DefaultInputContext;
        ActiveBindings = FindContext(EffectiveContextName);
    }
    Out.ActiveContext = EffectiveContextName;
    if (ActiveBindings == nullptr) {
        LastResolved = Out;
        return Out;
    }

    core::Vec2 ShapedLeftStick{0.0f, 0.0f};
    core::Vec2 ShapedRightStick{0.0f, 0.0f};
    f32 ShapedLeftTrigger = 0.0f;
    f32 ShapedRightTrigger = 0.0f;
    if (Frame.HasGamepadAnalog) {
        ShapedLeftStick = ApplyStickDeadzoneAndCurve(
            Frame.RawLeftStick,
            GamepadCurve.RadialDeadzone,
            GamepadCurve.AxialDeadzone,
            GamepadCurve.StickResponseExponent
        );
        ShapedRightStick = ApplyStickDeadzoneAndCurve(
            Frame.RawRightStick,
            GamepadCurve.RadialDeadzone,
            GamepadCurve.AxialDeadzone,
            GamepadCurve.StickResponseExponent
        );
        ShapedLeftTrigger = ApplyTriggerDeadzone(Frame.RawLeftTrigger, GamepadCurve.TriggerDeadzone);
        ShapedRightTrigger = ApplyTriggerDeadzone(Frame.RawRightTrigger, GamepadCurve.TriggerDeadzone);
    }

    Out.LookDelta = CombineLook(*ActiveBindings, Frame, ShapedRightStick);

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

std::vector<core::StringId> InputActionMap::ListContextNames() const {
    return SortedNames(Contexts);
}

core::Json InputActionMap::ToJson() const {
    core::Json ContextsJson = core::Json::MakeObject();
    for (const core::StringId Name : ListContextNames()) {
        ContextsJson[Name.GetText()] = SerializeContextBindings(Contexts.at(Name));
    }

    return core::Json{
        {"schema_version", InputBindingsSchemaVersion},
        {"default_context", ActiveContext.GetText()},
        {"gamepad", GamepadCurveParams::DescribeType().ToJson(&GamepadCurve)},
        {"contexts", std::move(ContextsJson)},
    };
}

core::Result<void> InputActionMap::FromJson(const core::Json& RootJson) {
    InputActionMap Staged;
    Staged.ActiveContext = ActiveContext;
    for (const auto& [Name, Bindings] : CodeContexts) {
        Staged.RegisterContext(Name, Bindings);  // The file below wins where it defines the same context.
    }
    if (core::Result<void> Patched = Staged.PatchFromJson(RootJson); !Patched) {
        return Patched;
    }
    *this = std::move(Staged);
    ++Revision;
    return {};
}

core::Result<void> InputActionMap::PatchFromJson(const core::Json& PatchJson) {
    core::JsonObjectReader Reader(PatchJson, "input bindings");
    std::optional<i32> SchemaVersion;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion.has_value() && *SchemaVersion != InputBindingsSchemaVersion) {
        Reader.Fail("schema_version", std::format("must be {}", InputBindingsSchemaVersion));
    }

    InputActionMap Staged = *this;
    if (Reader.Has("default_context") && !Reader.Find("default_context")->IsNull()) {
        std::string DefaultContext;
        Reader.Read("default_context", DefaultContext);
        if (DefaultContext.empty()) {
            Reader.Fail("default_context", "must be a non-empty string");
        } else {
            Staged.ActiveContext = core::StringId::FromText(DefaultContext);
        }
    }

    if (const core::Json* Gamepad = Reader.Find("gamepad"); Gamepad != nullptr && !Gamepad->IsNull()) {
        if (const core::Result<void> Written =
                GamepadCurveParams::DescribeType().PatchFromJson(&Staged.GamepadCurve, *Gamepad);
            !Written) {
            Reader.Fail("gamepad", Written.error().Message);
        }
    }

    if (const core::Json* ContextsValue = Reader.Find("contexts");
        ContextsValue != nullptr && !ContextsValue->IsNull()) {
        Reader.ReadObject("contexts", [&Staged](core::JsonObjectReader& ContextsReader) {
            for (const std::string& ContextName : ContextsReader.Keys()) {
                if (ContextName.empty()) {
                    ContextsReader.Fail(ContextName, "context name cannot be empty");
                    return;
                }
                ContextsReader.ReadObject(ContextName, [&Staged, &ContextName](core::JsonObjectReader& Context) {
                    PatchContextBindings(Context, Staged.Contexts[core::StringId::FromText(ContextName)]);
                });
            }
        });
    }

    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    *this = std::move(Staged);
    ++Revision;
    return {};
}

core::Result<void> InputActionMap::LoadFromFile(const VirtualFileSystem& Vfs, std::string_view LogicalOrPhysicalPath) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("failed reading '{}'", LogicalOrPhysicalPath));
    }
    const std::optional<core::Json> Parsed = core::Json::Parse(RawText);
    if (!Parsed.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not valid JSON", LogicalOrPhysicalPath));
    }
    return FromJson(*Parsed);
}

core::Result<void> InputActionMap::SaveToFile(VirtualFileSystem& Vfs, std::string_view LogicalOrPhysicalPath) const {
    if (core::Result<void> Written = Vfs.WriteTextAtomic(LogicalOrPhysicalPath, core::ToCanonicalJsonText(ToJson()));
        !Written) {
        return core::Fail(std::move(Written).error().WithContext("input bindings"));
    }
    return {};
}

std::vector<const InputContextBindings*> InputActionMap::ContextsInLookupOrder(
    std::vector<core::StringId>& OutNames
) const {
    OutNames.clear();
    OutNames.push_back(ActiveContext);
    if (ActiveContext != DefaultInputContext) {
        OutNames.push_back(DefaultInputContext);
    }
    for (const core::StringId Name : ListContextNames()) {
        if (Name != ActiveContext && Name != DefaultInputContext) {
            OutNames.push_back(Name);
        }
    }

    std::vector<const InputContextBindings*> Out;
    Out.reserve(OutNames.size());
    for (const core::StringId Name : OutNames) {
        Out.push_back(FindContext(Name));
    }
    return Out;
}

std::string InputActionMap::ListNamesForError(bool Axes) const {
    std::vector<std::string> Names;
    for (const auto& [ContextName, Context] : Contexts) {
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

core::Result<core::StringId> InputActionMap::ApplyActionToFrame(core::StringId ActionName, InputFrame& Frame) const {
    std::vector<core::StringId> Names;
    const std::vector<const InputContextBindings*> Ordered = ContextsInLookupOrder(Names);
    for (usize Index = 0; Index < Ordered.size(); ++Index) {
        const InputContextBindings* Context = Ordered[Index];
        if (Context == nullptr) {
            continue;
        }
        const auto It = Context->Actions.find(ActionName);
        if (It == Context->Actions.end()) {
            continue;
        }
        if (It->second.empty()) {
            continue;
        }
        Frame.SetKeyDown(It->second.front(), true);
        return Names[Index];
    }
    return core::Fail(
        core::ErrorCode::NotFound,
        std::format("unknown input action '{}' (available: {})", ActionName.GetText(), ListNamesForError(false))
    );
}

core::Result<core::StringId> InputActionMap::ApplyAxisToFrame(
    core::StringId AxisName,
    f32 Value,
    InputFrame& Frame
) const {
    if (!std::isfinite(Value)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("axis '{}' value must be finite", AxisName.GetText())
        );
    }
    std::vector<core::StringId> Names;
    const std::vector<const InputContextBindings*> Ordered = ContextsInLookupOrder(Names);
    for (usize Index = 0; Index < Ordered.size(); ++Index) {
        const InputContextBindings* Context = Ordered[Index];
        if (Context == nullptr) {
            continue;
        }
        const auto It = Context->Axes.find(AxisName);
        if (It == Context->Axes.end()) {
            continue;
        }
        const InputAxisBinding& Axis = It->second;
        const f32 Clamped = std::clamp(Value, Axis.MinValue, Axis.MaxValue);
        const core::StringId ContextName = Names[Index];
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
        const std::vector<KeyCode>& DigitalKeys = (Clamped > 0.0f) ? Axis.PositiveKeys : Axis.NegativeKeys;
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
        std::format("unknown input axis '{}' (available: {})", AxisName.GetText(), ListNamesForError(true))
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

core::Json InputActionMap::Inspect() const {
    core::Json Json = ToJson();
    Json["subsystem"] = "plana::platform::InputActionMap";
    Json["revision"] = Revision;
    Json["active_context"] = ActiveContext.GetText();
    Json["last_resolved"] = InspectLastResolved();
    return Json;
}

}  // namespace plana::platform
