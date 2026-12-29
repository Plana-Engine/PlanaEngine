use plana_core::error::ErrorCode;
use plana_core::input::{GamepadAnalog, InputFrame, KeyCode, KeySet};
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_world::input::actions::{
    InputActionMap, InputAxis2dBinding, InputAxis2dSource, InputAxisBinding, InputAxisSource,
    InputBindingsParams, InputContextBindings, ResolvedInputActions, shape_stick,
};

use crate::input_bindings::patched;
use crate::{holding, id};

fn resolve(
    bindings: &InputBindingsParams,
    context: &str,
    frame: &InputFrame,
) -> ResolvedInputActions {
    InputActionMap::default().resolve(bindings, 1, id(context), frame, None)
}
fn context<'a>(bindings: &'a mut InputBindingsParams, name: &str) -> &'a mut InputContextBindings {
    bindings.contexts.entry(id(name)).or_default()
}
fn stick(x: f32, y: f32) -> InputFrame {
    let analog = GamepadAnalog {
        left_stick: Vec2::new(x, y),
        ..Default::default()
    };
    InputFrame {
        gamepad: Some(analog),
        ..Default::default()
    }
}
fn with_presses(mut frame: InputFrame) -> InputFrame {
    frame.keys.add_changes_since(KeySet::default());
    frame
}
#[track_caller]
fn near(value: f32, expected: f32) {
    assert!((value - expected).abs() < 1e-4, "{value} is not {expected}");
}

fn with_mount() -> InputBindingsParams {
    let mut bindings = InputBindingsParams::default();
    let mount = context(&mut bindings, "CustomMount");
    mount
        .actions
        .insert(id("boost"), [KeyCode::KeyB, KeyCode::GamepadEast].into());
    let throttle = InputAxisBinding {
        sources: vec![InputAxisSource::RightTrigger],
        min_value: 0.0,
        ..Default::default()
    };
    let turn = InputAxisBinding {
        sources: vec![InputAxisSource::LeftStickX],
        use_axis_response_exponent: true,
        ..Default::default()
    };
    mount
        .axes
        .extend([(id("throttle"), throttle), (id("turn"), turn)]);
    bindings
}
fn mount_frame() -> InputFrame {
    let mut frame = stick(-0.75, 0.0);
    frame.gamepad.as_mut().expect("a gamepad").right_trigger = 0.85;
    frame.keys.down.insert(KeyCode::GamepadEast);
    frame
}

#[test]
fn free_camera_keys_fly_up_and_down_only_in_their_own_context() {
    let bindings = InputBindingsParams::default();
    let flies = |context: &str, action: &str, key| {
        bindings.is_action_down(id(context), id(action), &holding(&[key]))
    };
    assert!(flies("FreeCamera", "fly_up", KeyCode::KeyE));
    assert!(!flies("FreeCamera", "fly_down", KeyCode::KeyE));
    assert!(flies("FreeCamera", "fly_down", KeyCode::KeyQ));
    assert!(!flies("FreeCamera", "fly_up", KeyCode::KeyQ));
    for key in [
        KeyCode::Numpad9,
        KeyCode::PageUp,
        KeyCode::Numpad7,
        KeyCode::PageDown,
        KeyCode::Space,
    ] {
        assert!(!flies("FreeCamera", "fly_up", key));
        assert!(!flies("FreeCamera", "fly_down", key));
    }
    assert!(!flies("MissingContext", "fly_up", KeyCode::KeyE));
}

#[test]
fn the_stick_deadzone_cuts_noise_and_keeps_a_full_push_at_one() {
    let shape = |x, y| shape_stick(Vec2::new(x, y), 0.14, 0.04, 1.6);
    assert_eq!(shape(0.05, -0.06), Vec2::ZERO);
    let forward = shape(0.02, 0.90);
    assert_eq!(forward.x, 0.0);
    assert!(forward.y > 0.75 && forward.y <= 1.0);
    let (half, full) = (shape(0.55, 0.0), shape(1.0, 0.0));
    assert!(half.x > 0.0 && half.x < full.x);
    near(full.x, 1.0);
}

