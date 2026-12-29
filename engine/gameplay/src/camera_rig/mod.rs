//! Cameras that follow a character: behind its shoulder, at its eyes, or from a fixed angle.

mod drawn;
mod look;

use std::collections::BTreeMap;

use plana_core::angle::{Degrees, Radians};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{FloatExt, Vec3, WorldPosition, smoothing_blend, yaw_rad_of};
use plana_physics::queries::Physics;
use plana_world::components::{
    Camera, CameraRuntime, ChildOf, FollowLagRuntime, GAMEPLAY_WRITE, GameplayKey, GlobalTransform,
    Projection, Transform,
};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::input::actions::{InputBindingsParams, InputMouseMode};
use plana_world::query::{Query, With};
use plana_world::scheduler::Scheduler;
use plana_world::system::{ScopeOrder, SystemStage, WhilePaused};
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, Taker};
use plana_world::world::{Entities, MAX_PARENT_DEPTH, Request, World};
use plana_world::world_systems::ActiveCamera;
use plana_world::{Component, Reflect, SystemParam};

pub use drawn::DrawnCameraInput;
use look::{FreeRoom, Look, LookTurning};

use crate::player::{PlayerInputs, Players};
use crate::player_character_input::ListenedInputs;

/// 3rd-person spring-arm orbit camera controller with wall avoidance.
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera, Transform), root_only)]
pub struct ThirdPersonCamera {
    #[field(default = true)]
    pub enabled: bool,
    /// Player slot whose controlled character the camera follows while Target is unset
    pub follow_player_slot: u32,
    /// Uuid of an entity to follow instead of the player's character (cutscene, spectating)
    pub target: Option<EntityRef>,
    /// Entity game logic points the camera at instead of the target (e.g. a moving platform the player rides); unset =
    /// the target
    #[field(read_only, transient)]
    pub pivot_override: Option<EntityRef>,
    pub start_yaw_deg: Degrees,
    #[field(default = Degrees(-16.0))]
    pub start_pitch_deg: Degrees,
    #[field(default = 3.6, at_least = 0.2)]
    pub arm_length_m: f32,
    #[field(default = Vec3::new(0.0, 1.52, 0.0))]
    pub pivot_offset_m: Vec3,
    #[field(default = Vec3::new(0.36, 0.06, 0.0))]
    pub shoulder_offset_m: Vec3,
    #[field(default = 0.22, at_least = 0.02)]
    pub probe_sphere_radius_m: f32,
    #[field(default = 7.5, at_least = 0.0)]
    pub collision_recover_rate_per_sec: f32,
    #[field(default = Degrees(-70.0), range(-90.0, 0.0))]
    pub pitch_min_deg: Degrees,
    #[field(default = Degrees(52.0), range(0.0, 90.0))]
    pub pitch_max_deg: Degrees,
    #[field(default = 0.22, at_least = 0.0)]
    pub look_sensitivity_deg_per_unit: f32,
    #[field(default = Degrees(58.0), range(20.0, 130.0))]
    pub fov_deg: Degrees,
}

/// Look direction and spring-arm length the camera rig computed (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = ThirdPersonCamera)]
pub struct ThirdPersonCameraRuntime {
    pub orbit_yaw_deg: Degrees,
    #[field(default = Degrees(-16.0))]
    pub orbit_pitch_deg: Degrees,
    #[field(default = 3.6)]
    pub current_arm_length_m: f32,
    // How far out to the shoulder the camera is: a wall beside the character leaves less room.
    #[field(default = 1.0)]
    pub shoulder_fraction: f32,
    pub wall_occluded: bool,
    pub followed: Option<EntityRef>,
    pub has_started: bool,
}

