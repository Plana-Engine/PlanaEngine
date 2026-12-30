//! The bodies of a world and what a tick does with them.

use std::collections::BTreeSet;
use std::slice::from_ref;
use std::sync::{Arc, Condvar, LazyLock, Mutex, PoisonError};
use std::time::{Duration, Instant};

use log::warn;
use plana_asset::asset_manager::AssetManager;
use plana_asset::mesh::Mesh;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::sections;
use plana_core::string_id::StringId;
use plana_world::Resource;
use plana_world::changes::{Changing, EntityBlock, SeenChanges};
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::world::{Entities, World};
use rapier3d_f64::parry::bounding_volume::BoundingVolume;
use rapier3d_f64::prelude::{Collider, PhysicsWorld as RapierWorld};
use rayon::{ThreadPool, ThreadPoolBuilder};

use crate::bodies::{Simulation, groups_of};
use crate::breaking::Broken;
pub use crate::breaking::DrawnPiece;
use crate::components::{
    BodyMotionKind, Collider as ColliderComponent, ColliderShapeKind, CollisionMessage, PhysicsKey,
};
use crate::contacts::ContactCollector;
use crate::convert::{position_of, vector};
use crate::ground_marks::GroundMarks;
use crate::layers::{LayerMask, Layers, PhysicsLayersParams};
use crate::pieces::PreparedPieces;
pub use crate::shapes::MeshShape;
use crate::shapes::{ShapeBuilder, ShapeLibrary, collider_mesh_paths, scale_of_shape};
use crate::surface::SurfaceMaterialsParams;

pub(crate) const GRAVITY_MPS2: f32 = -9.81;

/// Where a body is, as a box around it.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct BodyBounds {
    pub center: WorldPosition,
    pub half_extents_m: Vec3,
    pub linear_velocity_mps: Vec3,
}

/// Rapier hands work to every thread of a pool and waits for the last one, so that a single thread that the machine runs
/// late holds up the whole step. Few threads are seldom late. How many there are never changes the result.
static STEPPERS: LazyLock<Mutex<ThreadPool>> = LazyLock::new(|| {
    let builder = ThreadPoolBuilder::new()
        .thread_name(|index| format!("physics {index}"))
        .num_threads((rayon::current_num_threads() / 4).clamp(2, 8));
    Mutex::new(builder.build().expect("the threads of physics start"))
});

/// A step blocks a thread while it waits for work that it left to the pool: two worlds at once would wait forever, so the
/// second one is stepped in the common pool.
fn step(rapier: &mut RapierWorld, contacts: &ContactCollector) {
    match STEPPERS.try_lock() {
        Ok(steppers) => run_on(&steppers, || rapier.step_with_events(&(), contacts)),
        Err(_) => rapier.step_with_events(&(), contacts),
    }
}

/// Work that waits by itself for other work which it left to the pool, as a step of Rapier does. Rayon expects a thread to
/// do such work itself in the end, so it takes no care that a thread which falls asleep right then sees it: both would
/// wait forever. Whatever comes from outside the pool is always seen, and the thread it wakes then finds the rest too.
fn run_on(pool: &ThreadPool, work: impl FnOnce() + Send) {
    const WAKES_EVERY: Duration = Duration::from_millis(2);

    struct EndsWhenDropped<'a>(&'a Mutex<bool>, &'a Condvar);
    impl Drop for EndsWhenDropped<'_> {
        fn drop(&mut self) {
            *self.0.lock().unwrap_or_else(PoisonError::into_inner) = true;
            self.1.notify_one();
        }
    }

    let (has_ended, ends) = (Mutex::new(false), Condvar::new());
    pool.in_place_scope(|scope| {
        let end = EndsWhenDropped(&has_ended, &ends);
        scope.spawn(move |_| {
            let _end = end;
            work();
        });
        let mut ended = has_ended.lock().unwrap_or_else(PoisonError::into_inner);
        while !*ended {
            let (still, waited) = ends
                .wait_timeout(ended, WAKES_EVERY)
                .unwrap_or_else(PoisonError::into_inner);
            ended = still;
            if waited.timed_out() {
                scope.spawn(|_| ());
            }
        }
    });
}