#[test]
fn bound_keys_give_actions_and_a_2d_axis() {
    let mut bindings = InputBindingsParams::default();
    let game = context(&mut bindings, "Default");
    assert!(game.actions.is_empty() && game.axes_2d.is_empty());
    game.actions.insert(id("jump"), [KeyCode::Space].into());
    game.actions
        .insert(id("interact"), [KeyCode::GamepadWest].into());
    let walk = InputAxis2dBinding {
        up: [KeyCode::KeyW].into(),
        right: [KeyCode::KeyD].into(),
        sources: vec![InputAxis2dSource::LeftStick],
        ..Default::default()
    };
    game.axes_2d.insert(id("move"), walk);

    let mut frame = with_presses(holding(&[KeyCode::Space, KeyCode::GamepadWest]));
    frame.injected_left_stick = Vec2::new(0.0, 1.0);
    let resolved = resolve(&bindings, "Default", &frame);
    assert_eq!(resolved.active_context, id("Default"));
    assert_eq!(resolved.axis_2d(id("move")), Vec2::new(0.0, 1.0));
    assert!(resolved.was_action_pressed(id("jump")));
    assert!(resolved.was_action_pressed(id("interact")));
    assert!(resolved.axes.is_empty());

    let diagonal = resolve(
        &bindings,
        "Default",
        &holding(&[KeyCode::KeyW, KeyCode::KeyD]),
    )
    .axis_2d(id("move"));
    near(diagonal.x, 0.707_106_77);
    near(diagonal.y, 0.707_106_77);
}

#[test]
fn a_custom_context_gives_its_own_axes_and_actions() {
    let bindings = with_mount();
    assert_eq!(
        bindings.context_names(),
        ["CustomMount", "Default", "FreeCamera", "Ui"].map(StringId::new)
    );
    let resolved = resolve(&bindings, "CustomMount", &mount_frame());
    assert_eq!(resolved.active_context, id("CustomMount"));
    assert!(resolved.axis(id("throttle")) > 0.75);
    assert!(resolved.axis(id("turn")) < -0.45);
    assert!(resolved.is_action_down(id("boost")));
    assert_eq!(resolved.axis_2d(id("move")).y, 0.0);
}

#[test]
fn the_ui_context_blocks_game_input_and_gives_ui_actions() {
    let mut frame = mount_frame();
    frame.look_delta = Vec2::new(4.0, 2.0);
    frame.keys.down.insert(KeyCode::Enter);
    let resolved = resolve(&with_mount(), "Ui", &with_presses(frame));
    assert_eq!(resolved.active_context, id("Ui"));
    assert_eq!(resolved.axis(id("throttle")), 0.0);
    assert_eq!(resolved.axis(id("turn")), 0.0);
    assert!(!resolved.is_action_down(id("boost")));
    assert!(resolved.was_action_pressed(id("ui_confirm")));
    assert_eq!(resolved.axis_2d(id("look")).x, 0.0);
}

#[test]
fn a_patched_menu_context_gives_its_actions() {
    let bindings = patched(
        r#"{"gamepad": {"radial_deadzone": 0.18}, "contexts": {"RpgMenu": {
            "actions": {"inventory": ["KeyI"], "choice_1": ["Digit1"], "quick_menu": ["Tab", "KeyM"]},
            "axes": {"zoom": {"positive_keys": ["Equals"], "negative_keys": ["Minus"]}}}}}"#,
    );
    near(bindings.gamepad.radial_deadzone, 0.18);
    let frame = with_presses(holding(&[KeyCode::KeyI, KeyCode::Digit1, KeyCode::Equals]));
    let resolved = resolve(&bindings, "RpgMenu", &frame);
    assert!(resolved.is_action_down(id("inventory")));
    assert!(resolved.was_action_pressed(id("inventory")));
    assert!(resolved.was_action_pressed(id("choice_1")));
    assert!(!resolved.is_action_down(id("quick_menu")));
    assert_eq!(resolved.axis(id("zoom")), 1.0);
}

