use first_person_sample::{FirstPersonModel, FirstPersonSample, ProjectileLauncher, WeaponHolder};
use plana_playtest::Playtest;
use plana_world::components::{Visibility, VisibilityMode};
use plana_world::prefab::Prefab;

fn start() -> Playtest {
    Playtest::new(Box::new(FirstPersonSample))
}

#[test]
fn the_character_owns_the_gun_and_the_camera_only_shows_its_model() {
    let mut play = start();
    let entities = play.world.entities();
    let [camera, character, gun] =
        ["PlayerCamera", "FirstPersonCharacter", "Gun"].map(|name| play.named(name));
    let equipped = play.get::<WeaponHolder>(character).equipped;
    assert_eq!(entities.resolve(&equipped), Some(gun));
    assert_eq!(play.world.parent_of(gun), Some(character));

    let gun_model = play.named("FirstPersonGun");
    assert_eq!(play.world.parent_of(gun_model), Some(camera));
    assert_eq!(
        play.get::<Prefab>(gun_model).path.as_str(),
        "game://prefabs/first_person_gun.prefab.json"
    );
    let model = play.get::<FirstPersonModel>(gun_model);
    assert_eq!(entities.resolve(&model.weapon), Some(gun));
    let flash = play.named("MuzzleFlash");
    assert_eq!(entities.resolve(&model.muzzle_flash), Some(flash));
    assert!(!play.world.has::<ProjectileLauncher>(gun_model));
    for part in [
        "GunSlide",
        "GunFrame",
        "GunGrip",
        "GunSight",
        "GunBarrel",
        "MuzzleFlash",
    ] {
        assert_eq!(play.world.parent_of(play.named(part)), Some(gun_model));
    }
    let body = play.get::<Visibility>(play.named("Body"));
    assert_eq!(body.value, VisibilityMode::Hidden);

    play.ticks(3);
    assert_eq!(play.world.query::<&FirstPersonModel>().iter().count(), 1);
}

#[test]
fn the_gun_goes_away_with_its_character() {
    let mut play = start();
    let character = play.named("FirstPersonCharacter");
    play.world.commands().despawn(character);
    play.ticks(2);
    assert_eq!(play.find("Gun"), None);
    assert_eq!(play.find("FirstPersonGun"), None);
    assert!(play.find("PlayerCamera").is_some());
}

#[test]
fn the_crosshair_opens_with_the_player_and_stays_one_screen_across_scene_loads() {
    let crosshair = ["game://ui/crosshair.ui.json"];
    let mut play = start();
    play.ticks(1);
    assert_eq!(play.open_screens(), crosshair);
    play.load_scene("game://scenes/first_person_sample.scene.json")
        .unwrap();
    assert_eq!(play.open_screens(), [""; 0]);
    play.ticks(2);
    assert_eq!(play.open_screens(), crosshair);
}
