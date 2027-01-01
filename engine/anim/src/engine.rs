//! Runs the animation of every character in a tick.

use std::collections::{BTreeSet, HashMap, HashSet};
use std::rc::Rc;
use std::sync::{Arc, LazyLock, Mutex, PoisonError};

use rayon::prelude::*;

use plana_asset::asset_manager::AssetManager;
use plana_asset::skeleton::Skeleton;
use plana_core::files::Files;
use plana_core::math::{DVec3, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_world::SystemParam;
use plana_world::components::{
    AnimationKey, BoneSocket, ChildOf, GlobalOutOfSight, GlobalTransform, GlobalVisibility,
};
use plana_world::components::{Projection, ProjectionKind, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::params::{MessageWriter, Res, ResMut, SrvMut, Steering, Taker};
use plana_world::world::{Entities, Service};
use plana_world::world_systems::ActiveCamera;

use crate::clips::{ClipRef, GraphClips, RetargetRigs};
use crate::components::{
    AnimationClipPlayer, AnimationExternalDriveRequest, AnimationGraphPlayer,
    AnimationMontageMessage, AnimationMontageRequest, AnimationNotifyMessage, Animator, Expression,
    FootPlacementRuntime, HandIk, LeaderPose, LocomotionInputRuntime, LookAtIk, MontageSlot,
    Posture, SkinnedMesh, SpringBone,
};
use crate::evaluation::{
    Animated, EntityPlace, PlayedClip, PlayedGraph, Player, Posing, SwingingBones, UpperLayer,
    WorkItem,
};
use crate::graph::{AnimationGraph, AnimationGraphs, StateClip, UpperBodyLayer};
use crate::pose_evaluation::evaluate;
use crate::runtime::{
    AnimationCacheRuntime, AnimationWorldState, AnimatorRuntime, BoundSkeleton, BoundSpringRig,
    CharacterModels, GraphUse, RootMotionDelta, SkinnedMeshRuntime, SpringBoneRuntime,
};
use crate::scratch::WorkerScratch;
use crate::spring_bone::SpringBoneTuning;
use crate::spring_bone_rig::SpringBoneRig;

/// The loaded graphs, clips and rigs that characters share. Any tick could make all of it again from the content; what
/// the next tick needs is in components and in [`AnimationWorldState`].
pub struct AnimationEngine {
    pub graphs: AnimationGraphs,
    files: Rc<dyn Files>,
    pub(crate) shared: Shared,
    pub(crate) last_step: StepStats,
}

/// What all threads use at once.
pub(crate) struct Shared {
    pub assets: Arc<AssetManager>,
    pub rigs: RetargetRigs,
    pub graph_clips: Vec<(Arc<GraphUse>, GraphClips)>,
    reported_names: Mutex<BTreeSet<String>>,
    /// One for each thread.
    scratches: Vec<Mutex<WorkerScratch>>,
}

impl Service for AnimationEngine {
    const SERVICE_NAME: &'static str = "AnimationEngine";
    type Key = AnimationKey;
}

#[derive(Clone, Copy, Debug, Default)]
pub(crate) struct StepStats {
    pub evaluated_entities: u32,
    pub throttled_entities: u32,
    pub evaluated_joints: usize,
    pub spring_entities: u32,
    pub spring_joints: usize,
    pub spring_joints_over_budget: u32,
    pub duration_ms: f64,
}

impl AnimationEngine {
    pub fn new(assets: Arc<AssetManager>, files: Rc<dyn Files>) -> Self {
        // One more for a thread that is not of the pool.
        let threads = rayon::current_num_threads() + 1;
        Self {
            graphs: AnimationGraphs::default(),
            files,
            shared: Shared {
                assets,
                rigs: RetargetRigs::default(),
                graph_clips: Vec::new(),
                reported_names: Mutex::default(),
                scratches: (0..threads).map(|_| Mutex::default()).collect(),
            },
            last_step: StepStats::default(),
        }
    }

    /// For the content of another scene or game.
    pub fn drop_shared_caches(&mut self) {
        self.shared.rigs.clear();
        self.shared.graph_clips.clear();
    }
}

impl Shared {
    pub fn clips_of(&self, graph_use: &Arc<GraphUse>) -> Option<&GraphClips> {
        let mut known = self.graph_clips.iter();
        let (_, clips) = known.find(|(known, _)| Arc::ptr_eq(known, graph_use))?;
        Some(clips)
    }

    /// Whether the text is new, so that a warning about it is written once.
    pub fn is_first_report(&self, text: String) -> bool {
        self.reported_names
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .insert(text)
    }

    /// Finds the shared clips of the graph on the skeleton and keeps the entity's hold on them.
    fn use_graph(&mut self, graph: &Arc<AnimationGraph>, cache: &mut AnimationCacheRuntime) {
        let Some(bound) = &cache.bound else {
            return;
        };
        // A restored snapshot can hold a use whose clips were dropped since.
        if cache
            .graph_use
            .as_ref()
            .is_some_and(|held| held.is_for(graph, bound) && self.clips_of(held).is_some())
        {
            return;
        }
        let mut known = self.graph_clips.iter().map(|(known, _)| known);
        let shared = known.find(|known| known.is_for(graph, bound)).cloned();
        cache.graph_use = Some(shared.unwrap_or_else(|| {
            let new = Arc::new(GraphUse {
                graph: graph.clone(),
                bound: bound.clone(),
            });
            self.graph_clips.push((new.clone(), GraphClips::default()));
            new
        }));
    }
}

/// Where the picture is seen from. The view is `view_height_m` + distance * `view_height_per_m` high at a distance.
#[derive(Clone, Copy, Debug)]
struct Viewer {
    position: WorldPosition,
    view_height_m: f32,
    view_height_per_m: f32,
}

impl Viewer {
    /// A pose is held for as long as a running character is then about 2 pixels off, in a view 1080 pixels high.
    fn ticks_per_pose(&self, transform: &Transform, skeleton_size_m: f32) -> u64 {
        const HELD_ONCE_FRACTION: f32 = 40.0 / 1080.0;
        const MOST_TICKS: u64 = 8;
        let distance_m = transform.position.distance_to(self.position) as f32;
        let view_height_m = self.view_height_m + distance_m * self.view_height_per_m;
        let Vec3 { x, y, z } = transform.scale;
        let scale = x.abs().max(y.abs()).max(z.abs());
        let size_m = skeleton_size_m * scale;
        let ticks_held = HELD_ONCE_FRACTION * view_height_m / size_m;
        (ticks_held as u64 + 1).min(MOST_TICKS)
    }
}

/// What characters see of the world around them.
#[derive(SystemParam)]
pub struct Surroundings<'w> {
    meshes: Query<'w, &'static SkinnedMesh>,
    leaders: Query<'w, (EntityId, &'static LeaderPose)>,
    sockets: Query<'w, (&'static BoneSocket, &'static ChildOf)>,
    out_of_sight: Query<'w, &'static GlobalOutOfSight>,
    visibility: Query<'w, &'static GlobalVisibility>,
    camera: Option<Res<'w, ActiveCamera>>,
    cameras: Query<'w, (&'static GlobalTransform, Option<&'static Projection>)>,
    spring_tuning: Res<'w, SpringBoneTuning>,
}

