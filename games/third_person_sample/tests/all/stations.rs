use plana_asset::humanoid::BoneId;
use plana_physics::character::CharacterController;

use crate::course::build_course;
use crate::session::Session;

const LEDGE_START_Z_M: f64 = -6.0;

fn on_course() -> Session {
    let mut session = Session::new();
    build_course(&mut session);
    session.ticks(10);
    session
}

#[test]
fn low_ledges_are_walked_onto_and_a_high_one_blocks() {
    let mut session = on_course();
    const WALK_TO_LEDGE_M: f64 = 3.5;
    let controller = session.get::<CharacterController>(session.player);
    let walk_mps = f64::from(controller.walk_speed_mps);
    let speed_up_sec = walk_mps / f64::from(controller.ground_acceleration_mps2);
    let walk_sec = speed_up_sec + (WALK_TO_LEDGE_M - 0.5 * walk_mps * speed_up_sec) / walk_mps;
    for (x, height_m) in [(-23.0, 0.3), (-25.0, 0.45), (-27.0, 0.6)] {
        session.place_player(x, 0.05, LEDGE_START_Z_M + 2.5, 0.0);
        session.ticks(20);
        session.walk_forward((walk_sec * 60.0).ceil() as u64);
        let at = session.at();
        if height_m < 0.5 {
            assert!(at.y > height_m - 0.05, "{height_m} m: {at:?}");
            assert!(at.z < LEDGE_START_Z_M, "{height_m} m: {at:?}");
        } else {
            assert!(at.y < 0.1, "{height_m} m: {at:?}");
            assert!(at.z > LEDGE_START_Z_M, "{height_m} m: {at:?}");
        }
    }
}

#[track_caller]
fn check_ankles_on_ground(session: &Session) {
    for (foot, toes) in [
        (BoneId::LeftFoot, BoneId::LeftToes),
        (BoneId::RightFoot, BoneId::RightToes),
    ] {
        let ankle = session.bone(foot);
        let grounds = [ankle, session.bone(toes)].map(|at| session.ground_below(at));
        let ground = grounds.into_iter().flatten().reduce(f64::max);
        let above_m = ankle.y - ground.expect("ground under the foot");
        assert!(above_m > -0.04 && above_m < 0.2, "{foot:?}: {above_m} m");
    }
}

#[test]
#[ignore = "plana_physics: it rests on the edge, 0.15 m above the ground"]
fn a_character_slides_off_an_edge_instead_of_hanging_in_the_air() {
    const LEDGE_X_M: f64 = -25.0;
    const LEDGE_TOP_M: f64 = 0.45;
    let mut session = on_course();
    let stand = |session: &mut Session, out_m: f64| {
        session.place_player(LEDGE_X_M, LEDGE_TOP_M + 0.05, LEDGE_START_Z_M + out_m, 0.0);
        session.ticks(60);
    };
    stand(&mut session, 0.05);
    assert!(session.at().y > LEDGE_TOP_M - 0.05);
    for out_m in [0.15, 0.2, 0.3] {
        stand(&mut session, out_m);
        assert!(session.at().y < 0.05, "{out_m} m: {:?}", session.at());
        assert!(session.character().is_grounded, "{out_m} m");
        check_ankles_on_ground(&session);
    }

    session.set_camera(180.0, 15.0); // forward is +Z, off the ledge's near side
    session.place_player(LEDGE_X_M, LEDGE_TOP_M + 0.05, LEDGE_START_Z_M - 0.4, 180.0);
    session.ticks(20);
    for _ in 0..120 {
        if session.at().z < LEDGE_START_Z_M + 0.15 {
            session.walk_forward(1);
        }
    }
    session.ticks(60);
    assert!(session.at().y < 0.05, "{:?}", session.at());
    assert!(session.character().is_grounded);
}

#[test]
#[ignore = "plana_physics: after 3.5 s of pushing it climbs the slope while its fall speed grows"]
fn a_steep_slope_cannot_be_walked_up_and_is_slid_down() {
    const X_M: f64 = -25.0;
    const START_Z_M: f64 = -12.0;
    let mut session = on_course();
    session.place_player(X_M, 0.05, START_Z_M + 1.5, 0.0);
    session.ticks(20);
    for _ in 0..16 {
        session.walk_forward(15);
        assert!(session.at().y < 0.8, "{:?}", session.at());
    }

    const MIDDLE_HEIGHT_M: f64 = 1.0;
    let middle_z = START_Z_M - MIDDLE_HEIGHT_M / 50.0_f64.to_radians().tan();
    session.place_player(X_M, MIDDLE_HEIGHT_M + 0.05, middle_z, 0.0);
    session.ticks(90);
    assert!(session.at().y < MIDDLE_HEIGHT_M - 0.3, "{:?}", session.at());
}