/// First-person camera at the target character's eyes, turned by the look input.
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera, Transform), root_only)]
pub struct FirstPersonCamera {
    #[field(default = true)]
    pub enabled: bool,
    /// Player slot whose controlled character the camera rides on while Target is unset
    pub follow_player_slot: u32,
    /// Uuid of a character to ride on instead of the player's character (cutscene, spectating)
    pub target: Option<EntityRef>,
    #[field(default = Vec3::new(0.0, 1.6, 0.0))]
    pub eye_offset_m: Vec3,
    /// Turn away from where the character faces when the camera begins to ride on it
    pub start_yaw_deg: Degrees,
    pub start_pitch_deg: Degrees,
    #[field(default = Degrees(-85.0), range(-90.0, 0.0))]
    pub pitch_min_deg: Degrees,
    #[field(default = Degrees(85.0), range(0.0, 90.0))]
    pub pitch_max_deg: Degrees,
    #[field(default = 0.22, at_least = 0.0)]
    pub look_sensitivity_deg_per_unit: f32,
    #[field(default = Degrees(75.0), range(20.0, 130.0))]
    pub fov_deg: Degrees,
}

/// Look direction the first-person rig computed (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = FirstPersonCamera)]
pub struct FirstPersonCameraRuntime {
    pub yaw_deg: Degrees,
    pub pitch_deg: Degrees,
    pub followed: Option<EntityRef>,
    pub has_started: bool,
}

/// Camera that follows the target character at one fixed angle and distance (top, side or quarter view); the look
/// input does not turn it.
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera, Transform), root_only)]
pub struct FixedAngleCamera {
    #[field(default = true)]
    pub enabled: bool,
    /// Player slot whose controlled character the camera follows while Target is unset
    pub follow_player_slot: u32,
    /// Uuid of an entity to follow instead of the player's character (cutscene, spectating)
    pub target: Option<EntityRef>,
    /// Turn around the up axis; 0 looks along -Z, and the player walks up the screen along it
    pub yaw_deg: Degrees,
    /// Tilt as in a Transform rotation (positive looks up): -90 = top view, 0 = side view
    #[field(default = Degrees(-55.0), range(-90.0, 90.0))]
    pub pitch_deg: Degrees,
    /// Distance from the pivot back along the view
    #[field(default = 14.0, at_least = 0.1)]
    pub distance_m: f32,
    /// Point above the target the camera looks at
    #[field(default = Vec3::new(0.0, 1.0, 0.0))]
    pub pivot_offset_m: Vec3,
    /// Vertical field of view of a perspective Projection
    #[field(default = Degrees(40.0), range(20.0, 130.0))]
    pub fov_deg: Degrees,
}

/// Turns a camera rig to look along a yaw and pitch
#[derive(Clone, Debug, Reflect)]
pub struct CameraAimRequest {
    /// Uuid of the camera rig entity
    pub camera: EntityRef,
    pub yaw_deg: Degrees,
    /// Tilt as in a Transform rotation: positive looks up
    pub pitch_deg: Degrees,
}
impl Request for CameraAimRequest {}

pub fn register_camera_rig_types(world: &mut World) {
    world.register::<ThirdPersonCamera>();
    world.register::<ThirdPersonCameraRuntime>();
    world.register::<FirstPersonCamera>();
    world.register::<FirstPersonCameraRuntime>();
    world.register::<FixedAngleCamera>();
    world.register_request::<CameraAimRequest>();
}

/// A camera that follows a character.
pub trait CameraRig {
    /// What the camera follows: its target, or the character of its player. `None` while the rig is off.
    fn followed(&self, players: &Players) -> Option<EntityId>;
}
macro_rules! camera_rig {
    ($($rig:ident)*) => {
        $(impl CameraRig for $rig {
            fn followed(&self, players: &Players) -> Option<EntityId> {
                self.enabled
                    .then(|| players.followed(self.target, self.follow_player_slot))
                    .flatten()
            }
        })*
    };
}
camera_rig!(ThirdPersonCamera FirstPersonCamera FixedAngleCamera);

impl ThirdPersonCamera {
    /// What the camera turns around: the override while that is placed in the world, else what it follows.
    pub(crate) fn pivot(
        &self,
        entities: &Entities,
        followed: EntityId,
        is_placed: impl Fn(EntityId) -> bool,
    ) -> EntityId {
        entities
            .resolve(&self.pivot_override)
            .filter(|&pivot| is_placed(pivot))
            .unwrap_or(followed)
    }
}

type AimByCamera = BTreeMap<EntityId, CameraAimRequest>;

/// What a rig that the look input turns keeps from tick to tick.
struct LookMemory<'a> {
    yaw: &'a mut Degrees,
    pitch: &'a mut Degrees,
    followed: &'a mut Option<EntityRef>,
    has_started: &'a mut bool,
}

