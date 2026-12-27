use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage::Gameplay;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut, TickRandom};
use plana_world::world::{Commands, Entities, GameResource, World};
use plana_world::{Component, Reflect, resource};

const TURN_AT_M: f64 = 5.0;

/// Walks to and fro
#[derive(Clone, Debug, Reflect, Component)]
pub struct Patrol {
    // trial: a new field goes here
    #[field(default = 1.0)]
    pub speed_mps: f32,
    #[field(read_only)]
    pub backwards: bool,
    #[field(read_only)]
    pub turns: u32,
}

#[derive(Clone, Debug, Reflect)]
pub struct AlarmResource {
    pub turns: u32,
}
resource!(AlarmResource, "AlarmResource");
impl GameResource for AlarmResource {}

fn walk(
    entities: &Entities,
    time: Res<FixedTime>,
    random: TickRandom,
    mut alarm: ResMut<AlarmResource>,
    mut guards: Query<(EntityId, &mut Patrol, &mut Transform)>,
) {
    for (entity, guard, mut place) in &mut guards {
        let uuid = entities.uuid(entity).unwrap_or_default();
        let pace = random.stream(uuid, 1).next_f32_in(0.5, 1.5);
        let direction = if guard.backwards { -1.0 } else { 1.0 };
        let step = guard.speed_mps * pace * direction * time.delta_sec;
        place.edit(|place| place.position.x += f64::from(step));
        if place.position.x.abs() > TURN_AT_M && (place.position.x > 0.0) != guard.backwards {
            guard.backwards = !guard.backwards;
            guard.turns += 1;
            alarm.turns += 1;
        }
    }
}

/// The scene file no longer tells who is there once this has run.
fn send_one_home(time: Res<FixedTime>, commands: Commands, guards: Query<(EntityId, &Patrol)>) {
    if time.tick % 40 == 39
        && let Some((entity, _)) = guards.iter().next()
    {
        commands.despawn(entity);
    }
}

pub fn register(world: &mut World) {
    world.register::<Patrol>();
    world.register_game_resource::<AlarmResource>();
}

pub fn add_systems(systems: &mut Scheduler) {
    systems.add(Gameplay, walk);
    systems.add(Gameplay, send_one_home);
}
