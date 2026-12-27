mod agents;
mod navigation_mesh;
mod navigation_state;
mod surface;

use plana_ai::navigation::add_navigation;
use plana_ai::navigation::components::NavigationSurface;
use plana_ai::navigation::navigation_mesh::Triangle;
use plana_ai::navigation::navigation_state::NavigationState;
use plana_core::math::{Vec3, WorldPosition};
use plana_physics::components::{BodyMotionKind, Collider, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::World;
use plana_world::world_systems::add_world_systems;

/// A world with physics and navigation, ticked by hand.
struct Level {
    world: World,
    systems: Scheduler,
}

impl Level {
    fn empty() -> Self {
        let mut world = World::new(1);
        let mut systems = Scheduler::default();
        world.set_resource(FixedTime::default());
        add_world_systems(&mut systems);
        PhysicsWorld::new(None).add_to(&mut world, &mut systems);
        add_navigation(&mut world, &mut systems);
        Self { world, systems }
    }

    /// A floor of 12 m with a wall across it at x = 0, from z = -6 to `wall_end_z`.
    fn with_wall(wall_end_z: f32) -> Self {
        let mut level = Self::empty();
        level.add_floor_and_wall(wall_end_z);
        level
    }

    fn add_floor_and_wall(&mut self, wall_end_z: f32) {
        self.spawn_box("Floor", [0.0, -0.1, 0.0], [6.0, 0.1, 6.0]);
        let surface = self.world.spawn("NavigationSurface");
        self.world.insert(surface, NavigationSurface::default());
        let center_z = f64::from(wall_end_z - 6.0) / 2.0;
        let half_z = f32::midpoint(wall_end_z, 6.0);
        self.spawn_box("Wall", [0.0, 1.0, center_z], [0.25, 1.0, half_z]);
    }

    fn tick(&mut self) {
        self.world.clear_messages();
        for stage in [
            SystemStage::Input,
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

    fn spawn_box(&mut self, name: &str, at: [f64; 3], half_extents: [f32; 3]) -> EntityId {
        let entity = self.spawn(name, at);
        let collider = Collider {
            half_extents_m: half_extents.into(),
            ..Collider::default()
        };
        self.world.insert(entity, collider);
        entity
    }

    fn set_motion(&mut self, entity: EntityId, motion_kind: BodyMotionKind) {
        let body = RigidBody {
            motion_kind,
            ..RigidBody::default()
        };
        self.world.insert(entity, body);
    }

    fn put(&mut self, entity: EntityId, at: [f64; 3]) {
        self.edit_transform(entity, |transform| transform.position = place(at));
    }

    fn edit_transform(&mut self, entity: EntityId, change: impl FnOnce(&mut Transform)) {
        let mut transform = self.world.get_mut::<Transform>(entity).unwrap();
        transform.edit(change);
    }

    fn position(&self, entity: EntityId) -> WorldPosition {
        self.world.expect::<Transform>(entity).position
    }

    fn navigation(&self) -> &NavigationState {
        self.world.resource::<NavigationState>().unwrap()
    }

    /// The corners from one side of the wall to the other.
    fn way_across(&self) -> Vec<Vec3> {
        let navigation = self.navigation();
        let on_mesh = |at| place(at).offset_from(navigation.origin()).as_vec3();
        let mesh = navigation.mesh().expect("a mesh");
        mesh.find_path(on_mesh([-3.0, 0.0, -3.0]), on_mesh([3.0, 0.0, -3.0]))
    }

    fn has_way_across(&self) -> bool {
        !self.way_across().is_empty()
    }
}

fn place([x, y, z]: [f64; 3]) -> WorldPosition {
    WorldPosition::new(x, y, z)
}

/// The two triangles of a corner, its two neighbors and the corner across, turned toward `outward`.
fn add_quad(triangles: &mut Vec<Triangle>, [a, mut b, c, mut d]: [Vec3; 4], outward: Vec3) {
    if (b - a).cross(c - a).dot(outward) < 0.0 {
        std::mem::swap(&mut b, &mut d);
    }
    triangles.extend([[a, b, c], [a, c, d]]);
}

fn add_box(triangles: &mut Vec<Triangle>, low: [f32; 3], high: [f32; 3]) {
    for axis in 0..3 {
        let (u, v) = ((axis + 1) % 3, (axis + 2) % 3);
        for (side, sign) in [(low, -1.0), (high, 1.0)] {
            let corner = |at_u: [f32; 3], at_v: [f32; 3]| {
                let mut point = [0.0; 3];
                (point[axis], point[u], point[v]) = (side[axis], at_u[u], at_v[v]);
                let [x, y, z] = point;
                Vec3::new(x, y, z)
            };
            let mut outward = [0.0; 3];
            outward[axis] = sign;
            let [x, y, z] = outward;
            add_quad(
                triangles,
                [
                    corner(low, low),
                    corner(high, low),
                    corner(high, high),
                    corner(low, high),
                ],
                Vec3::new(x, y, z),
            );
        }
    }
}

fn boxes(boxes: &[([f32; 3], [f32; 3])]) -> Vec<Triangle> {
    let mut triangles = Vec::new();
    for &(low, high) in boxes {
        add_box(&mut triangles, low, high);
    }
    triangles
}