struct SteppedLook {
    look: Look,
    /// The rig begins with its start values in this tick.
    starts: bool,
    /// It follows something else than before.
    is_cut: bool,
}

#[derive(SystemParam)]
pub struct RigWorld<'w> {
    entities: &'w Entities,
    time: Res<'w, FixedTime>,
    inputs: Res<'w, PlayerInputs>,
    listened: Res<'w, ListenedInputs>,
    players: Players<'w>,
    physics: Physics<'w>,
    parents: Query<'w, &'static ChildOf>,
    globals: Query<'w, &'static GlobalTransform>,
}

type Places<'w> = Query<'w, &'static mut Transform>;

impl RigWorld<'_> {
    fn root_of(&self, places: &Places, entity: EntityId) -> EntityId {
        let mut root = entity;
        for _ in 0..MAX_PARENT_DEPTH {
            let parent = self.parents.get(root);
            match parent.and_then(|child_of| self.entities.resolve(&child_of.parent)) {
                Some(parent) if places.contains(parent) => root = parent,
                _ => break,
            }
        }
        root
    }

    fn yaw_of(&self, places: &Places, entity: EntityId) -> Option<Degrees> {
        let rotation = if self.root_of(places, entity) == entity {
            places.get(entity)?.rotation
        } else {
            self.globals.get(entity)?.rotation
        };
        Some(Radians(yaw_rad_of(rotation * Vec3::NEG_Z)).into())
    }

    /// This tick's global transforms are not made yet: a child is where it was, moved by what its topmost parent
    /// moved. `None` for an entity without a place.
    fn position_of(&self, places: &Places, entity: EntityId) -> Option<WorldPosition> {
        let root = self.root_of(places, entity);
        let root_position = places.get(root)?.position;
        if root == entity {
            return Some(root_position);
        }
        let root_moved_m = root_position.offset_from(self.globals.get(root)?.position);
        Some(self.globals.get(entity)?.position + root_moved_m)
    }

    fn step_look(
        &self,
        aim: Option<&CameraAimRequest>,
        followed: EntityId,
        start: Look,
        turning: LookTurning,
        memory: LookMemory,
    ) -> SteppedLook {
        let mut is_cut = false;
        if self.entities.uuid(followed) != memory.followed.map(|before| before.id) {
            // The first one it follows is no cut.
            is_cut = memory.followed.is_some();
            *memory.has_started &= !is_cut;
            *memory.followed = self.entities.find_ref(followed);
        }
        let starts = !*memory.has_started;
        let mut look = Look {
            yaw: *memory.yaw,
            pitch: *memory.pitch,
        };
        if starts {
            look = start;
            *memory.has_started = self.time.has_time_moved() || aim.is_some();
        }
        if let Some(aim) = aim {
            look = Look {
                yaw: aim.yaw_deg.wrap_signed(),
                pitch: turning.limit_pitch(aim.pitch_deg),
            };
        }
        if !self.time.is_paused()
            && let Some((_, player)) = self.players.controlling(followed)
        {
            let axis = self.listened.for_player(player).look;
            let looked = axis.map(|axis| self.inputs.for_player(player).axis_2d(axis));
            look = look.turned_by(looked.unwrap_or_default(), turning);
        }
        (*memory.yaw, *memory.pitch) = (look.yaw, look.pitch);
        SteppedLook {
            look,
            starts,
            is_cut,
        }
    }

    fn third_person_place(
        &self,
        places: &Places,
        aim: Option<&CameraAimRequest>,
        rig: &ThirdPersonCamera,
        run: &mut ThirdPersonCameraRuntime,
        lag: Option<&mut FollowLagRuntime>,
    ) -> Option<RigPlace> {
        let followed = rig.followed(&self.players)?;
        self.position_of(places, followed)?;
        let start = Look {
            yaw: rig.start_yaw_deg,
            pitch: rig.start_pitch_deg,
        };
        let memory = LookMemory {
            yaw: &mut run.orbit_yaw_deg,
            pitch: &mut run.orbit_pitch_deg,
            followed: &mut run.followed,
            has_started: &mut run.has_started,
        };
        let stepped = self.step_look(aim, followed, start, rig.into(), memory);
        let look = stepped.look;
        if stepped.starts {
            run.current_arm_length_m = rig.arm_length_m;
            run.shoulder_fraction = 1.0;
        }

        let pivot = rig.pivot(self.entities, followed, |entity| places.contains(entity));
        let room = FreeRoom {
            physics: &self.physics,
            rig,
            ignore: [followed, pivot],
        };
        let mut center = self
            .position_of(places, pivot)?
            .translated(rig.pivot_offset_m);
        if let Some(lag) = lag {
            lag.behind_m = lag.behind_m * room.fraction_of(center, lag.behind_m);
            center = center.translated(lag.behind_m);
        }
        let recovered = smoothing_blend(rig.collision_recover_rate_per_sec, self.time.delta_sec);
        // In at once, so the camera never enters a wall; back out smoothly.
        let follow = |current: f32, free: f32| {
            if free < current {
                free
            } else {
                current.lerp(free, recovered)
            }
        };
        run.shoulder_fraction = follow(run.shoulder_fraction, room.shoulder_fraction(center, look));
        let shoulder = center.translated(rig.shoulder_at(look) * run.shoulder_fraction);
        let free_arm_m = room.arm_length_m(shoulder, look);
        run.wall_occluded = free_arm_m < rig.arm_length_m;
        run.current_arm_length_m = follow(run.current_arm_length_m, free_arm_m);
        Some(RigPlace {
            position: shoulder.translated(-look.forward() * run.current_arm_length_m),
            look,
            is_cut: stepped.is_cut,
        })
    }

    fn first_person_place(
        &self,
        places: &Places,
        aim: Option<&CameraAimRequest>,
        rig: &FirstPersonCamera,
        run: &mut FirstPersonCameraRuntime,
    ) -> Option<RigPlace> {
        let followed = rig.followed(&self.players)?;
        let position = self.position_of(places, followed)?;
        let start = Look {
            yaw: (self.yaw_of(places, followed)? + rig.start_yaw_deg).wrap_signed(),
            pitch: rig.start_pitch_deg,
        };
        let memory = LookMemory {
            yaw: &mut run.yaw_deg,
            pitch: &mut run.pitch_deg,
            followed: &mut run.followed,
            has_started: &mut run.has_started,
        };
        let stepped = self.step_look(aim, followed, start, rig.into(), memory);
        Some(RigPlace {
            position: position.translated(rig.eye_offset_m),
            look: stepped.look,
            is_cut: stepped.is_cut,
        })
    }

    fn fixed_angle_place(
        &self,
        places: &Places,
        rig: &FixedAngleCamera,
        lag: Option<&FollowLagRuntime>,
    ) -> Option<RigPlace> {
        let followed = rig.followed(&self.players)?;
        let look = Look {
            yaw: rig.yaw_deg,
            pitch: rig.pitch_deg,
        };
        let pivot = self
            .position_of(places, followed)?
            .translated(rig.pivot_offset_m)
            .translated(lag.map_or(Vec3::ZERO, |lag| lag.behind_m));
        Some(RigPlace {
            position: pivot.translated(-look.forward() * rig.distance_m),
            look,
            is_cut: false,
        })
    }
}