impl Surroundings<'_> {
    fn is_shown(&self, entity: EntityId) -> bool {
        self.visibility
            .get(entity)
            .is_none_or(|global| global.visible)
    }

    fn viewer(&self) -> Option<Viewer> {
        let (transform, projection) = self.cameras.get(self.camera.as_ref()?.entity?)?;
        let default = Projection::default();
        let projection = projection.unwrap_or(&default);
        let (view_height_m, view_height_per_m) = match projection.kind {
            ProjectionKind::Orthographic => (projection.orthographic_height_m, 0.0),
            ProjectionKind::Perspective => {
                let half_rad = projection.fov_y_deg.0.to_radians() * 0.5;
                (0.0, 2.0 * half_rad.tan())
            }
        };
        Some(Viewer {
            position: transform.position,
            view_height_m,
            view_height_per_m,
        })
    }

    /// The entity whose pose this mesh shows instead of its own; none when it has no leader or their skeletons differ.
    fn pose_leader(
        &self,
        entities: &Entities,
        assets: &AssetManager,
        entity: EntityId,
        mesh: &SkinnedMesh,
    ) -> Option<EntityId> {
        let (_, follower) = self.leaders.get(entity)?;
        let leader = entities.resolve(&follower.leader)?;
        if leader == entity {
            return None;
        }
        let leader_mesh = self.meshes.get(leader);
        let of_leader = leader_mesh.and_then(|mesh| mesh.skeleton_asset_path.as_ref());
        match (&mesh.skeleton_asset_path, of_leader) {
            (Some(own), Some(of_leader)) => assets
                .is_same_asset(own.as_str(), of_leader.as_str())
                .then_some(leader),
            _ => Some(leader),
        }
    }
}

/// Entities that others look at: their pose is made even while they are hidden.
#[derive(Default)]
struct RequiredPoses {
    leaders: HashSet<EntityId>,
    /// With something on a bone, which feeds the game.
    socket_hosts: HashSet<EntityId>,
}

impl RequiredPoses {
    fn collect(entities: &Entities, around: &Surroundings) -> Self {
        let mut required = Self::default();
        for (mut entity, _) in &around.leaders {
            if !around.is_shown(entity) {
                continue;
            }
            // A leader can follow another one.
            while let Some((_, follower)) = around.leaders.get(entity)
                && let Some(leader) = entities.resolve(&follower.leader)
                && required.leaders.insert(leader)
            {
                entity = leader;
            }
        }
        for (socket, child_of) in &around.sockets {
            if socket.socket_name.is_some() {
                required
                    .socket_hosts
                    .extend(entities.resolve(&child_of.parent));
            }
        }
        required
    }
}

#[derive(SystemParam)]
#[system_param(key = AnimationKey)]
pub struct AnimationRequests<'w> {
    drives: Taker<'w, AnimationExternalDriveRequest>,
    montages: Taker<'w, AnimationMontageRequest>,
    shared_montages: MessageWriter<'w, AnimationMontageMessage>,
    steering: Steering<'w>,
}

