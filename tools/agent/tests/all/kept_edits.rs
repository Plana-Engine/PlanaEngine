//! The copy of the unsaved edits that a crashed Editor leaves and the next one offers to restore.

use std::fs;
use std::path::PathBuf;
use std::time::{Duration, Instant};

use plana_agent::EditSource;
use plana_agent::unsaved::WRITE_INTERVAL;
use plana_platform::disk::ExclusiveFileLock;
use plana_world::components::Mesh;
use serde_json::{Value, json};

use crate::yard::{LAMP, POST, YARD, Yard, to_value};

const ROOM: &str = "game://scenes/room.scene.json";

/// The runs of the Editor on one yard, and their clock.
struct Runs {
    yard: Yard,
    now: Instant,
}

impl Runs {
    fn start() -> Self {
        let yard = Yard::closed_with_prefabs();
        let mut runs = Self {
            yard,
            now: Instant::now(),
        };
        runs.start_next();
        runs
    }
    /// The run before ends as in a crash, unless it was closed.
    fn start_next(&mut self) {
        self.yard.reopen();
        let file = self.file();
        self.yard.commands_mut().kept_edits_mut().open(file);
    }
    fn crash_with_post_at(&mut self, x: f64) {
        self.yard.move_to(POST, x);
        self.keep();
        self.start_next();
    }
    fn close(&mut self) {
        self.yard.commands_mut().kept_edits_mut().close();
    }
    fn file(&self) -> PathBuf {
        self.file_named("unsaved_edits.json")
    }
    fn file_named(&self, name: &str) -> PathBuf {
        self.yard.folder.path().join(name)
    }
    fn keep(&mut self) {
        self.now += WRITE_INTERVAL;
        self.yard.commands_mut().keep_unsaved_edits(self.now);
    }
    fn kept(&self) -> Value {
        serde_json::from_str(&fs::read_to_string(self.file()).unwrap()).unwrap()
    }
    fn has_leftover(&mut self) -> bool {
        self.yard
            .commands_mut()
            .kept_edits_mut()
            .leftover()
            .is_some()
    }
    fn recover(&mut self, action: &str) -> Value {
        let params = json!({ "action": action });
        self.yard.run("scene_recover", params)
    }
    fn restore(&mut self) -> Value {
        assert!(self.has_leftover());
        self.yard.run("scene_recover", json!({}))
    }
}

#[test]
fn edits_of_the_scene_and_the_settings_come_back_still_unsaved() {
    let mut runs = Runs::start();
    runs.yard.move_to(POST, 3.0);
    runs.yard.run("entity_spawn", json!({ "name": "Fence" }));
    let patch = json!({ "domain": "spring_bone", "patch": { "reference_rate_hz": 77.0 } });
    runs.yard.run("tuning_patch", patch);
    runs.keep();
    let edits = to_value(&runs.yard.runtime().scene_edits().to_json());
    runs.start_next();
    let leftover = runs
        .yard
        .commands_mut()
        .kept_edits_mut()
        .leftover()
        .unwrap();
    assert_eq!(leftover.entity_count(), 2);

    // Edits of the new run never replace those that wait for an answer.
    runs.yard.move_to(POST, 9.0);
    runs.keep();
    assert_eq!(runs.kept()["scene_edits"], edits);

    let restored = runs.restore();
    assert_eq!(restored["scene_path"], YARD);
    assert_eq!(restored["edited_entities"], 2);
    assert_eq!(restored["skipped_edit_entities"], json!([]));
    assert_eq!(restored["tunings"], json!(["spring_bone"]));
    assert_eq!(restored["problems"], json!([]));
    let yard = &runs.yard;
    assert_eq!(yard.x_of(POST), 3.0);
    assert_eq!(yard.tuning("spring_bone")["reference_rate_hz"], 77.0);
    let now = to_value(&yard.runtime().scene_edits().to_json());
    assert_eq!(now, edits);

    // A second crash loses nothing either.
    runs.keep();
    assert_eq!(runs.kept()["scene_edits"], edits);
    assert!(runs.kept()["tunings"]["spring_bone"].is_object());
    runs.yard.refusal("scene_recover", json!({}));
}

#[test]
fn an_edited_particle_effect_comes_back_still_unsaved() {
    let fire = "game://particles/fire.particle.json";
    let effect = |rate: f64| {
        json!({ "schema_version": 1, "emitters": [{
            "name": "flames", "spawn": { "rate_per_sec": rate },
            "init": [{ "type": "Lifetime", "sec": 0.5 }, { "type": "Size", "m": 0.2 }],
            "render": { "type": "Sprite" },
        }] })
    };
    let mut runs = Runs::start();
    runs.yard.write(fire, &effect(60.0));
    let runtime = runs.yard.runtime_mut();
    runtime.load_scene(fire).unwrap();
    let edited = crate::yard::to_json(&effect(90.0));
    runtime.edit_effect(fire, &edited).unwrap();
    runs.keep();
    runs.start_next();
    runs.restore();
    let runtime = runs.yard.runtime();
    assert_eq!(runtime.find_open_effect(), Some(fire));
    let restored = runtime.read_effect(fire).unwrap();
    assert!(restored.is_unsaved);
    let root = to_value(&restored.root);
    assert_eq!(root["emitters"][0]["spawn"]["rate_per_sec"], 90.0);
}

