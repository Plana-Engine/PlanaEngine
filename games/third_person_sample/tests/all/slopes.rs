use plana_asset::humanoid::BoneId;
use plana_core::math::WorldPosition;

use crate::session::Session;

const TOP_M: f64 = 1.5;
const TOP_Z_M: f64 = -12.0;

struct Slope {
    angle_deg: f64,
    x_m: f64,
}
const SLOPES: [Slope; 3] = [
    Slope {
        angle_deg: 10.0,
        x_m: -12.0,
    },
    Slope {
        angle_deg: 20.0,
        x_m: -15.0,
    },
    Slope {
        angle_deg: 30.0,
        x_m: -18.0,
    },
];

impl Slope {
    fn tangent(&self) -> f64 {
        self.angle_deg.to_radians().tan()
    }
    fn start_z_m(&self) -> f64 {
        TOP_Z_M + TOP_M / self.tangent()
    }
    fn middle_z_m(&self) -> f64 {
        f64::midpoint(self.start_z_m(), TOP_Z_M)
    }
    fn height_m(&self, z: f64) -> f64 {
        ((self.start_z_m() - z) * self.tangent()).clamp(0.0, TOP_M)
    }
    fn place(&self, session: &mut Session, z: f64, yaw_deg: f32) {
        session.place_player(self.x_m, self.height_m(z) + 0.05, z, yaw_deg);
    }

    #[track_caller]
    fn check_feet(&self, session: &Session) {
        for (bone, lowest_m, highest_m) in [
            (BoneId::LeftFoot, -0.02, 0.18),
            (BoneId::RightFoot, -0.02, 0.18),
            (BoneId::LeftToes, -0.03, 0.15),
            (BoneId::RightToes, -0.03, 0.15),
        ] {
            let at = session.bone(bone);
            let above_m = at.y - self.height_m(at.z);
            let fits = above_m > lowest_m && above_m < highest_m;
            assert!(
                fits,
                "{bone:?} is {above_m} m above {} degrees",
                self.angle_deg
            );
        }
    }
}

fn wait_until_feet_are_still(session: &mut Session) {
    const STILL_MPS: f64 = 0.05;
    const PROBE_TICKS: u64 = 3;
    let still_m = STILL_MPS * PROBE_TICKS as f64 / 60.0;
    let feet = |session: &Session| -> [WorldPosition; 2] {
        [BoneId::LeftFoot, BoneId::RightFoot].map(|foot| session.bone(foot))
    };
    let mut before = feet(session);
    for _ in 0..60 {
        session.ticks(PROBE_TICKS);
        let after = feet(session);
        if (0..2).all(|foot| after[foot].distance_to(before[foot]) < still_m) {
            return;
        }
        before = after;
    }
    panic!("the feet did not hold still within 3 s");
}

#[test]
fn the_player_walks_up_every_slope() {
    let mut session = Session::new();
    session.ticks(10);
    for slope in &SLOPES {
        slope.place(&mut session, slope.start_z_m() + 1.0, 0.0);
        session.ticks(20);
        let mut feet_follow_the_slope = false;
        for _ in 0..48 {
            if session.at().z <= TOP_Z_M - 1.0 {
                break;
            }
            session.walk_forward(15);
            let is_on_slope = session.at().y > 0.2 && session.at().z > TOP_Z_M + 0.5;
            let feet = session.feet();
            feet_follow_the_slope |= is_on_slope && feet.active && feet.weight > 0.4;
        }
        let at = session.at();
        assert!(at.z <= TOP_Z_M - 1.0, "{} degrees: {at:?}", slope.angle_deg);
        assert!(at.y > TOP_M - 0.1, "{} degrees: {at:?}", slope.angle_deg);
        assert!(feet_follow_the_slope, "{} degrees", slope.angle_deg);
    }
}

#[test]
fn both_feet_stand_on_each_slope() {
    let mut session = Session::new();
    session.ticks(10);
    for slope in &SLOPES {
        slope.place(&mut session, slope.middle_z_m(), 0.0);
        session.ticks(45);
        wait_until_feet_are_still(&mut session);
        let feet = session.feet();
        assert!(session.character().is_grounded);
        assert!(feet.active);
        assert!(feet.weight > 0.7);
        let normal_y = slope.angle_deg.to_radians().cos() as f32;
        for normal in [feet.left_foot_model_normal, feet.right_foot_model_normal] {
            assert!((normal.y - normal_y).abs() < 0.02, "{normal:?}");
        }
        slope.check_feet(&session);
    }

    // Standing across it.
    let slope = &SLOPES[1];
    slope.place(&mut session, slope.middle_z_m(), -90.0);
    session.ticks(45);
    wait_until_feet_are_still(&mut session);
    let feet = session.feet();
    assert!(feet.active);
    let step_m = feet.left_foot_ground_model_m.y - feet.right_foot_ground_model_m.y;
    assert!(step_m.abs() > 0.03);
    assert!(feet.pelvis_height_offset_m < -0.01);
    slope.check_feet(&session);
}