/// The last drive of an entity and the last montage of each of its slots count.
struct TickRequests {
    drives: HashMap<EntityId, AnimationExternalDriveRequest>,
    montages: HashMap<(EntityId, MontageSlot), Option<StringId>>,
}

impl TickRequests {
    fn take(mut requests: AnimationRequests, entities: &Entities) -> Self {
        let mut montages = HashMap::new();
        for shown in requests.shared_montages.received() {
            if let Some(entity) = entities.resolve(&shown.target) {
                montages.insert((entity, shown.slot), shown.montage);
            }
        }
        for asked in requests.montages.take() {
            let entity = entities.resolve(&asked.target);
            let Some(entity) = entity.filter(|it| !requests.steering.is_elsewhere(*it)) else {
                continue;
            };
            montages.insert((entity, asked.slot), asked.montage);
            if requests.steering.is_shared(entity) {
                requests.shared_montages.write(AnimationMontageMessage {
                    target: asked.target,
                    montage: asked.montage,
                    slot: asked.slot,
                });
            }
        }
        Self {
            drives: (requests.drives.take().into_iter())
                .filter_map(|drive| Some((entities.resolve(&drive.target)?, drive)))
                .collect(),
            montages,
        }
    }
}

/// What every character reads of this tick.
struct Tick<'a> {
    time: &'a FixedTime,
    state: &'a AnimationWorldState,
    requests: TickRequests,
    viewer: Option<Viewer>,
    spring_tuning: SpringBoneTuning,
}

pub type Characters<'w> = Query<
    'w,
    (
        EntityId,
        &'static SkinnedMesh,
        &'static mut AnimatorRuntime,
        &'static mut SkinnedMeshRuntime,
        &'static mut AnimationCacheRuntime,
        Option<&'static mut SpringBoneRuntime>,
        CharacterParts,
    ),
>;
type CharacterParts = (
    (
        Option<&'static Transform>,
        Option<&'static Animator>,
        Option<&'static AnimationClipPlayer>,
        Option<&'static AnimationGraphPlayer>,
        Option<&'static LocomotionInputRuntime>,
    ),
    (
        Option<&'static FootPlacementRuntime>,
        Option<&'static LookAtIk>,
        Option<&'static HandIk>,
        Option<&'static Expression>,
        Option<&'static SpringBone>,
    ),
);

struct Character<'a> {
    entity: EntityId,
    mesh: &'a SkinnedMesh,
    run: &'a mut AnimatorRuntime,
    mesh_run: &'a mut SkinnedMeshRuntime,
    cache: &'a mut AnimationCacheRuntime,
    spring_run: Option<&'a mut SpringBoneRuntime>,
    transform: Option<&'a Transform>,
    animator: Option<&'a Animator>,
    clip_player: Option<&'a AnimationClipPlayer>,
    graph_player: Option<&'a AnimationGraphPlayer>,
    input: &'a LocomotionInputRuntime,
    foot_run: Option<&'a FootPlacementRuntime>,
    look_at: Option<&'a LookAtIk>,
    hand_ik: Option<&'a HandIk>,
    expression: Option<&'a Expression>,
    spring: Option<&'a SpringBone>,
    /// It has a graph player, whatever drives it now.
    corrects_pose: bool,

    graph: Option<Arc<AnimationGraph>>,
    leader: Option<EntityRef>,
    /// It is shown, or another entity looks at its pose.
    needs_pose: bool,
    hosts_socket: bool,
    out_of_sight: bool,
    ticks_per_pose: u64,
    next: Next,
}

/// What this tick does with a character.
enum Next {
    /// It shows the pose of a leader, its skeleton is not loaded, or nothing plays while it is hidden.
    Nothing,
    Evaluate {
        posing: Posing,
        since_last_pose_sec: f32,
    },
}

#[derive(Default)]
struct Evaluated {
    notifies: Vec<AnimationNotifyMessage>,
    stats: StepStats,
}

static STANDING: LazyLock<LocomotionInputRuntime> = LazyLock::new(LocomotionInputRuntime::default);