/// What every body follows besides its own components.
#[derive(Clone, Default, PartialEq)]
struct SharedInputs {
    surfaces: SurfaceMaterialsParams,
    layers: PhysicsLayersParams,
    /// Which of the bodies are moved here.
    local_peer: u32,
    /// Goes on when the asset of a shape may have changed.
    unload_revision: u64,
}

/// All of it is copied into a snapshot of the world, the bodies that Rapier has included.
#[derive(Clone, Resource)]
#[resource(key = PhysicsKey)]
pub struct PhysicsWorld {
    pub(crate) assets: Option<Arc<AssetManager>>,
    layer_params: PhysicsLayersParams,
    shared_inputs: SharedInputs,
    pub(crate) layers: Layers,
    pub(crate) warned_meshes: BTreeSet<String>,
    shape_library: ShapeLibrary<MeshShape>,
    pub(crate) piece_library: ShapeLibrary<PreparedPieces>,
    pub(crate) warned_moved_by_others: BTreeSet<EntityId>,
    /// Characters with a `Collider` that is no `Sensor`.
    pub(crate) warned_second_shapes: BTreeSet<EntityId>,
    last_step: Duration,
    pub(crate) simulation: Simulation,
}

impl PhysicsWorld {
    /// Without assets, colliders of meshes are boxes; builtin shapes work.
    pub fn new(assets: Option<Arc<AssetManager>>) -> Self {
        let layer_params = PhysicsLayersParams::default();
        Self {
            assets,
            layers: Layers::new(&layer_params),
            layer_params,
            shared_inputs: SharedInputs::default(),
            warned_meshes: BTreeSet::new(),
            shape_library: ShapeLibrary::default(),
            piece_library: ShapeLibrary::default(),
            warned_moved_by_others: BTreeSet::new(),
            warned_second_shapes: BTreeSet::new(),
            last_step: Duration::ZERO,
            simulation: Simulation::default(),
        }
    }

    /// Registers the components, tunings, requests and messages, adds itself and its systems.
    pub fn add_to(self, world: &mut World, scheduler: &mut Scheduler) {
        crate::systems::register(world);
        crate::systems::add(scheduler);
        world.set_resource(self);
        world.set_resource(GroundMarks::default());
    }

    /// Removes every body, as for a new scene.
    pub fn reset(&mut self) {
        self.simulation = Simulation::default();
        self.warned_meshes.clear();
        self.warned_moved_by_others.clear();
        self.warned_second_shapes.clear();
    }

    pub(crate) fn rapier(&self) -> &RapierWorld {
        &self.simulation.rapier
    }
    pub(crate) fn layers(&self) -> &Layers {
        &self.layers
    }
    pub(crate) fn follow_layers(&mut self, params: &PhysicsLayersParams) {
        if self.layer_params != *params {
            self.layer_params = params.clone();
            self.layers = Layers::new(params);
            // Bodies follow their components, characters and limbs only this.
            for (_, collider) in self.simulation.rapier.colliders.iter_mut() {
                let layer = collider
                    .collision_groups()
                    .memberships
                    .bits()
                    .trailing_zeros() as u8;
                let groups = groups_of(&self.layers, layer, collider.is_sensor());
                collider.set_collision_groups(groups);
            }
        }
    }

    /// The entities whose body may no longer be what their components say.
    pub(crate) fn find_changed_blocks(
        &mut self,
        surfaces: &SurfaceMaterialsParams,
        local_peer: u32,
        components: &[&dyn Changing],
    ) -> Vec<EntityBlock> {
        let assets = self.assets.as_ref();
        let inputs = SharedInputs {
            surfaces: surfaces.clone(),
            layers: self.layer_params.clone(),
            local_peer,
            unload_revision: assets.map_or(0, |assets| assets.unload_revision()),
        };
        if self.shared_inputs != inputs {
            self.shared_inputs = inputs;
            self.simulation.seen = SeenChanges::default();
        }
        let seen = &mut self.simulation.seen;
        let mut changed = sections::time("physics.sync.find_changes", || {
            seen.take_changed(components)
        });
        let unsynced = std::mem::take(&mut self.simulation.unsynced);
        changed.extend(unsynced.into_iter().map(EntityBlock::of));
        changed.sort_unstable();
        changed.dedup();
        changed
    }

