//! A `.playtest.json` file: the steps to play, what must never be true meanwhile, and the goal.

use std::fmt;

use plana_core::NamedEnum;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::Vec3;
use plana_core::math::WorldPosition;
use plana_core::names::describe_unknown_name;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::{FieldFilter, read_whole};

use crate::command::{CommandKind, EditorCommand};
use crate::commands::SimulatedInput;

pub const PLAYTEST_SUFFIX: &str = ".playtest.json";
const SCHEMA_VERSION: u32 = 1;
const COMPARES: [&str; 4] = ["equals", "not_equals", "at_least", "at_most"];

pub struct Scenario {
    pub title: String,
    /// `None` plays the scene that is open.
    pub scene: Option<String>,
    pub fail_if: Vec<Check>,
    pub steps: Vec<Step>,
    pub goal: Vec<Check>,
}

pub struct Step {
    pub label: Option<String>,
    pub action: Action,
}

pub enum Action {
    Step {
        duration_sec: f64,
        held: HeldInput,
    },
    MoveTo {
        target: Target,
        held: HeldInput,
        within_m: f32,
        max_sec: f64,
    },
    LookAt(Target),
    WaitUntil {
        check: Check,
        held: HeldInput,
        max_sec: f64,
    },
    Check(Check),
    Call {
        tool: String,
        params: Json,
        /// A JSON Pointer to what the report shows of the answer.
        path: Option<String>,
    },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
enum ActionName {
    Step,
    MoveTo,
    LookAt,
    WaitUntil,
    Check,
    Call,
}

impl Action {
    /// As the file writes it.
    pub fn name(&self) -> &'static str {
        match self {
            Self::Step { .. } => "Step",
            Self::MoveTo { .. } => "MoveTo",
            Self::LookAt(_) => "LookAt",
            Self::WaitUntil { .. } => "WaitUntil",
            Self::Check(_) => "Check",
            Self::Call { .. } => "Call",
        }
    }
}

/// What the player holds while a step runs.
pub struct HeldInput {
    /// As one entry of sim_step's Inputs.
    pub input: Json,
    /// The actions that are pressed anew all the time.
    pub press_repeatedly: Vec<String>,
}

impl HeldInput {
    /// The input of a frame in which the repeated actions are pressed.
    pub fn first_frame(&self) -> Json {
        let mut frame = self.input.clone();
        if !self.press_repeatedly.is_empty() {
            let held = frame["actions"].elements().iter().cloned();
            let pressed = self
                .press_repeatedly
                .iter()
                .map(|action| Json::from(action.as_str()));
            let actions: Vec<Json> = held.chain(pressed).collect();
            frame.set("actions", actions);
        }
        frame
    }
}

pub enum Target {
    Position(WorldPosition),
    /// By name.
    Entity(String),
}

pub enum Compare {
    Equals(Json),
    NotEquals(Json),
    AtLeast(f64),
    AtMost(f64),
}

impl Compare {
    pub fn name(&self) -> &'static str {
        match self {
            Self::Equals(_) => "equals",
            Self::NotEquals(_) => "not_equals",
            Self::AtLeast(_) => "at_least",
            Self::AtMost(_) => "at_most",
        }
    }
    pub fn value(&self) -> Json {
        match self {
            Self::Equals(value) | Self::NotEquals(value) => value.clone(),
            Self::AtLeast(limit) | Self::AtMost(limit) => Json::from(*limit),
        }
    }
}

/// Compares one value in the answer of a query command.
pub struct Check {
    pub tool: String,
    pub params: Json,
    /// A JSON Pointer; empty is the whole answer.
    pub path: String,
    pub compare: Compare,
}

impl fmt::Display for Check {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{} {}", self.tool, self.path)
    }
}

