//! Which string a text shows, in which language.

use std::cell::RefCell;
use std::collections::BTreeSet;

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::string_id::StringId;
use plana_platform::files::Files;

use crate::resources::{UiLocale, UiStringTable, UiStrings};
use crate::ui_world::UiPurpose;
use crate::values::UiTextArgs;

pub const EDITOR_STRING_TABLE_FOLDER: &str = "engine://editor/localization/";

/// Problems that show again every frame are logged once.
#[derive(Default)]
pub(crate) struct ReportedOnce(RefCell<BTreeSet<(String, &'static str)>>);

impl ReportedOnce {
    /// Whether it is the first time.
    pub fn note(&self, scope: &str, name: StringId) -> bool {
        self.0.borrow_mut().insert((scope.to_owned(), name.text()))
    }
}

enum PatternPart<'a> {
    Text(&'a str),
    Arg(&'a str),
}

fn pattern_parts(mut pattern: &str) -> impl Iterator<Item = PatternPart<'_>> {
    std::iter::from_fn(move || {
        if pattern.is_empty() {
            return None;
        }
        let open = pattern.find('{');
        let close = open.and_then(|open| Some(open + pattern[open..].find('}')?));
        let (part, rest) = match (open, close) {
            (Some(0), Some(close)) => (PatternPart::Arg(&pattern[1..close]), &pattern[close + 1..]),
            (Some(open), Some(_)) => (PatternPart::Text(&pattern[..open]), &pattern[open..]),
            _ => (PatternPart::Text(pattern), ""),
        };
        pattern = rest;
        Some(part)
    })
}

/// The names of the {arguments} a string has.
pub(crate) fn find_text_args(pattern: &str) -> BTreeSet<&str> {
    pattern_parts(pattern)
        .filter_map(|part| match part {
            PatternPart::Arg(name) => Some(name),
            PatternPart::Text(_) => None,
        })
        .collect()
}

fn substitute_args(pattern: &str, args: &UiTextArgs) -> String {
    let mut text = String::with_capacity(pattern.len());
    for part in pattern_parts(pattern) {
        match part {
            PatternPart::Text(plain) => text.push_str(plain),
            PatternPart::Arg(name) => match args.0.get(name) {
                Some(value) => text.push_str(&UiTextArgs::format_value(value)),
                None => text.extend(["{", name, "}"]),
            },
        }
    }
    text
}

/// Longer, as translations are, and in brackets, so that a text that is cut or not translated shows.
fn pseudo_localize(text: &str) -> String {
    let characters = text.chars().count();
    let target = (characters * 14).div_ceil(10);
    let padding = "~".repeat(target.saturating_sub(characters + 2));
    format!("[{text}{padding}]")
}

fn find_pattern<'a>(
    key: StringId,
    table: &'a UiStringTable,
    locale: &UiLocale,
    reported: &ReportedOnce,
) -> Option<&'a str> {
    if let Some(found) = table.strings.get(&key) {
        return Some(found);
    }
    let UiLocale {
        language,
        default_language,
        ..
    } = locale;
    if let Some(found) = table.fallback_strings.get(&key) {
        if reported.note(language, key) {
            log::warn!(
                "Text key '{}' has no '{language}' string; showing the default language's ('{default_language}')",
                key.text()
            );
        }
        return Some(found);
    }
    if !language.is_empty() && reported.note(default_language, key) {
        log::error!(
            "Text key '{}' has no string in the default language '{default_language}'; add it to its localization table",
            key.text()
        );
    }
    None
}

pub(crate) fn localized_text(
    key: StringId,
    args: &UiTextArgs,
    table: &UiStringTable,
    locale: &UiLocale,
    reported: &ReportedOnce,
) -> String {
    if key.is_empty() {
        return String::new();
    }
    let text = match find_pattern(key, table, locale, reported) {
        Some(pattern) => substitute_args(pattern, args),
        None => key.text().to_owned(),
    };
    if locale.pseudo_localized {
        pseudo_localize(&text)
    } else {
        text
    }
}

/// The files a language's texts are read from, there or not.
pub fn list_string_tables(purpose: UiPurpose, language: &str) -> Vec<String> {
    match purpose {
        UiPurpose::Editor => vec![format!("{EDITOR_STRING_TABLE_FOLDER}{language}.json")],
        UiPurpose::Runtime => vec![
            format!("engine://localization/engine_{language}.json"),
            format!("game://localization/{language}.json"),
        ],
    }
}

pub(crate) fn read_language(
    files: &dyn Files,
    purpose: UiPurpose,
    language: &str,
) -> Result<UiStrings> {
    let mut strings = UiStrings::default();
    let paths = list_string_tables(purpose, language);
    let mut has_table = false;
    for path in &paths {
        let table = files.read_json(path);
        if table
            .as_ref()
            .is_err_and(|error| error.code == ErrorCode::NotFound)
        {
            continue;
        }
        has_table = true;
        let read = table.and_then(|table| UiStringTable::read_strings(&table));
        strings.extend(read.context(format!("string table '{path}'"))?);
    }
    if has_table {
        return Ok(strings);
    }
    let missing = paths.join(", ");
    Err(Error::new(
        ErrorCode::NotFound,
        format!("language '{language}' has no string table (looked for {missing})"),
    ))
}

pub(crate) fn check_language_code(code: &str) -> Result<()> {
    let is_allowed = |byte: u8| byte.is_ascii_lowercase() || byte.is_ascii_digit() || byte == b'-';
    if (1..=16).contains(&code.len()) && code.bytes().all(is_allowed) {
        return Ok(());
    }
    bail!(r#"'{code}' is not a language code: lowercase letters, digits and '-', such as "ko""#)
}

/// Fails for a string that has other {arguments} than the same string of the default language.
pub(crate) fn check_same_args(strings: &UiStrings, defaults: &UiStrings) -> Result<()> {
    for (key, string) in strings {
        if let Some(default) = defaults.get(key)
            && find_text_args(string) != find_text_args(default)
        {
            let key = key.text();
            bail!(
                r#"'{key}' ("{string}") has other {{arguments}} than the default language's string ("{default}")"#
            );
        }
    }
    Ok(())
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UiLanguageSource {
    Chosen,
    Os,
    Default,
}

/// Picks the language that a game starts in: the one the player chose, or else the first one of the OS that the game
/// has.
pub fn pick_start_language<'a>(
    chosen: Option<&'a str>,
    os_languages: &'a [String],
    supported: &[String],
    default_language: &'a str,
) -> (&'a str, UiLanguageSource) {
    let is_supported = |language: &&str| supported.iter().any(|other| other == language);
    if let Some(chosen) = chosen.filter(is_supported) {
        return (chosen, UiLanguageSource::Chosen);
    }
    let of_os = os_languages.iter().find_map(|language| {
        let main_part = language.split('-').next()?;
        [language.as_str(), main_part]
            .into_iter()
            .find(is_supported)
    });
    match of_os {
        Some(language) => (language, UiLanguageSource::Os),
        None => (default_language, UiLanguageSource::Default),
    }
}
