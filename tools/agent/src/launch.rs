//! Agents on the command line of a program.

use std::io::stdout;
use std::path::PathBuf;

use clap::Args;
use log::warn;
use plana_core::error::{Error, Result};
use plana_platform::platform::PlatformMode;
use plana_runtime::runtime::FrameEnd;

use crate::EditorCommands;
use crate::json_rpc::run_requests;
use crate::mcp::serve_stdio;
use crate::server::{AgentServer, AgentServerConfig};

const AGENTS: &str = "Agent control: JSON-RPC and MCP";

#[derive(Args, Clone, Debug, Default)]
pub struct AgentOptions {
    /// Serve agent JSON-RPC on 127.0.0.1:<PORT> (0 = any free port, as a window does by itself). Without a window and
    /// --frames it runs until engine_quit, and the game moves only when sim_step asks
    #[arg(long, value_name = "PORT", help_heading = AGENTS)]
    pub agent_port: Option<u16>,
    /// Run one JSON-RPC request, whose method is the name of a command, and print its response (repeatable; the run ends
    /// at the first that fails). '{"id": 1, "method": "tools/list"}' lists the commands with their parameters
    #[arg(long, value_name = "JSON", help_heading = AGENTS)]
    pub rpc: Vec<String>,
    /// Run the JSON-RPC requests of a file, one per line ('#' lines skipped). It stops after the first request that
    /// fails, and the rest does not run
    #[arg(long, value_name = "FILE", help_heading = AGENTS)]
    pub rpc_file: Option<PathBuf>,
    /// Serve the Model Context Protocol over stdio
    #[arg(long, help_heading = AGENTS)]
    pub mcp: bool,
}

/// How the engine goes on once the requests of the command line are answered.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FrameRun {
    Count(u64),
    UntilQuit,
    /// Only commands move the game.
    OnRequest,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RunEnd {
    Done,
    /// A request failed, or its result says `"passed": false`.
    RequestFailed,
}

impl AgentOptions {
    /// The caller plays the same game each time, and no person does.
    pub fn takes_requests(&self) -> bool {
        self.mcp || !self.rpc.is_empty() || self.rpc_file.is_some()
    }
    /// The engine needs neither a window nor frames of its own.
    pub fn runs_on_request(&self) -> bool {
        self.takes_requests() || self.agent_port.is_some()
    }

    /// Those of `--rpc`, then those of `--rpc-file`.
    pub fn read_requests(&self) -> Result<Vec<String>> {
        let mut requests = self.rpc.clone();
        if let Some(path) = &self.rpc_file {
            let text = std::fs::read_to_string(path).map_err(|error| {
                let message = format!("--rpc-file {}: {error}", path.display());
                Error::not_found(message)
            })?;
            let lines = text.lines().map(str::trim);
            let lines = lines.filter(|line| !line.is_empty() && !line.starts_with('#'));
            requests.extend(lines.map(str::to_owned));
        }
        Ok(requests)
    }

    /// `None` when agents do not come in through a socket. A window that nobody asked to serve agents opens without it.
    pub fn start_server(
        &self,
        commands: &mut EditorCommands,
        mode: PlatformMode,
    ) -> Result<Option<AgentServer>> {
        let in_window = (mode == PlatformMode::Window).then_some(0);
        let Some(port) = self.agent_port.or(in_window) else {
            return Ok(None);
        };
        let config = AgentServerConfig {
            port,
            ..AgentServerConfig::default()
        };
        match AgentServer::start(commands, config) {
            Ok(server) => Ok(Some(server)),
            Err(error) if self.agent_port.is_none() => {
                warn!("Agents cannot reach this engine: {error}");
                Ok(None)
            }
            Err(error) => Err(error),
        }
    }

    /// Answers `requests`, then serves or plays until the run is over.
    pub fn run(
        &self,
        commands: &mut EditorCommands,
        requests: &[String],
        frames: FrameRun,
    ) -> Result<RunEnd> {
        if !run_requests(commands, requests, &mut stdout())? {
            return Ok(RunEnd::RequestFailed);
        }
        if self.mcp {
            serve_stdio(commands)?;
            return Ok(RunEnd::Done);
        }
        let played = match frames {
            FrameRun::Count(count) => play(commands, count),
            FrameRun::UntilQuit if requests.is_empty() => commands.run(),
            FrameRun::OnRequest if self.agent_port.is_some() => {
                commands.serve_until_quit();
                Ok(())
            }
            FrameRun::UntilQuit | FrameRun::OnRequest => Ok(()),
        };
        if played.is_err() {
            commands.leave_unsaved_edits_for_next_run();
        }
        played.map(|()| RunEnd::Done)
    }
}

fn play(commands: &mut EditorCommands, count: u64) -> Result<()> {
    for _ in 0..count {
        if commands.step_frame()? == FrameEnd::Quit {
            break;
        }
    }
    Ok(())
}
