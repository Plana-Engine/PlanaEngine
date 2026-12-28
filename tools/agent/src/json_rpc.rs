//! The requests of `--rpc`: a command by its name as a JSON-RPC method, alone or several in a list.

use std::io::Write;

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;

use crate::mcp::describe_tools;
use crate::{EditSource, EditorCommands};

const PARSE_ERROR: i32 = -32700;
const INVALID_REQUEST: i32 = -32600;
const METHOD_NOT_FOUND: i32 = -32601;
const INVALID_PARAMS: i32 = -32602;
const INTERNAL_ERROR: i32 = -32603;
/// Named and answered as in MCP.
const LIST_TOOLS: &str = "tools/list";
/// The request was right, but the engine could not do it.
const FAILED: i32 = -32000;

/// A command that did not run or failed, as JSON-RPC tells it.
#[derive(Clone, Debug)]
pub(crate) struct RpcError {
    pub code: i32,
    pub message: String,
}

pub(crate) fn invoke_method(
    commands: &mut EditorCommands,
    method: &str,
    params: &Json,
    source: &EditSource,
) -> std::result::Result<Json, RpcError> {
    let result = commands.invoke(method, params, source);
    result.map_err(|error| RpcError {
        code: code_of(commands, method, &error),
        message: error.message,
    })
}

fn code_of(commands: &mut EditorCommands, method: &str, error: &Error) -> i32 {
    if !commands.list().iter().any(|command| command.name == method) {
        return METHOD_NOT_FOUND;
    }
    match error.code {
        ErrorCode::NotFound | ErrorCode::InvalidData => INVALID_PARAMS,
        ErrorCode::Internal => INTERNAL_ERROR,
        _ => FAILED,
    }
}

/// Prints the answer to each request and stops after the first that failed; `false` when one did.
pub fn run_requests(
    commands: &mut EditorCommands,
    requests: &[String],
    output: &mut dyn Write,
) -> Result<bool> {
    let source = EditSource::agent("rpc");
    for request in requests {
        let answer = answer_text(commands, request, &source);
        writeln!(output, "{}", answer.to_compact_text())
            .and_then(|()| output.flush())
            .map_err(|error| {
                Error::new(
                    ErrorCode::IoFailed,
                    format!("the answer cannot be written: {error}"),
                )
            })?;
        let succeeded = match &answer {
            Json::Array(answers) => answers.iter().all(says_success),
            answer => says_success(answer),
        };
        if !succeeded {
            return Ok(false);
        }
    }
    Ok(true)
}

/// A playtest or a check runs without an error and still says that the game failed it.
fn says_success(answer: &Json) -> bool {
    answer
        .get("result")
        .is_some_and(|result| result["Passed"].as_bool() != Some(false))
}

/// Also answers a request without an id, whose failure would stay unseen otherwise.
fn answer_text(commands: &mut EditorCommands, text: &str, source: &EditSource) -> Json {
    match Json::parse(text.as_bytes()) {
        Err(error) => failure(
            &Json::Null,
            PARSE_ERROR,
            &format!("Invalid JSON payload: {error}"),
        ),
        Ok(Json::Array(requests)) if requests.is_empty() => {
            failure(&Json::Null, INVALID_REQUEST, "Empty JSON-RPC batch")
        }
        Ok(Json::Array(requests)) => requests
            .iter()
            .map(|request| answer(commands, request, source))
            .collect::<Vec<_>>()
            .into(),
        Ok(request) => answer(commands, &request, source),
    }
}

fn answer(commands: &mut EditorCommands, request: &Json, source: &EditSource) -> Json {
    if !request.is_object() {
        return failure(
            &Json::Null,
            INVALID_REQUEST,
            "Request must be a JSON object",
        );
    }
    let id = &request["id"];
    let Some(method) = request["method"].as_str() else {
        return failure(id, INVALID_REQUEST, "Missing or non-string 'method' field");
    };
    if method == LIST_TOOLS {
        let tools = describe_tools(commands);
        return json_object! { "jsonrpc": "2.0", "id": id.clone(), "result": tools };
    }
    let no_params = Json::object();
    let params = match &request["params"] {
        Json::Null => &no_params,
        params @ Json::Object(_) => params,
        _ => return failure(id, INVALID_PARAMS, "'params' must be a JSON object"),
    };
    match invoke_method(commands, method, params, source) {
        Ok(result) => json_object! { "jsonrpc": "2.0", "id": id.clone(), "result": result },
        Err(error) => failure(id, error.code, &error.message),
    }
}

pub(crate) fn failure(id: &Json, code: i32, message: &str) -> Json {
    json_object! {
        "jsonrpc": "2.0",
        "id": id.clone(),
        "error": json_object! { "code": code, "message": message },
    }
}
