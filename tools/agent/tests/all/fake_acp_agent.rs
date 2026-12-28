//! Stands in for an AI agent that speaks the Agent Client Protocol, so that the chat is tested without any AI account.
//!
//! Options:
//!   --require-login        opens no conversation until `authenticate` with "fake-login"
//!   --account-file <path>  opens a conversation without an account, but says "unauthenticated" until the file exists;
//!                          signing in is this same command with --sign-in added, which writes the file
//!   --no-load              cannot continue a conversation
//!   --fail-load            continuing one fails, as without a network
//!   --no-http-mcp          takes no MCP server over HTTP
//!   --no-pictures          takes no picture in a prompt
//!   --system-prompt        takes the client's instructions as a system prompt
//!
//! A prompt with a line that begins with one of these gets that answer, any other an echo with one tool call:
//!   "please exit"  ends with code 3
//!   "sign out"     loses its account
//!   "wait"         none until it is cancelled
//!   "ask"          a permission question, then the choice
//!   "fail"         an error
//!   "do it in steps"  two tool calls with words between them
//!   "show setup"   the folder and MCP servers it was given

use std::io::{BufRead as _, Write as _};
use std::path::PathBuf;
use std::process::ExitCode;

use plana_core::json::Json;
use plana_core::json_object;

#[derive(Default)]
struct FakeAgent {
    needs_login: bool,
    account_file: Option<PathBuf>,
    cannot_load: bool,
    fails_load: bool,
    refuses_http_mcp: bool,
    refuses_pictures: bool,
    takes_system_prompt: bool,
    setup: Json,
    /// The prompt that is still to be answered.
    open_prompt: Option<Json>,
}

fn main() -> ExitCode {
    let mut agent = FakeAgent::default();
    let mut signs_in = false;
    let mut arguments = std::env::args().skip(1);
    while let Some(argument) = arguments.next() {
        match argument.as_str() {
            "--require-login" => agent.needs_login = true,
            "--account-file" => agent.account_file = arguments.next().map(PathBuf::from),
            "--no-load" => agent.cannot_load = true,
            "--fail-load" => agent.fails_load = true,
            "--no-http-mcp" => agent.refuses_http_mcp = true,
            "--no-pictures" => agent.refuses_pictures = true,
            "--system-prompt" => agent.takes_system_prompt = true,
            "--sign-in" => signs_in = true,
            unknown => panic!("{unknown} is no option"),
        }
    }
    if signs_in {
        let written = std::fs::write(agent.account_file.unwrap(), "signed in");
        return ExitCode::from(u8::from(written.is_err()));
    }
    eprintln!("fake agent: ready");
    for line in std::io::stdin().lock().lines() {
        let message = Json::parse(line.unwrap().as_bytes()).unwrap();
        if let Some(code) = agent.take(&message) {
            return code;
        }
    }
    ExitCode::SUCCESS
}

fn emit(mut message: Json) {
    message.set("jsonrpc", "2.0");
    println!("{}", message.to_compact_text());
    std::io::stdout().flush().unwrap();
}
fn respond(id: &Json, result: Json) {
    emit(json_object! {"id": id.clone(), "result": result});
}
fn fail(id: &Json, code: i32, message: &str, details: &str) {
    let data = json_object! {"details": details};
    let error = json_object! {"code": code, "message": message, "data": data};
    emit(json_object! {"id": id.clone(), "error": error});
}
fn end_turn(id: &Json, reason: &str) {
    respond(id, json_object! {"stopReason": reason});
}
fn update(kind: &str, mut update: Json) {
    update.set("sessionUpdate", kind);
    let params = json_object! {"sessionId": "fake-session-1", "update": update};
    emit(json_object! {"method": "session/update", "params": params});
}
fn say(kind: &str, text: &str) {
    let content = json_object! {"type": "text", "text": text};
    update(kind, json_object! {"content": content});
}
fn call_tool(id: &str, title: &str, status: &str, output: &str) {
    let call = json_object! {
        "toolCallId": id, "title": title, "status": "pending", "rawInput": json_object! {"Id": id},
    };
    update("tool_call", call);
    let result = json_object! {"toolCallId": id, "status": status, "rawOutput": output};
    update("tool_call_update", result);
}
fn tell_account(state: &str) {
    let params = json_object! {"state": state};
    emit(json_object! {"method": "auth/status_update", "params": params});
}
fn modes() -> Json {
    let mode = |id: &str, name: &str| json_object! {"id": id, "name": name};
    let offered = vec![mode("default", "Ask"), mode("acceptEdits", "Accept edits")];
    json_object! {"currentModeId": "default", "availableModes": offered}
}

