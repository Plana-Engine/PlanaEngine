use std::array;
use std::f32::consts::{FRAC_PI_2, PI, TAU};

use plana_anim::motion::{
    Activity, ActivityRules, ArrivalRules, FEATURE_COUNT, FeatureJoints, FeatureWeights, Features,
    GaitQuery, GaitScale, Goal, MotionClip, MotionDatabase, MotionRoot, PAST_TIMES_SEC,
    RootHistory, SearchExclusion, ShownPose, Situation, SituationState, SourceClip,
    TRAJECTORY_TIMES_SEC, Trajectory, feature, label_activities,
};
use plana_anim::pose::JointTransform;
use plana_anim::scratch::WorkerScratch;
use plana_asset::skeleton::Skeleton;
use plana_core::ground_motion::GroundMoveLimits;
use plana_core::math::{DVec2, Quat, Vec2, Vec3, yaw_forward_xz, yaw_rad_of_xz};

use crate::{TICK_SEC, assert_near, distance, model_matrices, position, skeleton};

const HIPS: u32 = 1;
const LEFT_FOOT: u32 = 2;
const RIGHT_FOOT: u32 = 3;
const CHEST: u32 = 4;
const JOINTS: FeatureJoints = FeatureJoints {
    hips: HIPS,
    left_foot: LEFT_FOOT,
    right_foot: RIGHT_FOOT,
    upper_arms: Some([5, 6]),
};
const CLIP_SEC: f32 = 4.0;

fn walker_skeleton() -> Skeleton {
    skeleton(&[
        ("Root", None, Vec3::ZERO),
        ("Hips", Some(0), Vec3::new(0.0, 0.9, 0.0)),
        ("LeftFoot", Some(HIPS), Vec3::new(-0.1, -0.8, 0.0)),
        ("RightFoot", Some(HIPS), Vec3::new(0.1, -0.8, 0.0)),
        ("Chest", Some(HIPS), Vec3::new(0.0, 0.3, 0.0)),
        ("LeftUpperArm", Some(CHEST), Vec3::new(-0.2, 0.1, 0.0)),
        ("RightUpperArm", Some(CHEST), Vec3::new(0.2, 0.1, 0.0)),
    ])
}

/// A clip that a formula gives.
#[derive(Clone, Copy, Default)]
struct Walker {
    speed_mps: f32,
    turn_rate_rad_per_sec: f32,
    sway_m: f32,
    hops: bool,
    chest_turn_rad: f32,
}

fn walker(speed_mps: f32) -> Walker {
    Walker {
        speed_mps,
        ..Walker::default()
    }
}

impl Walker {
    fn hopping(self) -> Self {
        Self { hops: true, ..self }
    }
    fn turning(self, turn_rate_rad_per_sec: f32) -> Self {
        Self {
            turn_rate_rad_per_sec,
            ..self
        }
    }

    fn sample(&self, skeleton: &Skeleton, time_sec: f32, pose: &mut Vec<JointTransform>) {
        pose.clear();
        pose.extend(skeleton.joints.iter().map(|joint| JointTransform {
            translation: joint.bind_translation,
            ..JointTransform::default()
        }));
        let yaw = self.turn_rate_rad_per_sec * time_sec;
        let mut position = if self.turn_rate_rad_per_sec == 0.0 {
            Vec3::new(0.0, 0.9, -self.speed_mps * time_sec)
        } else {
            let radius = self.speed_mps / self.turn_rate_rad_per_sec;
            Vec3::new(-radius * (1.0 - yaw.cos()), 0.9, -radius * yaw.sin())
        };
        position.x -= self.sway_m * (TAU * 1.6 * time_sec).sin();
        pose[HIPS as usize].translation = position;
        pose[HIPS as usize].rotation = Quat::from_axis_angle(Vec3::Y, yaw);
        pose[CHEST as usize].rotation = Quat::from_axis_angle(Vec3::Y, self.chest_turn_rad);
        let swing = 0.25 * (TAU * time_sec * (0.8 + self.speed_mps * 0.4)).sin();
        let lift = if self.hops {
            0.12 * (TAU * 2.5 * time_sec).sin().max(0.0)
        } else {
            0.0
        };
        for (foot, swing) in [(LEFT_FOOT, -swing), (RIGHT_FOOT, swing)] {
            let foot = &mut pose[foot as usize].translation;
            foot.z += swing;
            foot.y += lift;
        }
    }

