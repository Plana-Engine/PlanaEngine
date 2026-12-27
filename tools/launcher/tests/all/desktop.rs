use std::path::Path;
use std::process::Command;

use plana_launcher::desktop::{free_bytes, make_private_folder};

fn rights_of(path: &Path) -> String {
    let told = Command::new("icacls").arg(path).output().unwrap();
    assert!(told.status.success());
    String::from_utf8_lossy(&told.stdout).into_owned()
}

/// Everyone who may do something with the folder: one line each, such as `BUILTIN\Administrators:(OI)(CI)(F)`.
fn count_rights(path: &Path) -> usize {
    rights_of(path).matches(":(").count()
}

#[test]
fn only_the_installing_user_can_change_the_install_folder() {
    let around = tempfile::tempdir().unwrap();
    let folder = around.path().join("도구/Plana");
    make_private_folder(&folder).unwrap();
    // This user, administrators and the system.
    assert_eq!(count_rights(&folder), 3, "{}", rights_of(&folder));
    std::fs::write(folder.join("plana.exe"), "program").unwrap();
    assert_eq!(count_rights(&folder.join("plana.exe")), 3);
}

#[test]
fn a_folder_that_is_there_already_loses_the_rights_of_others() {
    let around = tempfile::tempdir().unwrap();
    let folder = around.path().join("Plana");
    std::fs::create_dir(&folder).unwrap();
    let shared = Command::new("icacls")
        .arg(&folder)
        .args(["/grant", "*S-1-5-32-545:(OI)(CI)M"])
        .output()
        .unwrap();
    assert!(shared.status.success());
    assert!(count_rights(&folder) > 3);
    make_private_folder(&folder).unwrap();
    assert_eq!(count_rights(&folder), 3, "{}", rights_of(&folder));
}

#[test]
fn a_folder_that_cannot_be_made_is_named() {
    let around = tempfile::tempdir().unwrap();
    std::fs::write(around.path().join("file"), "").unwrap();
    assert!(make_private_folder(&around.path().join("file/Plana")).is_err());
}

#[test]
fn free_space_is_told_for_a_folder_that_does_not_exist_yet() {
    let around = tempfile::tempdir().unwrap();
    assert!(free_bytes(&around.path().join("not/yet")) > 0);
    assert_eq!(free_bytes(Path::new(r"\\?\Volume{none}\")), 0);
}
