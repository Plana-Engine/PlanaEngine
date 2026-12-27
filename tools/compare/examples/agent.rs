//! Answers a file of JSON-RPC requests with a content folder, as `plana --content-root <folder> --rpc-file <file>` of
//! the C++ engine does; without a file, tells the name, the text and the parameters of every command.

use std::path::PathBuf;

use plana_agent::EditorCommands;
use plana_agent::json_rpc::run_requests;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::{self, History};
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::Runtime;

fn main() -> Result<()> {
    let mut arguments = std::env::args().skip(1);
    let folder = PathBuf::from(arguments.next().expect("a content folder"));
    logging::start();
    let history = History::new(History::DEFAULT_CAPACITY);
    let mut config = RuntimeConfig {
        platform: PlatformConfig {
            mode: PlatformMode::Headless,
            ..PlatformConfig::default()
        },
        ..RuntimeConfig::default()
    };
    config.files.save_folder = Some(folder.join("../save"));
    config.files.capture_folder = Some(folder.join("../capture"));
    config.files.game_content_root = Some(folder.join("../game"));
    // The programs of the engine are beside the folder of the examples.
    let program = std::env::current_exe().expect("a program knows where it is");
    let cooker = format!("plana_cooker{}", std::env::consts::EXE_SUFFIX);
    config.asset_cooker = Some(program.ancestors().nth(2).unwrap().join(cooker));
    config.files.content_root = Some(folder);
    let mut commands = EditorCommands::new(Runtime::new(config, None)?, history);
    if let Some(file) = arguments.next() {
        let requests = std::fs::read_to_string(file).expect("the file of requests is text");
        let requests: Vec<String> = requests.lines().map(str::to_owned).collect();
        run_requests(&mut commands, &requests, &mut std::io::stdout())?;
        return Ok(());
    }
    let described = commands.list().iter().map(describe).collect::<Vec<_>>();
    println!("{}", Json::from(described).to_compact_text());
    Ok(())
}

fn describe(command: &plana_agent::command::EditorCommand) -> Json {
    json_object! {
        "name": command.name,
        "description": &*command.description,
        "inputSchema": command.input_schema.clone(),
    }
}
