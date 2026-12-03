#include "plana/platform/InputActionMap.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileSystem.h"

namespace plana::platform {

namespace {

[[nodiscard]] bool TryParseInputBinding(std::string_view Name, InputBinding& OutBinding) noexcept {
    InputButton ParsedButton{};
    if (TryParseInputButton(Name, ParsedButton)) {
        OutBinding = InputBinding{ParsedButton};
        return true;
    }
    KeyCode ParsedKey{};
    if (TryParseKeyCode(Name, ParsedKey)) {
        OutBinding = InputBinding{ParsedKey};
        return true;
    }
    return false;
}

[[nodiscard]] nlohmann::json SerializeAxisBinding(const InputAxisBinding& Axis) {
    nlohmann::json Obj = nlohmann::json::object();
    if (Axis.PositiveButton.IsValid()) {
        Obj["positive_button"] = Axis.PositiveButton.ToString();
    }
    if (Axis.NegativeButton.IsValid()) {
        Obj["negative_button"] = Axis.NegativeButton.ToString();
    }
    if (Axis.UseMoveAxisX) {
        Obj["use_move_axis_x"] = true;
    }
    if (Axis.UseMoveAxisY) {
        Obj["use_move_axis_y"] = true;
    }
    if (Axis.UseLeftTrigger) {
        Obj["use_left_trigger"] = true;
    }
    if (Axis.UseRightTrigger) {
        Obj["use_right_trigger"] = true;
    }
    if (Axis.UseLeftStickX) {
        Obj["use_left_stick_x"] = true;
    }
    if (Axis.UseLeftStickY) {
        Obj["use_left_stick_y"] = true;
    }
    if (Axis.UseSignedAxisCurve) {
        Obj["use_signed_axis_curve"] = true;
    }
    Obj["min_value"] = Axis.MinValue;
    Obj["max_value"] = Axis.MaxValue;
    return Obj;
}

[[nodiscard]] bool ParseAxisBinding(const nlohmann::json& Obj, InputAxisBinding& OutAxis, std::string& OutError) {
    if (!Obj.is_object()) {
        OutError = "axis binding entry must be a JSON object";
        return false;
    }
    InputAxisBinding Staged{};
    auto ReadOptBtn = [&](std::string_view Key, InputBinding& Target) -> bool {
        const auto It = Obj.find(Key);
        if (It == Obj.end() || It->is_null()) {
            return true;
        }
        if (!It->is_string()) {
            OutError = std::format("axis '{}' must be an InputButton or KeyCode string", Key);
            return false;
        }
        InputBinding Parsed{};
        if (!TryParseInputBinding(It->get_ref<const std::string&>(), Parsed)) {
            OutError = std::format("unknown InputButton/KeyCode '{}' for '{}'", It->get<std::string>(), Key);
            return false;
        }
        Target = Parsed;
        return true;
    };
    auto ReadOptBool = [&](std::string_view Key, bool& Target) -> bool {
        const auto It = Obj.find(Key);
        if (It == Obj.end() || It->is_null()) {
            return true;
        }
        if (!It->is_boolean()) {
            OutError = std::format("axis '{}' must be a boolean", Key);
            return false;
        }
        Target = It->get<bool>();
        return true;
    };
    auto ReadOptFloat = [&](std::string_view Key, f32& Target) -> bool {
        const auto It = Obj.find(Key);
        if (It == Obj.end() || It->is_null()) {
            return true;
        }
        if (!It->is_number()) {
            OutError = std::format("axis '{}' must be a number", Key);
            return false;
        }
        const f32 Val = It->get<f32>();
        if (!std::isfinite(Val)) {
            OutError = std::format("axis '{}' must be finite", Key);
            return false;
        }
        Target = Val;
        return true;
    };

    if (!ReadOptBtn("positive_button", Staged.PositiveButton) ||
        !ReadOptBtn("negative_button", Staged.NegativeButton) || !ReadOptBool("use_move_axis_x", Staged.UseMoveAxisX) ||
        !ReadOptBool("use_move_axis_y", Staged.UseMoveAxisY) ||
        !ReadOptBool("use_left_trigger", Staged.UseLeftTrigger) ||
        !ReadOptBool("use_right_trigger", Staged.UseRightTrigger) ||
        !ReadOptBool("use_left_stick_x", Staged.UseLeftStickX) ||
        !ReadOptBool("use_left_stick_y", Staged.UseLeftStickY) ||
        !ReadOptBool("use_signed_axis_curve", Staged.UseSignedAxisCurve) ||
        !ReadOptFloat("min_value", Staged.MinValue) || !ReadOptFloat("max_value", Staged.MaxValue)) {
        return false;
    }
    if (Staged.MaxValue < Staged.MinValue) {
        OutError = "axis max_value must be >= min_value";
        return false;
    }
    OutAxis = Staged;
    return true;
}

[[nodiscard]] nlohmann::json SerializeContextBindings(const InputContextBindings& Bindings) {
    nlohmann::json ActionsJson = nlohmann::json::object();
    std::vector<std::string> ActionNames;
    ActionNames.reserve(Bindings.Actions.size());
    for (const auto& [Name, _] : Bindings.Actions) {
        ActionNames.push_back(Name);
    }
    std::ranges::sort(ActionNames);
    for (const std::string& Name : ActionNames) {
        const auto& BindingsList = Bindings.Actions.at(Name);
        if (BindingsList.size() == 1u) {
            ActionsJson[Name] = BindingsList.front().ToString();
        } else {
            nlohmann::json Arr = nlohmann::json::array();
            for (const InputBinding& Binding : BindingsList) {
                Arr.push_back(Binding.ToString());
            }
            ActionsJson[Name] = std::move(Arr);
        }
    }

    nlohmann::json AxesJson = nlohmann::json::object();
    std::vector<std::string> AxisNames;
    AxisNames.reserve(Bindings.Axes.size());
    for (const auto& [Name, _] : Bindings.Axes) {
        AxisNames.push_back(Name);
    }
    std::ranges::sort(AxisNames);
    for (const std::string& Name : AxisNames) {
        AxesJson[Name] = SerializeAxisBinding(Bindings.Axes.at(Name));
    }

    return nlohmann::json{
        {"blocks_gameplay_contexts", Bindings.BlocksGameplayContexts},
        {"evaluate_move_vector", Bindings.EvaluateMoveVector},
        {"actions", std::move(ActionsJson)},
        {"axes", std::move(AxesJson)},
    };
}

[[nodiscard]] bool ParseBindingList(
    const nlohmann::json& Val,
    std::vector<InputBinding>& OutBindings,
    std::string_view ActionName,
    std::string& OutError
) {
    OutBindings.clear();
    if (Val.is_string()) {
        InputBinding Parsed{};
        if (!TryParseInputBinding(Val.get_ref<const std::string&>(), Parsed)) {
            OutError =
                std::format("unknown InputButton/KeyCode '{}' for action '{}'", Val.get<std::string>(), ActionName);
            return false;
        }
        OutBindings.push_back(Parsed);
        return true;
    }
    if (Val.is_array()) {
        for (const nlohmann::json& Item : Val) {
            if (!Item.is_string()) {
                OutError = std::format("action '{}' array entries must be strings", ActionName);
                return false;
            }
            InputBinding Parsed{};
            if (!TryParseInputBinding(Item.get_ref<const std::string&>(), Parsed)) {
                OutError = std::format(
                    "unknown InputButton/KeyCode '{}' for action '{}'",
                    Item.get<std::string>(),
                    ActionName
                );
                return false;
            }
            OutBindings.push_back(Parsed);
        }
        return true;
    }
    OutError = std::format("action '{}' must be an InputButton/KeyCode string or array", ActionName);
    return false;
}

[[nodiscard]] bool PatchContextBindings(
    const nlohmann::json& Obj,
    InputContextBindings& InOutBindings,
    std::string& OutError
) {
    if (!Obj.is_object()) {
        OutError = "context binding entry must be a JSON object";
        return false;
    }

    InputContextBindings Staged = InOutBindings;
    if (Obj.contains("blocks_gameplay_contexts") && !Obj["blocks_gameplay_contexts"].is_null()) {
        if (!Obj["blocks_gameplay_contexts"].is_boolean()) {
            OutError = "'blocks_gameplay_contexts' must be a boolean";
            return false;
        }
        Staged.BlocksGameplayContexts = Obj["blocks_gameplay_contexts"].get<bool>();
    }
    if (Obj.contains("evaluate_move_vector") && !Obj["evaluate_move_vector"].is_null()) {
        if (!Obj["evaluate_move_vector"].is_boolean()) {
            OutError = "'evaluate_move_vector' must be a boolean";
            return false;
        }
        Staged.EvaluateMoveVector = Obj["evaluate_move_vector"].get<bool>();
    }

    if (Obj.contains("actions") && !Obj["actions"].is_null()) {
        if (!Obj["actions"].is_object()) {
            OutError = "'actions' must be a JSON object";
            return false;
        }
        for (const auto& [ActionName, Val] : Obj["actions"].items()) {
            std::vector<InputBinding> BindingsList;
            if (!ParseBindingList(Val, BindingsList, ActionName, OutError)) {
                return false;
            }
            Staged.Actions[ActionName] = std::move(BindingsList);
        }
    }

    if (Obj.contains("axes") && !Obj["axes"].is_null()) {
        if (!Obj["axes"].is_object()) {
            OutError = "'axes' must be a JSON object";
            return false;
        }
        for (const auto& [AxisName, Val] : Obj["axes"].items()) {
            InputAxisBinding Parsed{};
            if (!ParseAxisBinding(Val, Parsed, OutError)) {
                return false;
            }
            Staged.Axes[AxisName] = Parsed;
        }
    }

    // Also allow flat action bindings directly on the context object (e.g. {"jump": "Jump", "inv": "KeyI"}).
    for (const auto& [Key, Val] : Obj.items()) {
        if (Key == "blocks_gameplay_contexts" || Key == "evaluate_move_vector" || Key == "actions" || Key == "axes") {
            continue;
        }
        std::vector<InputBinding> BindingsList;
        if (!ParseBindingList(Val, BindingsList, Key, OutError)) {
            return false;
        }
        Staged.Actions[Key] = std::move(BindingsList);
    }

    InOutBindings = std::move(Staged);
    return true;
}

void SanitizeGamepadSettings(GamepadCurveSettings& Settings) noexcept {
    Settings.RadialDeadzone = std::clamp(Settings.RadialDeadzone, 0.0f, 0.85f);
    Settings.AxialDeadzone = std::clamp(Settings.AxialDeadzone, 0.0f, 0.50f);
    Settings.TriggerDeadzone = std::clamp(Settings.TriggerDeadzone, 0.0f, 0.85f);
    Settings.StickResponseExponent = std::clamp(Settings.StickResponseExponent, 0.25f, 4.0f);
    Settings.SignedAxisResponseExponent = std::clamp(Settings.SignedAxisResponseExponent, 0.25f, 4.0f);
    Settings.GamepadLookSensitivity = std::clamp(Settings.GamepadLookSensitivity, 0.05f, 20.0f);
}

[[nodiscard]] bool AnyButtonDown(const InputFrame& Frame, const std::vector<InputBinding>& Bindings) noexcept {
    for (const InputBinding& Binding : Bindings) {
        if (Binding.IsDown(Frame)) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool AnyButtonPressed(const InputFrame& Frame, const std::vector<InputBinding>& Bindings) noexcept {
    for (const InputBinding& Binding : Bindings) {
        if (Binding.WasPressed(Frame)) {
            return true;
        }
    }
    return false;
}

}  // namespace

const core::TypeDescriptor& GamepadCurveSettings::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<GamepadCurveSettings>(
            "GamepadCurveSettings",
            "Analog stick deadzones, trigger deadzone, and non-linear response curves"
        )
            .Field(
                "radial_deadzone",
                "RadialDeadzone",
                &GamepadCurveSettings::RadialDeadzone,
                core::FieldFlags::Default,
                "Radial analog stick inner deadzone [0..0.85]"
            )
            .Field(
                "axial_deadzone",
                "AxialDeadzone",
                &GamepadCurveSettings::AxialDeadzone,
                core::FieldFlags::Default,
                "Per-axis cardinal snap deadzone [0..0.5]"
            )
            .Field(
                "trigger_deadzone",
                "TriggerDeadzone",
                &GamepadCurveSettings::TriggerDeadzone,
                core::FieldFlags::Default,
                "Analog L2/R2 trigger deadzone [0..0.85]"
            )
            .Field(
                "stick_response_exponent",
                "StickResponseExponent",
                &GamepadCurveSettings::StickResponseExponent,
                core::FieldFlags::Default,
                "Movement/look stick power curve exponent (1.0 = linear)"
            )
            .Field(
                "signed_axis_response_exponent",
                "SignedAxisResponseExponent",
                &GamepadCurveSettings::SignedAxisResponseExponent,
                core::FieldFlags::Default,
                "Non-linear response curve exponent for signed 1D analog axes"
            )
            .Field(
                "gamepad_look_sensitivity",
                "GamepadLookSensitivity",
                &GamepadCurveSettings::GamepadLookSensitivity,
                core::FieldFlags::Default,
                "Right-stick camera look speed multiplier"
            )
            .Field(
                "invert_look_y",
                "InvertLookY",
                &GamepadCurveSettings::InvertLookY,
                core::FieldFlags::Default,
                "Invert vertical camera look axis"
            )
            .Build();
    return Desc;
}

InputActionMap::InputActionMap() {
    ResetDefaults();
}

void InputActionMap::ResetDefaults() {
    ActiveContext = "Default";
    UiOverlayActive = false;
    GamepadSettings = GamepadCurveSettings{};
    Contexts.clear();
    CodeContexts.clear();

    InputContextBindings DefaultCtx{};
    DefaultCtx.BlocksGameplayContexts = false;
    DefaultCtx.EvaluateMoveVector = true;
    DefaultCtx.Actions["jump"] = {InputButton::Jump};
    DefaultCtx.Actions["sprint"] = {InputButton::Sprint};
    DefaultCtx.Actions["crouch"] = {InputButton::Crouch};
    DefaultCtx.Actions["interact"] = {InputButton::Interact};
    DefaultCtx.Actions["camera_toggle"] = {InputButton::CameraToggle};
    DefaultCtx.Actions["primary_action"] = {InputButton::PrimaryAction};
    DefaultCtx.Actions["secondary_action"] = {InputButton::SecondaryAction};
    Contexts.emplace("Default", std::move(DefaultCtx));

    InputContextBindings FreeCamCtx{};
    FreeCamCtx.BlocksGameplayContexts = false;
    FreeCamCtx.EvaluateMoveVector = true;
    FreeCamCtx.Actions["sprint"] = {InputButton::Sprint};
    FreeCamCtx.Actions["camera_toggle"] = {InputButton::CameraToggle};
    // Unreal-style viewport fly (only applied while the look button / RMB is held).
    FreeCamCtx.Actions["fly_up"] = {KeyCode::KeyE};
    FreeCamCtx.Actions["fly_down"] = {KeyCode::KeyQ};
    Contexts.emplace("FreeCam", std::move(FreeCamCtx));

    InputContextBindings UiCtx{};
    UiCtx.BlocksGameplayContexts = true;
    UiCtx.EvaluateMoveVector = false;
    UiCtx.Actions["ui_confirm"] = {InputButton::UiConfirm};
    UiCtx.Actions["ui_cancel"] = {InputButton::UiCancel};
    Contexts.emplace("Ui", std::move(UiCtx));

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
    const InputContextBindings* Ctx = FindContext(ContextName);
    if (Ctx == nullptr) {
        return false;
    }
    const auto It = Ctx->Actions.find(std::string(ActionName));
    return It != Ctx->Actions.end() && AnyButtonDown(Frame, It->second);
}

void InputActionMap::SetGamepadSettings(const GamepadCurveSettings& Settings) {
    GamepadSettings = Settings;
    SanitizeGamepadSettings(GamepadSettings);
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

    const f32 Mag = glm::length(RawStick);
    const f32 SafeRadial = std::clamp(RadialDeadzone, 0.0f, 0.85f);
    if (Mag <= SafeRadial || Mag <= 1e-6f) {
        return core::Vec2{0.0f, 0.0f};
    }

    const core::Vec2 Dir = RawStick / Mag;
    const f32 Rescaled = std::clamp((Mag - SafeRadial) / (1.0f - SafeRadial), 0.0f, 1.0f);
    const f32 SafeExp = std::clamp(Exponent, 0.25f, 4.0f);
    const f32 CurvedMag = std::pow(Rescaled, SafeExp);
    return Dir * CurvedMag;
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
    const f32 AbsVal = std::abs(Clamped);
    if (AbsVal <= 1e-6f) {
        return 0.0f;
    }
    const f32 Sign = (Clamped >= 0.0f) ? 1.0f : -1.0f;
    return Sign * std::pow(AbsVal, std::clamp(Exponent, 0.25f, 4.0f));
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
            for (const auto& [ActionName, Buttons] : Bindings.Actions) {
                (void)Buttons;
                Catalog->Actions.insert(ActionName);
            }
            for (const auto& [AxisName, AxisDef] : Bindings.Axes) {
                (void)AxisDef;
                Catalog->Axes.insert(AxisName);
            }
        }
        NameCatalog = std::move(Catalog);
        NameCatalogRevision = Revision;
    }

