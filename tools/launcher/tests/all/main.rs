//! The tests of `plana_launcher` as one program, which links faster than one for each file.

#[cfg(windows)]
mod desktop;
mod manifest;
#[cfg(unix)]
mod my_games;
mod page;
#[cfg(not(windows))]
mod page_in_browser;
mod session;
mod signature;

use plana_launcher::manifest::{ReleaseAsset, ReleaseManifest, ReleaseProduct};

fn some_hash() -> String {
    "a".repeat(64)
}

fn release(version: &str) -> ReleaseManifest {
    ReleaseManifest {
        version: Some(version.parse().unwrap()),
        release_date: "2030-01-02".to_owned(),
        title: String::new(),
        notes: Vec::new(),
        launcher: ReleaseAsset {
            release_tag: "v1".to_owned(),
            file_name: "Setup.exe".to_owned(),
            size: 1,
            sha256: some_hash(),
        },
        products: vec![ReleaseProduct {
            name: "editor".to_owned(),
            display_name: "Editor".to_owned(),
            description: String::new(),
            executable: "plana.exe".to_owned(),
            game: None,
            default_scene: "engine://a.scene.json".to_owned(),
            is_game: false,
            packs: Vec::new(),
        }],
        packs: Vec::new(),
    }
}