#[test]
fn the_file_goes_once_nothing_is_unsaved_and_with_a_normal_end() {
    let finish: [fn(&mut Runs); 3] = [
        |runs| {
            runs.yard.run("scene_save", json!({ "path": YARD }));
            runs.keep();
        },
        |runs| {
            runs.yard.undo();
            runs.keep();
        },
        Runs::close,
    ];
    for finish in finish {
        let mut runs = Runs::start();
        runs.yard.move_to(POST, 3.0);
        runs.keep();
        assert!(runs.file().exists());
        finish(&mut runs);
        assert!(!runs.file().exists());
    }
}

#[test]
fn a_run_that_failed_leaves_its_edits_for_the_next_one() {
    let mut runs = Runs::start();
    runs.yard.move_to(POST, 3.0);
    runs.yard.commands_mut().leave_unsaved_edits_for_next_run();
    runs.close();
    runs.start_next();
    runs.restore();
    assert_eq!(runs.yard.x_of(POST), 3.0);
}

#[test]
fn edits_are_written_at_once_and_then_at_most_once_per_interval() {
    let mut runs = Runs::start();
    runs.keep();
    assert!(!runs.file().exists());
    runs.yard.move_to(POST, 1.0);
    runs.keep();
    let first = runs.kept();
    runs.yard.move_to(POST, 2.0);
    let soon = runs.now + Duration::from_millis(1);
    runs.yard.commands_mut().keep_unsaved_edits(soon);
    assert_eq!(runs.kept(), first);
    // The edit held back is written later without another one.
    runs.keep();
    assert_ne!(runs.kept(), first);
}

#[test]
fn a_write_that_failed_is_made_again() {
    let mut runs = Runs::start();
    let file = runs.file();
    fs::create_dir_all(file.join("in_the_way")).unwrap();
    runs.yard.move_to(POST, 3.0);
    runs.keep();
    assert!(file.is_dir());
    fs::remove_dir_all(&file).unwrap();
    runs.keep();
    assert_eq!(runs.kept()["scene_path"], YARD);
}

#[test]
fn a_leftover_can_be_discarded() {
    let mut runs = Runs::start();
    runs.crash_with_post_at(3.0);
    runs.recover("discard");
    assert!(!runs.file().exists());
    assert_eq!(runs.yard.x_of(POST), 0.0);
}

#[test]
fn a_leftover_without_an_answer_or_a_readable_scene_waits() {
    let mut runs = Runs::start();
    runs.crash_with_post_at(3.0);
    runs.close();
    runs.start_next();
    assert!(runs.has_leftover());

    fs::write(runs.yard.file_of(YARD), "{").unwrap();
    runs.yard.refusal("scene_recover", json!({}));
    assert!(runs.has_leftover());
    assert!(runs.file().exists());
}

#[test]
fn an_unreadable_leftover_does_not_keep_the_new_run_from_writing() {
    let mut runs = Runs::start();
    fs::write(runs.file(), "{").unwrap();
    runs.start_next();
    assert!(!runs.has_leftover());
    let aside = runs.yard.commands_mut().kept_edits_mut().take_unreadable();
    assert_eq!(fs::read_to_string(aside.unwrap()).unwrap(), "{");
    runs.yard.move_to(POST, 4.0);
    runs.keep();
    assert_eq!(runs.kept()["scene_path"], YARD);
}

#[test]
fn a_leftover_can_be_put_off_until_the_next_start() {
    let mut runs = Runs::start();
    runs.crash_with_post_at(3.0);
    runs.recover("put_off");
    assert!(!runs.has_leftover());
    assert_eq!(runs.yard.x_of(POST), 0.0);
    // This run's own edits are kept as ever, and its own crash takes nothing from those put off.
    runs.crash_with_post_at(4.0);
    runs.restore();
    assert_eq!(runs.yard.x_of(POST), 4.0);
    assert!(!runs.has_leftover());
    runs.yard.run("scene_save", json!({ "path": YARD }));
    runs.close();

    runs.start_next();
    runs.restore();
    assert_eq!(runs.yard.x_of(POST), 3.0);
    runs.close();
    runs.start_next();
    assert!(!runs.has_leftover());
}

