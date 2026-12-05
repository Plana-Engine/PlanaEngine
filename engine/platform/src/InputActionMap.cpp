#include "plana/platform/InputActionMap.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/platform/FileSystem.h"

namespace plana::platform {

namespace {

inline constexpr int InputBindingsSchemaVersion = 3;

// Reads a JSON array of KeyCode names ("KeyW", "Space", "MouseRight", "GamepadSouth").
[[nodiscard]] bool ParseKeyList(
    const nlohmann::json& Value,
    std::vector<KeyCode>& OutKeys,
    std::string_view Where,
    std::string& OutError
) {
    OutKeys.clear();
    if (!Value.is_array()) {
        OutError = std::format(R"({} must be an array of KeyCode names (e.g. ["KeyW", "GamepadSouth"]))", Where);
        return false;
    }
    for (const nlohmann::json& Item : Value) {
        const std::optional<KeyCode> Parsed =
            Item.is_string() ? core::EnumFromName<KeyCode>(Item.get_ref<const std::string&>()) : std::nullopt;
        if (!Parsed) {
            OutError = std::format("{}: unknown KeyCode {}", Where, Item.dump());
            return false;
        }
        OutKeys.push_back(*Parsed);
    }
    return true;
}

[[nodiscard]] nlohmann::json SerializeKeyList(const std::vector<KeyCode>& Keys) {
    nlohmann::json Array = nlohmann::json::array();
    for (const KeyCode Key : Keys) {
        Array.push_back(core::EnumName(Key));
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

[[nodiscard]] nlohmann::json SerializeAxisBinding(const InputAxisBinding& Axis) {
    nlohmann::json Object = nlohmann::json::object();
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

[[nodiscard]] bool ParseAxisBinding(
    const nlohmann::json& Object,
    std::string_view AxisName,
    InputAxisBinding& OutAxis,
    std::string& OutError
) {
    if (!Object.is_object()) {
        OutError = std::format("axis '{}' must be a JSON object", AxisName);
        return false;
    }
    InputAxisBinding Staged{};
    for (const auto& [Key, Value] : Object.items()) {
        const std::string Where = std::format("axis '{}' {}", AxisName, Key);
        bool* Flag = nullptr;
        f32* Number = nullptr;
        if (Key == "positive_keys" || Key == "negative_keys") {
            if (!ParseKeyList(
                    Value,
                    Key == "positive_keys" ? Staged.PositiveKeys : Staged.NegativeKeys,
                    Where,
                    OutError
                )) {
                return false;
            }
            continue;
        }
        if (Key == "use_move_axis_x") {
            Flag = &Staged.UseMoveAxisX;
        } else if (Key == "use_move_axis_y") {
            Flag = &Staged.UseMoveAxisY;
        } else if (Key == "use_left_trigger") {
            Flag = &Staged.UseLeftTrigger;
        } else if (Key == "use_right_trigger") {
            Flag = &Staged.UseRightTrigger;
        } else if (Key == "use_left_stick_x") {
            Flag = &Staged.UseLeftStickX;
        } else if (Key == "use_left_stick_y") {
            Flag = &Staged.UseLeftStickY;
        } else if (Key == "use_signed_axis_curve") {
            Flag = &Staged.UseSignedAxisCurve;
        } else if (Key == "min_value") {
            Number = &Staged.MinValue;
        } else if (Key == "max_value") {
            Number = &Staged.MaxValue;
        } else {
            OutError = std::format("axis '{}': unknown key '{}'", AxisName, Key);
            return false;
        }
        if (Flag != nullptr) {
            if (!Value.is_boolean()) {
                OutError = std::format("{} must be a boolean", Where);
                return false;
            }
            *Flag = Value.get<bool>();
        } else {
            if (!Value.is_number() || !std::isfinite(Value.get<f32>())) {
                OutError = std::format("{} must be a finite number", Where);
                return false;
            }
            *Number = Value.get<f32>();
        }
    }
    if (Staged.MaxValue < Staged.MinValue) {
        OutError = std::format("axis '{}' max_value must be >= min_value", AxisName);
        return false;
    }
    OutAxis = std::move(Staged);
    return true;
}

[[nodiscard]] nlohmann::json SerializeMoveBinding(const InputMoveBinding& Move) {
    return nlohmann::json{
        {"forward", SerializeKeyList(Move.Forward)},
        {"backward", SerializeKeyList(Move.Backward)},
        {"left", SerializeKeyList(Move.Left)},
        {"right", SerializeKeyList(Move.Right)},
    };
}

[[nodiscard]] bool ParseMoveBinding(const nlohmann::json& Object, InputMoveBinding& OutMove, std::string& OutError) {
    if (!Object.is_object()) {
        OutError = "'move' must be a JSON object with forward / backward / left / right key arrays";
        return false;
    }
    InputMoveBinding Staged{};
    for (const auto& [Key, Value] : Object.items()) {
        std::vector<KeyCode>* Target = nullptr;
        if (Key == "forward") {
            Target = &Staged.Forward;
        } else if (Key == "backward") {
            Target = &Staged.Backward;
        } else if (Key == "left") {
            Target = &Staged.Left;
        } else if (Key == "right") {
            Target = &Staged.Right;
        } else {
            OutError = std::format("move: unknown key '{}' (forward, backward, left, right)", Key);
            return false;
        }
        if (!ParseKeyList(Value, *Target, std::format("move {}", Key), OutError)) {
            return false;
        }
    }
    OutMove = std::move(Staged);
    return true;
}

[[nodiscard]] nlohmann::json SerializeContextBindings(const InputContextBindings& Bindings) {
    nlohmann::json ActionsJson = nlohmann::json::object();
    for (const auto& [Name, Keys] : Bindings.Actions) {
        ActionsJson[Name] = SerializeKeyList(Keys);
    }
    nlohmann::json AxesJson = nlohmann::json::object();
    for (const auto& [Name, Axis] : Bindings.Axes) {
        AxesJson[Name] = SerializeAxisBinding(Axis);
    }
    nlohmann::json Object{
        {"camera_look", Bindings.CameraLook},
        {"actions", std::move(ActionsJson)},
        {"axes", std::move(AxesJson)},
    };
    if (Bindings.Move.has_value()) {
        Object["move"] = SerializeMoveBinding(*Bindings.Move);
    }
    return Object;
}

[[nodiscard]] bool PatchContextBindings(
    const nlohmann::json& Object,
    InputContextBindings& InOutBindings,
    std::string& OutError
) {
    if (!Object.is_object()) {
        OutError = "context binding entry must be a JSON object";
        return false;
    }

    InputContextBindings Staged = InOutBindings;
    for (const auto& [Key, Value] : Object.items()) {
        if (Key == "camera_look") {
            if (!Value.is_boolean()) {
                OutError = "'camera_look' must be a boolean";
                return false;
            }
            Staged.CameraLook = Value.get<bool>();
        } else if (Key == "move") {
            if (Value.is_null()) {
                Staged.Move.reset();
                continue;
            }
            InputMoveBinding Parsed{};
            if (!ParseMoveBinding(Value, Parsed, OutError)) {
                return false;
            }
            Staged.Move = std::move(Parsed);
        } else if (Key == "actions") {
            if (!Value.is_object()) {
                OutError = "'actions' must be a JSON object of action name -> KeyCode array";
                return false;
            }
            for (const auto& [ActionName, Keys] : Value.items()) {
                std::vector<KeyCode> Parsed;
                if (!ParseKeyList(Keys, Parsed, std::format("action '{}'", ActionName), OutError)) {
                    return false;
                }
                Staged.Actions[ActionName] = std::move(Parsed);
            }
        } else if (Key == "axes") {
            if (!Value.is_object()) {
                OutError = "'axes' must be a JSON object";
                return false;
            }
            for (const auto& [AxisName, AxisObject] : Value.items()) {
                InputAxisBinding Parsed{};
                if (!ParseAxisBinding(AxisObject, AxisName, Parsed, OutError)) {
                    return false;
                }
                Staged.Axes[AxisName] = std::move(Parsed);
            }
        } else {
            OutError = std::format("unknown context key '{}' (camera_look, move, actions, axes)", Key);
            return false;
        }
    }

    InOutBindings = std::move(Staged);
    return true;
}

void SanitizeGamepadCurve(GamepadCurveParams& Curve) noexcept {
    Curve.RadialDeadzone = std::clamp(Curve.RadialDeadzone, 0.0f, 0.85f);
    Curve.AxialDeadzone = std::clamp(Curve.AxialDeadzone, 0.0f, 0.50f);
    Curve.TriggerDeadzone = std::clamp(Curve.TriggerDeadzone, 0.0f, 0.85f);
    Curve.StickResponseExponent = std::clamp(Curve.StickResponseExponent, 0.25f, 4.0f);
    Curve.SignedAxisResponseExponent = std::clamp(Curve.SignedAxisResponseExponent, 0.25f, 4.0f);
    Curve.GamepadLookSensitivity = std::clamp(Curve.GamepadLookSensitivity, 0.05f, 20.0f);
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
            .Field(
                "AxialDeadzone",
                &GamepadCurveParams::AxialDeadzone,
                core::FieldFlags::Default,
                "Per-axis cardinal snap deadzone [0..0.5]"
            )
            .Field(
                "TriggerDeadzone",
                &GamepadCurveParams::TriggerDeadzone,
                core::FieldFlags::Default,
                "Analog L2/R2 trigger deadzone [0..0.85]"
            )
            .Field(
                "StickResponseExponent",
                &GamepadCurveParams::StickResponseExponent,
                core::FieldFlags::Default,
                "Movement/look stick power curve exponent (1.0 = linear)"
            )
            .Field(
                "SignedAxisResponseExponent",
                &GamepadCurveParams::SignedAxisResponseExponent,
                core::FieldFlags::Default,
                "Non-linear response curve exponent for signed 1D analog axes"
            )
            .Field(
                "GamepadLookSensitivity",
                &GamepadCurveParams::GamepadLookSensitivity,
                core::FieldFlags::Default,
                "Right-stick camera look speed multiplier"
            )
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
    ActiveContext = "Default";
    UiOverlayActive = false;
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
    const std::vector<KeyCode> CameraToggleKeys{KeyCode::KeyV, KeyCode::GamepadNorth};

    InputContextBindings DefaultContext{};
    DefaultContext.Move = WasdMove;
    DefaultContext.Actions["jump"] = {KeyCode::Space, KeyCode::GamepadSouth};
    DefaultContext.Actions["sprint"] = SprintKeys;
    DefaultContext.Actions["crouch"] = {KeyCode::LeftControl, KeyCode::KeyC, KeyCode::GamepadLeftStick};
    DefaultContext.Actions["interact"] = {KeyCode::KeyE, KeyCode::KeyF, KeyCode::GamepadWest};
    DefaultContext.Actions["camera_toggle"] = CameraToggleKeys;
    DefaultContext.Actions["primary_action"] = {KeyCode::MouseLeft};
    DefaultContext.Actions["secondary_action"] = {KeyCode::MouseRight};
    Contexts.emplace("Default", std::move(DefaultContext));

    InputContextBindings FreeCameraContext{};
    FreeCameraContext.Move = WasdMove;
    FreeCameraContext.Actions["sprint"] = SprintKeys;
    FreeCameraContext.Actions["camera_toggle"] = CameraToggleKeys;
    // Unreal-style viewport fly: the camera moves and turns only while "look" is held.
    FreeCameraContext.Actions["look"] = {KeyCode::MouseRight};
    FreeCameraContext.Actions["fly_up"] = {KeyCode::KeyE};
    FreeCameraContext.Actions["fly_down"] = {KeyCode::KeyQ};
    Contexts.emplace("FreeCamera", std::move(FreeCameraContext));

    InputContextBindings UiContext{};
    UiContext.CameraLook = false;
    UiContext.Actions["ui_confirm"] = {KeyCode::Enter, KeyCode::Space, KeyCode::MouseLeft, KeyCode::GamepadSouth};
    UiContext.Actions["ui_cancel"] = {KeyCode::Backspace, KeyCode::Escape, KeyCode::GamepadEast, KeyCode::GamepadStart};
    Contexts.emplace("Ui", std::move(UiContext));

    LastResolved = ResolvedInputActions{};
    ++Revision;
}

void InputActionMap::RegisterContext(std::string Name, InputContextBindings Bindings) {
    if (Name.empty()) {
        return;
    }
    CodeContexts[Name] = Bindings;
    Contexts[std::move(Name)] = std::move(Bindings);
    ++Revision;
}

bool InputActionMap::HasContext(std::string_view Name) const {
    return Contexts.find(std::string(Name)) != Contexts.end();
}

const InputContextBindings* InputActionMap::FindContext(std::string_view Name) const {
    const auto It = Contexts.find(std::string(Name));
    return (It != Contexts.end()) ? &It->second : nullptr;
}

bool InputActionMap::IsContextActionDown(
    std::string_view ContextName,
    std::string_view ActionName,
    const InputFrame& Frame
) const {
    const InputContextBindings* Context = FindContext(ContextName);
    if (Context == nullptr) {
        return false;
    }
    const auto It = Context->Actions.find(std::string(ActionName));
    return It != Context->Actions.end() && AnyKeyDown(Frame, It->second);
}

core::Vec2 InputActionMap::EvaluateContextMoveVector(std::string_view ContextName, const InputFrame& Frame) const {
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

void InputActionMap::SetGamepadCurve(const GamepadCurveParams& NewCurve) {
    GamepadCurve = NewCurve;
    SanitizeGamepadCurve(GamepadCurve);
    ++Revision;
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

f32 InputActionMap::ApplySignedAxisCurve(f32 Value, f32 Exponent) noexcept {
    const f32 Clamped = std::clamp(Value, -1.0f, 1.0f);
    const f32 AbsoluteValue = std::abs(Clamped);
    if (AbsoluteValue <= 1e-6f) {
        return 0.0f;
    }
    const f32 Sign = (Clamped >= 0.0f) ? 1.0f : -1.0f;
    return Sign * std::pow(AbsoluteValue, std::clamp(Exponent, 0.25f, 4.0f));
}

void ResolvedInputActions::CheckKnownName(std::string_view Name, bool IsAxis) const {
    if (KnownNames == nullptr) {
        return;
    }
    const std::unordered_set<std::string>& Known = IsAxis ? KnownNames->Axes : KnownNames->Actions;
    PLANA_ASSERT(
        Known.contains(std::string(Name)),
        "input {} '{}' is not defined in any input context (typo, or a context that was never registered)",
        IsAxis ? "axis" : "action",
        Name
    );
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
    const bool IsUiActive = UiOverlayActive || (ActiveContext == "Ui");
    Out.UiOverlayActive = IsUiActive;
    std::string EffectiveContextName = IsUiActive ? std::string("Ui") : ActiveContext;
    const InputContextBindings* ActiveBindings = FindContext(EffectiveContextName);
    if (ActiveBindings == nullptr) {
        EffectiveContextName = "Default";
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

    if (ActiveBindings->CameraLook) {
        const f32 DeltaScale = (Frame.DeltaSec > 0.0f) ? (Frame.DeltaSec * 60.0f) : 1.0f;
        core::Vec2 CombinedLook =
            Frame.LookDelta + ShapedRightStick * (GamepadCurve.GamepadLookSensitivity * 12.0f * DeltaScale);
        if (GamepadCurve.InvertLookY) {
            CombinedLook.y = -CombinedLook.y;
        }
        Out.LookDelta = CombinedLook;
    }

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

std::vector<std::string> InputActionMap::ListContextNames() const {
    std::vector<std::string> Names;
    Names.reserve(Contexts.size());
    for (const auto& [Name, _] : Contexts) {
        Names.push_back(Name);
    }
    std::ranges::sort(Names);
    return Names;
}

nlohmann::json InputActionMap::ToJson() const {
    nlohmann::json ContextsJson = nlohmann::json::object();
    for (const std::string& Name : ListContextNames()) {
        ContextsJson[Name] = SerializeContextBindings(Contexts.at(Name));
    }

    return nlohmann::json{
        {"schema_version", InputBindingsSchemaVersion},
        {"default_context", ActiveContext},
        {"gamepad", GamepadCurveParams::DescribeType().SerializeToJson(&GamepadCurve)},
        {"contexts", std::move(ContextsJson)},
    };
}

bool InputActionMap::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    InputActionMap Staged;
    Staged.ActiveContext = ActiveContext;
    Staged.UiOverlayActive = UiOverlayActive;
    for (const auto& [Name, Bindings] : CodeContexts) {
        Staged.RegisterContext(Name, Bindings);  // The file below wins where it defines the same context.
    }
    if (!Staged.PatchFromJson(RootJson, OutError)) {
        return false;
    }
    *this = std::move(Staged);
    ++Revision;
    return true;
}

bool InputActionMap::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "InputActionMap JSON must be an object";
        return false;
    }

    for (const auto& [Key, Value] : PatchJson.items()) {
        if (Key != "schema_version" && Key != "default_context" && Key != "gamepad" && Key != "contexts") {
            OutError = std::format(
                "unknown input bindings key '{}' (schema_version, default_context, gamepad, contexts)",
                Key
            );
            return false;
        }
    }
    if (PatchJson.contains("schema_version") &&
        (!PatchJson["schema_version"].is_number_integer() ||
         PatchJson["schema_version"].get<int>() != InputBindingsSchemaVersion)) {
        OutError = std::format("input bindings 'schema_version' must be {}", InputBindingsSchemaVersion);
        return false;
    }

    InputActionMap Staged = *this;
    if (PatchJson.contains("default_context") && !PatchJson["default_context"].is_null()) {
        if (!PatchJson["default_context"].is_string() ||
            PatchJson["default_context"].get_ref<const std::string&>().empty()) {
            OutError = "'default_context' must be a non-empty string";
            return false;
        }
        Staged.ActiveContext = PatchJson["default_context"].get<std::string>();
    }

    if (PatchJson.contains("gamepad") && !PatchJson["gamepad"].is_null()) {
        if (!GamepadCurveParams::DescribeType().PatchFromJson(&Staged.GamepadCurve, PatchJson["gamepad"], OutError)) {
            return false;
        }
        SanitizeGamepadCurve(Staged.GamepadCurve);
    }

    if (PatchJson.contains("contexts") && !PatchJson["contexts"].is_null()) {
        if (!PatchJson["contexts"].is_object()) {
            OutError = "'contexts' must be a JSON object";
            return false;
        }
        for (const auto& [ContextName, ContextObject] : PatchJson["contexts"].items()) {
            if (ContextName.empty()) {
                OutError = "context name cannot be empty";
                return false;
            }
            InputContextBindings& Target = Staged.Contexts[ContextName];
            if (!PatchContextBindings(ContextObject, Target, OutError)) {
                return false;
            }
        }
    }

    *this = std::move(Staged);
    ++Revision;
    return true;
}

bool InputActionMap::LoadFromFile(
    const VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("failed reading '{}'", LogicalOrPhysicalPath);
        return false;
    }
    nlohmann::json Parsed;
    try {
        Parsed = nlohmann::json::parse(RawText);
    } catch (const std::exception& Ex) {
        OutError = std::format("InputActionMap JSON parse error: {}", Ex.what());
        return false;
    }
    return LoadFromJson(Parsed, OutError);
}

bool InputActionMap::SaveToFile(
    VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) const {
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, core::ToCanonicalJsonText(ToJson()))) {
        OutError = std::format("failed writing '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

std::vector<const InputContextBindings*> InputActionMap::ContextsInLookupOrder(
    std::vector<std::string>& OutNames
) const {
    OutNames.clear();
    OutNames.push_back(ActiveContext);
    if (ActiveContext != "Default") {
        OutNames.emplace_back("Default");
    }
    std::vector<std::string> Others;
    for (const auto& [Name, _] : Contexts) {
        if (Name != ActiveContext && Name != "Default") {
            Others.push_back(Name);
        }
    }
    std::ranges::sort(Others);
    OutNames.insert(OutNames.end(), Others.begin(), Others.end());

    std::vector<const InputContextBindings*> Out;
    Out.reserve(OutNames.size());
    for (const std::string& Name : OutNames) {
        Out.push_back(FindContext(Name));
    }
    return Out;
}

std::string InputActionMap::ListNamesForError(bool Axes) const {
    std::vector<std::string> Names;
    for (const auto& [ContextName, Context] : Contexts) {
        if (Axes) {
            for (const auto& [Name, _] : Context.Axes) {
                Names.push_back(std::format("{}:{}", ContextName, Name));
            }
        } else {
            for (const auto& [Name, _] : Context.Actions) {
                Names.push_back(std::format("{}:{}", ContextName, Name));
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

bool InputActionMap::ApplyActionToFrame(
    std::string_view ActionName,
    InputFrame& Frame,
    std::string& OutContext,
    std::string& OutError
) const {
    std::vector<std::string> Names;
    const std::vector<const InputContextBindings*> Ordered = ContextsInLookupOrder(Names);
    for (usize Index = 0; Index < Ordered.size(); ++Index) {
        const InputContextBindings* Context = Ordered[Index];
        if (Context == nullptr) {
            continue;
        }
        const auto It = Context->Actions.find(std::string(ActionName));
        if (It == Context->Actions.end()) {
            continue;
        }
        if (It->second.empty()) {
            continue;
        }
        Frame.SetKeyDown(It->second.front(), true);
        OutContext = Names[Index];
        return true;
    }
    OutError = std::format("unknown input action '{}' (available: {})", ActionName, ListNamesForError(false));
    return false;
}

bool InputActionMap::ApplyAxisToFrame(
    std::string_view AxisName,
    f32 Value,
    InputFrame& Frame,
    std::string& OutContext,
    std::string& OutError
) const {
    if (!std::isfinite(Value)) {
        OutError = std::format("axis '{}' value must be finite", AxisName);
        return false;
    }
    std::vector<std::string> Names;
    const std::vector<const InputContextBindings*> Ordered = ContextsInLookupOrder(Names);
    for (usize Index = 0; Index < Ordered.size(); ++Index) {
        const InputContextBindings* Context = Ordered[Index];
        if (Context == nullptr) {
            continue;
        }
        const auto It = Context->Axes.find(std::string(AxisName));
        if (It == Context->Axes.end()) {
            continue;
        }
        const InputAxisBinding& Axis = It->second;
        const f32 Clamped = std::clamp(Value, Axis.MinValue, Axis.MaxValue);
        OutContext = Names[Index];
        if (std::abs(Clamped) < 1e-6f) {
            return true;
        }
        // Prefer an analog channel so fractional values survive; fall back to the digital buttons.
        if (Clamped > 0.0f && Axis.UseRightTrigger) {
            Frame.RightTrigger = Clamped;
            return true;
        }
        if (Clamped > 0.0f && Axis.UseLeftTrigger) {
            Frame.LeftTrigger = Clamped;
            return true;
        }
        if (Axis.UseMoveAxisX) {
            Frame.MoveAxis.x = Clamped;
            return true;
        }
        if (Axis.UseMoveAxisY) {
            Frame.MoveAxis.y = Clamped;
            return true;
        }
        const std::vector<KeyCode>& DigitalKeys = (Clamped > 0.0f) ? Axis.PositiveKeys : Axis.NegativeKeys;
        if (DigitalKeys.empty()) {
            OutError = std::format(
                "axis '{}' in context '{}' has no binding that can produce {}",
                AxisName,
                OutContext,
                Clamped
            );
            return false;
        }
        Frame.SetKeyDown(DigitalKeys.front(), true);
        return true;
    }
    OutError = std::format("unknown input axis '{}' (available: {})", AxisName, ListNamesForError(true));
    return false;
}

nlohmann::json InputActionMap::InspectLastResolved() const {
    std::vector<std::string> Down;
    std::vector<std::string> Pressed;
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
    std::ranges::sort(Down);
    std::ranges::sort(Pressed);
    nlohmann::json AxesJson = nlohmann::json::object();
    for (const auto& [Name, AxisValue] : LastResolved.Axes) {
        AxesJson[Name] = AxisValue;
    }
    return nlohmann::json{
        {"active_context", LastResolved.ActiveContext},
        {"ui_overlay_active", LastResolved.UiOverlayActive},
        {"move_vector", {LastResolved.MoveVector.x, LastResolved.MoveVector.y}},
        {"look_delta", {LastResolved.LookDelta.x, LastResolved.LookDelta.y}},
        {"actions_down", Down},
        {"actions_pressed", Pressed},
        {"axes", std::move(AxesJson)},
    };
}

nlohmann::json InputActionMap::Inspect() const {
    nlohmann::json Json = ToJson();
    Json["subsystem"] = "plana::platform::InputActionMap";
    Json["revision"] = Revision;
    Json["active_context"] = ActiveContext;
    Json["ui_overlay_active"] = UiOverlayActive;
    Json["last_resolved"] = InspectLastResolved();
    return Json;
}

}  // namespace plana::platform