    ResolvedInputActions Out{};
    Out.KnownNames = NameCatalog;
    const bool IsUiActive = UiOverlayActive || (ActiveContext == "Ui");
    const std::string EffectiveCtxName = IsUiActive ? "Ui" : ActiveContext;
    Out.ActiveContext = EffectiveCtxName;
    Out.UiOverlayActive = IsUiActive;
    Out.PausePressed = Frame.WasPressed(InputButton::Pause);

    core::Vec2 ShapedLeftStick{0.0f, 0.0f};
    core::Vec2 ShapedRightStick{0.0f, 0.0f};
    f32 ShapedLeftTrigger = 0.0f;
    f32 ShapedRightTrigger = 0.0f;
    if (Frame.HasGamepadAnalog) {
        ShapedLeftStick = ApplyStickDeadzoneAndCurve(
            Frame.RawLeftStick,
            GamepadSettings.RadialDeadzone,
            GamepadSettings.AxialDeadzone,
            GamepadSettings.StickResponseExponent
        );
        ShapedRightStick = ApplyStickDeadzoneAndCurve(
            Frame.RawRightStick,
            GamepadSettings.RadialDeadzone,
            GamepadSettings.AxialDeadzone,
            GamepadSettings.StickResponseExponent
        );
        ShapedLeftTrigger = ApplyTriggerDeadzone(Frame.RawLeftTrigger, GamepadSettings.TriggerDeadzone);
        ShapedRightTrigger = ApplyTriggerDeadzone(Frame.RawRightTrigger, GamepadSettings.TriggerDeadzone);
    }

