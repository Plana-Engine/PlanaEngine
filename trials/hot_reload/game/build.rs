//! Copies of the doors, so that the game is as large as the horror sample (about 2,100 lines).

use std::fmt::Write as _;

const COPIES: usize = 12;

fn main() {
    println!("cargo::rerun-if-changed=src/doors.rs");
    let doors = std::fs::read_to_string("src/doors.rs").expect("the doors");
    let doors = doors.replace("//! ", "// ");
    let folder = std::env::var("OUT_DIR").expect("cargo sets it");
    let mut modules = String::new();
    let (mut register, mut add) = (String::new(), String::new());
    for copy in 1..=COPIES {
        let before = if copy == 1 {
            String::new()
        } else {
            (copy - 1).to_string()
        };
        let code = doors
            .replace("struct Door ", &format!("struct Door{copy} "))
            .replace("impl Door ", &format!("impl Door{copy} "))
            .replace("&Door>", &format!("&Door{copy}>"))
            .replace("&mut Door,", &format!("&mut Door{copy},"))
            .replace("::<Door>", &format!("::<Door{copy}>"))
            // A real game has them once; here they need an order.
            .replace(
                ".before(\"gameplay.interaction\")",
                ".after(\"trial_game.EVALUATE_BEFORE\")",
            )
            .replace(
                ".only_in(HorrorState::Playing);",
                ".only_in(HorrorState::Playing).after(\"trial_game.USE_BEFORE\");",
            )
            .replace(
                "evaluate_door_affordances",
                &format!("evaluate_door{copy}_affordances"),
            )
            .replace("use_doors", &format!("use_doors{copy}"))
            .replace(
                "EVALUATE_BEFORE",
                &format!("evaluate_door{before}_affordances"),
            )
            .replace("USE_BEFORE", &format!("use_doors{before}"));
        writeln!(modules, "pub mod doors{copy} {{\n{code}\n}}").unwrap();
        writeln!(register, "doors{copy}::register_door_components(world);").unwrap();
        writeln!(add, "doors{copy}::add_door_systems(systems);").unwrap();
    }
    let all = format!(
        "{modules}\npub fn register(world: &mut plana_world::world::World) {{\n{register}}}\n\
         pub fn add_systems(systems: &mut plana_world::scheduler::Scheduler) {{\n{add}}}\n"
    );
    std::fs::write(format!("{folder}/more_doors.rs"), all).expect("a file in OUT_DIR");
}
