use std::process::ExitCode;

use plana_platform::crash::install_crash_handler;
use plana_platform::file_system::report_folder;
use plana_platform::process::executable_folder;

fn main() -> ExitCode {
    plana_core::logging::start();
    install_crash_handler(report_folder("plana", "crashes", &executable_folder()));
    plana_cli::app::run(std::env::args_os().collect())
}
