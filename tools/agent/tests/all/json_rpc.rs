use plana_agent::json_rpc::run_requests;
use plana_core::json::Json;

use crate::engine::TestEngine;

fn run(requests: &[&str]) -> (bool, Vec<Json>) {
    let mut engine = TestEngine::new();
    let requests: Vec<_> = requests.iter().map(ToString::to_string).collect();
    let mut output = Vec::new();
    let succeeded = run_requests(&mut engine.commands, &requests, &mut output).unwrap();
    let lines = output.split(|&byte| byte == b'\n');
    let answers = lines
        .filter(|line| !line.is_empty())
        .map(|line| Json::parse(line).unwrap());
    (succeeded, answers.collect())
}

fn error_code(answer: &Json) -> Option<i64> {
    answer["error"]["code"].as_i64()
}

#[test]
fn requests_are_answered_in_order_until_one_fails() {
    let (succeeded, answers) = run(&[
        r#"{"jsonrpc":"2.0","id":"a","method":"log_read"}"#,
        r#"{"jsonrpc":"2.0","id":2,"method":"log_read","params":{"limit":0}}"#,
        r#"{"jsonrpc":"2.0","id":3,"method":"log_read"}"#,
    ]);
    assert!(!succeeded);
    assert_eq!(answers.len(), 2);
    assert_eq!(answers[0]["id"].as_str(), Some("a"));
    assert!(answers[0]["result"].contains("lines"));
    assert_eq!(answers[1]["id"].as_i64(), Some(2));
    assert_eq!(error_code(&answers[1]), Some(-32602));
}

#[test]
fn a_request_without_an_id_is_answered_too() {
    let (succeeded, answers) = run(&[r#"{"method":"log_read","params":null}"#]);
    assert!(succeeded);
    assert!(answers[0]["id"].is_null());

    let (succeeded, answers) = run(&[r#"{"method":"no_such_command"}"#]);
    assert!(!succeeded);
    assert_eq!(error_code(&answers[0]), Some(-32601));
}

#[test]
fn the_commands_are_listed_as_in_mcp() {
    let (succeeded, answers) = run(&[r#"{"id":1,"method":"tools/list"}"#]);
    assert!(succeeded);
    let tools = answers[0]["result"]["tools"].elements();
    let step = tools
        .iter()
        .find(|tool| tool.str_or("name", "") == "sim_step");
    let step = step.expect("sim_step is listed");
    assert!(step["inputSchema"]["properties"].contains("frames"));
    assert!(step.str_or("description", "").contains("[control:"));
}

#[test]
fn a_list_of_requests_gives_a_list_of_answers() {
    let (succeeded, answers) =
        run(&[r#"[{"id":1,"method":"log_read"},{"id":2,"method":"nothing"},3]"#]);
    assert!(!succeeded);
    let answers = answers[0].elements();
    assert_eq!(answers.len(), 3);
    assert!(answers[0].contains("result"));
    assert_eq!(error_code(&answers[1]), Some(-32601));
    assert_eq!(error_code(&answers[2]), Some(-32600));
}

#[test]
fn what_is_no_request_is_an_error() {
    for (request, code) in [
        ("{", -32700),
        ("[]", -32600),
        (r#"{"id":1}"#, -32600),
        (r#"{"id":1,"method":"log_read","params":[1]}"#, -32602),
        (r#"{"id":1,"method":"engine_rebuild_restart"}"#, -32000),
    ] {
        let (succeeded, answers) = run(&[request]);
        assert!(!succeeded, "{request}");
        assert_eq!(error_code(&answers[0]), Some(code), "{request}");
    }
}