#[test]
fn an_agent_plays_by_action_and_axis_name() {
    let mut bindings = InputBindingsParams::default();
    context(&mut bindings, "Default")
        .actions
        .insert(id("jump"), [KeyCode::Space].into());
    let vehicle = context(&mut bindings, "Vehicle");
    vehicle.actions.insert(
        id("handbrake"),
        [KeyCode::Space, KeyCode::GamepadEast].into(),
    );
    let throttle = InputAxisBinding {
        positive_keys: [KeyCode::KeyW].into(),
        sources: vec![InputAxisSource::RightTrigger],
        min_value: 0.0,
        ..Default::default()
    };
    let steer = InputAxisBinding {
        positive_keys: [KeyCode::KeyD].into(),
        negative_keys: [KeyCode::KeyA].into(),
        ..Default::default()
    };
    vehicle
        .axes
        .extend([(id("throttle"), throttle), (id("steer"), steer)]);
    let push = |axis: &str, value, frame: &mut InputFrame| {
        bindings.push_axis(id("Default"), id(axis), value, frame)
    };

    let mut frame = InputFrame::default();
    let pressed = bindings
        .press_action(id("Default"), id("jump"), &mut frame)
        .expect("a bound action");
    assert_eq!(pressed, id("Default"));
    assert!(frame.is_key_down(KeyCode::Space));
    let pressed = bindings
        .press_action(id("Default"), id("handbrake"), &mut frame)
        .expect("a bound action");
    assert_eq!(pressed, id("Vehicle"));
    push("throttle", 0.4, &mut frame).expect("a bound axis");
    near(frame.injected_right_trigger, 0.4);

    let mut clamped = InputFrame::default();
    push("throttle", 3.0, &mut clamped).expect("a bound axis");
    near(clamped.injected_right_trigger, 1.0);
    let mut steered = InputFrame::default();
    push("steer", -0.7, &mut steered).expect("a bound axis");
    assert!(steered.is_key_down(KeyCode::KeyA));
    assert!(!steered.is_key_down(KeyCode::KeyD));

    let mut map = InputActionMap::default();
    let resolved = map.resolve(&bindings, 1, id("Vehicle"), &frame, None);
    assert!(resolved.is_action_down(id("handbrake")));
    near(resolved.axis(id("throttle")), 0.4);
    let told = resolved.inspect();
    assert_eq!(told["active_context"].as_str(), Some("Vehicle"));
    near(told["axes"]["throttle"].as_f32().expect("a number"), 0.4);

    let unknown = bindings
        .press_action(id("Default"), id("teleport"), &mut frame)
        .expect_err("no such action");
    assert_eq!(unknown.code, ErrorCode::NotFound);
    assert!(unknown.message.contains("Vehicle:handbrake"));
    let unknown = push("altitude", 1.0, &mut frame).expect_err("no such axis");
    assert_eq!(unknown.code, ErrorCode::NotFound);
    assert!(unknown.message.contains("Vehicle:throttle"));
}

#[test]
fn an_axis_refuses_values_it_cannot_give() {
    let bindings = patched(
        r#"{"contexts": {"Walk": {"axes": {
            "zoom": {"positive_keys": ["Equals"]},
            "turn": {"positive_keys": ["KeyD"], "negative_keys": ["KeyA"]}}}}}"#,
    );
    let mut frame = InputFrame::default();
    let mut push = |axis: &str, value| bindings.push_axis(id("Walk"), id(axis), value, &mut frame);
    assert_eq!(
        push("zoom", f32::NAN).expect_err("not finite").code,
        ErrorCode::InvalidData
    );
    let no_key = push("zoom", -0.5).expect_err("no negative key");
    assert_eq!(no_key.code, ErrorCode::Unsupported);
    assert!(no_key.message.contains("no binding"));
    assert_eq!(push("turn", 0.0).expect("nothing to do"), id("Walk"));
    push("turn", -1.0).expect("a bound axis");
    assert!(frame.is_key_down(KeyCode::KeyA));
}

#[test]
fn of_the_sources_of_an_axis_the_one_pushed_furthest_wins() {
    let bindings = patched(
        r#"{"contexts": {"Walk": {"axes": {"turn": {"positive_keys": ["KeyD"], "sources": ["LeftStickX"]}}}}}"#,
    );
    let mut frame = InputFrame {
        injected_left_stick: Vec2::new(-0.2, 0.0),
        ..Default::default()
    };
    assert_eq!(resolve(&bindings, "Walk", &frame).axis(id("turn")), -0.2);
    frame.keys.down.insert(KeyCode::KeyD);
    assert_eq!(resolve(&bindings, "Walk", &frame).axis(id("turn")), 1.0);
}

#[test]
fn an_axis_takes_the_stick_and_the_keys() {
    let bindings = patched(
        r#"{"contexts": {"Drive": {"axes": {"steer": {"negative_keys": ["KeyA"], "sources": ["LeftStickX"]}}}}}"#,
    );
    let mut frame = InputFrame {
        gamepad: Some(GamepadAnalog {
            left_stick: Vec2::X,
            ..Default::default()
        }),
        ..Default::default()
    };
    assert_eq!(resolve(&bindings, "Drive", &frame).axis(id("steer")), 1.0);
    frame.gamepad = None;
    frame.keys.down.insert(KeyCode::KeyA);
    assert_eq!(resolve(&bindings, "Drive", &frame).axis(id("steer")), -1.0);
}