impl Check {
    /// What the check looks at: a list or an object that is compared with a limit counts as how many it has.
    pub fn find_actual(&self, answer: &Json) -> Option<Json> {
        let found = find_at_pointer(answer, &self.path)?;
        let is_limit = matches!(self.compare, Compare::AtLeast(_) | Compare::AtMost(_));
        Some(match found {
            Json::Array(elements) if is_limit => Json::from(elements.len()),
            Json::Object(members) if is_limit => Json::from(members.len()),
            other => other.clone(),
        })
    }

    pub fn is_met(&self, actual: &Json) -> bool {
        match &self.compare {
            Compare::Equals(value) => actual == value,
            Compare::NotEquals(value) => actual != value,
            Compare::AtLeast(limit) => actual.as_f64().is_some_and(|number| number >= *limit),
            Compare::AtMost(limit) => actual.as_f64().is_some_and(|number| number <= *limit),
        }
    }
}

pub fn find_at_pointer<'a>(root: &'a Json, pointer: &str) -> Option<&'a Json> {
    let mut at = root;
    for name in pointer.split('/').skip(1) {
        let name = name.replace("~1", "/").replace("~0", "~");
        at = match at {
            Json::Array(elements) => elements.get(name.parse::<usize>().ok()?)?,
            _ => at.get(&name)?,
        };
    }
    Some(at)
}

fn read_params(reader: &JsonObjectReader, command: &EditorCommand) -> Result<Json> {
    let params = reader.find("params").cloned().unwrap_or_else(Json::object);
    command
        .check_params(&params)
        .map_err(|error| reader.error("params", error))?;
    Ok(params)
}

fn read_pointer(reader: &JsonObjectReader) -> Result<Option<String>> {
    let path: Option<String> = reader.get("path")?;
    if (path.as_ref()).is_some_and(|path| !path.is_empty() && !path.starts_with('/')) {
        let message =
            "must be a JSON Pointer starting with '/' (\"/game_state\", \"/entities/0/name\")";
        return Err(reader.error("path", message));
    }
    Ok(path)
}

fn read_compare(reader: &JsonObjectReader) -> Result<Compare> {
    let mut given = COMPARES.iter().filter(|key| reader.has(key));
    let (Some(&key), None) = (given.next(), given.next()) else {
        let message = "a check needs exactly one of equals, not_equals, at_least, at_most";
        return Err(reader.error("equals", message));
    };
    let value = reader.find(key).cloned().unwrap_or_default();
    match key {
        "equals" => Ok(Compare::Equals(value)),
        "not_equals" => Ok(Compare::NotEquals(value)),
        "at_least" => reader.required(key).map(Compare::AtLeast),
        _ => reader.required(key).map(Compare::AtMost),
    }
}

fn read_tool<'a>(
    reader: &JsonObjectReader,
    commands: &'a [EditorCommand],
) -> Result<&'a EditorCommand> {
    let tool: String = reader.required("tool")?;
    let available = commands.iter().filter(|command| !command.for_editor_only);
    if let Some(command) = available.clone().find(|command| command.name == tool) {
        return Ok(command);
    }
    let names: Vec<_> = available.map(|command| command.name).collect();
    Err(reader.error("tool", describe_unknown_name("tool", &tool, &names)))
}

fn read_check(reader: &JsonObjectReader, commands: &[EditorCommand]) -> Result<Check> {
    let command = read_tool(reader, commands)?;
    if command.kind != CommandKind::Query {
        let message = format!("'{}' is not a query tool; a check only reads", command.name);
        return Err(reader.error("tool", message));
    }
    Ok(Check {
        tool: command.name.to_owned(),
        params: read_params(reader, command)?,
        path: read_pointer(reader)?.unwrap_or_default(),
        compare: read_compare(reader)?,
    })
}

fn read_held_input(reader: &JsonObjectReader) -> Result<HeldInput> {
    let input = reader.find("input").cloned().unwrap_or_else(Json::object);
    if !input.is_object() || input.contains("repeat") {
        let message = "must be one sim_step inputs[] object without 'repeat' (the step sets it)";
        return Err(reader.error("input", message));
    }
    read_whole::<SimulatedInput>(&input, FieldFilter::All)
        .map_err(|error| reader.error("input", error))?;
    Ok(HeldInput {
        input,
        press_repeatedly: reader.get_or_default("press_repeatedly")?,
    })
}

