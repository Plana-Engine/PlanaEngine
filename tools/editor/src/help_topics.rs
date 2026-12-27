//! The engine help: a Markdown file for each language, as topics of plain lines.

use crate::keymap::Keymap;
use crate::shortcuts::find_shortcut;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HelpShape {
    Text,
    Heading,
    Bullet,
}

#[derive(Clone, Debug, PartialEq)]
pub struct HelpLine {
    pub shape: HelpShape,
    pub text: String,
}

#[derive(Clone, Debug, PartialEq)]
pub struct HelpTopic {
    pub title: String,
    pub lines: Vec<HelpLine>,
}

pub fn help_file(language: &str) -> String {
    format!("engine://editor/ui/help_{language}.md")
}

/// "# " starts a topic, "## " is a heading and "- " a bullet; other lines go on with the one before.
pub fn parse_help(markdown: &str) -> Vec<HelpTopic> {
    let mut topics: Vec<HelpTopic> = Vec::new();
    let mut continues = false;
    for line in markdown.lines() {
        let line = line.trim().replace('`', "");
        if let Some(title) = line.strip_prefix("# ") {
            topics.push(HelpTopic {
                title: title.to_owned(),
                lines: Vec::new(),
            });
            continues = false;
            continue;
        }
        let Some(topic) = topics.last_mut().filter(|_| !line.is_empty()) else {
            continues = false;
            continue;
        };
        let (shape, text) = if let Some(heading) = line.strip_prefix("## ") {
            (HelpShape::Heading, heading)
        } else if let Some(bullet) = line.strip_prefix("- ") {
            (HelpShape::Bullet, bullet)
        } else if let Some(before) = topic.lines.last_mut().filter(|_| continues) {
            before.text.push(' ');
            before.text.push_str(&line);
            continue;
        } else {
            (HelpShape::Text, line.as_str())
        };
        continues = shape != HelpShape::Heading;
        topic.lines.push(HelpLine {
            shape,
            text: text.to_owned(),
        });
    }
    topics
}

/// Puts the person's keys in the places that say `{keys:name of a shortcut}`.
pub fn fill_help_keys(text: &str, keys: &Keymap, no_key: &str) -> String {
    const OPENING: &str = "{keys:";
    let mut filled = String::new();
    let mut rest = text;
    while let Some((before, after)) = rest.split_once(OPENING) {
        let Some((name, after)) = after.split_once('}') else {
            break;
        };
        filled.push_str(before);
        match find_shortcut(name).map(|row| keys.chord(row)) {
            Some(Some(chord)) => filled.push_str(&chord.to_string()),
            Some(None) => filled.push_str(no_key),
            None => filled.push_str(name),
        }
        rest = after;
    }
    filled + rest
}