    fn shown_pose(&self, skeleton: &Skeleton, time_sec: f32, delta_sec: f32) -> ShownPose {
        let mut pose = Vec::new();
        let mut model_at = |time_sec| {
            self.sample(skeleton, time_sec, &mut pose);
            model_matrices(skeleton, &pose)
        };
        let (before, now) = (model_at(time_sec - delta_sec), model_at(time_sec));
        ShownPose {
            hips_model: now[HIPS as usize],
            facing_yaw_rad: None,
            feet_m: [position(&now, LEFT_FOOT), position(&now, RIGHT_FOOT)],
            previous_hips_m: position(&before, HIPS),
            previous_feet_m: [position(&before, LEFT_FOOT), position(&before, RIGHT_FOOT)],
            delta_sec,
        }
    }
}

fn database_of(clips: &[Walker], aims: &[bool]) -> MotionDatabase {
    let skeleton = walker_skeleton();
    let sources: Vec<SourceClip> = (0..clips.len())
        .map(|clip| SourceClip {
            duration_sec: CLIP_SEC,
            aims: aims.get(clip) == Some(&true),
        })
        .collect();
    MotionDatabase::build(
        &skeleton,
        &JOINTS,
        &sources,
        &|clip: usize, time_sec: f32, pose: &mut Vec<JointTransform>, _: &mut WorkerScratch| {
            clips[clip].sample(&skeleton, time_sec, pose);
        },
        &FeatureWeights::default(),
        &ActivityRules::default(),
    )
}
fn database(clips: &[Walker]) -> MotionDatabase {
    database_of(clips, &[])
}

/// A feature as it was before it was scaled.
fn raw(database: &MotionDatabase, frame: usize, column: usize) -> f32 {
    database.features[frame][column] * database.scale[column] + database.offset[column]
}

fn predict(velocity_mps: [f32; 2], wanted_mps: [f32; 2], yaw_rate_rad_per_sec: f32) -> Trajectory {
    let [velocity, wanted] = [velocity_mps, wanted_mps].map(|[x, z]| Vec2::new(x, z));
    Trajectory::from_velocity(velocity, wanted, 0.25, yaw_rate_rad_per_sec, 0.3)
}
/// Straight ahead at a steady speed.
fn ahead(speed_mps: f32) -> Trajectory {
    predict([0.0, -speed_mps], [0.0, -speed_mps], 0.0)
}
fn query(database: &MotionDatabase, frame: usize, path: &Trajectory) -> Features {
    database.query(Some(frame), None, path)
}
fn best(database: &MotionDatabase, query: &Features, gait: &GaitQuery) -> usize {
    database.search(query, None, gait).unwrap().frame
}
fn best_clip(database: &MotionDatabase, query: &Features) -> usize {
    database.frames[best(database, query, &GaitQuery::default())].clip
}

#[test]
fn a_clip_tells_how_it_moves_the_character() {
    let turning = walker(1.5).turning(FRAC_PI_2 / CLIP_SEC);
    let aiming = Walker {
        chest_turn_rad: FRAC_PI_2,
        ..walker(2.0)
    };
    let database = database_of(&[walker(0.0), turning, aiming], &[false, false, true]);
    let [stands, turns, aims] = [0, 1, 2].map(|clip| database.clip_move(clip));
    assert!(stands.top_speed_mps < 0.01 && stands.start.way_rad.is_none());
    assert_near(turns.duration_sec, CLIP_SEC, 0.05);
    assert_near(turns.turn_rad, FRAC_PI_2, 0.05);
    for gait in [turns.start, turns.end] {
        assert_near(gait.speed_mps, 1.5, 0.05);
        assert_near(gait.way_rad.unwrap(), 0.0, 0.05);
    }
    // The shoulders face left, so the way ahead is to the right of them.
    assert_near(aims.turn_rad, 0.0, 0.01);
    assert_near(aims.start.way_rad.unwrap(), -FRAC_PI_2, 0.05);
}

const LEFT_TURN: Goal = Goal {
    turn_rad: FRAC_PI_2,
    travel_rad: None,
    speed_mps: 1.0,
};
fn go(speed_mps: f32) -> Goal {
    Goal {
        speed_mps,
        ..Goal::default()
    }
}
fn arrival_rules() -> ArrivalRules {
    ArrivalRules {
        miss_goal_cost: 1000.0,
        ..ArrivalRules::default()
    }
}

fn clip_in(situations: &[Situation], cost: f32) -> MotionClip {
    MotionClip {
        situations: situations.to_vec(),
        cost,
        ..MotionClip::default()
    }
}