fn read_target(reader: &JsonObjectReader) -> Result<Target> {
    let position: Option<Vec3> = reader.get("position")?;
    let entity: Option<String> = reader.get("entity")?;
    match (position, entity.filter(|name| !name.is_empty())) {
        (Some(position), None) => Ok(Target::Position(
            WorldPosition::default().translated(position),
        )),
        (None, Some(name)) => Ok(Target::Entity(name)),
        _ => Err(reader.error(
            "position",
            "give either position [x, y, z] or entity (a name)",
        )),
    }
}

fn read_positive(reader: &JsonObjectReader, key: &str, default: f64) -> Result<f64> {
    let value = reader.get_or(key, default)?;
    if value <= 0.0 {
        return Err(reader.error(key, "must be positive"));
    }
    Ok(value)
}

fn read_step(reader: &JsonObjectReader, commands: &[EditorCommand]) -> Result<Step> {
    const LONGEST_WAIT_SEC: f64 = 30.0;
    let name: ActionName = reader.required("do")?;
    let label = reader.get("label")?;
    let read_condition = || {
        let check = reader.object("check", |check| read_check(check, commands))?;
        check.ok_or_else(|| reader.error("check", "is required"))
    };
    let action = match name {
        ActionName::Step => {
            let duration_sec: f64 = reader.required("duration_sec")?;
            if duration_sec < 0.0 {
                return Err(reader.error("duration_sec", "must not be negative"));
            }
            Action::Step {
                duration_sec,
                held: read_held_input(reader)?,
            }
        }
        ActionName::MoveTo => Action::MoveTo {
            target: read_target(reader)?,
            held: read_held_input(reader)?,
            within_m: read_positive(reader, "within_m", 0.3)? as f32,
            max_sec: read_positive(reader, "max_sec", LONGEST_WAIT_SEC)?,
        },
        ActionName::LookAt => Action::LookAt(read_target(reader)?),
        ActionName::WaitUntil => Action::WaitUntil {
            check: read_condition()?,
            held: read_held_input(reader)?,
            max_sec: read_positive(reader, "max_sec", LONGEST_WAIT_SEC)?,
        },
        ActionName::Check => Action::Check(read_condition()?),
        ActionName::Call => {
            let command = read_tool(reader, commands)?;
            if command.name == "playtest_run" {
                return Err(reader.error("tool", "a scenario cannot run another scenario"));
            }
            if command.name == "sim_step" {
                return Err(reader.error(
                    "tool",
                    "use Step to advance time so every tick is checked and counted",
                ));
            }
            Action::Call {
                tool: command.name.to_owned(),
                params: read_params(reader, command)?,
                path: read_pointer(reader)?,
            }
        }
    };
    Ok(Step { label, action })
}

impl Scenario {
    /// `commands` are those that the checks may name.
    pub fn parse(root: &Json, path: &str, commands: &[EditorCommand]) -> Result<Self> {
        let scenario = read_object(root, path, |reader| {
            let version: u32 = reader.required("schema_version")?;
            if version != SCHEMA_VERSION {
                let message = format!("{version} is not {SCHEMA_VERSION}");
                return Err(reader.error("schema_version", message));
            }
            let scene: Option<String> = reader.get("scene")?;
            Ok(Self {
                title: reader.required("title")?,
                scene: scene.filter(|scene| !scene.is_empty()),
                fail_if: reader.array("fail_if", |check| read_check(check, commands))?,
                steps: reader.array("steps", |step| read_step(step, commands))?,
                goal: reader.array("goal", |check| read_check(check, commands))?,
            })
        })?;
        if scenario.steps.is_empty() || scenario.goal.is_empty() {
            bail!("{path}: needs steps and a goal");
        }
        Ok(scenario)
    }
}