    if (Out.UiOverlayActive) {
        const InputContextBindings* UiCtx = FindContext("Ui");
        bool ConfirmPressed = Frame.WasPressed(InputButton::Jump) || Frame.WasPressed(InputButton::PrimaryAction);
        bool CancelPressed = Frame.WasPressed(InputButton::Pause);
        if (UiCtx != nullptr) {
            if (const auto It = UiCtx->Actions.find("ui_confirm"); It != UiCtx->Actions.end()) {
                ConfirmPressed = ConfirmPressed || AnyButtonPressed(Frame, It->second);
            }
            if (const auto It = UiCtx->Actions.find("ui_cancel"); It != UiCtx->Actions.end()) {
                CancelPressed = CancelPressed || AnyButtonPressed(Frame, It->second);
            }
        } else {
            ConfirmPressed = ConfirmPressed || Frame.WasPressed(InputButton::UiConfirm);
            CancelPressed = CancelPressed || Frame.WasPressed(InputButton::UiCancel);
        }
        Out.UiConfirmPressed = ConfirmPressed;
        Out.UiCancelPressed = CancelPressed;
        Out.UiNavStep.x =
            (Frame.WasPressed(InputButton::UiNavRight) ? 1 : 0) - (Frame.WasPressed(InputButton::UiNavLeft) ? 1 : 0);
        Out.UiNavStep.y =
            (Frame.WasPressed(InputButton::UiNavUp) ? 1 : 0) - (Frame.WasPressed(InputButton::UiNavDown) ? 1 : 0);

        if (UiCtx == nullptr || UiCtx->BlocksGameplayContexts) {
            LastResolved = Out;
            return Out;
        }
    }