#[test]
fn a_situation_follows_the_speed_and_the_asked_way() {
    let ahead = |speed_mps: f32| yaw_forward_xz(0.0) * speed_mps;
    let to = |turn_deg: f32| Goal {
        turn_rad: turn_deg.to_radians(),
        ..go(3.0)
    };
    let from = |situation| SituationState {
        situation,
        ..SituationState::default()
    };
    let after = |last, speed_mps, goal| from(last).next(ahead(speed_mps), &goal, false).situation;
    let stand = Goal::default();
    assert_eq!(after(Situation::Go, 0.1, stand), Situation::Stand);
    assert_eq!(after(Situation::Go, 3.0, stand), Situation::Stop);
    assert_eq!(after(Situation::Stand, 0.1, to(170.0)), Situation::Start);
    assert_eq!(after(Situation::Start, 2.0, to(10.0)), Situation::Go);
    assert_eq!(after(Situation::Go, 3.0, to(-90.0)), Situation::Turn);
    assert_eq!(after(Situation::Go, 3.0, to(170.0)), Situation::TurnBack);
    // A turn out of the brake, or while still starting, is a start.
    assert_eq!(after(Situation::Stop, 2.0, to(170.0)), Situation::Start);
    assert_eq!(after(Situation::Start, 2.0, to(90.0)), Situation::Start);

    // While the character faces one way, the way to go counts.
    let strafe = Goal {
        turn_rad: 0.0,
        travel_rad: Some(FRAC_PI_2),
        ..go(3.0)
    };
    let turned = from(Situation::Go).next(ahead(3.0), &strafe, false);
    assert_eq!(turned.situation, Situation::Turn);
    assert_near(turned.turn_rad, FRAC_PI_2, 1e-4);
}

#[test]
fn a_search_with_no_frame_playing_starts_from_the_shown_pose() {
    let fast = walker(3.5).hopping();
    let database = database(&[walker(0.5), fast]);
    let frame = database.frame_at(1, 2.0).unwrap();
    let time_sec = database.frames[frame].time_sec;
    let shown = fast.shown_pose(&walker_skeleton(), time_sec, 1.0 / database.sample_rate_hz);
    let query = database.query(None, Some(&shown), &ahead(2.0));
    for column in 0..feature::TRAJECTORY_POSITION {
        // The clip gives a velocity from this sample to the next, the shown pose from the last to this.
        let is_velocity = column >= feature::FOOT_VELOCITY;
        let row = &database.features[frame - usize::from(is_velocity)];
        assert_near(query[column], row[column], 0.02);
    }
    let elsewhere = SearchExclusion {
        clip: usize::MAX,
        time_sec: 0.0,
        window_sec: 0.2,
    };
    let found = database.search(&query, Some(elsewhere), &GaitQuery::default());
    assert_eq!(database.frames[found.unwrap().frame].clip, 1);

    let without_pose = database.query(None, None, &ahead(2.0));
    assert!(
        without_pose[..feature::TRAJECTORY_POSITION]
            .iter()
            .all(|value| *value == 0.0)
    );
}

#[test]
fn a_predicted_way_follows_the_velocity_spring_and_the_turn_rate() {
    let straight = ahead(2.0).future;
    for (point, time_sec) in TRAJECTORY_TIMES_SEC.into_iter().enumerate() {
        assert_near(straight.positions_m[point].x, 0.0, 1e-5);
        assert_near(straight.positions_m[point].y, -2.0 * time_sec, 2e-4);
        assert_near(straight.directions[point].y, -1.0, 1e-5);
    }

    let [first, second, last] = predict([0.0, 0.0], [0.0, -2.0], 0.0).future.positions_m;
    assert!(first.y < 0.0);
    assert!(last.y > -2.0);
    assert!(second.y - last.y > first.y - second.y);

    let turn = predict([0.0, -2.0], [0.0, -2.0], 2.0).future.directions;
    assert!(turn[0].x < 0.0);
    assert!(turn[2].x < turn[0].x);
    let [first_rad, last_rad] = [turn[0], turn[2]].map(yaw_rad_of_xz);
    assert!(first_rad > 0.0);
    assert!(last_rad - first_rad < first_rad * 2.0);
}

#[test]
fn a_steady_gait_has_no_start_stop_or_turn_ahead() {
    let is_steady = |path: Trajectory, max_turn_deg: f32| {
        path.is_steady_gait(max_turn_deg.to_radians(), &ActivityRules::default())
    };
    let forward = [0.0, -1.6];
    let stand = [0.0, 0.0];
    assert!(is_steady(ahead(1.6), 20.0));
    assert!(is_steady(predict([-1.0, 0.0], [-1.0, 0.0], 0.0), 20.0));
    assert!(is_steady(predict(stand, stand, 0.0), 20.0));
    assert!(!is_steady(predict(stand, forward, 0.0), 20.0));
    assert!(!is_steady(predict(forward, stand, 0.0), 20.0));
    assert!(!is_steady(predict(forward, forward, 3.0), 20.0));
    assert!(!is_steady(predict(forward, [-1.6, 0.0], 0.0), 20.0));
    assert!(is_steady(predict(forward, [-0.2, -1.6], 0.0), 20.0));
    assert!(is_steady(predict(forward, forward, 0.3), 60.0));
}

