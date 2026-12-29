use std::fs::{self, File};
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use plana_asset::format::{AssetKind, Cooked};
use plana_cooker::files::{
    MIN_UNLISTED_AGE, cooked_file_name, update_manifest, write_cooked_asset, write_cooked_file,
};
use plana_core::uuid::Uuid;
use plana_platform::disk::cooked_lock_file;

use crate::ContentFolder;

fn make_old(path: &Path) {
    let file = File::options().write(true).open(path).unwrap();
    file.set_modified(SystemTime::now() - 2 * MIN_UNLISTED_AGE)
        .unwrap();
}

fn cooked_file(number: u8) -> Cooked {
    Cooked {
        hash: Uuid {
            high: 1,
            low: number.into(),
        },
        bytes: vec![number, 2, 3, 4],
    }
}

fn file_of(cooked: &Path, number: u8) -> PathBuf {
    cooked.join(cooked_file_name(cooked_file(number).hash))
}

fn cook(cooked: &Path, number: u8) {
    let key = "game://textures/door.png";
    write_cooked_asset(cooked, key, AssetKind::Texture, &cooked_file(number), false).unwrap();
}

/// As if the last look for old files was long ago.
fn look_for_old_files_again(cooked: &Path) {
    make_old(&cooked_lock_file(cooked));
    update_manifest(cooked, |_| {}).unwrap();
}

#[test]
fn a_cook_removes_the_cooked_files_that_the_manifest_has_not_listed_for_an_hour() {
    let folder = ContentFolder::new();
    let cooked = folder.cooked();
    cook(&cooked, 1);
    make_old(&file_of(&cooked, 1));
    look_for_old_files_again(&cooked);
    assert!(file_of(&cooked, 1).exists());

    // A running game may still read the file that the door had until now, however long ago it was cooked.
    cook(&cooked, 2);
    look_for_old_files_again(&cooked);
    assert!(file_of(&cooked, 1).exists());

    let unfinished_name = cooked_file_name(cooked_file(1).hash) + ".tmp.42.0";
    let [unfinished, by_hand, record] = [&unfinished_name, "by_hand.passet", "cooked_sources.json"]
        .map(|name| {
            let path = cooked.join(name);
            fs::write(&path, "{}").unwrap();
            make_old(&path);
            path
        });
    make_old(&file_of(&cooked, 1));
    // Looking through thousands of files in every cook would slow a build down.
    update_manifest(&cooked, |_| {}).unwrap();
    assert!(file_of(&cooked, 1).exists());

    look_for_old_files_again(&cooked);
    assert!(!file_of(&cooked, 1).exists());
    assert!(!unfinished.exists());
    assert!(file_of(&cooked, 2).exists());
    assert!(by_hand.exists());
    assert!(record.exists());
    assert_eq!(folder.manifest()["assets"].members().len(), 1);
}

#[test]
fn an_old_cooked_file_that_a_cook_makes_again_stays_before_the_manifest_lists_it() {
    let folder = ContentFolder::new();
    let cooked = folder.cooked();
    cook(&cooked, 1);
    cook(&cooked, 2);
    make_old(&file_of(&cooked, 1));

    let is_up_to_date = write_cooked_file(&cooked, &cooked_file(1), false).unwrap();
    assert!(is_up_to_date);
    look_for_old_files_again(&cooked);
    assert!(file_of(&cooked, 1).exists());
}
