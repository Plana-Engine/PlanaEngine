use std::path::{Path, PathBuf};

use plana_particles::Effect;
use plana_particles::patch;
use plana_platform::json_library::JsonDocument;

use crate::json;

fn collect(folder: &Path, found: &mut Vec<PathBuf>) {
    for entry in std::fs::read_dir(folder).expect("the folder is there") {
        let path = entry.expect("it reads").path();
        if path.is_dir() {
            collect(&path, found);
        } else if path.to_string_lossy().ends_with(".particle.json") {
            found.push(path);
        }
    }
}

#[test]
fn every_effect_of_the_engine_and_its_games_reads() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let mut paths = Vec::new();
    collect(&root.join("engine/content"), &mut paths);
    collect(&root.join("games"), &mut paths);
    assert!(paths.len() > 20, "{}", paths.len());
    for path in paths {
        let effect = json(&std::fs::read_to_string(&path).expect("it reads"));
        if let Err(error) = Effect::parse(&effect, "effect") {
            panic!("{}: {}", path.display(), error.message);
        }
        let mut read_back = patch::to_keyed(&effect);
        read_back.remove("EmitterOrder");
        let same = patch::patch(&effect, &read_back).expect("what was read can be sent back");
        assert_eq!(same, effect, "{}", path.display());
    }
}