#[allow(clippy::too_many_arguments)]
pub(crate) fn evaluate_characters(
    entities: &Entities,
    time: Res<FixedTime>,
    mut engine: SrvMut<AnimationEngine>,
    mut state: ResMut<AnimationWorldState>,
    requests: AnimationRequests,
    around: Surroundings,
    mut characters: Characters,
    mut notifies: MessageWriter<AnimationNotifyMessage>,
    mut character_models: ResMut<CharacterModels>,
) {
    let started = std::time::Instant::now();
    let engine = &mut *engine;
    let revision = engine.shared.assets.manifest_revision();
    character_models.update(&engine.shared.assets, revision);
    if revision != state.asset_manifest_revision {
        engine.drop_shared_caches();
        for character in &mut characters {
            *character.4 = AnimationCacheRuntime::default();
        }
        state.asset_manifest_revision = revision;
    }
    let is_advancing = time.delta_sec > 0.0;
    if is_advancing {
        state.sim_time_sec += f64::from(time.delta_sec);
    }

    let mut characters: Vec<Character> = characters.iter_mut().map(Character::new).collect();
    let required = RequiredPoses::collect(entities, &around);
    for character in &mut characters {
        character.graph = character.graph_player.and_then(|player| {
            // Asked for without a path too, as the library then warns.
            let path = player.graph.as_deref().unwrap_or_default();
            engine.graphs.get_or_load(path, engine.files.as_ref())
        });
        character.look_around(entities, &around, &required, &engine.shared.assets);
    }
    let tick = Tick {
        time: &time,
        state: &state,
        requests: TickRequests::take(requests, entities),
        viewer: around.viewer(),
        spring_tuning: around.spring_tuning.clone(),
    };
    let shared = &mut engine.shared;
    for_each_side_by_side(characters.iter_mut().collect(), |character| {
        character.prepare(&tick, shared);
    });
    follow_graph_clips(shared, &mut characters, time.deterministic);
    let evaluated = for_each_side_by_side(characters, |character| {
        (character.entity, character.evaluate(&tick, shared))
    });

    let mut stats = StepStats::default();
    for (entity, character) in evaluated {
        stats.add(&character.stats);
        for notify in character.notifies {
            notifies.write(AnimationNotifyMessage {
                source: entities.make_ref(entity),
                ..notify
            });
        }
    }
    stats.duration_ms = started.elapsed().as_secs_f64() * 1000.0;
    engine.last_step = stats;
    if is_advancing {
        state.steps_executed += 1;
    }
}

/// Few are done by this thread alone: waking others takes longer than that when the machine is busy.
fn for_each_side_by_side<T: Send, R: Send>(
    items: Vec<T>,
    work: impl Fn(T) -> R + Send + Sync,
) -> Vec<R> {
    const WORTH_WAKING_THREADS: usize = 24;
    if items.len() < WORTH_WAKING_THREADS {
        return items.into_iter().map(work).collect();
    }
    // A share for each thread, small enough to even out characters of different cost.
    let share = items.len() / (rayon::current_num_threads() * 8) + 1;
    let items = items.into_par_iter().with_min_len(share);
    items.map(work).collect()
}

impl StepStats {
    fn add(&mut self, other: &Self) {
        self.evaluated_entities += other.evaluated_entities;
        self.throttled_entities += other.throttled_entities;
        self.evaluated_joints += other.evaluated_joints;
        self.spring_entities += other.spring_entities;
        self.spring_joints += other.spring_joints;
        self.spring_joints_over_budget += other.spring_joints_over_budget;
    }
}

/// Keeps the clips of every graph in use loaded and drops those of the others.
fn follow_graph_clips(shared: &mut Shared, characters: &mut [Character], wait: bool) {
    for character in &mut *characters {
        if let (Some(graph), Next::Evaluate { .. }) = (&character.graph, &character.next) {
            shared.use_graph(graph, character.cache);
        }
    }
    shared
        .graph_clips
        .retain(|(graph_use, _)| Arc::strong_count(graph_use) > 1);
    let in_use: HashSet<*const GraphUse> = characters
        .iter()
        .filter(|character| {
            character.graph.is_some() && matches!(character.next, Next::Evaluate { .. })
        })
        .filter_map(|character| character.cache.graph_use.as_ref().map(Arc::as_ptr))
        .collect();
    for (graph_use, clips) in &mut shared.graph_clips {
        if in_use.contains(&Arc::as_ptr(graph_use)) {
            let GraphUse { graph, bound } = &**graph_use;
            clips.follow(graph, bound, &shared.assets, &shared.rigs, wait);
        }
    }
}

impl<'a> Character<'a> {
    fn new(
        (entity, mesh, run, mesh_run, cache, spring_run, parts): (
            EntityId,
            &'a SkinnedMesh,
            &'a mut AnimatorRuntime,
            &'a mut SkinnedMeshRuntime,
            &'a mut AnimationCacheRuntime,
            Option<&'a mut SpringBoneRuntime>,
            <CharacterParts as plana_world::query::QueryData>::Item<'a>,
        ),
    ) -> Self {
        let ((transform, animator, clip_player, graph_player, input), looks) = parts;
        let (foot_run, look_at, hand_ik, expression, spring) = looks;
        Self {
            entity,
            mesh,
            run,
            mesh_run,
            cache,
            spring_run,
            transform,
            animator,
            clip_player: clip_player.filter(|_| animator.is_some()),
            graph_player: graph_player.filter(|_| animator.is_some()),
            input: input.unwrap_or(&STANDING),
            foot_run,
            look_at,
            hand_ik,
            expression,
            spring,
            corrects_pose: graph_player.is_some(),
            graph: None,
            leader: None,
            needs_pose: false,
            hosts_socket: false,
            out_of_sight: false,
            ticks_per_pose: 1,
            next: Next::Nothing,
        }
    }

