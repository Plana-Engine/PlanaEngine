use std::process::ExitCode;

fn main() -> ExitCode {
    plana_platform::crash::install_crash_handler(None);
    plana_core::logging::start();
    plana_cli::app::run(std::env::args_os().collect())
}
