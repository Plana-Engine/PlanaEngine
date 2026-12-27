use std::ops::{Deref, DerefMut};

use plana_anim::components::FootPlacementRuntime;
use plana_anim::shown_pose::ShownPoses;
use plana_asset::humanoid::BoneId;
use plana_core::angle::Degrees;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::{ThirdPersonCamera, ThirdPersonCameraRuntime};
use plana_physics::character::CharacterControllerRuntime;
use plana_physics::layers::DEFAULT_LAYER;
use plana_physics::queries::{MotionMask, Physics, PhysicsQueryFilter, Raycast};
use plana_playtest::{Held, Playtest};
use plana_world::components::{GAMEPLAY_WRITE, Transform};
use plana_world::entity::EntityId;
use third_person_sample::ThirdPersonSample;

/// The first level with the player's character in it.
pub struct Session {
    play: Playtest,
    pub player: EntityId,
}

impl Deref for Session {
    type Target = Playtest;
    fn deref(&self) -> &Playtest {
        &self.play
    }
}
impl DerefMut for Session {
    fn deref_mut(&mut self) -> &mut Playtest {
        &mut self.play
    }
}

pub fn facing(yaw_deg: f32) -> Quat {
    Quat::from_axis_angle(Vec3::Y, yaw_deg.to_radians())
}

impl Session {
    pub fn new() -> Self {
        Self::of(Playtest::new(Box::new(ThirdPersonSample)))
    }
    /// `None` on a machine that cannot draw.
    pub fn drawn(picture_size: (u32, u32)) -> Option<Self> {
        let mut play = Playtest::with_pictures(Box::new(ThirdPersonSample), picture_size)?;
        play.ticks(1);
        Some(Self::of(play))
    }
    fn of(play: Playtest) -> Self {
        let player = play.named("PlayerMannequin");
        Self { play, player }
    }

    pub fn place_player(&mut self, x: f64, y: f64, z: f64, yaw_deg: f32) {
        let player = self.player;
        self.teleport(player, WorldPosition::new(x, y, z), facing(yaw_deg));
    }
    pub fn walk_forward(&mut self, ticks: u64) {
        self.hold(ticks, Held::FORWARD);
    }
    pub fn set_camera(&mut self, yaw_deg: f32, pitch_deg: f32) {
        let camera = self.named("PlayerCamera");
        let (yaw_deg, pitch_deg) = (Degrees(yaw_deg), Degrees(pitch_deg));
        let world = self.world_and_edits().0;
        let rig = world.get_mut::<ThirdPersonCamera>(camera).unwrap();
        rig.start_yaw_deg = yaw_deg;
        rig.start_pitch_deg = pitch_deg;
        let look = world.get_mut_with::<ThirdPersonCameraRuntime>(&GAMEPLAY_WRITE, camera);
        let look = look.unwrap();
        look.orbit_yaw_deg = yaw_deg;
        look.orbit_pitch_deg = pitch_deg;
    }

    pub fn place(&self) -> &Transform {
        self.get(self.player)
    }
    pub fn at(&self) -> WorldPosition {
        self.place().position
    }
    pub fn character(&self) -> &CharacterControllerRuntime {
        self.get(self.player)
    }
    pub fn feet(&self) -> &FootPlacementRuntime {
        self.get(self.player)
    }

    pub fn bone(&self, bone: BoneId) -> WorldPosition {
        let poses = ShownPoses::of(&self.world);
        let joint = poses.avatar(self.player).unwrap().joint_index(bone);
        let model = poses.model_matrices(self.player)[joint.unwrap() as usize];
        self.place()
            .transform_point3(model.transform_point3(Vec3::ZERO))
    }
    pub fn ground_below(&self, position: WorldPosition) -> Option<f64> {
        let physics = Physics::of(&self.world).unwrap();
        let hit = physics.raycast_closest(&Raycast {
            origin: position.translated(Vec3::Y * 0.5),
            direction: Vec3::NEG_Y,
            max_distance_m: 4.0, // reaches the ground from a foot at the top of a jump
            filter: PhysicsQueryFilter {
                layers: physics.world().layer_mask([StringId::new(DEFAULT_LAYER)]),
                motions: MotionMask::STATIC,
                ignore: &[self.player],
                ..PhysicsQueryFilter::default()
            },
        });
        hit.map(|hit| hit.position.y)
    }
}