    const f32 DtScale = (Frame.DeltaSeconds > 0.0f) ? (Frame.DeltaSeconds * 60.0f) : 1.0f;
    core::Vec2 CombinedLook =
        Frame.LookDelta + ShapedRightStick * (GamepadSettings.GamepadLookSensitivity * 12.0f * DtScale);
    if (GamepadSettings.InvertLookY) {
        CombinedLook.y = -CombinedLook.y;
    }
    Out.LookDelta = CombinedLook;

    const InputContextBindings* ActiveBindings = FindContext(EffectiveCtxName);
    if (ActiveBindings == nullptr) {
        ActiveBindings = FindContext("Default");
    }

    if (ActiveBindings != nullptr) {
        for (const auto& [ActionName, Buttons] : ActiveBindings->Actions) {
            Out.ActionDown[ActionName] = AnyButtonDown(Frame, Buttons);
            Out.ActionPressed[ActionName] = AnyButtonPressed(Frame, Buttons);
        }

        for (const auto& [AxisName, AxisDef] : ActiveBindings->Axes) {
            f32 Value = 0.0f;
            auto AccumulateMaxAbs = [&](f32 Candidate) {
                if (std::abs(Candidate) > std::abs(Value)) {
                    Value = Candidate;
                }
            };

            if (AxisDef.UseRightTrigger) {
                AccumulateMaxAbs(std::max(Frame.RightTrigger, ShapedRightTrigger));
            }
            if (AxisDef.UseLeftTrigger) {
                AccumulateMaxAbs(std::max(Frame.LeftTrigger, ShapedLeftTrigger));
            }
            if (AxisDef.UseMoveAxisX) {
                AccumulateMaxAbs(Frame.MoveAxis.x);
            }
            if (AxisDef.UseMoveAxisY) {
                AccumulateMaxAbs(Frame.MoveAxis.y);
            }
            if (AxisDef.UseLeftStickX && Frame.HasGamepadAnalog && std::abs(Frame.RawLeftStick.x) > 1e-5f) {
                const f32 Exp = AxisDef.UseSignedAxisCurve ? GamepadSettings.SignedAxisResponseExponent
                                                           : GamepadSettings.StickResponseExponent;
                const core::Vec2 Curved = ApplyStickDeadzoneAndCurve(
                    core::Vec2{Frame.RawLeftStick.x, 0.0f},
                    GamepadSettings.RadialDeadzone,
                    GamepadSettings.AxialDeadzone,
                    Exp
                );
                AccumulateMaxAbs(Curved.x);
            }
            if (AxisDef.UseLeftStickY && Frame.HasGamepadAnalog && std::abs(Frame.RawLeftStick.y) > 1e-5f) {
                const f32 Exp = AxisDef.UseSignedAxisCurve ? GamepadSettings.SignedAxisResponseExponent
                                                           : GamepadSettings.StickResponseExponent;
                const core::Vec2 Curved = ApplyStickDeadzoneAndCurve(
                    core::Vec2{0.0f, Frame.RawLeftStick.y},
                    GamepadSettings.RadialDeadzone,
                    GamepadSettings.AxialDeadzone,
                    Exp
                );
                AccumulateMaxAbs(Curved.y);
            }

            f32 Digital = 0.0f;
            if (AxisDef.PositiveButton.IsDown(Frame)) {
                Digital += 1.0f;
            }
            if (AxisDef.NegativeButton.IsDown(Frame)) {
                Digital -= 1.0f;
            }
            if (std::abs(Digital) > 0.0f && std::abs(Value) < 1e-5f) {
                Value = Digital;
            } else if (AxisDef.MinValue >= 0.0f) {
                Value = std::max(Value, Digital);
            }

            Out.Axes[AxisName] = std::clamp(Value, AxisDef.MinValue, AxisDef.MaxValue);
        }

        // Built-in actions a custom context may leave out: read the maps directly (no unknown-name check).
        const auto Down = [&Out](const char* Name) {
            const auto It = Out.ActionDown.find(Name);
            return It != Out.ActionDown.end() && It->second;
        };
        const auto Pressed = [&Out](const char* Name) {
            const auto It = Out.ActionPressed.find(Name);
            return It != Out.ActionPressed.end() && It->second;
        };
        Out.JumpPressed = Pressed("jump");
        Out.JumpHeld = Down("jump");
        Out.SprintHeld = Down("sprint");
        Out.CrouchPressed = Pressed("crouch");
        Out.CrouchHeld = Down("crouch");
        Out.InteractPressed = Pressed("interact");
        Out.CameraTogglePressed = Pressed("camera_toggle");

        if (ActiveBindings->EvaluateMoveVector) {
            core::Vec2 Move = Frame.MoveAxis;
            if (glm::length(ShapedLeftStick) > glm::length(Move)) {
                Move = ShapedLeftStick;
            }
            if (glm::dot(Move, Move) < 1e-8f) {
                const f32 MoveX = (Frame.IsDown(InputButton::MoveRight) ? 1.0f : 0.0f) -
                    (Frame.IsDown(InputButton::MoveLeft) ? 1.0f : 0.0f);
                const f32 MoveY = (Frame.IsDown(InputButton::MoveForward) ? 1.0f : 0.0f) -
                    (Frame.IsDown(InputButton::MoveBackward) ? 1.0f : 0.0f);
                Move = core::Vec2{MoveX, MoveY};
            }
            if (glm::length(Move) > 1.0f) {
                Move = glm::normalize(Move);
            }
            Out.MoveVector = Move;
        }
    }

