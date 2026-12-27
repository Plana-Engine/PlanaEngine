use plana_runtime::placement::{Floating, check_placement};
use plana_world::entity::EntityId;

use super::WorldEditor;
use crate::EditSource;

const MOST_OVERLAPS: usize = 5;

impl WorldEditor<'_> {
    /// What the entity floats above or overlaps, for an agent. A person sees it.
    pub fn describe_placement_problems(&self, entity: EntityId) -> Vec<String> {
        let runtime = self.runtime();
        if *self.source == EditSource::Person || runtime.find_open_prefab_root().is_some() {
            return Vec::new();
        }
        let world = self.world();
        let name_of = |other| match world.name_of(other) {
            "" => world.entities().uuid(other).unwrap_or_default().to_string(),
            name => name.to_owned(),
        };
        let placement = check_placement(world, runtime.assets(), entity);
        let floating = placement.floating.map(|floating| match floating {
            Floating::Above { below, height_m } => {
                format!("floats {height_m:.2} m above '{}'", name_of(below))
            }
            Floating::AboveNothing => "floats, with nothing below it".to_owned(),
        });
        let mut problems = Vec::from_iter(floating);
        for overlap in placement.overlaps.iter().take(MOST_OVERLAPS) {
            let way = overlap.way_out_m;
            problems.push(format!(
                "overlaps '{}'; moving it by [{:.2}, {:.2}, {:.2}] takes it out",
                name_of(overlap.other),
                way.x,
                way.y,
                way.z
            ));
        }
        let left_out = placement.overlaps.len().saturating_sub(MOST_OVERLAPS);
        if left_out > 0 {
            problems.push(format!("overlaps {left_out} more"));
        }
        problems
    }
}