#[test]
fn a_search_finds_the_clip_that_goes_the_asked_way() {
    let clips = [walker(1.0), walker(3.0), walker(1.5).turning(1.2)];
    let database = database(&clips);
    assert_eq!(database.frames.len(), 3 * 91);
    assert_eq!(database.features.len(), database.frames.len());

    let slow_frame = database.frame_at(0, 1.0).unwrap();
    assert_near(
        raw(&database, slow_frame, feature::TRAJECTORY_POSITION + 5),
        -1.0,
        1e-3,
    );

    let long_turn = |speed_mps: f32, yaw_rate_rad_per_sec| {
        let velocity = Vec2::new(0.0, -speed_mps);
        Trajectory::from_velocity(velocity, velocity, 0.25, yaw_rate_rad_per_sec, 10.0)
    };
    let turning_frame = database.frame_at(2, 1.0).unwrap();
    let clip_for = |frame, path| best_clip(&database, &query(&database, frame, &path));
    assert_eq!(clip_for(turning_frame, long_turn(3.0, 0.0)), 1);
    assert_eq!(clip_for(slow_frame, long_turn(1.0, 0.0)), 0);
    assert_eq!(clip_for(slow_frame, long_turn(1.5, 1.2)), 2);

    let query = query(&database, slow_frame, &long_turn(1.0, 0.0));
    let left_out = SearchExclusion {
        clip: 0,
        time_sec: 1.0,
        window_sec: 0.2,
    };
    let gait = GaitQuery::default();
    let found = database.search(&query, Some(left_out), &gait).unwrap();
    let picked = &database.frames[found.frame];
    assert!(picked.clip != 0 || (picked.time_sec - 1.0).abs() > 0.2);
    assert!(found.cost >= database.search(&query, None, &gait).unwrap().cost);

    assert_eq!(self::database(&clips).features, database.features);
}

#[test]
fn a_search_prefers_a_clip_that_gets_to_the_asked_heading_and_speed() {
    let database = database(&[walker(1.0), walker(1.0).turning(0.75)]);
    let rules = arrival_rules();
    let arrival = |clip, goal| database.find_arrival(clip, 0.0, &goal, &rules);
    assert!(arrival(0, LEFT_TURN).is_none());
    assert_near(arrival(1, LEFT_TURN).unwrap().after_sec, 1.2, 0.15);
    assert_near(arrival(0, go(1.0)).unwrap().after_sec, 0.5, 1e-5);
    assert!(arrival(0, go(3.0)).is_none());
    assert!(arrival(0, Goal::default()).is_none());

    let query = query(&database, 0, &ahead(1.0));
    let best_clip = |gait: GaitQuery| {
        let found = database.search(&query, None, &gait).unwrap();
        let margin = found.cost * 1e-5;
        assert_near(
            database.frame_cost(&query, found.frame, &gait),
            found.cost,
            margin,
        );
        let parts = database.cost_breakdown(&query, found.frame, &gait).unwrap();
        assert_near(parts.total(), found.cost, margin);
        database.frames[found.frame].clip
    };
    assert_eq!(best_clip(GaitQuery::default()), 0);
    let to_the_left = GaitQuery {
        goal: Some(LEFT_TURN),
        arrival: rules,
        ..GaitQuery::default()
    };
    assert_eq!(best_clip(to_the_left), 1);
    let straight_costs_more = GaitQuery {
        clips: &[
            clip_in(&[Situation::Go], 1000.0),
            clip_in(&[Situation::Go], 0.0),
        ],
        situation: Situation::Go,
        ..GaitQuery::default()
    };
    assert_eq!(best_clip(straight_costs_more), 1);
}

#[test]
fn a_search_in_front_of_a_wall_takes_a_clip_that_stays() {
    let database = database(&[walker(0.0), walker(3.0)]);
    let runs = query(&database, database.frame_at(1, 1.0).unwrap(), &ahead(3.0));
    let goes_no_farther = GaitQuery {
        max_way_left_m: Some(0.1),
        ..GaitQuery::default()
    };
    assert_eq!(best_clip(&database, &runs), 1);
    let stays = best(&database, &runs, &goes_no_farther);
    assert_eq!(database.frames[stays].clip, 0);
}