    fn look_around(
        &mut self,
        entities: &Entities,
        around: &Surroundings,
        required: &RequiredPoses,
        assets: &AssetManager,
    ) {
        // What it carries feeds the game only where somebody is near.
        self.out_of_sight = around.out_of_sight.contains(self.entity);
        self.hosts_socket = required.socket_hosts.contains(&self.entity) && !self.out_of_sight;
        self.needs_pose = self.hosts_socket
            || required.leaders.contains(&self.entity)
            || around.is_shown(self.entity);
        self.leader = around
            .pose_leader(entities, assets, self.entity, self.mesh)
            .and_then(|leader| entities.find_ref(leader));
    }

    fn prepare(&mut self, tick: &Tick, shared: &Shared) {
        if !tick.time.is_paused() {
            self.run.pending_root_motion = RootMotionDelta::default();
        }
        self.start_clock(tick);
        self.warn_unknown_names(shared);
        self.apply_requests(tick);

        self.cache.leader = self.leader.take();
        if self.cache.leader.is_some() {
            *self.mesh_run = SkinnedMeshRuntime {
                shows_leader_pose: true,
                ..SkinnedMeshRuntime::default()
            };
            return;
        }
        self.mesh_run.shows_leader_pose = false;
        if !self.needs_pose && self.animator.is_none() {
            return;
        }
        let skeleton_before = self
            .cache
            .bound
            .as_ref()
            .map(|bound| bound.skeleton.clone());
        let Some(bound) = bind_skeleton(
            self.mesh,
            self.cache,
            &shared.assets,
            tick.time.deterministic,
        ) else {
            return;
        };
        let is_other_skeleton =
            skeleton_before.is_some_and(|before| !Arc::ptr_eq(&before, &bound.skeleton));
        if is_other_skeleton || !self.run.fits_joints(bound.skeleton.joints.len()) {
            self.run.forget_poses();
            *self.mesh_run = SkinnedMeshRuntime::default();
        }
        self.mesh_run.avatar.clone_from(&bound.avatar);
        if self.is_driven() {
            self.run.current_time_sec = self.run.external_time_sec;
            self.clip_player = None;
            self.graph_player = None;
            self.graph = None;
        }
        self.follow_spring_rig(&bound, &tick.spring_tuning);

        self.ticks_per_pose = match (&tick.viewer, self.transform) {
            (Some(viewer), Some(transform)) => viewer.ticks_per_pose(transform, bound.size_m),
            _ => 1,
        };
        self.mesh_run.looks_small = self.ticks_per_pose > 1;
        self.run.only_seen_small =
            self.mesh_run.looks_small && !self.hosts_socket && self.can_wait();
        if self.run.only_seen_small {
            self.stop_swinging();
        }
        self.next = self.plan_pose(tick);
    }

    /// The clock starts with the character and with every other clip of its clip player.
    fn start_clock(&mut self, tick: &Tick) {
        let clip = self
            .clip_player
            .and_then(|player| player.clip_asset_path.as_ref());
        if clip != self.run.clock_clip_path.as_ref() {
            self.run.clock_clip_path = clip.cloned();
            self.run.clock_started = false;
        }
        if !self.run.clock_started {
            self.run.current_time_sec = self
                .animator
                .map_or(0.0, |animator| animator.start_time_sec);
            self.run.clock_started = tick.time.has_time_moved();
        }
    }

    fn is_driven(&self) -> bool {
        self.animator.is_some() && self.run.external_drive_applied
    }

    fn apply_requests(&mut self, tick: &Tick) {
        let Some(animator) = self.animator else {
            return;
        };
        let requests = &tick.requests;
        let drive = requests.drives.get(&self.entity);
        if let Some(drive) = drive {
            self.run.external_clip_path = Some(drive.clip_path.clone());
            self.run.external_time_sec = drive.time_sec;
            if let Some(spring) = self.spring_run.as_mut().filter(|_| drive.cut) {
                spring.simulation.reset();
            }
        }
        // A paused tick keeps the last drive, so the frames drawn until the next tick show the same pose.
        if tick.time.delta_sec > 0.0 || drive.is_some() {
            self.run.external_drive_applied = drive.is_some();
        }
        let asked = |slot| requests.montages.get(&(self.entity, slot)).copied();
        let (full_body, upper_body) = (asked(MontageSlot::FullBody), asked(MontageSlot::UpperBody));
        if let Some(montage) =
            full_body.filter(|&montage| self.can_play_montage(montage, MontageSlot::FullBody))
        {
            self.run.full_body_montage_restarts =
                montage.is_some() && montage == self.run.full_body_montage;
            self.run.full_body_montage = montage;
            self.run.full_body_montage_in_air = self.input.posture == Posture::Jumping;
        }
        if let Some(montage) =
            upper_body.filter(|&montage| self.can_play_montage(montage, MontageSlot::UpperBody))
        {
            self.run.upper_body_montage = montage;
            self.run.upper_body_time_sec = 0.0;
            self.run.active_upper_body_layer = None;
        }
        self.land_hard();
        self.run
            .aim_at_state(animator, self.graph_player, self.input.posture);
    }