#[test]
fn moving_takes_the_longest_of_the_injected_axis_the_stick_and_the_keys() {
    let mut bindings = InputBindingsParams::default();
    let walk = InputAxis2dBinding {
        up: [KeyCode::KeyW].into(),
        sources: vec![InputAxis2dSource::LeftStick],
        ..Default::default()
    };
    context(&mut bindings, "Default")
        .axes_2d
        .insert(id("move"), walk);
    let moved = |frame: &InputFrame| resolve(&bindings, "Default", frame).axis_2d(id("move"));
    // A stick that rests past the deadzone.
    let mut frame = stick(0.25, 0.0);
    assert!(moved(&frame).x > 0.0);
    frame.keys.down.insert(KeyCode::KeyW);
    assert_eq!(moved(&frame), Vec2::new(0.0, 1.0));
    frame.keys.down.remove(KeyCode::KeyW);
    frame.injected_left_stick = Vec2::new(-1.0, 0.0);
    assert_eq!(moved(&frame), Vec2::new(-1.0, 0.0));
}

#[test]
fn an_action_is_released_once_with_the_last_of_its_keys() {
    let mut bindings = InputBindingsParams::default();
    context(&mut bindings, "Default")
        .actions
        .insert(id("fire"), [KeyCode::KeyF, KeyCode::MouseLeft].into());
    let mut previous = KeySet::default();
    let mut released = |keys: &[KeyCode]| {
        let mut frame = holding(keys);
        frame.keys.add_changes_since(previous);
        previous = frame.keys.down;
        resolve(&bindings, "Default", &frame).was_action_released(id("fire"))
    };
    assert!(!released(&[KeyCode::KeyF, KeyCode::MouseLeft]));
    assert!(!released(&[KeyCode::KeyF]));
    assert!(released(&[]));
    assert!(!released(&[]));
}

#[test]
fn the_right_stick_and_the_mouse_wheel_drive_an_axis_also_by_name() {
    let mut bindings = InputBindingsParams::default();
    let from = |source| InputAxisBinding {
        sources: vec![source],
        ..Default::default()
    };
    let zoom = InputAxisBinding {
        min_value: -3.0,
        max_value: 3.0,
        ..from(InputAxisSource::MouseWheel)
    };
    context(&mut bindings, "Default").axes.extend([
        (id("aim_x"), from(InputAxisSource::RightStickX)),
        (id("aim_y"), from(InputAxisSource::RightStickY)),
        (id("zoom"), zoom),
    ]);
    let frame = InputFrame {
        gamepad: Some(GamepadAnalog {
            right_stick: Vec2::new(1.0, 0.0),
            ..Default::default()
        }),
        scroll_delta: -2.0,
        ..Default::default()
    };
    let resolved = resolve(&bindings, "Default", &frame);
    near(resolved.axis(id("aim_x")), 1.0);
    assert_eq!(resolved.axis(id("aim_y")), 0.0);
    assert_eq!(resolved.axis(id("zoom")), -2.0);

    for value in [-1.0, -0.4, 0.3, 0.8] {
        let mut frame = InputFrame::default();
        for axis in ["aim_x", "zoom"] {
            bindings
                .push_axis(id("Default"), id(axis), value, &mut frame)
                .expect("a bound axis");
        }
        let resolved = resolve(&bindings, "Default", &frame);
        near(resolved.axis(id("aim_x")), value);
        near(resolved.axis(id("zoom")), value);
    }
}

#[test]
fn a_name_that_no_context_defines_does_nothing() {
    let input = resolve(
        &InputBindingsParams::default(),
        "gameplay",
        &holding(&[KeyCode::Space]),
    );
    assert!(!input.has_action(id("int[ract")));
    assert!(!input.is_action_down(id("int[ract")));
    assert_eq!(input.axis(id("thr[ttle")), 0.0);
}

#[test]
fn a_2d_axis_with_the_mouse_adds_what_a_stick_stands_for() {
    let bindings = patched(
        r#"{"contexts": {"Default": {"axes_2d": {"look": {"sources": ["MouseMove", "RightStick"]}}}}}"#,
    );
    let look = |frame: &InputFrame| resolve(&bindings, "Default", frame).axis_2d(id("look"));
    let mut frame = InputFrame {
        look_delta: Vec2::new(4.0, 2.0),
        ..Default::default()
    };
    assert_eq!(look(&frame), Vec2::new(4.0, 2.0));
    frame.gamepad = Some(GamepadAnalog {
        right_stick: Vec2::X,
        ..Default::default()
    });
    assert!(look(&frame).x > 20.0);
    assert_eq!(look(&frame).y, 2.0);
}
