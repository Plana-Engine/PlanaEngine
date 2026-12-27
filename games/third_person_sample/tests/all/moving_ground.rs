use plana_anim::components::LocomotionInputRuntime;
use plana_asset::humanoid::BoneId;
use plana_core::math::{DVec3, Quat, Vec3, WorldPosition};
use plana_gameplay::kinematic_mover::{KinematicMover, MoverMoveRequest};
use plana_physics::components::{BodyMotionKind, Collider, RigidBody};
use plana_world::components::Transform;
use plana_world::entity::EntityId;

use crate::session::Session;

/// The player stands on a kinematic box far from the rest of the level.
struct Ride {
    session: Session,
    platform: EntityId,
}

impl Ride {
    fn new() -> Self {
        const HALF_EXTENTS_M: Vec3 = Vec3::new(5.0, 0.25, 12.0);
        const START: WorldPosition = WorldPosition::new(300.0, 20.0, 300.0);
        let mut session = Session::new();
        let world = session.world_and_edits().0;
        let platform = world.spawn("Platform");
        world.insert(platform, Transform::at(START.x, START.y, START.z));
        world.insert(
            platform,
            RigidBody {
                motion_kind: BodyMotionKind::Kinematic,
                ..RigidBody::default()
            },
        );
        world.insert(
            platform,
            Collider {
                half_extents_m: HALF_EXTENTS_M,
                ..Collider::default()
            },
        );
        world.insert(platform, KinematicMover::default());
        session.ticks(2);
        let top_m = START.y + f64::from(HALF_EXTENTS_M.y);
        session.place_player(START.x, top_m + 0.02, START.z, 0.0);
        session.ticks(120);
        assert!(session.character().is_grounded);
        Self { session, platform }
    }

    fn go(&mut self, offset_m: Vec3, duration_sec: f32) {
        let world = self.session.world_and_edits().0;
        let mover = world.get_mut::<KinematicMover>(self.platform).unwrap();
        mover.move_duration_sec = duration_sec;
        let mover = world.entities().make_ref(self.platform);
        world.send_request(MoverMoveRequest {
            mover,
            offset_m,
            rotation_offset: Quat::IDENTITY,
        });
    }

    /// From the platform: what stands still on it does not change.
    fn bone(&self, bone: BoneId) -> DVec3 {
        let platform = self.session.position(self.platform);
        self.session.bone(bone).offset_from(platform)
    }
    fn speed_mps(&self) -> f32 {
        let input = self
            .session
            .get::<LocomotionInputRuntime>(self.session.player);
        input.locomotion_speed_mps
    }
}

#[test]
fn a_player_on_a_lift_keeps_the_feet_on_it_and_the_body_over_them() {
    for rise_m in [3.0, -3.0] {
        let mut ride = Ride::new();
        let bones = [BoneId::LeftFoot, BoneId::Hips];
        let standing_m = bones.map(|bone| ride.bone(bone).y);
        ride.go(Vec3::UP * rise_m, 3.0);
        for tick in 0..240 {
            ride.session.ticks(1);
            for (bone, standing_m) in bones.into_iter().zip(standing_m) {
                let off_m = (ride.bone(bone).y - standing_m).abs();
                assert!(
                    off_m < 0.05,
                    "{rise_m} m, tick {tick}: {bone:?} by {off_m} m"
                );
            }
        }
    }
}

#[test]
fn a_player_carried_by_a_platform_stands_still_on_it_and_can_walk() {
    let mut ride = Ride::new();
    let start_z = ride.session.at().z;
    ride.go(Vec3::new(0.0, 0.0, -8.0), 4.0);
    ride.session.ticks(60);
    let foot = ride.bone(BoneId::LeftFoot);
    for tick in 0..120 {
        ride.session.ticks(1);
        assert!(ride.speed_mps() < 0.1, "tick {tick}");
        let slide_m = (ride.bone(BoneId::LeftFoot) - foot).length();
        assert!(slide_m < 0.05, "tick {tick}: {slide_m} m");
    }
    assert!(ride.session.at().z < start_z - 4.0);
    ride.session.walk_forward(40);
    assert!(ride.speed_mps() > 1.0);
}
