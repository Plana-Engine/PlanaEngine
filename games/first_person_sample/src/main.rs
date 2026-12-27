#![windows_subsystem = "windows"]

fn main() -> std::process::ExitCode {
    let project = include_str!("../plana_project.json");
    plana_launch::player::run_game(Box::new(first_person_sample::FirstPersonSample), project)
}
