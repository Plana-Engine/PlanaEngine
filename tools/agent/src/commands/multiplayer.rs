use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_net::LineConditions;

use crate::EditorCommands;
use crate::command::EditorCommand;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::control(
            "multiplayer_set_people",
            "Set how many people the next play has, like Number of Players in the Play options of Editor. From 2 on this \
             engine hosts when the play starts, and one more program for each other person joins it by itself (a \
             window, or none when this engine has none); all of them end with the play. They read the scene from its \
             file, so it has to be saved. engine_state part multiplayer tells who is in the game",
            set_people,
        ),
        EditorCommand::control(
            "multiplayer_set_line",
            "Make the network line of this engine to all other machines worse, to test how a multiplayer game plays \
             then, also while it runs and also between real PCs; one machine that does so is enough. What is left out \
             is 0, so without parameters the line is as it is. perf_inspect tells what is sent, by component",
            set_line,
        ),
    ]
}

#[derive(Clone, Debug, Reflect)]
struct SetPeople {
    /// 1 plays alone
    #[field(required, range(1.0, 4.0))]
    people: u32,
}

fn set_people(commands: &mut EditorCommands, params: SetPeople) -> Result<Json> {
    let previous = commands.set_people_of_play(params.people);
    Ok(json_object! { "people": params.people, "previous_people": previous })
}

#[derive(Clone, Debug, Reflect)]
struct SetLine {
    /// Added to the time that a packet and its answer take
    #[field(range(0.0, 2000.0))]
    ping_ms: f64,
    /// Up to this much more for each packet, by chance, so that they overtake each other
    #[field(range(0.0, 1000.0))]
    jitter_ms: f64,
    /// Of the packets in each direction
    #[field(range(0.0, 90.0))]
    loss_percent: f64,
}

fn set_line(commands: &mut EditorCommands, params: SetLine) -> Result<Json> {
    let conditions = LineConditions {
        latency_sec: params.ping_ms / 2.0 / 1000.0,
        jitter_sec: params.jitter_ms / 1000.0,
        loss_rate: (params.loss_percent / 100.0) as f32,
        ..LineConditions::default()
    };
    let runtime = commands.runtime_mut();
    runtime.set_line_conditions(conditions);
    Ok(json_object! { "in_multiplayer_game": runtime.is_in_multiplayer_game() })
}
