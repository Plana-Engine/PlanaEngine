#![windows_subsystem = "windows"]

fn main() -> std::process::ExitCode {
    let project = include_str!("../plana_project.json");
    plana_launch::player::run_game(Box::new(template_3d::Template3d), project)
}