    /// What a body with this mesh will need, for a thread in the background to `MeshShape::make` ahead of it.
    /// It is kept as long as someone holds it.
    pub fn mesh_shapes(
        &self,
        collider: &ColliderComponent,
        motion: BodyMotionKind,
        scale: Vec3,
    ) -> Vec<Arc<MeshShape>> {
        let path = collider.mesh_asset_path.as_deref().unwrap_or_default();
        let Some(assets) = self
            .assets
            .as_deref()
            .filter(|_| collider.shape == ColliderShapeKind::Mesh)
        else {
            return Vec::new();
        };
        let paths = collider_mesh_paths(Some(assets), path).into_iter();
        let scale = scale_of_shape(scale);
        paths
            .map(|(path, _)| {
                self.shape_library
                    .find(&path, scale, motion == BodyMotionKind::Static)
            })
            .collect()
    }

    /// The simulation, with what makes shapes for it.
    pub(crate) fn parts(&mut self) -> (&mut Simulation, &Layers, ShapeBuilder<'_>) {
        let shapes = ShapeBuilder {
            assets: self.assets.as_deref(),
            warned: &mut self.warned_meshes,
            library: &self.shape_library,
            surfaces: &self.shared_inputs.surfaces,
        };
        (&mut self.simulation, &self.layers, shapes)
    }

    pub(crate) fn advance(&mut self, delta_sec: f32, entities: &Entities) -> &[CollisionMessage] {
        let start = Instant::now();
        let simulation = &mut self.simulation;
        simulation.rapier.integration_parameters.dt = delta_sec.into();
        let contacts = ContactCollector::default();
        sections::time("physics.step.solver", || {
            step(&mut simulation.rapier, &contacts);
        });
        simulation.contacts = contacts.into_messages(&simulation.rapier, entities);
        simulation.steps += 1;
        simulation.age_parts(delta_sec);
        let is_of_two = |contact: &CollisionMessage| contact.entity_a != contact.entity_b;
        simulation.contacts.retain(is_of_two);
        self.last_step = start.elapsed();
        &self.simulation.contacts
    }

    /// The layers with these names, for a query. An unknown one is no layer and logged once.
    pub fn layer_mask(&self, names: impl IntoIterator<Item = StringId>) -> LayerMask {
        self.layers.mask_of(names)
    }
    /// The layers that hide from sight, muffle sound and carry feet.
    pub fn wall_layers(&self) -> LayerMask {
        self.layers.walls
    }

    /// One, or that of each standing piece of what broke. Of a character its capsule, also when it carries a sensor.
    pub(crate) fn colliders_of(&self, entity: EntityId) -> impl Iterator<Item = &Collider> {
        let simulation = &self.simulation;
        let character = simulation.characters.get(&entity);
        let body = simulation.bodies.get(&entity);
        let body = body.filter(|_| character.is_none()).into_iter();
        let whole = character.map(|character| character.collider).into_iter();
        let whole = whole.chain(body.flat_map(|body| body.colliders()));
        let broken = simulation.breaking.broken.get(&entity).into_iter();
        let all = whole.chain(broken.flat_map(Broken::colliders));
        all.filter_map(|collider| simulation.rapier.colliders.get(collider))
    }
    /// The meshes that one stands on, for an entity whose `Collider` is a mesh.
    pub(crate) fn meshes_of(&self, entity: EntityId) -> impl Iterator<Item = &Arc<Mesh>> {
        let body = self.simulation.bodies.get(&entity).into_iter();
        body.flat_map(|body| body.shape.meshes())
    }
    pub(crate) fn sensors_of(&self, entity: EntityId) -> impl Iterator<Item = &Collider> {
        let body = self.simulation.bodies.get(&entity).into_iter();
        body.flat_map(|body| body.colliders())
            .filter_map(|collider| self.rapier().colliders.get(collider))
            .filter(|collider| collider.is_sensor())
    }
    pub(crate) fn standing_colliders(&self) -> impl Iterator<Item = &Collider> {
        (self.simulation.bodies.values())
            .filter(|body| body.motion() == BodyMotionKind::Static && !body.wanted.is_sensor)
            .flat_map(|body| body.colliders())
            .chain((self.simulation.breaking.broken.values()).flat_map(Broken::colliders))
            .map(|collider| &self.rapier().colliders[collider])
    }

