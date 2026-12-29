//! Works out the waves of every tick.

use std::sync::Arc;

use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::Res;

use crate::components::{Sea, SeaRuntime, SeaShoreRuntime};
use crate::sea_waves::SeaWaves;

pub fn move_seas(
    entities: &Entities,
    time: Res<FixedTime>,
    beaches: Query<(EntityId, &SeaShoreRuntime)>,
    mut seas: Query<(&Sea, &mut SeaRuntime)>,
) {
    let beach = beaches.iter().find(|(_, beach)| beach.map.is_some());
    let beach = beach.and_then(|(entity, _)| entities.find_ref(entity));
    for (sea, moving) in &mut seas {
        move_sea(sea, moving, &time);
        moving.beach = beach;
    }
}

fn move_sea(sea: &Sea, moving: &mut SeaRuntime, time: &FixedTime) {
    let time_sec = time.game_sec;
    let waves = match &moving.waves {
        Some(waves) if waves.sea() == sea => waves.clone(),
        _ => {
            let waves = Arc::new(SeaWaves::new(sea));
            *moving = SeaRuntime {
                waves: Some(waves.clone()),
                ..SeaRuntime::default()
            };
            waves
        }
    };
    if (moving.surface.as_ref()).is_some_and(|surface| surface.time_sec == time_sec) {
        // It stands, so a frame between two ticks has no way to show.
        moving.tick_before = None;
        return;
    }
    moving.tick_before = moving.surface.take().filter(|surface| {
        let passed_sec = time_sec - surface.time_sec;
        passed_sec > 0.0 && passed_sec < 1.5 * time.step_sec
    });
    moving.surface = Some(Arc::new(
        waves.surface_at(time_sec, moving.tick_before.as_deref()),
    ));
}
