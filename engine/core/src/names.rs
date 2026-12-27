//! Names that people and agents write, and what to say about a wrong one.

/// The known name that is meant; `None` when none is close.
pub fn find_closest_name<'a>(
    name: &str,
    known: impl IntoIterator<Item = &'a str>,
) -> Option<&'a str> {
    if name.is_empty() {
        return None;
    }
    let wanted = name.to_ascii_lowercase();
    let farness = |known: &str| {
        let candidate = known.to_ascii_lowercase();
        let contained = candidate.contains(&wanted) || wanted.contains(&candidate);
        // "Shift" means "LeftShift" more than it means "KeyF", and "E" means "KeyE" more than "KeyA".
        let edits = strsim::levenshtein(&wanted, &candidate);
        (
            if contained { edits.min(1) } else { edits },
            !candidate.ends_with(&wanted),
            edits,
            contained,
        )
    };
    let (closest, (distance, .., contained)) = known
        .into_iter()
        .map(|known| (known, farness(known)))
        .min_by_key(|&(_, (near, ends, edits, _))| (near, ends, edits))?;
    (contained || distance * 2 <= name.len()).then_some(closest)
}

/// "unknown key 'wieght' (known: clip, weight)"; from a long list it also names the closest one.
pub fn describe_unknown_name(what: &str, name: &str, known: &[impl AsRef<str>]) -> String {
    const EASY_TO_SCAN: usize = 12;
    let list = known
        .iter()
        .map(AsRef::as_ref)
        .collect::<Vec<_>>()
        .join(", ");
    let closest = if known.len() > EASY_TO_SCAN {
        find_closest_name(name, known.iter().map(AsRef::as_ref))
    } else {
        None
    };
    let hint = closest.map_or_else(String::new, |closest| {
        format!("; did you mean '{closest}'?")
    });
    format!(
        "unknown {what} '{name}' (known: {}){hint}",
        if list.is_empty() { "none" } else { &list }
    )
}

/// "hdr_scale" for both "HdrScale" and "HDRScale".
pub fn to_snake_case(name: &str) -> String {
    let bytes = name.as_bytes();
    let mut snake = String::with_capacity(name.len() + 8);
    for (index, letter) in name.char_indices() {
        if letter.is_ascii_uppercase() && index > 0 {
            let previous = bytes[index - 1];
            let next_is_lower = bytes.get(index + 1).is_some_and(u8::is_ascii_lowercase);
            if previous.is_ascii_lowercase()
                || previous.is_ascii_digit()
                || (previous.is_ascii_uppercase() && next_is_lower)
            {
                snake.push('_');
            }
        }
        snake.push(letter.to_ascii_lowercase());
    }
    snake
}

/// "leftupperarm2" for "Left_Upper-Arm 2".
pub fn to_lower_letters_and_digits(text: &str) -> String {
    text.chars()
        .filter(char::is_ascii_alphanumeric)
        .map(|letter| letter.to_ascii_lowercase())
        .collect()
}

/// In names that the engine gives its own files: save slots and imported assets.
pub fn is_file_name_character(letter: char) -> bool {
    matches!(letter, 'a'..='z' | '0'..='9' | '_' | '-')
}

/// Cuts between two characters, never inside one, and says that it did.
pub fn shorten(text: &str, max_bytes: usize) -> String {
    if text.len() <= max_bytes {
        text.to_owned()
    } else {
        format!("{} ...", &text[..text.floor_char_boundary(max_bytes)])
    }
}
