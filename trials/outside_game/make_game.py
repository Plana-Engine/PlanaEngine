#!/usr/bin/env python3
"""Makes a game outside the checkout from games/template_3d: with a component, a system and a crate of its own.

python3 -B trials/outside_game/make_game.py --output <game folder>
"""

import argparse
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = """[package]
name = "my_game"
version = "0.1.0"
edition = "2024"

[lib]
crate-type = ["rlib", "dylib"]

[[bin]]
name = "plana_my_game"
path = "src/main.rs"
required-features = ["shipping"]

[features]
shipping = []

[dependencies]
rand = "0.9"
"""
SPINNER = """//! What this game has of its own.

use plana_core::math::Vec3;
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::{Component, Reflect};
use rand::{Rng as _, SeedableRng as _, rngs::StdRng};

/// Turns its entity, and counts how often it did
#[derive(Clone, Debug, Reflect, Component)]
pub struct Spinner {
    #[field(default = 1.0, at_least = 0.0)]
    pub speed: f32,
    #[field(transient, read_only)]
    pub turns: u32,
    #[field(transient, read_only)]
    pub code: u32,
}

pub fn spin(mut spinners: Query<(&mut Spinner, &mut Transform)>) {
    for (spinner, mut transform) in &mut spinners {
        let wobble: f32 = StdRng::seed_from_u64(u64::from(spinner.turns)).random_range(0.0..0.01);
        spinner.turns += 1;
        spinner.code = CODE;
        transform.edit(|place| place.position = place.position.translated(Vec3::Y * wobble * spinner.speed));
    }
}

const CODE: u32 = 1;
"""


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", type=Path, required=True)
    game = parser.parse_args().output.resolve()
    ignored = shutil.ignore_patterns("tests", "cooked")
    shutil.copytree(ROOT / "games" / "template_3d", game, ignore=ignored)
    for file in game.rglob("*"):
        if file.suffix in {".json", ".rs", ".md"}:
            text = file.read_text(encoding="utf-8")
            text = text.replace("template_3d", "my_game").replace("Template3d", "MyGame")
            file.write_text(text, encoding="utf-8", newline="\n")
    (game / "Cargo.toml").write_text(MANIFEST, encoding="utf-8", newline="\n")
    (game / "src" / "spinner.rs").write_text(SPINNER, encoding="utf-8", newline="\n")
    library = game / "src" / "lib.rs"
    code = library.read_text(encoding="utf-8")
    code = code.replace("pub struct MyGame;", "pub mod spinner;\n\npub struct MyGame;", 1)
    code = code.replace(
        "_: &mut GameTypes) {}", "types: &mut GameTypes) {\n        types.component::<spinner::Spinner>();\n    }"
    )
    code = code.replace(
        "        systems.on_player_joined",
        "        systems.add(SystemStage::Gameplay, spinner::spin);\n        systems.on_player_joined",
        1,
    )
    library.write_text(code, encoding="utf-8", newline="\n")
    crate = game / "content" / "prefabs" / "crate.prefab.json"
    text = crate.read_text(encoding="utf-8")
    crate.write_text(text.replace('"Transform": {},', '"Spinner": {},\n        "Transform": {},', 1), encoding="utf-8")
    print(game)


if __name__ == "__main__":
    main()
