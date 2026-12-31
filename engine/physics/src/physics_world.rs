//! The bodies of a world and what a tick does with them.

use std::collections::BTreeSet;
use std::sync::{Arc, LazyLock, Mutex};
use std::time::{Duration, Instant};

use log::warn;
use plana_asset::asset_manager::AssetManager;
use plana_asset::mesh::Mesh;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::sections;
use plana_core::string_id::StringId;
use plana_core::workers::WorkerPool;
use plana_world::Resource;
use plana_world::changes::{Changing, EntityBlock, SeenChanges};
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::world::{Entities, World};
use rapier3d_f64::parry::bounding_volume::BoundingVolume;
use rapier3d_f64::prelude::{
    Collider, ColliderHandle, PhysicsWorld as RapierWorld, RigidBodyHandle,
};

use crate::bodies::{Simulation, groups_of};
use crate::breaking::Broken;
pub use crate::breaking::DrawnPiece;
use crate::components::{
    BodyMotionKind, Collider as ColliderComponent, ColliderShapeKind, CollisionMessage, PhysicsKey,
};
use crate::contacts::ContactCollector;
use crate::convert::{position_of, vector};
use crate::copied_beside::CopiedBeside;
use crate::far_bodies::FarBodies;
pub use crate::far_bodies::ReadParked;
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
static STEPPERS: LazyLock<Mutex<WorkerPool>> = LazyLock::new(|| {
    let threads = (rayon::current_num_threads() / 4).clamp(2, 8);
    Mutex::new(WorkerPool::new("physics", Some(threads)))
});

/// A step blocks a thread while it waits for work that it left to the pool: two worlds at once would wait forever, so the
/// second one is stepped in the common pool.
fn step(rapier: &mut RapierWorld, contacts: &ContactCollector) {
    const SOLVER: &str = "physics.step.solver";
    match STEPPERS.try_lock() {
        Ok(steppers) => steppers.run(SOLVER, "physics.step_world", || {
            rapier.step_with_events(&(), contacts);
        }),
        Err(_) => sections::time(SOLVER, || rapier.step_with_events(&(), contacts)),
    }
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
    pub(crate) simulation: CopiedBeside<Simulation>,
    pub(crate) far: FarBodies,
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
            simulation: CopiedBeside::new(Simulation::default()),
            far: FarBodies::default(),
        }
    }

    /// Without bodies, for those that this one has beside its own.
    pub(crate) fn new_beside(&self) -> Self {
        Self {
            layers: self.layers.clone(),
            layer_params: self.layer_params.clone(),
            shared_inputs: self.shared_inputs.clone(),
            shape_library: self.shape_library.clone(),
            piece_library: self.piece_library.clone(),
            ..Self::new(self.assets.clone())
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
        self.simulation = CopiedBeside::new(Simulation::default());
        self.far = FarBodies::default();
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
    pub(crate) fn surfaces(&self) -> &SurfaceMaterialsParams {
        &self.shared_inputs.surfaces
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
            let before = &self.shared_inputs;
            if before.surfaces != inputs.surfaces || before.layers != inputs.layers {
                self.far.remake_all();
            } else {
                self.far.remake_outdated();
            }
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
        step(&mut simulation.rapier, &contacts);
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
        self.rapier().bodies.get(body.handle?)
    }

    pub fn add_impulse(&mut self, entity: EntityId, impulse_ns: Vec3) {
        if self.simulation.push_ragdoll(entity, impulse_ns) {
            return;
        }
        let simulation = &mut *self.simulation;
        let body = simulation.bodies.get(&entity);
        let body = body.and_then(|body| simulation.rapier.bodies.get_mut(body.handle?));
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
        let of_body = |body: RigidBodyHandle| {
            let colliders = self.rapier().bodies[body].colliders().to_vec();
            (Some(body), colliders)
        };
        let bodies: Vec<(Option<RigidBodyHandle>, Vec<ColliderHandle>)> = match (
            simulation.ragdolls.get(&entity),
            simulation.characters.get(&entity),
        ) {
            (Some(ragdoll), _) => ragdoll.limbs.iter().map(|limb| of_body(*limb)).collect(),
            (None, Some(character)) => vec![of_body(character.body)],
            (None, None) => {
                let body = simulation.bodies.get(&entity).into_iter();
                body.map(|body| (body.handle, body.colliders().collect()))
                    .collect()
            }
        };
        bodies.into_iter().filter_map(|(body, colliders)| {
            let bounds = colliders
                .iter()
                .map(|it| self.rapier().colliders[*it].compute_aabb());
            let bounds = bounds.reduce(|all, part| all.merged(&part))?;
            let body = body.map(|body| &self.rapier().bodies[body]);
            Some(BodyBounds {
                center: position_of(bounds.center()),
                half_extents_m: bounds.half_extents().as_vec3(),
                linear_velocity_mps: body.map_or(Vec3::ZERO, |body| body.linvel().as_vec3()),
            })
        })
    }

    pub(crate) fn last_step(&self) -> Duration {
        self.last_step
    }
    pub fn total_body_count(&self) -> usize {
        let still = self.simulation.bodies.values();
        let still = still.filter(|body| body.handle.is_none());
        self.rapier().bodies.len() + still.count()
    }
    pub fn active_body_count(&self) -> usize {
        self.rapier().active_bodies().count()
    }
}