    /// The pieces of a `Breakable` that broke, those that stand and those that fall. `None` while it is whole.
    pub fn drawn_pieces(&self, entity: EntityId) -> Option<impl Iterator<Item = DrawnPiece<'_>>> {
        self.simulation.drawn_pieces(entity)
    }
    fn body_of(&self, entity: EntityId) -> Option<&rapier3d_f64::prelude::RigidBody> {
        let body = self.simulation.bodies.get(&entity)?;
        self.rapier().bodies.get(body.handle)
    }

    pub fn add_impulse(&mut self, entity: EntityId, impulse_ns: Vec3) {
        if self.simulation.push_ragdoll(entity, impulse_ns) {
            return;
        }
        let body = self.simulation.bodies.get(&entity);
        let body = body.and_then(|body| self.simulation.rapier.bodies.get_mut(body.handle));
        match body.filter(|body| body.is_dynamic()) {
            Some(body) => body.apply_impulse(vector(impulse_ns), true),
            None => warn!(
                "An impulse on entity {entity:?} does nothing: it is neither a dynamic body nor an active ragdoll"
            ),
        }
    }

    /// Zero without a body.
    pub fn linear_velocity(&self, entity: EntityId) -> Vec3 {
        self.body_of(entity)
            .map_or(Vec3::ZERO, |body| body.linvel().as_vec3())
    }
    pub fn is_body_active(&self, entity: EntityId) -> bool {
        self.body_of(entity)
            .is_some_and(|body| !body.is_fixed() && !body.is_sleeping())
    }

    /// One for each limb of an active ragdoll, hips first; none for an entity without a body.
    pub fn body_bounds(&self, entity: EntityId) -> impl Iterator<Item = BodyBounds> {
        let simulation = &self.simulation;
        let bodies = match (
            simulation.ragdolls.get(&entity),
            simulation.characters.get(&entity),
        ) {
            (Some(ragdoll), _) => &ragdoll.limbs[..],
            (None, Some(character)) => from_ref(&character.body),
            (None, None) => {
                (simulation.bodies.get(&entity)).map_or(&[][..], |body| from_ref(&body.handle))
            }
        };
        let bodies = bodies.iter().map(|body| &self.rapier().bodies[*body]);
        bodies.filter_map(|body| {
            let colliders = body.colliders().iter();
            let bounds = colliders.map(|it| self.rapier().colliders[*it].compute_aabb());
            let bounds = bounds.reduce(|all, part| all.merged(&part))?;
            Some(BodyBounds {
                center: position_of(bounds.center()),
                half_extents_m: bounds.half_extents().as_vec3(),
                linear_velocity_mps: body.linvel().as_vec3(),
            })
        })
    }

    pub(crate) fn last_step(&self) -> Duration {
        self.last_step
    }
    pub fn total_body_count(&self) -> usize {
        self.rapier().bodies.len()
    }
    pub fn active_body_count(&self) -> usize {
        self.rapier().active_bodies().count()
    }
}

#[cfg(test)]
mod tests {
    use std::panic::{AssertUnwindSafe, catch_unwind};
    use std::sync::mpsc::channel;
    use std::thread::sleep;

    use super::*;

    #[test]
    fn work_that_blocks_its_thread_gets_what_it_left_to_the_pool() {
        let pool = ThreadPoolBuilder::new().num_threads(2).build().unwrap();
        let mut got = 0;
        run_on(&pool, || {
            let (sender, receiver) = channel();
            // The other thread sleeps by now.
            sleep(Duration::from_millis(10));
            rayon::spawn(move || sender.send(7).unwrap());
            got = receiver.recv().unwrap();
        });
        assert_eq!(got, 7);
        let failed = catch_unwind(AssertUnwindSafe(|| run_on(&pool, || panic!("on purpose"))));
        assert!(failed.is_err());
    }
}
