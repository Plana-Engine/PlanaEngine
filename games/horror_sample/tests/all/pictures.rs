use std::path::Path;

use horror_sample::HorrorSample;
use horror_sample::flow::HorrorState;
use plana_core::angle::Degrees;
use plana_core::json_object;
use plana_gameplay::camera_rig::CameraAimRequest;
use plana_gameplay::game_state::GameStateChangeRequest;
use plana_playtest::Playtest;
use plana_playtest::pictures::assert_looks_like;

#[test]
fn the_dark_lobby_looks_in_the_flashlight_as_it_was_reviewed() {
    let Some(mut play) = Playtest::with_pictures(Box::new(HorrorSample), (320, 240)) else {
        return;
    };
    play.patch_tuning("render", &json_object! { "AntiAliasing": "None" })
        .unwrap();
    play.ticks(1);
    play.world
        .send_request(GameStateChangeRequest::to(HorrorState::Playing));
    play.ticks(2);
    let camera = play.named("PlayerCamera");
    let camera = play.world.entities().make_ref(camera);
    play.world.send_request(CameraAimRequest {
        camera,
        yaw_deg: Degrees(-80.0),
        pitch_deg: Degrees(-15.0),
    });
    play.ticks(30);
    let picture = play.draw_picture(true).unwrap();
    let expected = "tests/pictures/horror_lobby_flashlight_320x240.png";
    assert_looks_like(
        &picture,
        &Path::new(env!("CARGO_MANIFEST_DIR")).join(expected),
    );
}