/// A run that is offered what two other Editors left, and the lock that keeps the others off.
fn start_beside_two_others() -> (Runs, PathBuf, PathBuf, PathBuf) {
    let mut runs = Runs::start();
    let (second, third) = (
        runs.file_named("second.json"),
        runs.file_named("third.json"),
    );
    for (file, x) in [(&second, 5.0), (&third, 6.0)] {
        runs.yard.commands_mut().kept_edits_mut().open(file.clone());
        runs.yard.move_to(POST, x);
        runs.keep();
        runs.start_next();
    }
    assert!(!runs.has_leftover());
    let lock = runs.file_named("second.lock");
    let marks = vec![ExclusiveFileLock::try_acquire(&lock).unwrap()];
    let files = vec![second.clone(), third.clone()];
    let kept = runs.yard.commands_mut().kept_edits_mut();
    kept.offer_also(files, marks);
    assert!(runs.has_leftover());
    assert!(ExclusiveFileLock::try_acquire(&lock).is_err());
    (runs, second, third, lock)
}

#[test]
fn restoring_the_leftover_of_one_editor_leaves_the_next_for_another_start() {
    let (mut runs, second, third, lock) = start_beside_two_others();
    let restored = runs.restore();
    assert_eq!(restored["others_waiting"], 1);
    assert_eq!(runs.yard.x_of(POST), 5.0);
    assert!(!second.exists());
    assert!(runs.file().exists());
    assert!(third.exists());
    assert!(!runs.has_leftover());
    assert!(ExclusiveFileLock::try_acquire(&lock).is_ok());
}

#[test]
fn putting_off_or_discarding_one_leftover_offers_the_next() {
    let (mut runs, second, third, lock) = start_beside_two_others();
    runs.recover("put_off");
    let next = runs
        .yard
        .commands_mut()
        .kept_edits_mut()
        .leftover()
        .unwrap();
    assert_eq!(next.file, third);
    runs.recover("discard");
    assert!(second.exists());
    assert!(!third.exists());
    assert!(!runs.has_leftover());
    assert!(ExclusiveFileLock::try_acquire(&lock).is_ok());
}

#[test]
fn edits_of_the_scene_that_play_began_in_are_kept_while_the_game_is_in_another() {
    let mut runs = Runs::start();
    let yard = &mut runs.yard;
    yard.write(ROOM, &crate::yard::yard_of_prefabs());
    yard.move_to(POST, 3.0);
    yard.play(2);
    yard.game_opens(ROOM);
    runs.keep();
    runs.start_next();
    runs.yard.runtime_mut().load_scene(ROOM).unwrap();
    runs.restore();
    assert_eq!(runs.yard.runtime().scene_path(), Some(YARD));
    assert_eq!(runs.yard.x_of(POST), 3.0);
}

#[test]
fn a_new_prefab_instance_with_a_changed_root_comes_back() {
    let mut runs = Runs::start();
    let yard = &mut runs.yard;
    let placed = json!({ "path": LAMP, "name": "Placed" });
    let placed = yard.make("prefab_spawn", placed);
    yard.patch(&placed, json!({ "Mesh": { "cast_shadows": false } }));
    runs.keep();
    runs.start_next();
    runs.restore();
    let placed = runs.yard.entity(&placed);
    assert!(!runs.yard.world().expect::<Mesh>(placed).cast_shadows);
}

#[test]
fn a_discard_after_a_failed_restore_leaves_none_of_the_edits_behind() {
    let mut runs = Runs::start();
    let components = json!({ "Transform": {}, "PointLight": {} });
    let fence = json!({ "name": "Fence", "components": components });
    runs.yard.run("entity_spawn", fence);
    runs.keep();
    // A component that this build does not have, as after a component was renamed.
    let kept = fs::read_to_string(runs.file()).unwrap();
    assert!(kept.contains("PointLight"));
    fs::write(runs.file(), kept.replace("PointLight", "GoneComponent")).unwrap();
    runs.start_next();
    runs.yard.refusal("scene_recover", json!({}));
    runs.recover("discard");
    assert!(!runs.yard.has_edits());
    _ = runs
        .yard
        .invoke("scene_save", &json!({}), &EditSource::Person);
    assert!(!runs.yard.read_text(YARD).contains("GoneComponent"));
}

#[test]
fn a_tuning_that_cannot_be_restored_stays_in_a_file_that_is_named() {
    let mut runs = Runs::start();
    let patch = json!({ "domain": "spring_bone", "patch": { "reference_rate_hz": 77.0 } });
    runs.yard.run("tuning_patch", patch);
    runs.keep();
    let kept = fs::read_to_string(runs.file()).unwrap();
    assert!(kept.contains("reference_rate_hz"));
    // As after a rebuild in which the field got another name.
    let kept = kept.replace("reference_rate_hz", "gone_rate_hz");
    fs::write(runs.file(), &kept).unwrap();
    runs.start_next();
    let restored = runs.restore();
    assert_eq!(restored["problems"].as_array().unwrap().len(), 1);
    let kept_in = PathBuf::from(restored["kept_in"].as_str().unwrap());
    runs.keep();
    assert_eq!(fs::read_to_string(&kept_in).unwrap(), kept);
    runs.start_next();
    assert!(!runs.has_leftover());
}