#[test]
fn an_aim_clip_faces_where_its_shoulders_do_and_may_go_another_way() {
    let sixty_rad = 60.0_f32.to_radians();
    let to_the_left = Walker {
        chest_turn_rad: -sixty_rad,
        ..walker(1.0)
    };
    let database = database_of(&[walker(1.0), to_the_left], &[false, true]);
    assert_near(database.root_at(1, 1.0).yaw_rad, -sixty_rad, 0.01);

    let toward = |travel_deg: f32| Goal {
        travel_rad: Some(travel_deg.to_radians()),
        ..go(1.0)
    };
    let arrival = |clip, goal| database.find_arrival(clip, 0.0, &goal, &arrival_rules());
    assert!(arrival(0, toward(0.0)).is_some());
    assert!(arrival(0, toward(70.0)).is_none());
    assert!(arrival(1, toward(0.0)).is_none());
    let left = arrival(1, toward(70.0)).unwrap();
    assert_near(left.turn_left_rad, 0.0, 0.01);
    assert_near(left.travel_left_rad.to_degrees(), 10.0, 1.0);

    let without_aim = self::database(&[walker(1.0)]);
    assert_eq!(without_aim.scale, database.scale);
    assert_eq!(without_aim.offset, database.offset);
}

#[test]
fn a_clip_that_turns_too_little_costs_what_the_capsule_must_steer() {
    let database = database(&[walker(1.0)]);
    let slightly_left = Goal {
        turn_rad: 20.0_f32.to_radians(),
        ..go(1.0)
    };
    let rules = |steer_cost_per_deg| ArrivalRules {
        steer_cost_per_deg,
        ..arrival_rules()
    };
    let arrival = database
        .find_arrival(0, 0.0, &slightly_left, &rules(2.0))
        .unwrap();
    assert_near(arrival.turn_left_rad, slightly_left.turn_rad, 0.01);
    let cost = |steer_cost_per_deg| {
        let gait = GaitQuery {
            goal: Some(slightly_left),
            arrival: rules(steer_cost_per_deg),
            ..GaitQuery::default()
        };
        database.frame_cost(&[0.0; FEATURE_COUNT], 0, &gait)
    };
    assert_near(cost(2.0) - cost(0.0), 40.0, 1.0);
}

#[test]
fn a_clip_cut_out_of_a_walk_keeps_its_speed_at_both_ends() {
    const STEP_SEC: f32 = 0.05;
    let database = database(&[walker(1.5)]);
    for time_sec in [0.0, CLIP_SEC - 2.0 * STEP_SEC] {
        let [from, to] =
            [time_sec, time_sec + STEP_SEC].map(|at| database.root_at(0, at).position_m);
        assert_near(distance(from, to) / STEP_SEC, 1.5, 0.02);
    }
}

#[test]
fn the_past_of_a_way_is_where_the_character_came_from() {
    let database = database(&[walker(1.0)]);
    let far_past_z = feature::PAST_POSITION + 5;
    let far_sec = PAST_TIMES_SEC[2];
    let walking = database.frame_at(0, 1.0).unwrap();
    assert_near(raw(&database, walking, far_past_z), far_sec, 0.02);
    assert_near(
        raw(&database, walking, feature::PAST_DIRECTION + 5),
        -1.0,
        1e-3,
    );
    assert_near(raw(&database, 0, far_past_z), 0.0, 1e-3);
    let without_past = query(&database, walking, &Trajectory::default());
    assert_eq!(
        without_past[feature::PAST_POSITION..],
        database.features[walking][feature::PAST_POSITION..]
    );

    for rate_hz in [60.0_f32, 144.0] {
        let mut history = RootHistory::default();
        for tick in 0..=(rate_hz * 1.5) as u32 {
            let time_sec = tick as f32 / rate_hz;
            let delta_sec = if tick == 0 { 0.0 } else { 1.0 / rate_hz };
            history.record(DVec2::new(-f64::from(time_sec), 0.0), FRAC_PI_2, delta_sec);
        }
        let past = history.past(1.0).unwrap();
        for (point, ago_sec) in PAST_TIMES_SEC.into_iter().enumerate() {
            assert_near(past.positions_m[point].x, 0.0, 1e-3);
            assert_near(past.positions_m[point].y, ago_sec, 0.01);
            assert_near(past.directions[point].y, -1.0, 1e-4);
        }
    }

    let mut turning = RootHistory::default();
    for tick in 0..=90 {
        let time_sec = tick as f32 * TICK_SEC;
        let (sin, cos) = f64::from(time_sec).sin_cos();
        let delta_sec = if tick == 0 { 0.0 } else { TICK_SEC };
        turning.record(DVec2::new(cos - 1.0, -sin), time_sec, delta_sec);
    }
    let halved = turning.past(2.0).unwrap().positions_m[2];
    let curve = turning.past(1.0).unwrap();
    assert_near(halved.length() * 2.0, curve.positions_m[2].length(), 1e-5);
    assert_near(yaw_rad_of_xz(curve.directions[2]), -far_sec, 0.01);
    assert!(curve.positions_m[2].x < -0.1);
    assert_near(
        curve.positions_m[2].length(),
        2.0 * (far_sec * 0.5).sin(),
        0.01,
    );

    let mut fresh = RootHistory::default();
    assert!(fresh.past(1.0).is_none());
    fresh.record(DVec2::new(3.0, 4.0), 1.0, 0.0);
    assert_near(fresh.past(1.0).unwrap().positions_m[2].length(), 0.0, 1e-5);
}

