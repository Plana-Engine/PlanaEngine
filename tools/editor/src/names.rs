//! What the Editor calls entities, files and fields, and how a search finds them.

use plana_world::entity::EntityId;
use plana_world::world::World;

pub const SCENE_SUFFIX: &str = ".scene.json";
pub const PARTICLE_EFFECT_SUFFIX: &str = ".particle.json";
/// After what is not saved yet.
pub const UNSAVED_MARK: &str = " *";

/// Its name, or its place in the world while it has none.
pub fn entity_label(world: &World, entity: EntityId) -> String {
    match world.name_of(entity) {
        "" => format!("Entity #{}", entity.index),
        name => name.to_owned(),
    }
}

pub fn uuid_text(world: &World, entity: EntityId) -> String {
    world.entities().make_ref(entity).id.to_string()
}

pub fn file_name(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}

/// Whether every word of the search is in the text, in any case.
pub fn matches_search(text: &str, search: &str) -> bool {
    let text = text.to_ascii_lowercase();
    let search = search.to_ascii_lowercase();
    search.split(' ').all(|word| text.contains(word))
}

/// "Base Height" for "base_height" and "Point Light" for "PointLight"; in "UIScale" the last capital of a run starts
/// the next word.
pub fn space_words(name: &str) -> String {
    let letters: Vec<char> = name.chars().collect();
    let is_capital = |place: usize| letters.get(place).map(char::is_ascii_uppercase);
    let mut spaced = String::with_capacity(name.len() + 4);
    for (place, letter) in letters.iter().enumerate() {
        if *letter == '_' {
            spaced.push(' ');
            continue;
        }
        let starts_word = place > 0
            && letter.is_ascii_uppercase()
            && (is_capital(place - 1) == Some(false) || is_capital(place + 1) == Some(false));
        if starts_word {
            spaced.push(' ');
        }
        if place == 0 || matches!(letters[place - 1], '_' | '.') {
            spaced.push(letter.to_ascii_uppercase());
        } else {
            spaced.push(*letter);
        }
    }
    spaced
}