    fn land_hard(&mut self) {
        let lands = self.run.active_state == Posture::Jumping
            && self.input.posture == Posture::Grounded
            && self.run.full_body_montage.is_none();
        let Some(graph) = self.graph.as_ref().filter(|_| lands) else {
            return;
        };
        let state = graph.states.get(&self.run.active_state_key());
        let landing = state.and_then(|state| state.landing.as_ref());
        let fall_speed_mps = self.run.locomotion.fall_speed_mps;
        let hard = landing.and_then(|landing| {
            landing.hard_landing(fall_speed_mps, self.input.locomotion_speed_mps)
        });
        if hard.is_some() {
            self.run.full_body_montage = hard;
            // The clip bends the knees itself.
            self.run.locomotion.fall_speed_mps = 0.0;
        }
    }

    fn can_play_montage(&self, montage: Option<StringId>, slot: MontageSlot) -> bool {
        if self.graph_player.is_none() && slot == MontageSlot::FullBody {
            log::warn!(
                "AnimationMontageRequest '{}' ignored: the entity plays no animation graph, which the slot FullBody \
                 needs",
                montage.map_or("", StringId::text)
            );
            return false;
        }
        let Some(name) = montage.filter(|&montage| !is_clip_path(montage)) else {
            return true;
        };
        let has_state = |graph: &Arc<AnimationGraph>| graph.states.contains_key(&name);
        let is_state = self.graph.as_ref().is_some_and(has_state);
        let is_layer = self.has_upper_body_layer(name);
        let (can_play, wanted, hint) = match slot {
            MontageSlot::FullBody if is_layer => (
                is_state,
                "state",
                "; it is an upper body layer, for the slot UpperBody",
            ),
            MontageSlot::FullBody => (is_state, "state", ""),
            MontageSlot::UpperBody if is_state => (
                is_layer,
                "upper body layer",
                "; it is a state, for the slot FullBody",
            ),
            MontageSlot::UpperBody => (is_layer, "upper body layer", ""),
        };
        if !can_play {
            log::warn!(
                "AnimationMontageRequest ignored: animation graph '{}' has no {wanted} '{name}'{hint}",
                self.graph_path()
            );
        }
        can_play
    }

    /// For messages.
    fn graph_path(&self) -> &str {
        let path = self.graph_player.and_then(|player| player.graph.as_deref());
        path.unwrap_or_default()
    }

    fn has_upper_body_layer(&self, name: StringId) -> bool {
        let is_known = |graph: &Arc<AnimationGraph>| graph.upper_body_layers.contains_key(&name);
        self.graph.as_ref().is_some_and(is_known)
    }

    fn warn_unknown_names(&self, shared: &Shared) {
        let graph_path = self.graph_path();
        let warn = |field: &str, name: StringId, wanted: &str| {
            let name = name.text();
            if shared.is_first_report(format!("{graph_path} {field} {name}")) {
                log::warn!(
                    "{field} '{name}' plays nothing: animation graph '{graph_path}' has no {wanted}"
                );
            }
        };
        if let (Some(player), Some(graph)) = (self.graph_player, &self.graph)
            && let Some(state) = player.custom_state_name
            && !graph.states.contains_key(&state)
            && player.override_clip_path.is_none()
        {
            warn(
                "AnimationGraphPlayer custom_state_name",
                state,
                "such state",
            );
        }
        let layer = self
            .animator
            .and_then(|animator| animator.upper_body_layer)
            .filter(|&layer| !is_clip_path(layer) && !self.has_upper_body_layer(layer));
        if let Some(layer) = layer {
            warn("Animator upper_body_layer", layer, "such upper body layer");
        }
    }

    fn stop_swinging(&mut self) {
        if let Some(run) = self.spring_run.as_mut()
            && run.simulation.initialized
        {
            run.simulation.reset();
        }
        self.spring = None;
    }

    fn follow_spring_rig(&mut self, bound: &Arc<BoundSkeleton>, tuning: &SpringBoneTuning) {
        if self.spring_run.is_none() {
            return;
        }
        let springs = bound
            .avatar
            .as_ref()
            .map(|avatar| &avatar.spring_bones)
            .filter(|springs| !springs.springs.is_empty());
        let is_enabled = tuning.enabled && self.spring.is_some_and(|spring| spring.enabled);
        let Some(springs) = springs.filter(|_| is_enabled) else {
            self.stop_swinging();
            return;
        };
        let max_joints = tuning.max_joints_per_entity;
        let known = self.cache.spring_rig.as_ref();
        if known.is_some_and(|rig| Arc::ptr_eq(&rig.bound, bound) && rig.max_joints == max_joints) {
            return;
        }
        let rig = SpringBoneRig::new(&bound.skeleton, springs, max_joints);
        if rig.joints_over_budget > 0 {
            log::warn!(
                "SpringBone budget of {max_joints} joints per entity leaves {} swinging joints unsimulated; raise \
                 max_joints_per_entity of the spring_bone tuning",
                rig.joints_over_budget
            );
        }
        self.cache.spring_rig = Some(BoundSpringRig {
            rig,
            bound: bound.clone(),
            max_joints,
        });
    }

    /// What hangs on a bone and a body moved by physics feed the game.
    fn can_wait(&self) -> bool {
        let run = &*self.run;
        !self.mesh_run.model_matrices.is_empty()
            && !run.ragdoll_driven
            && (self.animator.is_none() || run.target_state != Posture::Ragdoll)
    }

