use std::path::Path;

use plana_core::error::Result;
use plana_platform::file_system::FileSystem;
use plana_platform::files::Files;

use crate::runtime::find_shader_compiler_of;

/// Writes the shaders of the engine and all surface code of the game that packages can hold. An engine that finds the
/// folder as `shaders/cooked` beside it draws without a compiler. Returns how many there are.
pub fn cook_shaders(files: &FileSystem, folder: &Path) -> Result<usize> {
    let mut surface_code = Vec::new();
    for root in ["engine://", "game://"] {
        for path in files.list_files(root, ".slang", true) {
            let inside = &path[root.len()..];
            if inside.starts_with("local/") || inside.starts_with("editor/") {
                continue;
            }
            let code = files.read(&path)?;
            surface_code.push((path, String::from_utf8_lossy(&code).into_owned()));
        }
    }
    let compiler = find_shader_compiler_of(files, None)?;
    plana_render::cook_shaders(&compiler, &surface_code, folder)
}