/// Where a rig puts its camera.
struct RigPlace {
    position: WorldPosition,
    look: Look,
    is_cut: bool,
}

impl RigPlace {
    fn give_to(self, fov: Degrees, transform: &mut Transform, projection: Option<&mut Projection>) {
        transform.position = self.position;
        transform.rotation = self.look.rotation();
        if self.is_cut {
            transform.mark_teleported();
        }
        if let Some(projection) = projection {
            projection.fov_y_deg = fov;
        }
    }
}

type ThirdPersonCameras<'w> = Query<
    'w,
    (
        EntityId,
        &'static ThirdPersonCamera,
        &'static mut ThirdPersonCameraRuntime,
    ),
    With<Camera>,
>;
type FirstPersonCameras<'w> = Query<
    'w,
    (
        EntityId,
        &'static FirstPersonCamera,
        &'static mut FirstPersonCameraRuntime,
    ),
    With<Camera>,
>;

pub fn step_camera_rigs(
    rigs: RigWorld,
    mut aims: Taker<CameraAimRequest>,
    mut third_person: ThirdPersonCameras,
    mut first_person: FirstPersonCameras,
    fixed_angle: Query<(EntityId, &FixedAngleCamera), With<Camera>>,
    shown: Query<&CameraRuntime>,
    mut lags: Query<&mut FollowLagRuntime>,
    mut projections: Query<&mut Projection>,
    mut places: Places,
) {
    let aims: AimByCamera = (aims.take().into_iter())
        .filter_map(|aim| Some((rigs.entities.resolve(&aim.camera)?, aim)))
        .collect();
    let mut put = |places: &mut Places, camera, place: Option<RigPlace>, fov| {
        if (shown.get(camera)).is_some_and(|run| run.before_sequence.is_some()) {
            return;
        }
        if let (Some(place), Some(mut transform)) = (place, places.get_mut(camera)) {
            transform.edit(|transform| place.give_to(fov, transform, projections.get_mut(camera)));
        }
    };
    for (camera, rig, run) in &mut third_person {
        let mut lag = lags.get(camera).cloned();
        let place = rigs.third_person_place(&places, aims.get(&camera), rig, run, lag.as_mut());
        if let (Some(lag), Some(mut stored)) = (lag, lags.get_mut(camera)) {
            stored.set(lag);
        }
        put(&mut places, camera, place, rig.fov_deg);
    }
    for (camera, rig, run) in &mut first_person {
        let place = rigs.first_person_place(&places, aims.get(&camera), rig, run);
        put(&mut places, camera, place, rig.fov_deg);
    }
    for (camera, rig) in &fixed_angle {
        let place = rigs.fixed_angle_place(&places, rig, lags.get(camera));
        put(&mut places, camera, place, rig.fov_deg);
    }
}