    /// The time of a pose that was left out is added to the next one.
    fn plan_pose(&mut self, tick: &Tick) -> Next {
        let delta_sec = tick.time.delta_sec;
        if !self.needs_pose {
            if self.out_of_sight && !self.run.ragdoll_driven {
                self.run.free_poses();
                self.mesh_run.free_poses();
            }
            self.run.since_last_pose_sec = 0.0;
            return Next::Evaluate {
                posing: Posing::Hidden,
                since_last_pose_sec: 0.0,
            };
        }
        if delta_sec <= 0.0 {
            return Next::Evaluate {
                posing: Posing::Now,
                since_last_pose_sec: delta_sec,
            };
        }
        self.run.since_last_pose_sec += delta_sec;
        let turn = u64::from(self.entity.index) + tick.state.steps_executed;
        if self.run.only_seen_small && !turn.is_multiple_of(self.ticks_per_pose) {
            return Next::Evaluate {
                posing: Posing::NextTick,
                since_last_pose_sec: 0.0,
            };
        }
        Next::Evaluate {
            posing: Posing::Now,
            since_last_pose_sec: std::mem::take(&mut self.run.since_last_pose_sec),
        }
    }

    fn evaluate(mut self, tick: &Tick, shared: &Shared) -> Evaluated {
        let mut result = Evaluated::default();
        let Next::Evaluate {
            posing,
            since_last_pose_sec,
        } = self.next
        else {
            return result;
        };
        let Some(bound) = self.cache.bound.clone() else {
            return result;
        };
        let graph_use = self.cache.graph_use.clone();
        let animated = self.play(&bound, graph_use.as_ref(), shared, tick.time.deterministic);
        let spring = match (self.spring, self.spring_run, &self.cache.spring_rig) {
            (Some(component), Some(run), Some(rig)) => {
                result.stats.spring_entities = 1;
                result.stats.spring_joints = rig.rig.sim_joints.len();
                result.stats.spring_joints_over_budget = rig.rig.joints_over_budget;
                (!rig.rig.sim_joints.is_empty()).then_some(SwingingBones {
                    component,
                    run,
                    tuning: &tick.spring_tuning,
                    tick_sec: tick.time.delta_sec,
                    sim_time_sec: tick.state.sim_time_sec,
                })
            }
            _ => None,
        };
        let mut item = WorkItem {
            entity: self.entity,
            delta_sec: tick.time.delta_sec,
            posing,
            since_last_pose_sec,
            held_by_tools: tick.time.is_paused_by_tools(),
            bound,
            external_drive: self.animator.is_some() && self.run.external_drive_applied,
            corrects_pose: self.corrects_pose,
            cache: self.cache,
            run: self.run,
            mesh_run: self.mesh_run,
            animated,
            foot_run: self.foot_run,
            input: self.input,
            look_at: self.look_at,
            hand_ik: self.hand_ik,
            expression: self.expression,
            place: self
                .transform
                .map_or_else(EntityPlace::default, |transform| {
                    EntityPlace::new(transform, self.input.ground_travel_m)
                }),
            spring,
            root_offset: None,
            root_motion: None,
            upper_body_pose_sec: None,
            notifies: Vec::new(),
            hold_ragdoll_pose: false,
            animated_pose: false,
            matrices_current: false,
            playback_delta_sec: 0.0,
            pose_playback_delta_sec: 0.0,
            previous_time_sec: 0.0,
        };
        let thread = rayon::current_thread_index().map_or(0, |index| index + 1);
        let scratches = &shared.scratches;
        let mut scratch = scratches[thread % scratches.len()]
            .lock()
            .unwrap_or_else(PoisonError::into_inner);
        evaluate(&mut item, &mut scratch);

        if posing == Posing::Now {
            result.stats.evaluated_entities = 1;
            result.stats.evaluated_joints = item.mesh_run.skinning_matrices.matrices().len();
        }
        result.stats.throttled_entities = u32::from(posing == Posing::NextTick);
        result.notifies = item.notifies;
        result
    }