#[test]
fn the_steady_speeds_leave_out_turns_and_aim_clips() {
    let clips = [walker(1.0), walker(3.0).turning(0.5), walker(2.0)];
    let database = database_of(&clips, &[false, false, true]);
    let [speed_mps] = database.steady_speeds_mps[..] else {
        panic!("{:?}", database.steady_speeds_mps);
    };
    assert_near(speed_mps, 1.0, 1e-3);
}

#[test]
fn a_gait_fits_another_speed_with_faster_steps_first_and_longer_ones_for_the_rest() {
    let fit = |speed_mps, size| GaitScale::for_speed(speed_mps, size, &[1.25, 3.7], 0.12);
    assert_eq!(fit(1.3, 1.0), GaitScale::default());
    let brisk = fit(1.5, 1.0);
    assert_near(brisk.playback, 1.2, 1e-4);
    assert_near(brisk.travel, 1.0, 1e-4);
    let sprint = fit(7.4, 1.0);
    assert_near(sprint.playback, 1.3, 1e-4);
    assert_near(sprint.speed(), 2.0, 1e-4);
    assert_near(fit(2.5, 1.0).speed() * 3.7, 2.5, 1e-4); // a slow run, not a hasty walk
    assert_eq!(fit(7.4, 2.0), GaitScale::of_size(2.0));
    assert_eq!(
        GaitScale::for_speed(3.0, 1.0, &[], 0.12),
        GaitScale::default()
    );
}

#[test]
fn frames_know_which_foot_stands() {
    let marching = database(&[walker(0.0)]);
    let hopping = database(&[walker(0.0).hopping()]);
    let stands_at = |database: &MotionDatabase, time_sec: f32| {
        database.frames[(time_sec * database.sample_rate_hz).round() as usize].foot_stands
    };
    const FEET_FARTHEST_APART_SEC: f32 = 0.3125;
    const FEET_PASSING_SEC: f32 = 0.625;
    const HIGHEST_IN_HOP_SEC: f32 = 0.9;
    assert_eq!(stands_at(&marching, FEET_FARTHEST_APART_SEC), [true, true]);
    assert_eq!(stands_at(&marching, FEET_PASSING_SEC), [false, false]);
    assert_eq!(stands_at(&marching, HIGHEST_IN_HOP_SEC), [true, true]);
    assert_eq!(stands_at(&hopping, HIGHEST_IN_HOP_SEC), [false, false]);
}

#[test]
fn a_search_keeps_the_first_of_frames_that_cost_the_same() {
    const OFFSET_M: f32 = 0.01;
    const COLUMN: usize = feature::HIPS_VELOCITY;
    let database = database(&[walker(1.0), walker(1.0)]);
    let [first, second] = [0, 1].map(|clip| database.frame_at(clip, 1.0).unwrap());
    let mut query = database.features[first];
    query[COLUMN] += OFFSET_M;
    let search_with_second_moved = |share: f32| {
        let mut moved = database.clone();
        moved.features[second][COLUMN] += share * OFFSET_M;
        best(&moved, &query, &GaitQuery::default())
    };
    assert_eq!(search_with_second_moved(1.0e-6), first);
    assert_eq!(search_with_second_moved(0.1), second);
    assert_eq!(search_with_second_moved(-0.1), first);
}

