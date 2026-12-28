use plana_anim::runtime::AnimatorRuntime;
use plana_core::math::WorldPosition;
use plana_core::string_id::StringId;
use plana_gameplay::ui::UiActionRequest;
use plana_world::components::Camera;
use showcase::play::goals::Goals;

use crate::on_foot::OnFoot;

const HUD: &str = "game://ui/play/hud.ui.json";
const VIDEO: &str = "game://ui/sequence_showcase/video.ui.json";

#[test]
fn the_button_plays_the_cutscene_while_the_player_waits_and_can_play_it_again() {
    let mut play = OnFoot::start("sequence");
    let button = WorldPosition::new(-1.2, 1.0, -1.4);
    let is_driven = |play: &OnFoot| {
        let animator = play.get::<AnimatorRuntime>(play.named("Mannequin"));
        animator.external_drive_applied
    };
    let shows = |play: &OnFoot, camera: &str| play.get::<Camera>(play.named(camera)).is_active;
    play.aim((-1.2, -0.2), "CutsceneButton", button);
    for _ in 0..2 {
        play.tap_interact();
        play.ticks(30);
        assert!(play.is_cutscene_running() && is_driven(&play));
        assert!(shows(&play, "CutsceneCamera"));
        let before = play.position(play.character());
        play.run(60);
        let moved_m = play.position(play.character()).distance_to(before);
        assert!(moved_m < 0.05, "{moved_m}");

        play.ticks(420);
        assert!(!play.is_cutscene_running() && !is_driven(&play));
        assert!(shows(&play, "PlayerCamera") && !shows(&play, "CutsceneCamera"));
        assert_eq!(
            play.shown::<Goals>().reached,
            [StringId::new("watch_cutscene")]
        );
    }
}

#[test]
fn the_button_opens_the_video_until_it_is_skipped() {
    let mut play = OnFoot::start("sequence");
    let button = WorldPosition::new(3.2, 1.0, -3.4);
    play.aim((3.2, -2.0), "VideoButton", button);
    play.tap_interact();
    play.ticks(2);
    assert_eq!(play.open_screens(), [HUD, VIDEO]);
    // What the video sends when it ends or is skipped.
    play.world.send_request(UiActionRequest {
        action: StringId::new("sequence_showcase.close_video"),
        ..UiActionRequest::default()
    });
    play.ticks(3);
    assert_eq!(play.open_screens(), [HUD]);
    assert_eq!(
        play.shown::<Goals>().reached,
        [StringId::new("watch_video")]
    );
}
