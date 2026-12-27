mod behavior;
mod behavior_file;
mod navigation;
mod perception;

use std::rc::Rc;

use plana_ai::add_ai;
use plana_ai::navigation::add_navigation;
use plana_core::math::WorldPosition;
use plana_physics::physics_world::PhysicsWorld;
use plana_platform::files::MemoryFiles;
use plana_world::components::Transform;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::World;
use plana_world::world_systems::add_world_systems;

/// A world with physics, navigation and AI, ticked by hand.
struct Scene {
    world: World,
    systems: Scheduler,
}

impl Scene {
    fn new(files: MemoryFiles) -> Self {
        let mut world = World::new(1);
        let mut systems = Scheduler::default();
        world.set_resource(FixedTime::default());
        add_world_systems(&mut systems);
        PhysicsWorld::new(None).add_to(&mut world, &mut systems);
        add_navigation(&mut world, &mut systems);
        add_ai(&mut world, &mut systems, Rc::new(files));
        Self { world, systems }
    }

    fn tick(&mut self) {
        self.world.clear_messages();
        for stage in [
            SystemStage::PrePhysics,
            SystemStage::Physics,
            SystemStage::PostPhysics,
            SystemStage::Gameplay,
        ] {
            self.systems.run_stage(stage, &mut self.world).unwrap();
        }
    }

    fn spawn(&mut self, name: &str, at: [f64; 3]) -> EntityId {
        let entity = self.world.spawn(name);
        self.world.insert(entity, Transform::default());
        self.put(entity, at);
        entity
    }

    fn put(&mut self, entity: EntityId, at: [f64; 3]) {
        let mut transform = self.world.get_mut::<Transform>(entity).unwrap();
        transform.edit(|transform| transform.position = place(at));
    }

    fn make_ref(&self, entity: EntityId) -> EntityRef {
        self.world.entities().make_ref(entity)
    }
}

fn place([x, y, z]: [f64; 3]) -> WorldPosition {
    WorldPosition::new(x, y, z)
}