pub fn add_camera_rig_systems(systems: &mut Scheduler) {
    systems
        .add_with(&GAMEPLAY_WRITE, SystemStage::Gameplay, step_camera_rigs)
        .before(plana_world::world_systems::sync_camera_transforms)
        .writes_only_with::<Camera>(ScopeOrder::AfterOthers)
        .writes_only_with::<ThirdPersonCamera>(ScopeOrder::AfterOthers)
        .writes_only_with::<FirstPersonCamera>(ScopeOrder::AfterOthers)
        .writes_only_with::<FixedAngleCamera>(ScopeOrder::AfterOthers)
        .in_pause(WhilePaused::RunsInAnyPause);
    systems.add_with(
        &GAMEPLAY_WRITE,
        SystemStage::Extract,
        drawn::place_drawn_camera,
    );
}

/// Whether the mouse turns the view of player 0, the only one with a mouse, instead of moving a pointer.
pub fn wants_mouse_lock(world: &World) -> bool {
    let players = Players::of(world);
    let bindings = world.tuning::<InputBindingsParams>();
    let mouse_mode = (bindings.contexts.get(&players.input_context_of(0)))
        .map_or(InputMouseMode::FollowsCamera, |context| context.mouse_mode);
    if mouse_mode != InputMouseMode::FollowsCamera {
        return mouse_mode == InputMouseMode::Locked;
    }
    let camera = world
        .resource::<ActiveCamera>()
        .and_then(|active| active.entity);
    let Some(camera) = camera else {
        return false;
    };
    let first_person = world.get::<FirstPersonCamera>(camera);
    let third_person = world.get::<ThirdPersonCamera>(camera);
    first_person
        .map_or_else(
            || third_person.and_then(|rig| rig.followed(&players)),
            |rig| rig.followed(&players),
        )
        .is_some()
}

pub fn inspect_camera_rigs(world: &World) -> Json {
    fn following<R: CameraRig + Component>(world: &World, players: &Players) -> usize {
        let rigs = world.query::<&R>();
        rigs.iter()
            .filter(|rig| rig.followed(players).is_some())
            .count()
    }
    let players = Players::of(world);
    let active = following::<FirstPersonCamera>(world, &players)
        + following::<ThirdPersonCamera>(world, &players)
        + following::<FixedAngleCamera>(world, &players);
    json_object! {
        "active_rigs": active as i64,
        "wants_mouse_lock": wants_mouse_lock(world),
    }
}