#[test]
fn the_root_of_a_clip_does_not_sway_and_its_running_frames_are_known() {
    let swaying = Walker {
        sway_m: 0.05,
        ..walker(1.0)
    };
    let database = database(&[swaying, walker(2.5).hopping()]);
    let roots = &database.roots[0];
    assert!(roots.len() > 60);
    for root in &roots[15..roots.len() - 15] {
        assert!(root.position_m.x.abs() < 0.02, "{root:?}");
    }
    assert_near(database.root_at(0, 1.01).position_m.z, -1.01, 0.02);
    let any_runs = |clip| {
        let mut frames = database.frames.iter();
        frames.any(|frame| frame.clip == clip && frame.running)
    };
    assert!(!any_runs(0));
    assert!(any_runs(1));

    let query = query(&database, 10, &ahead(1.7));
    let gait = |running| GaitQuery {
        running: Some(running),
        mismatch_cost: 100.0,
        ..GaitQuery::default()
    };
    let walk = best(&database, &query, &gait(false));
    let run = database.search(&query, None, &gait(true)).unwrap();
    assert_eq!(database.frames[walk].clip, 0);
    assert!(database.frames[run.frame].running);

    let parts_as_run = |frame| database.cost_breakdown(&query, frame, &gait(true)).unwrap();
    assert_eq!(parts_as_run(run.frame).gait_mismatch, 0.0);
    let walk_parts = parts_as_run(walk);
    assert_eq!(walk_parts.gait_mismatch, 100.0);
    for frame in [walk, run.frame] {
        let cost = database.frame_cost(&query, frame, &gait(true));
        assert_near(parts_as_run(frame).total(), cost, cost * 1e-5);
    }
    let costs = [
        walk_parts.foot_position,
        walk_parts.foot_velocity,
        walk_parts.hips_velocity,
        walk_parts.trajectory_position,
        walk_parts.trajectory_direction,
        walk_parts.past_trajectory_position,
        walk_parts.past_trajectory_direction,
    ];
    assert!(costs.iter().all(|cost| *cost >= 0.0), "{costs:?}");
    let after_last = database.frames.len();
    assert!(
        database
            .cost_breakdown(&query, after_last, &gait(true))
            .is_none()
    );
}

#[test]
fn a_search_asks_for_a_gait_and_leaves_out_clips_and_their_ends() {
    let database = database(&[walker(1.0), walker(3.0), walker(1.0).hopping()]);
    for (index, frame) in database.frames.iter().enumerate() {
        if frame.remaining_sec > 0.5 {
            let speed_mps = if frame.clip == 1 { 3.0 } else { 1.0 };
            assert_near(frame.end_speed_mps, speed_mps, 0.05);
        }
        let next = database.frames.get(index + 1);
        let remaining_sec = next
            .filter(|next| next.clip == frame.clip)
            .map_or(0.0, |next| {
                next.remaining_sec + next.time_sec - frame.time_sec
            });
        assert_near(frame.remaining_sec, remaining_sec, 1e-5);
    }
    assert!(database.frames[0].remaining_sec > 1.0);

    let query = query(&database, 10, &ahead(2.0));
    let by_feet = GaitQuery {
        running: Some(true),
        mismatch_cost: 100.0,
        ..GaitQuery::default()
    };
    let by_speed = GaitQuery {
        run_speed_mps: 2.0,
        ..by_feet
    };
    let by_speed_or_flight = GaitQuery {
        flight_also_runs: true,
        ..by_speed
    };
    let gait_cost = |frame, gait| {
        let parts = database.cost_breakdown(&query, frame, gait);
        parts.unwrap().gait_mismatch
    };
    let first_of = |clip, running: bool| {
        let mut frames = database.frames.iter();
        let found = frames.position(|frame| frame.clip == clip && (frame.running || !running));
        found.unwrap()
    };
    let slow_walk = first_of(0, false) + 20;
    let fast = first_of(1, false) + 10;
    let slow_hop = first_of(2, true);
    assert_eq!(gait_cost(fast, &by_feet), 100.0);
    assert_eq!(gait_cost(fast, &by_speed), 0.0);
    assert_eq!(gait_cost(slow_walk, &by_speed), 100.0);
    assert_eq!(gait_cost(slow_hop, &by_feet), 0.0);
    assert_eq!(gait_cost(slow_hop, &by_speed), 100.0);
    assert_eq!(gait_cost(slow_hop, &by_speed_or_flight), 0.0);

    let search_with_remaining = |min_remaining_sec| {
        let gait = GaitQuery {
            min_remaining_sec,
            ..by_speed
        };
        database.search(&query, None, &gait)
    };
    let kept = search_with_remaining(1.5).unwrap();
    assert!(database.frames[kept.frame].remaining_sec >= 1.5);
    assert!(search_with_remaining(100.0).is_none());

    let best_clip_of_all = database.frames[best(&database, &query, &by_speed)].clip;
    let mut clips = [0; 3].map(|_| clip_in(&[Situation::Go], 0.0));
    clips[best_clip_of_all].situations = vec![Situation::Turn];
    let in_situation = |situation| GaitQuery {
        clips: &clips,
        situation,
        ..by_speed
    };
    let clip_in = |situation| {
        let found = database.search(&query, None, &in_situation(situation));
        found.map(|found| database.frames[found.frame].clip)
    };
    assert_ne!(clip_in(Situation::Go).unwrap(), best_clip_of_all);
    assert_eq!(clip_in(Situation::Turn), Some(best_clip_of_all));
    assert!(clip_in(Situation::Stop).is_none());

    // Tools also see the clips that the situation leaves out.
    let going = in_situation(Situation::Go);
    let all = database.best_of_each_clip(&query, None, &going);
    assert_eq!(all.len(), 3);
    assert_eq!(database.frames[all[0].frame].clip, best_clip_of_all);
    assert!(all.is_sorted_by_key(|found| found.cost));
}