    LastResolved = Out;
    return Out;
}

nlohmann::json InputActionMap::ToJson() const {
    nlohmann::json ContextsJson = nlohmann::json::object();
    std::vector<std::string> CtxNames;
    CtxNames.reserve(Contexts.size());
    for (const auto& [Name, _] : Contexts) {
        CtxNames.push_back(Name);
    }
    std::ranges::sort(CtxNames);
    for (const std::string& Name : CtxNames) {
        ContextsJson[Name] = SerializeContextBindings(Contexts.at(Name));
    }

    return nlohmann::json{
        {"schema_version", 2},
        {"default_context", ActiveContext},
        {"gamepad", GamepadCurveSettings::DescribeType().SerializeToJson(&GamepadSettings)},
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
        if (!GamepadCurveSettings::DescribeType()
                 .PatchFromJson(&Staged.GamepadSettings, PatchJson["gamepad"], OutError)) {
            return false;
        }
        SanitizeGamepadSettings(Staged.GamepadSettings);
    }

    if (PatchJson.contains("contexts") && !PatchJson["contexts"].is_null()) {
        if (!PatchJson["contexts"].is_object()) {
            OutError = "'contexts' must be a JSON object";
            return false;
        }
        for (const auto& [CtxName, CtxObj] : PatchJson["contexts"].items()) {
            if (CtxName.empty()) {
                OutError = "context name cannot be empty";
                return false;
            }
            InputContextBindings& Target = Staged.Contexts[CtxName];
            if (!PatchContextBindings(CtxObj, Target, OutError)) {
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
    for (const auto& [CtxName, Ctx] : Contexts) {
        if (Axes) {
            for (const auto& [Name, _] : Ctx.Axes) {
                Names.push_back(std::format("{}:{}", CtxName, Name));
            }
        } else {
            for (const auto& [Name, _] : Ctx.Actions) {
                Names.push_back(std::format("{}:{}", CtxName, Name));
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
        const InputContextBindings* Ctx = Ordered[Index];
        if (Ctx == nullptr) {
            continue;
        }
        const auto It = Ctx->Actions.find(std::string(ActionName));
        if (It == Ctx->Actions.end()) {
            continue;
        }
        const auto Valid = std::ranges::find_if(It->second, [](const InputBinding& B) {
            return B.IsValid();
        });
        if (Valid == It->second.end()) {
            continue;
        }
        if (Valid->Button != InputButton::Count) {
            Frame.SetButtonDown(Valid->Button, true);
        } else {
            Frame.SetKeyDown(Valid->Key, true);
        }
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
        const InputContextBindings* Ctx = Ordered[Index];
        if (Ctx == nullptr) {
            continue;
        }
        const auto It = Ctx->Axes.find(std::string(AxisName));
        if (It == Ctx->Axes.end()) {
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
        const InputBinding& Digital = (Clamped > 0.0f) ? Axis.PositiveButton : Axis.NegativeButton;
        if (!Digital.IsValid()) {
            OutError = std::format(
                "axis '{}' in context '{}' has no binding that can produce {}",
                AxisName,
                OutContext,
                Clamped
            );
            return false;
        }
        if (Digital.Button != InputButton::Count) {
            Frame.SetButtonDown(Digital.Button, true);
        } else {
            Frame.SetKeyDown(Digital.Key, true);
        }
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
