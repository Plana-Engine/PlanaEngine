use log::warn;
use plana_core::json::Json;
use plana_core::json_object;

use crate::server::{Client, with_server};

fn call(client: &mut Client, tool: &str, arguments: Json) -> Json {
    let params = json_object! { "name": tool, "arguments": arguments };
    let answer = client.ask("tools/call", params).expect("an answer");
    answer.get("result").clone()
}

#[test]
fn a_client_learns_the_tools() {
    with_server(|door| {
        let mut client = Client::new(door);
        let hello = json_object! {
            "protocolVersion": "2025-06-18",
            "capabilities": Json::object(),
            "clientInfo": json_object! { "name": "test", "version": "1" },
        };
        let answer = client.ask("initialize", hello).unwrap();
        let result = answer.get("result");
        assert_eq!(result.str_or("protocolVersion", ""), "2025-06-18");
        assert_eq!(result.get("serverInfo").str_or("name", ""), "plana-engine");
        assert!(result.str_or("instructions", "").contains("+Y up"));
        client.send(json_object! { "jsonrpc": "2.0", "method": "notifications/initialized" });

        let answer = client.ask("tools/list", Json::object()).unwrap();
        let tools = answer.get("result").get("tools");
        for tool in tools.elements() {
            let schema = tool.get("inputSchema");
            assert_eq!(schema.str_or("type", ""), "object", "{tool:?}");
            let only_reads = tool.get("annotations").get("readOnlyHint").as_bool();
            let says_so = tool.str_or("description", "").contains("[query");
            assert_eq!(only_reads, Some(says_so), "{tool:?}");
        }
        let log_read = tools
            .elements()
            .iter()
            .find(|tool| tool.str_or("name", "") == "log_read")
            .unwrap();
        let parameters = log_read.get("inputSchema").get("properties");
        assert_eq!(parameters.get("Limit").get("default").as_u64(), Some(50));
        assert!(!parameters.get("Contains").contains("default"));
    });
}

#[test]
fn the_catalog_for_later_clients_lists_the_same_tools() {
    use plana_agent::server::{AgentServer, AgentServerConfig};

    let mut engine = crate::engine::TestEngine::new();
    let folder = engine.folder.path().join("agent");
    let config = AgentServerConfig {
        token_folder: Some(folder.clone()),
        ..AgentServerConfig::default()
    };
    let _server = AgentServer::start(&mut engine.commands, config).unwrap();
    let catalog = std::fs::read(folder.join("mcp_catalog.json")).unwrap();
    let catalog = Json::parse(&catalog).unwrap();
    assert!(catalog.str_or("instructions", "").contains("+Y up"));
    let told = engine.commands.list();
    let told = told.iter().filter(|command| !command.for_editor_only);
    let names: Vec<_> = told.map(|command| command.name).collect();
    let listed = catalog.get("tools").elements().iter();
    let listed: Vec<_> = listed.map(|tool| tool.str_or("name", "")).collect();
    assert_eq!(listed, names);
}

#[test]
fn a_failed_call_is_an_answer_that_says_why() {
    with_server(|door| {
        let mut client = Client::new(door);
        let result = call(&mut client, "log_read", json_object! { "Limt": 3 });
        assert_eq!(result.get("isError").as_bool(), Some(true));
        let error = result.get("structuredContent").str_or("error", "");
        assert!(error.contains("Limit"), "{error}");
        let text = result.get("content").at(0).str_or("text", "");
        assert!(text.contains("Limit"), "{text}");

        // Not run with the arguments left out.
        let params = json_object! { "name": "engine_quit", "arguments": "all" };
        let refused = client.ask("tools/call", params).unwrap();
        assert!(refused.contains("error"), "{refused:?}");
        let alive = call(&mut client, "log_read", Json::object());
        assert_eq!(alive.get("isError").as_bool(), Some(false));
    });
}

#[test]
fn an_answer_brings_the_new_warnings_once() {
    with_server(|door| {
        let mut client = Client::new(door);
        let told = |client: &mut Client| {
            let answer = call(client, "debug_draw", Json::object());
            let problems = answer.get("structuredContent").get("NewLogProblems");
            let lines = problems.get("Lines").elements().iter();
            lines
                .filter(|line| line.str_or("Message", "") == "the kettle boils over")
                .count()
        };
        assert_eq!(told(&mut client), 0);
        warn!("the kettle boils over");
        assert_eq!(told(&mut client), 1);
        assert_eq!(told(&mut client), 0);
    });
}