#[test]
fn removing_the_root_of_a_pose_and_applying_it_again_changes_nothing() {
    let skeleton = walker_skeleton();
    let mut pose = Vec::new();
    walker(1.5).turning(1.2).sample(&skeleton, 2.0, &mut pose);
    let model = model_matrices(&skeleton, &pose);
    let root_of = |model: &[_]| MotionRoot::of_hips(&model[HIPS as usize], Quat::IDENTITY);
    let root = root_of(&model);
    assert_near(root.yaw_rad, 2.4, 1e-4);
    assert!(root.position_m.length() > 0.1);

    root.remove_from(&skeleton, HIPS, &model, &mut pose);
    let model = model_matrices(&skeleton, &pose);
    assert_near(
        distance(position(&model, HIPS), Vec3::new(0.0, 0.9, 0.0)),
        0.0,
        2e-4,
    );
    assert_near(root_of(&model).yaw_rad, 0.0, 1e-4);

    root.apply_to(&skeleton, HIPS, &model, &mut pose);
    let applied = root_of(&model_matrices(&skeleton, &pose));
    assert_near(distance(applied.position_m, root.position_m), 0.0, 1e-4);
    assert_near(applied.yaw_rad, root.yaw_rad, 1e-4);
}

#[test]
fn a_way_on_the_ground_follows_the_rules_of_the_mover() {
    let limits = GroundMoveLimits {
        acceleration_mps2: 3.5,
        deceleration_mps2: 2.0,
        turn_rate_rad_per_sec: PI,
        turn_friction_per_sec: 3.0,
        face_before_accelerating: true,
        ..GroundMoveLimits::default()
    };
    let predict =
        |velocity, intent| Trajectory::on_ground(velocity, intent, None, 1.25, &limits).future;
    let turn = predict(Vec2::new(0.0, -1.25), Vec2::new(-1.0, 0.0));
    assert!(turn.positions_m[0].y < -0.25);
    assert!(turn.positions_m[2].x < -0.6);
    assert!(turn.directions[2].x < -0.95);
    let pivot = predict(Vec2::ZERO, Vec2::new(0.0, 1.0));
    assert!(pivot.positions_m[0].length() < 0.05);
    assert!(pivot.directions[0].y > -0.6);
    assert!(pivot.positions_m[2].y > 0.05);
}

#[test]
fn frames_know_whether_the_clip_stands_sets_off_or_stops() {
    const RATE_HZ: f32 = 30.0;
    let rules = ActivityRules::default();
    let mut z = 0.0;
    let roots: Vec<MotionRoot> = (0..120)
        .map(|sample| {
            if (1.0..3.0).contains(&(sample as f32 / RATE_HZ)) {
                z += 1.2 / RATE_HZ;
            }
            MotionRoot {
                position_m: Vec3::new(0.0, 0.0, -z),
                yaw_rad: 0.0,
            }
        })
        .collect();
    let activities = label_activities(&roots, RATE_HZ, &rules);
    assert_eq!(activities.len(), roots.len());
    let found: [Activity; 5] =
        array::from_fn(|at| activities[([0.5, 1.3, 2.0, 2.7, 3.5][at] * RATE_HZ).round() as usize]);
    let expected = [
        Activity::Idle,
        Activity::Starting,
        Activity::Moving,
        Activity::Stopping,
        Activity::Idle,
    ];
    assert_eq!(found, expected);
    assert_eq!(
        label_activities(&[], RATE_HZ, &rules),
        [] as [plana_anim::motion::Activity; 0]
    );

    let wanted = |velocity, desired| predict(velocity, desired, 0.0).wanted_activity(&rules);
    let (stand, walk) = ([0.0, 0.0], [0.0, -1.5]);
    assert_eq!(wanted(stand, stand), Some(Activity::Idle));
    assert_eq!(wanted(stand, walk), Some(Activity::Starting));
    assert_eq!(wanted(walk, stand), Some(Activity::Stopping));
    assert_eq!(wanted(walk, walk), None);

    let database = database(&[walker(1.0)]);
    assert_eq!(database.frames[20].activity, Activity::Moving);
    let query = query(&database, 20, &ahead(1.0));
    let cost = |activity| {
        let gait = GaitQuery {
            activity,
            activity_mismatch_cost: 7.0,
            ..GaitQuery::default()
        };
        database.frame_cost(&query, 20, &gait)
    };
    assert_near(cost(Some(Activity::Idle)), cost(None) + 7.0, 1e-4);
    assert_near(cost(Some(Activity::Moving)), cost(None), 1e-5);
}
