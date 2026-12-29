//! Scenes from before each entity had a file of its own.

use std::path::Path;

use log::{info, warn};
use plana_core::asset_path::SCENE_SUFFIX;
use plana_core::scene_files::divide_old_scene;
use plana_platform::disk::path_text;
use plana_platform::file_system::{Access, FileSystem};

/// Gives the entities of every such scene in the folder their files. One that is wrong stays as it is, and the engine
/// says why when it opens it.
pub fn divide_old_scenes(content: &Path) {
    let mut files = FileSystem::default();
    files.mount_folder("content", content, 0, Access::ReadWrite);
    for scene in files.list_files("content://", SCENE_SUFFIX, true) {
        let file = path_text(&content.join(scene.trim_start_matches("content://")));
        match divide_old_scene(&files, &scene) {
            Ok(true) => {
                info!("{file}: each entity has a file of its own now, in the folder beside it");
            }
            Ok(false) => {}
            Err(error) => warn!("{file} was not divided: {}", error.message),
        }
    }
}
