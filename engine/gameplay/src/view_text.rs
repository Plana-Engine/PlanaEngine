//! What the functions that make ViewModels turn values into. A conversion that a second screen needs belongs here.

/// "80.0%" for 0.8: a text and a length of a `Node`.
pub fn percent(ratio: f32) -> String {
    format!("{:.1}%", 100.0 * ratio)
}

/// "80" for 0.8, where the screen draws the sign itself.
pub fn percent_number(ratio: f32) -> String {
    format!("{:.0}", 100.0 * ratio)
}

/// "12.5px": a length of a `Node`.
pub fn pixels(length: f32) -> String {
    format!("{length:.1}px")
}

/// "12,480"
pub fn with_commas(number: u32) -> String {
    let mut text = number.to_string();
    let mut end = text.len();
    while end > 3 {
        end -= 3;
        text.insert(end, ',');
    }
    text
}
