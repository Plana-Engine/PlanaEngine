//! The AI agents that the chat can start.

use std::path::{Path, PathBuf};
use std::process::Command;

use plana_core::bail;
use plana_core::error::{ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_platform::disk::{path_text, read_json_file};
use plana_platform::process::find_executable_on_path;

#[derive(Clone, Debug, Default, PartialEq)]
pub struct AiAgent {
    pub id: String,
    pub display_name: String,
    /// Looked for on PATH, in this order: a program and its arguments.
    pub commands: Vec<Vec<String>>,
    /// Its name in the registry of the Agent Client Protocol, from which `AgentInstaller` downloads it when none of
    /// `commands` is there.
    pub registry_id: Option<String>,
    /// The first of these that the agent has is chosen for a new conversation.
    pub preferred_mode_ids: Vec<String>,
    /// The ways to sign in that the chat offers, of those the agent has. Empty: all of them.
    pub sign_in_method_ids: Vec<String>,
    /// Told when the agent does not start.
    pub setup_hint: Option<String>,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct AgentProgram {
    pub path: PathBuf,
    pub arguments: Vec<String>,
}

impl AgentProgram {
    pub fn command(&self, folder: &Path) -> Command {
        let mut command = Command::new(&self.path);
        command.args(&self.arguments).current_dir(folder);
        command
    }
}

impl AiAgent {
    pub fn find_on_path(&self) -> Option<AgentProgram> {
        self.commands.iter().find_map(|command| {
            let (name, arguments) = command.split_first()?;
            Some(AgentProgram {
                path: find_executable_on_path(name)?,
                arguments: arguments.to_vec(),
            })
        })
    }

    fn from_json(entry: &Json) -> Result<Self> {
        let text = |key: &str| {
            let text = entry[key].as_str().filter(|text| !text.is_empty());
            text.map(str::to_owned)
        };
        let commands = entry["commands"]
            .elements()
            .iter()
            .map(|command| -> Vec<_> { command.texts().map(str::to_owned).collect() });
        let commands: Vec<_> = commands.filter(|command| !command.is_empty()).collect();
        let Some(id) = text("id").filter(|_| !commands.is_empty()) else {
            bail!(r#"every agent needs an "id" and at least one command in "commands""#);
        };
        Ok(Self {
            display_name: text("display_name").unwrap_or_else(|| id.clone()),
            id,
            commands,
            registry_id: text("registry_id"),
            preferred_mode_ids: entry["preferred_mode_ids"]
                .texts()
                .map(str::to_owned)
                .collect(),
            sign_in_method_ids: Vec::new(),
            setup_hint: text("setup_hint"),
        })
    }
}

pub fn builtin_agents() -> Vec<AiAgent> {
    let owned = |texts: &[&str]| texts.iter().map(|&text| text.to_owned()).collect();
    let agent =
        |id: &str, name: &str, command: &[&str], modes: &[&str], sign_ins: &[&str]| AiAgent {
            id: id.to_owned(),
            display_name: name.to_owned(),
            commands: vec![owned(command)],
            registry_id: Some(format!("{id}-acp")),
            preferred_mode_ids: owned(modes),
            sign_in_method_ids: owned(sign_ins),
            setup_hint: None,
        };
    vec![
        agent(
            "claude",
            "Claude Code",
            &["claude-agent-acp"],
            &["auto", "acceptEdits"],
            &["claude-ai-login", "console-login"],
        ),
        agent(
            "codex",
            "Codex",
            &["codex-acp"],
            // Shown as "Auto review".
            &["agent"],
            &["chat-gpt"],
        ),
        agent(
            "antigravity",
            "Google Antigravity",
            &["antigravity", "acp", "--process-per-session"],
            &["auto"],
            &["oauth-personal"],
        ),
    ]
}

/// The built-in agents with those of an `agents.json`, which need not exist: one of the same id takes the place of the
/// built-in one.
pub fn load_agents(file: &Path) -> Result<Vec<AiAgent>> {
    let mut agents = builtin_agents();
    let root = match read_json_file(file) {
        Ok(root) => root,
        Err(error) if error.code == ErrorCode::NotFound => return Ok(agents),
        Err(error) => return Err(error),
    };
    let name = format!("'{}'", path_text(file));
    if !root["agents"].is_array() {
        bail!(r#"{name} needs an "agents" array"#);
    }
    for entry in root["agents"].elements() {
        let agent = AiAgent::from_json(entry).context(&name)?;
        match agents.iter_mut().find(|known| known.id == agent.id) {
            Some(known) => *known = agent,
            None => agents.push(agent),
        }
    }
    Ok(agents)
}