impl FakeAgent {
    /// Returns the code with which the program ends.
    fn take(&mut self, message: &Json) -> Option<ExitCode> {
        let (id, params) = (&message["id"], &message["params"]);
        match message.str_or("method", "") {
            "" => {
                let prompt = self.open_prompt.take()?;
                let outcome = &message["result"]["outcome"];
                match outcome["optionId"].as_str() {
                    Some(choice) => {
                        say("agent_message_chunk", &format!("chose {choice}"));
                        end_turn(&prompt, "end_turn");
                    }
                    None => end_turn(&prompt, "cancelled"),
                }
            }
            "session/cancel" => {
                if let Some(prompt) = self.open_prompt.take() {
                    end_turn(&prompt, "cancelled");
                }
            }
            "initialize" => self.initialize(id, params),
            "authenticate" => {
                self.needs_login = params.str_or("methodId", "") != "fake-login";
                respond(id, Json::object());
            }
            method if method.starts_with("session/") && self.needs_login => {
                fail(id, -32000, "Authentication required", "");
            }
            "session/prompt" => return self.answer(id, params),
            "session/new" => {
                self.setup = params.clone();
                let session = json_object! {"sessionId": "fake-session-1", "modes": modes()};
                respond(id, session);
                self.tell_account();
            }
            "session/load" if self.fails_load => fail(id, -32603, "No network", ""),
            "session/load" => {
                self.setup = params.clone();
                let question = "[Plana Editor] game=none\n\nearlier question";
                say("user_message_chunk", question);
                say(
                    "user_message_chunk",
                    "\n[Plana Editor] attached: /art/plan.md\n",
                );
                let picture = json_object! {"type": "image", "mimeType": "image/png", "data": ""};
                update("user_message_chunk", json_object! {"content": picture});
                call_tool(
                    "earlier",
                    "mcp__plana__world_query",
                    "completed",
                    "3 entities",
                );
                say("agent_message_chunk", "earlier answer");
                respond(id, json_object! {"modes": modes()});
                self.tell_account();
            }
            "session/set_mode" => {
                respond(id, Json::object());
                let mode = json_object! {"currentModeId": params.str_or("modeId", "")};
                update("current_mode_update", mode);
            }
            _ => fail(id, -32601, "Method not found", ""),
        }
        None
    }

    fn tell_account(&self) {
        if let Some(file) = &self.account_file {
            tell_account(if file.exists() {
                "authenticated"
            } else {
                "unauthenticated"
            });
        }
    }

    fn initialize(&self, id: &Json, params: &Json) {
        let mut capabilities = json_object! {
            "loadSession": !self.cannot_load,
            "promptCapabilities": json_object! {"image": !self.refuses_pictures},
            "mcpCapabilities": json_object! {"http": !self.refuses_http_mcp, "sse": false},
        };
        if self.takes_system_prompt {
            let session = json_object! {"systemPrompt": Json::object()};
            capabilities.set("sessionCapabilities", session);
        }
        let method = |id: &str, name: &str| json_object! {"id": id, "name": name};
        let auth = &params["clientCapabilities"]["auth"];
        let sign_ins = if self.account_file.is_none() {
            vec![
                method("fake-key", "API key"),
                method("fake-login", "Fake login"),
            ]
        } else if auth["terminal"].as_bool() == Some(true) {
            let mut program = method("fake-program", "Fake account");
            program.set("type", "terminal");
            program.set("args", vec!["--sign-in"]);
            vec![program]
        } else {
            Vec::new()
        };
        let info = json_object! {"name": "fake-agent", "title": "Fake Agent", "version": "1.0"};
        let result = json_object! {
            "protocolVersion": 1,
            "agentCapabilities": capabilities,
            "agentInfo": info,
            "authMethods": sign_ins,
        };
        respond(id, result);
    }

    fn answer(&mut self, id: &Json, params: &Json) -> Option<ExitCode> {
        let blocks = params["prompt"].elements().iter();
        let prompt: String = blocks
            .map(|block| match block.str_or("type", "") {
                "image" => format!(
                    "[{} of {} letters]",
                    block.str_or("mimeType", ""),
                    block.str_or("data", "").len()
                ),
                _ => block.str_or("text", "").to_owned(),
            })
            .collect();
        // The output of a build has such words too.
        let has = |text: &str| prompt.lines().any(|line| line.starts_with(text));
        if has("please exit") {
            return Some(ExitCode::from(3));
        }
        if has("sign out") {
            std::fs::remove_file(self.account_file.as_ref().unwrap()).unwrap();
            end_turn(id, "end_turn");
            self.tell_account();
        } else if has("wait") {
            self.open_prompt = Some(id.clone());
        } else if has("ask") {
            self.open_prompt = Some(id.clone());
            let option = |id: &str, name: &str, kind: &str| json_object! {"optionId": id, "name": name, "kind": kind};
            let params = json_object! {
                "toolCall": json_object! {
                    "toolCallId": "asked",
                    "title": "Run echo hi",
                    "rawInput": json_object! {"command": "echo hi"},
                },
                "options": vec![
                    option("allow-once", "Allow", "allow_once"),
                    option("allow-always", "Always allow", "allow_always"),
                    option("reject-once", "Reject", "reject_once"),
                ],
            };
            let method = "session/request_permission";
            emit(json_object! {"id": "permission-1", "method": method, "params": params});
        } else if has("fail") {
            fail(id, -32603, "Fake failure", "no reason");
        } else if has("do it in steps") {
            say("agent_message_chunk", "I will look at the scene first.");
            call_tool(
                "step_1",
                "mcp__plana__world_query",
                "completed",
                "3 entities",
            );
            say("agent_message_chunk", "Now I will move the box.");
            call_tool(
                "step_2",
                "mcp__plana__entity_patch",
                "failed",
                "no such entity",
            );
            say(
                "agent_message_chunk",
                "The box is gone, so nothing was moved.",
            );
            update(
                "usage_update",
                json_object! {"used": 90000, "size": 200_000},
            );
            end_turn(id, "end_turn");
        } else if has("show setup") {
            say("agent_message_chunk", &self.setup.to_compact_text());
            end_turn(id, "end_turn");
        } else {
            say("agent_message_chunk", "Echo: ");
            say("agent_message_chunk", &prompt);
            call_tool(
                "echo",
                "mcp__plana__world_query",
                "completed",
                "{\"EntityCount\": 3}",
            );
            end_turn(id, "end_turn");
        }
        None
    }
}