    /// What the character plays now, with every clip that is loaded.
    fn play<'t>(
        &mut self,
        bound: &BoundSkeleton,
        graph_use: Option<&'t Arc<GraphUse>>,
        shared: &'t Shared,
        wait: bool,
    ) -> Option<Animated<'t>> {
        static LOOPING_OVERRIDE: StateClip = {
            let mut state = StateClip::DEFAULT;
            state.looping = true;
            state
        };
        static CLIP_MONTAGE: StateClip = StateClip::DEFAULT;
        static NO_LAYER: UpperBodyLayer = UpperBodyLayer::DEFAULT;
        static UPPER_BODY_CLIP_MONTAGE: UpperBodyLayer = {
            let mut layer = UpperBodyLayer::DEFAULT;
            layer.looping = false;
            layer
        };
        let animator = self.animator?;
        let (assets, rigs) = (&shared.assets, &shared.rigs);
        let cache = &mut *self.cache;
        let run = &*self.run;

        let graph = graph_use.filter(|_| self.graph.is_some());
        let graph_clips =
            graph.and_then(|graph_use| Some((graph_use, shared.clips_of(graph_use)?)));
        let mut upper_layer = UpperLayer {
            settings: &NO_LAYER,
            clip: ClipRef::default(),
        };
        if let Some(layer) = run.target_upper_body_layer
            && run.target_upper_body_weight > 1e-3
        {
            let of_graph = graph_clips.and_then(|(graph_use, clips)| {
                let settings = graph_use.graph.upper_body_layers.get(&layer)?;
                Some((settings, clips.upper_body.get(&layer)?))
            });
            if let Some((settings, clip)) = of_graph {
                upper_layer.settings = settings;
                upper_layer.clip = clip.clone();
            } else if is_clip_path(layer) {
                if run.upper_body_montage.is_some() {
                    upper_layer.settings = &UPPER_BODY_CLIP_MONTAGE;
                }
                let slot = &mut cache.upper_body_clip;
                upper_layer.clip = slot.resolve(layer.text(), bound, assets, rigs, wait);
            }
        }

        if let Some(path) = (run.external_clip_path.as_ref()).filter(|_| run.external_drive_applied)
        {
            let slot = &mut cache.player_clip;
            let clip = slot.resolve(path.as_str(), bound, assets, rigs, wait);
            return Some(Animated {
                animator: Animator {
                    playing: false,
                    ..animator.clone()
                },
                player: Player::Clip(PlayedClip {
                    clip,
                    looping: false,
                    extract_root_motion: false,
                }),
                upper_layer,
            });
        }
        let player = if let Some(player) = self.clip_player {
            let path = player.clip_asset_path.as_deref().unwrap_or_default();
            Player::Clip(PlayedClip {
                clip: cache.player_clip.resolve(path, bound, assets, rigs, wait),
                looping: player.looping,
                extract_root_motion: player.extract_root_motion,
            })
        } else if let (Some(player), Some((graph_use, clips))) = (self.graph_player, graph_clips) {
            let graph = &*graph_use.graph;
            let mut played = PlayedGraph::new(graph, clips, run);
            if run.target_state == Posture::CustomState && graph.find_target_state(run).is_none() {
                let (state, path) = match run.full_body_montage {
                    Some(clip) => (&CLIP_MONTAGE, Some(clip.text())),
                    None => (&LOOPING_OVERRIDE, player.override_clip_path.as_deref()),
                };
                if let Some(path) = path {
                    played.state = state;
                    let slot = &mut cache.clip_outside_graph;
                    played.state_clip = slot.resolve(path, bound, assets, rigs, wait);
                }
            }
            Player::Graph(played)
        } else {
            Player::None
        };
        Some(Animated {
            animator: animator.clone(),
            player,
            upper_layer,
        })
    }
}

fn is_clip_path(name: StringId) -> bool {
    name.text().contains('/')
}

impl EntityPlace {
    fn new(transform: &Transform, ground_travel_m: DVec3) -> Self {
        let WorldPosition { x, y, z } = transform.position;
        Self {
            position: transform.position,
            position_on_ground: WorldPosition::new(
                x - ground_travel_m.x,
                y - ground_travel_m.y,
                z - ground_travel_m.z,
            ),
            rotation: transform.rotation,
            scale: transform.scale,
            teleport_serial: transform.teleport_serial,
        }
    }
}

/// None while the skeleton is not there to pose.
fn bind_skeleton(
    mesh: &SkinnedMesh,
    cache: &mut AnimationCacheRuntime,
    assets: &AssetManager,
    wait: bool,
) -> Option<Arc<BoundSkeleton>> {
    let skeleton = follow_skeleton(mesh, cache, assets, wait)?;
    let path = match (&mesh.avatar_asset_path, &mesh.skeleton_asset_path) {
        (Some(avatar), _) => avatar.as_str(),
        (None, Some(skeleton)) => skeleton.as_str(),
        (None, None) => return None,
    };
    let known = cache
        .bound
        .as_ref()
        .filter(|bound| Arc::ptr_eq(&bound.skeleton, &skeleton) && bound.avatar_path == path);
    if let Some(known) = known.filter(|bound| bound.avatar.is_some()) {
        return Some(known.clone());
    }
    let avatar = assets.find_or_load_avatar(path);
    if let Some(known) = known.filter(|_| avatar.is_none()) {
        return Some(known.clone());
    }
    let bound = Arc::new(BoundSkeleton::new(skeleton, path, avatar));
    cache.root_yaw_base = None;
    cache.bound = Some(bound.clone());
    Some(bound)
}

/// None while it loads or when it has no joints.
pub(crate) fn follow_skeleton(
    mesh: &SkinnedMesh,
    cache: &mut AnimationCacheRuntime,
    assets: &AssetManager,
    wait: bool,
) -> Option<Arc<Skeleton>> {
    let path = mesh.skeleton_asset_path.as_ref()?;
    let skeleton = cache.skeleton.follow(assets, path.as_str(), wait)?;
    (!skeleton.joints.is_empty()).then(|| skeleton.clone())
}
