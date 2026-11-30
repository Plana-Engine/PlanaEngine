#include "plana/platform/InputActionMap.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>

#include "plana/platform/FileSystem.h"

namespace plana::platform {

namespace {

nlohmann::json SerializeContextBindings(const ContextActionBindings& Bindings) {
    return nlohmann::json{
        {"jump", InputButtonToString(Bindings.JumpButton)},
        {"sprint", InputButtonToString(Bindings.SprintButton)},
        {"crouch", InputButtonToString(Bindings.CrouchButton)},
        {"interact", InputButtonToString(Bindings.InteractButton)},
        {"handbrake", InputButtonToString(Bindings.HandbrakeButton)},
        {"horn", InputButtonToString(Bindings.HornButton)},
        {"camera_toggle", InputButtonToString(Bindings.CameraToggleButton)},
        {"shift_up", InputButtonToString(Bindings.ShiftUpButton)},
        {"shift_down", InputButtonToString(Bindings.ShiftDownButton)},
        {"ui_confirm", InputButtonToString(Bindings.UiConfirmButton)},
        {"ui_cancel", InputButtonToString(Bindings.UiCancelButton)},
        {"blocks_gameplay_contexts", Bindings.BlocksGameplayContexts},
    };
}

bool PatchContextBindings(const nlohmann::json& Obj, ContextActionBindings& InOutBindings, std::string& OutError) {
    if (!Obj.is_object()) {
        OutError = "context binding entry must be a JSON object";
        return false;
    }

    auto ReadBtn = [&](std::string_view Key, InputButton& Target) -> bool {
        const auto It = Obj.find(Key);
        if (It == Obj.end() || It->is_null()) {
            return true;
        }
        if (!It->is_string()) {
            OutError = std::format("binding '{}' must be an InputButton string", Key);
            return false;
        }
        InputButton Parsed{};
        if (!TryParseInputButton(It->get_ref<const std::string&>(), Parsed)) {
            OutError = std::format("unknown InputButton '{}' for '{}'", It->get<std::string>(), Key);
            return false;
        }
        Target = Parsed;
        return true;
    };

    ContextActionBindings Staged = InOutBindings;
    if (!ReadBtn("jump", Staged.JumpButton) || !ReadBtn("sprint", Staged.SprintButton) ||
        !ReadBtn("crouch", Staged.CrouchButton) || !ReadBtn("interact", Staged.InteractButton) ||
        !ReadBtn("handbrake", Staged.HandbrakeButton) || !ReadBtn("horn", Staged.HornButton) ||
        !ReadBtn("camera_toggle", Staged.CameraToggleButton) || !ReadBtn("shift_up", Staged.ShiftUpButton) ||
        !ReadBtn("shift_down", Staged.ShiftDownButton) || !ReadBtn("ui_confirm", Staged.UiConfirmButton) ||
        !ReadBtn("ui_cancel", Staged.UiCancelButton)) {
        return false;
    }

    if (Obj.contains("blocks_gameplay_contexts") && !Obj["blocks_gameplay_contexts"].is_null()) {
        if (!Obj["blocks_gameplay_contexts"].is_boolean()) {
            OutError = "'blocks_gameplay_contexts' must be a boolean";
            return false;
        }
        Staged.BlocksGameplayContexts = Obj["blocks_gameplay_contexts"].get<bool>();
    }

    InOutBindings = Staged;
    return true;
}

void SanitizeGamepadSettings(GamepadCurveSettings& Settings) noexcept {
    Settings.RadialDeadzone = std::clamp(Settings.RadialDeadzone, 0.0f, 0.85f);
    Settings.AxialDeadzone = std::clamp(Settings.AxialDeadzone, 0.0f, 0.50f);
    Settings.TriggerDeadzone = std::clamp(Settings.TriggerDeadzone, 0.0f, 0.85f);
    Settings.StickResponseExponent = std::clamp(Settings.StickResponseExponent, 0.25f, 4.0f);
    Settings.SteerResponseExponent = std::clamp(Settings.SteerResponseExponent, 0.25f, 4.0f);
    Settings.GamepadLookSensitivity = std::clamp(Settings.GamepadLookSensitivity, 0.05f, 20.0f);
}

}  // namespace

const char* InputContextToString(InputContext Context) noexcept {
    switch (Context) {
        case InputContext::OnFoot:
            return "OnFoot";
        case InputContext::Vehicle:
            return "Vehicle";
        case InputContext::Ui:
            return "Ui";
        case InputContext::FreeCam:
            return "FreeCam";
        case InputContext::Count:
        default:
            return "OnFoot";
    }
}

bool TryParseInputContext(std::string_view Name, InputContext& OutContext) noexcept {
    for (u8 Index = 0; Index < static_cast<u8>(InputContext::Count); ++Index) {
        const auto Candidate = static_cast<InputContext>(Index);
        if (Name == InputContextToString(Candidate)) {
            OutContext = Candidate;
            return true;
        }
    }
    return false;
}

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
                "steer_response_exponent",
                "SteerResponseExponent",
                &GamepadCurveSettings::SteerResponseExponent,
                core::FieldFlags::Default,
                "Vehicle steering stick power curve exponent"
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
    ActiveContext = InputContext::OnFoot;
    UiOverlayActive = false;
    GamepadSettings = GamepadCurveSettings{};
    OnFootBindings = ContextActionBindings{};
    VehicleBindings = ContextActionBindings{};
    VehicleBindings.HandbrakeButton = InputButton::Jump;
    UiBindings = ContextActionBindings{};
    UiBindings.BlocksGameplayContexts = true;
    LastResolved = ResolvedInputActions{};
    ++Revision;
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

ResolvedInputActions InputActionMap::Evaluate(const InputFrame& Frame) {
    ResolvedInputActions Out{};
    const InputContext EffectiveCtx =
        (UiOverlayActive || ActiveContext == InputContext::Ui) ? InputContext::Ui : ActiveContext;
    Out.ActiveContext = EffectiveCtx;
    Out.UiOverlayActive = UiOverlayActive || (ActiveContext == InputContext::Ui);
    Out.PausePressed = Frame.WasPressed(InputButton::Pause);

    // Shape raw gamepad sticks & triggers deterministically if present.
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

    // UI actions are evaluated whenever UI context or overlay is active.
    if (Out.UiOverlayActive) {
        Out.UiConfirmPressed = Frame.WasPressed(UiBindings.UiConfirmButton) || Frame.WasPressed(InputButton::Jump) ||
            Frame.WasPressed(InputButton::PrimaryAction);
        Out.UiCancelPressed = Frame.WasPressed(UiBindings.UiCancelButton) || Frame.WasPressed(InputButton::Pause);
        Out.UiNavStep.x =
            (Frame.WasPressed(InputButton::UiNavRight) ? 1 : 0) - (Frame.WasPressed(InputButton::UiNavLeft) ? 1 : 0);
        Out.UiNavStep.y =
            (Frame.WasPressed(InputButton::UiNavUp) ? 1 : 0) - (Frame.WasPressed(InputButton::UiNavDown) ? 1 : 0);

        if (UiBindings.BlocksGameplayContexts) {
            LastResolved = Out;
            return Out;
        }
    }

    // Combine mouse/synthetic look delta with right analog stick look delta.
    const f32 DtScale = (Frame.DeltaSeconds > 0.0f) ? (Frame.DeltaSeconds * 60.0f) : 1.0f;
    core::Vec2 CombinedLook =
        Frame.LookDelta + ShapedRightStick * (GamepadSettings.GamepadLookSensitivity * 12.0f * DtScale);
    if (GamepadSettings.InvertLookY) {
        CombinedLook.y = -CombinedLook.y;
    }
    Out.LookDelta = CombinedLook;

    if (EffectiveCtx == InputContext::Vehicle) {
        Out.InteractPressed = Frame.WasPressed(VehicleBindings.InteractButton);
        Out.CameraTogglePressed = Frame.WasPressed(VehicleBindings.CameraToggleButton);
        Out.HandbrakeHeld = Frame.IsDown(VehicleBindings.HandbrakeButton) || Frame.IsDown(InputButton::Handbrake);
        Out.HornHeld = Frame.IsDown(VehicleBindings.HornButton);
        Out.ShiftUpPressed = Frame.WasPressed(VehicleBindings.ShiftUpButton);
        Out.ShiftDownPressed = Frame.WasPressed(VehicleBindings.ShiftDownButton);

        const f32 DigitalThrottle = Frame.IsDown(InputButton::MoveForward) ? 1.0f : 0.0f;
        const f32 DigitalBrake = Frame.IsDown(InputButton::MoveBackward) ? 1.0f : 0.0f;
        const f32 DigitalSteer =
            (Frame.IsDown(InputButton::MoveRight) ? 1.0f : 0.0f) - (Frame.IsDown(InputButton::MoveLeft) ? 1.0f : 0.0f);

        Out.Throttle = std::clamp(std::max({Frame.Throttle, DigitalThrottle, ShapedRightTrigger}), 0.0f, 1.0f);
        Out.Brake = std::clamp(std::max({Frame.Brake, DigitalBrake, ShapedLeftTrigger}), 0.0f, 1.0f);

        f32 RawSteer = Frame.Steer;
        if (Frame.HasGamepadAnalog && std::abs(Frame.RawLeftStick.x) > 1e-5f) {
            const core::Vec2 SteerStick = ApplyStickDeadzoneAndCurve(
                core::Vec2{Frame.RawLeftStick.x, 0.0f},
                GamepadSettings.RadialDeadzone,
                GamepadSettings.AxialDeadzone,
                GamepadSettings.SteerResponseExponent
            );
            if (std::abs(SteerStick.x) > std::abs(RawSteer)) {
                RawSteer = SteerStick.x;
            }
        }
        if (std::abs(RawSteer) < 1e-5f && std::abs(DigitalSteer) > 0.0f) {
            RawSteer = DigitalSteer;
        }
        Out.Steer = std::clamp(RawSteer, -1.0f, 1.0f);
    } else {
        // OnFoot or FreeCam context
        Out.InteractPressed = Frame.WasPressed(OnFootBindings.InteractButton);
        Out.CameraTogglePressed = Frame.WasPressed(OnFootBindings.CameraToggleButton);
        Out.JumpPressed = Frame.WasPressed(OnFootBindings.JumpButton);
        Out.JumpHeld = Frame.IsDown(OnFootBindings.JumpButton);
        Out.SprintHeld = Frame.IsDown(OnFootBindings.SprintButton);
        Out.CrouchPressed = Frame.WasPressed(OnFootBindings.CrouchButton);
        Out.CrouchHeld = Frame.IsDown(OnFootBindings.CrouchButton);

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

    LastResolved = Out;
    return Out;
}

nlohmann::json InputActionMap::ToJson() const {
    return nlohmann::json{
        {"schema_version", 1},
        {"default_context", InputContextToString(ActiveContext)},
        {"gamepad", GamepadCurveSettings::DescribeType().SerializeToJson(&GamepadSettings)},
        {"contexts",
         {
             {"OnFoot", SerializeContextBindings(OnFootBindings)},
             {"Vehicle", SerializeContextBindings(VehicleBindings)},
             {"Ui", SerializeContextBindings(UiBindings)},
         }},
    };
}

bool InputActionMap::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    InputActionMap Staged;
    Staged.ActiveContext = ActiveContext;
    Staged.UiOverlayActive = UiOverlayActive;
    if (!Staged.PatchFromJson(RootJson, OutError)) {
        return false;
    }
    *this = Staged;
    ++Revision;
    return true;
}

bool InputActionMap::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "InputActionMap JSON must be an object";
        return false;
    }

    InputContext StagedCtx = ActiveContext;
    GamepadCurveSettings StagedGamepad = GamepadSettings;
    ContextActionBindings StagedOnFoot = OnFootBindings;
    ContextActionBindings StagedVehicle = VehicleBindings;
    ContextActionBindings StagedUi = UiBindings;

    if (PatchJson.contains("default_context") && !PatchJson["default_context"].is_null()) {
        if (!PatchJson["default_context"].is_string() ||
            !TryParseInputContext(PatchJson["default_context"].get_ref<const std::string&>(), StagedCtx)) {
            OutError = "invalid 'default_context' value";
            return false;
        }
    }
    if (PatchJson.contains("active_context") && !PatchJson["active_context"].is_null()) {
        if (!PatchJson["active_context"].is_string() ||
            !TryParseInputContext(PatchJson["active_context"].get_ref<const std::string&>(), StagedCtx)) {
            OutError = "invalid 'active_context' value";
            return false;
        }
    }

    if (PatchJson.contains("gamepad") && !PatchJson["gamepad"].is_null()) {
        std::string GpErr;
        if (!GamepadCurveSettings::DescribeType()
                 .PatchFromJson(&StagedGamepad, PatchJson["gamepad"], GpErr, core::FieldFlags::LiveTunable)) {
            OutError = std::format("gamepad: {}", GpErr);
            return false;
        }
        SanitizeGamepadSettings(StagedGamepad);
    }

    if (PatchJson.contains("contexts") && !PatchJson["contexts"].is_null()) {
        const nlohmann::json& CtxObj = PatchJson["contexts"];
        if (!CtxObj.is_object()) {
            OutError = "'contexts' must be an object";
            return false;
        }
        if (CtxObj.contains("OnFoot") && !PatchContextBindings(CtxObj["OnFoot"], StagedOnFoot, OutError)) {
            return false;
        }
        if (CtxObj.contains("Vehicle") && !PatchContextBindings(CtxObj["Vehicle"], StagedVehicle, OutError)) {
            return false;
        }
        if (CtxObj.contains("Ui") && !PatchContextBindings(CtxObj["Ui"], StagedUi, OutError)) {
            return false;
        }
    }

    ActiveContext = StagedCtx;
    GamepadSettings = StagedGamepad;
    OnFootBindings = StagedOnFoot;
    VehicleBindings = StagedVehicle;
    UiBindings = StagedUi;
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
        OutError = std::format("failed to read input bindings '{}'", LogicalOrPhysicalPath);
        return false;
    }
    const nlohmann::json Parsed = nlohmann::json::parse(RawText, nullptr, false, true);
    if (Parsed.is_discarded()) {
        OutError = std::format("malformed JSON in '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return LoadFromJson(Parsed, OutError);
}

bool InputActionMap::SaveToFile(
    VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) const {
    const std::string Formatted = ToJson().dump(2) + "\n";
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Formatted)) {
        OutError = std::format("failed to write input bindings '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

nlohmann::json InputActionMap::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::platform::InputActionMap"},
        {"active_context", InputContextToString(ActiveContext)},
        {"ui_overlay_active", UiOverlayActive},
        {"revision", Revision},
        {"gamepad", GamepadCurveSettings::DescribeType().SerializeToJson(&GamepadSettings)},
        {"last_resolved",
         {
             {"context", InputContextToString(LastResolved.ActiveContext)},
             {"move_vector", {LastResolved.MoveVector.x, LastResolved.MoveVector.y}},
             {"look_delta", {LastResolved.LookDelta.x, LastResolved.LookDelta.y}},
             {"throttle", LastResolved.Throttle},
             {"brake", LastResolved.Brake},
             {"steer", LastResolved.Steer},
             {"jump_held", LastResolved.JumpHeld},
             {"sprint_held", LastResolved.SprintHeld},
             {"handbrake_held", LastResolved.HandbrakeHeld},
             {"interact_pressed", LastResolved.InteractPressed},
         }},
    };
}

}  // namespace plana::platform
