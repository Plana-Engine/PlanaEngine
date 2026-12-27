use log::{Level, LevelFilter};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::logging::{self, History, HistoryEntry};
use plana_core::names::describe_unknown_name;
use plana_core::reflect::{NamedEnum, Reflect};
use plana_core::{bail, json_object};

use crate::EditorCommands;
use crate::command::EditorCommand;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::query(
            "log_read",
            "Read the engine's recent log lines (newest kept: 2000). Default: warnings and errors only. Pass \
             AfterSequence = the LastSequence of your previous read to get only new lines; check this after changing \
             the game or rebuilding, since problems often show only in the log. A line logged inside a scheduled \
             system also has System (its name) and Tick (the simulation tick). Contains filters by text (Message, \
             Category or System); Category keeps one category (the module that logged: Render, Physics, the name of \
             the game ...). MinLevels in the reply is the lowest kept level: Default, and the categories with one of \
             their own (log_set_level changes it)",
            read,
        ),
        EditorCommand::control(
            "log_set_level",
            "Set the lowest log level the engine keeps, for one category (\"Physics\") or, without Category, for all. \
             Lines below it are never made, so log_read cannot show them. Every category starts at info; use debug on \
             one category while chasing a problem, then set it back to info. Live only (the person sets start values \
             with --log-level). log_read's MinLevels shows the current levels",
            set_level,
        ),
    ]
}

/// Every module of the engine that can log.
pub const ENGINE_CATEGORIES: &[&str] = &[
    "Agent",
    "Ai",
    "Anim",
    "Asset",
    "Audio",
    "Cli",
    "Cooker",
    "Core",
    "Editor",
    "Gameplay",
    "Landscape",
    "Launch",
    "Navigation",
    "Net",
    "Particles",
    "Physics",
    "Platform",
    "Render",
    "RenderExtract",
    "Rhi",
    "Runtime",
    "Ui",
    "Video",
    "Water",
    "Weather",
    "World",
];

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
#[named_enum(snake_case)]
enum KeptLevel {
    Debug,
    Info,
    #[default]
    Warn,
    Error,
}

impl From<KeptLevel> for Level {
    fn from(level: KeptLevel) -> Self {
        match level {
            KeptLevel::Debug => Self::Debug,
            KeptLevel::Info => Self::Info,
            KeptLevel::Warn => Self::Warn,
            KeptLevel::Error => Self::Error,
        }
    }
}

#[derive(Clone, Debug, Reflect)]
struct Read {
    /// Only lines after this one: LastSequence of the last answer
    after_sequence: u64,
    /// Most lines to return
    #[field(default = 50, range(1.0, 500.0))]
    limit: u32,
    /// This level and worse
    min_level: KeptLevel,
    /// Only lines with this text, its category or system included
    contains: String,
    /// Left out: every category
    category: Option<String>,
}

fn read(commands: &EditorCommands, params: Read) -> Result<Json> {
    let category = params.category.as_deref();
    check_category(commands, category)?;
    let history = commands.history();
    let mut found = history.read(params.after_sequence, params.min_level.into(), usize::MAX);
    found.entries.retain(|line| {
        category.is_none_or(|wanted| line.category == wanted)
            && [line.text.as_str(), line.context.system, &line.category]
                .iter()
                .any(|text| text.contains(&params.contains))
    });
    let omitted = found.entries.len().saturating_sub(params.limit as usize);
    let lines: Vec<_> = found.entries[omitted..].iter().map(line_to_json).collect();
    let since = |level| history.count_after(params.after_sequence, level);
    Ok(json_object! {
        "Lines": lines,
        "LastSequence": found.last_sequence,
        "Omitted": omitted,
        "Dropped": found.evicted,
        "WarningsSince": since(Level::Warn),
        "ErrorsSince": since(Level::Error),
        "MinLevels": min_levels(),
    })
}

#[derive(Clone, Debug, Reflect)]
struct SetLevel {
    /// The lowest level kept
    #[field(required)]
    level: KeptLevel,
    /// Left out: every category
    category: Option<String>,
}

fn set_level(commands: &mut EditorCommands, params: SetLevel) -> Result<Json> {
    let level = Level::from(params.level).to_level_filter();
    let category = params.category.as_deref();
    check_category(commands, category)?;
    match category {
        Some(category) => logging::set_category_level(category, level),
        None => logging::set_level(level),
    }
    Ok(json_object! { "MinLevels": min_levels() })
}

/// The engine, the game and the libraries that already logged something.
fn check_category(commands: &EditorCommands, category: Option<&str>) -> Result<()> {
    let Some(category) = category else {
        return Ok(());
    };
    let logged = commands.history().read(0, Level::Trace, usize::MAX).entries;
    let mut known: Vec<&str> = ENGINE_CATEGORIES.to_vec();
    known.extend(commands.runtime().game_name());
    known.extend(logged.iter().map(|line| line.category.as_str()));
    known.sort_unstable();
    known.dedup();
    if !known.contains(&category) {
        bail!(
            "{}",
            describe_unknown_name("log category", category, &known)
        );
    }
    Ok(())
}

fn min_levels() -> Json {
    let text = |level: LevelFilter| level.as_str().to_ascii_lowercase();
    let (default, of_categories) = logging::levels();
    let mut levels = json_object! { "Default": text(default) };
    for (category, level) in of_categories {
        levels.set(&category, text(level));
    }
    levels
}

fn line_to_json(entry: &HistoryEntry) -> Json {
    let mut line = json_object! {
        "Sequence": entry.sequence,
        "Level": entry.level.as_str(),
        "Category": &entry.category,
        "Message": &entry.text,
    };
    if !entry.source.is_empty() {
        line.set("Source", &entry.source);
    }
    if !entry.context.system.is_empty() {
        line.set("System", entry.context.system);
        line.set("Tick", entry.context.tick);
    }
    line
}

/// The warnings and errors logged since a client last heard of some.
pub struct NewProblems {
    pub lines: Vec<Json>,
    pub omitted: usize,
    pub last_sequence: u64,
}

pub fn new_problems(history: &History, after: u64) -> NewProblems {
    const MAX_LINES: usize = 5;
    let new = history.read(after, Level::Warn, MAX_LINES);
    NewProblems {
        lines: new.entries.iter().map(line_to_json).collect(),
        omitted: new.over_limit,
        last_sequence: new.last_sequence,
    }
}
