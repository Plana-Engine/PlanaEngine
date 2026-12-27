use plana_core::math::DVec3;

use super::body::{Body, Leg, flat};

pub const TICK_SEC: f64 = 1.0 / 60.0;
const CONTACT_HEIGHT_M: f64 = 0.025;
const CONTACT_VERTICAL_MPS: f64 = 0.8;
const MIN_CONTACT_TICKS: usize = 3;
const MIN_KNEE_BEND_M: f64 = 0.02;
const MIN_FOOT_LENGTH_M: f64 = 0.04;
const MIN_FOOT_FLAT_SHARE: f64 = 0.7;
const FACING_TOLERANCE_DEG: f64 = 15.0;
const STOPPED_SPEED_MPS: f64 = 0.05;
const SIDES: [&str; 2] = ["left", "right"];

fn signed_yaw_deg(from: DVec3, to: DVec3) -> f64 {
    let cross = from.z * to.x - from.x * to.z;
    cross.atan2(from.x * to.x + from.z * to.z).to_degrees()
}
fn angle_between_deg(one: DVec3, other: DVec3) -> f64 {
    let lengths = one.length() * other.length();
    if lengths <= 0.0 {
        return 0.0;
    }
    let cos = one.dot(other) / lengths;
    cos.clamp(-1.0, 1.0).acos().to_degrees()
}

/// How high the ankles and toes of the standing character are.
pub struct Rest([(f64, f64); 2]);

impl Rest {
    pub fn of(standing: &Body) -> Self {
        Self(
            [0, 1]
                .map(|side| &standing.legs[side])
                .map(|leg| (leg.ankle_above_ground_m, leg.toes_above_ground_m)),
        )
    }
    /// How high the lower part of a foot is over where it stands; below 0 it sinks into the ground.
    fn foot_height_m(&self, body: &Body, side: usize) -> f64 {
        let (leg, (ankle_m, toes_m)) = (&body.legs[side], self.0[side]);
        (leg.ankle_above_ground_m - ankle_m).min(leg.toes_above_ground_m - toes_m)
    }
}

#[derive(Clone, Copy, Default)]
pub struct Options {
    pub leaves_out_float: bool,
    pub is_standing: bool,
}

pub struct Measured {
    pub name: String,
    pub value: f64,
    /// The index of the body that it is worst at; none for a mean or where nothing is wrong.
    pub worst_tick: Option<usize>,
}

/// The largest value above 0 and the index that comes with it.
#[derive(Clone, Copy, Default)]
struct Peak {
    value: f64,
    at: Option<usize>,
}

impl FromIterator<(usize, f64)> for Peak {
    fn from_iter<I: IntoIterator<Item = (usize, f64)>>(values: I) -> Self {
        let mut peak = Self::default();
        for (at, value) in values {
            if value > peak.value {
                peak = Self {
                    value,
                    at: Some(at),
                };
            }
        }
        peak
    }
}

fn mean(values: impl IntoIterator<Item = f64>) -> Option<f64> {
    let (sum, count) = values
        .into_iter()
        .fold((0.0, 0), |(sum, count), value| (sum + value, count + 1));
    (count > 0).then(|| sum / f64::from(count))
}

/// The way that the foot points, seen from above; none for one that stands on its tip.
fn foot_forward(leg: &Leg) -> Option<DVec3> {
    let foot = leg.toes - leg.ankle;
    let forward = flat(foot);
    let min_m = MIN_FOOT_LENGTH_M.max(MIN_FOOT_FLAT_SHARE * foot.length());
    (forward.length() >= min_m).then_some(forward)
}
fn knee_bend(leg: &Leg) -> DVec3 {
    let to_ankle = leg.ankle - leg.hip;
    let along = (leg.knee - leg.hip).dot(to_ankle) / to_ankle.dot(to_ankle);
    flat(leg.knee - (leg.hip + to_ankle * along))
}
/// How far a foot points away from the pelvis, outward.
fn toe_out_deg(body: &Body, side: usize) -> Option<f64> {
    let yaw_deg = signed_yaw_deg(body.pelvis_forward(), foot_forward(&body.legs[side])?);
    Some(if side == 0 { yaw_deg } else { -yaw_deg })
}
/// How far a palm looks away from the thigh.
fn palm_off_thigh_deg(body: &Body, side: usize) -> f64 {
    let to_left = DVec3::new(0.0, 1.0, 0.0).cross(body.pelvis_forward());
    let left_normal = body.palms[side].left_normal();
    let (looks, thigh) = if side == 0 {
        (left_normal, -to_left)
    } else {
        (-left_normal, to_left)
    };
    angle_between_deg(looks, thigh)
}

struct Bodies<'a> {
    all: &'a [Body],
    first: usize,
    rest: &'a Rest,
}

impl Bodies<'_> {
    /// Whether the ball of the foot stands on the ground, which needs a tick before.
    fn stands(&self, at: usize, side: usize) -> bool {
        if at == self.first {
            return false;
        }
        let [before, now] = [at - 1, at].map(|at| &self.all[at].legs[side]);
        let vertical_mps = (now.toes.y - before.toes.y).abs() / TICK_SEC;
        now.toes_above_ground_m - self.rest.0[side].1 <= CONTACT_HEIGHT_M
            && vertical_mps < CONTACT_VERTICAL_MPS
    }

    /// How far a foot slides in each of its steps, with the tick in which the step begins.
    fn step_slides_m(&self, side: usize) -> Vec<(usize, f64)> {
        let ticks: Vec<usize> = (self.first..self.all.len()).collect();
        let steps = ticks.chunk_by(|&one, &next| self.stands(one, side) == self.stands(next, side));
        let steps =
            steps.filter(|step| step.len() >= MIN_CONTACT_TICKS && self.stands(step[0], side));
        let slid_m = |&at: &usize| {
            let [before, now] = [at - 1, at].map(|at| &self.all[at].legs[side]);
            let ankle_m = flat(now.ankle - before.ankle).length();
            ankle_m.min(flat(now.toes - before.toes).length())
        };
        steps
            .map(|step| (step[0], step.iter().map(slid_m).sum()))
            .collect()
    }

    fn jerks_mps3(&self) -> Vec<(usize, f64)> {
        let points = |body: &Body| {
            let ankles = [0, 1].map(|side| body.legs[side].ankle);
            [
                body.hips,
                body.head,
                body.hands[0],
                body.hands[1],
                ankles[0],
                ankles[1],
            ]
        };
        let spans = self.all[self.first..].windows(4).enumerate();
        let jerks = spans.flat_map(|(at, span)| {
            let [a, b, c, d] = [0, 1, 2, 3].map(|index| points(&span[index]));
            (0..a.len()).map(move |point| {
                let change = d[point] - c[point] * 3.0 + b[point] * 3.0 - a[point];
                (at + 3, change.length() / TICK_SEC.powi(3))
            })
        });
        jerks.map(|(at, jerk)| (self.first + at, jerk)).collect()
    }
}

/// The numbers of the bodies from `first` on.
pub fn measure(all: &[Body], first: usize, rest: &Rest, options: Options) -> Vec<Measured> {
    let bodies = Bodies { all, first, rest };
    let ticks = || first..all.len();
    let foot_height_m = |at: usize, side| rest.foot_height_m(&all[at], side);
    let standing = || {
        ticks()
            .flat_map(|at| [(at, 0), (at, 1)])
            .filter(|&(at, side)| bodies.stands(at, side))
    };
    let mut measured = Vec::new();
    let mut put = |name: &str, value: f64, worst_tick| {
        measured.push(Measured {
            name: name.to_owned(),
            value,
            worst_tick,
        });
    };

    let slides_m = [0, 1].map(|side| bodies.step_slides_m(side)).concat();
    let mean_slide_m = mean(slides_m.iter().map(|&(_, slide_m)| slide_m));
    put(
        "foot_slide_per_step_cm",
        mean_slide_m.unwrap_or(0.0) * 100.0,
        None,
    );
    let slide: Peak = slides_m.into_iter().collect();
    put("foot_slide_max_step_cm", slide.value * 100.0, slide.at);
    let sink: Peak = ticks()
        .map(|at| (at, -foot_height_m(at, 0).min(foot_height_m(at, 1))))
        .collect();
    put("foot_sink_max_cm", sink.value * 100.0, sink.at);
    if !options.leaves_out_float {
        let float: Peak = ticks()
            .filter(|&at| all[at].is_grounded)
            .map(|at| (at, foot_height_m(at, 0).min(foot_height_m(at, 1))))
            .collect();
        put("support_foot_float_max_cm", float.value * 100.0, float.at);
    }

    let jerks = bodies.jerks_mps3();
    let mean_square = mean(jerks.iter().map(|&(_, jerk)| jerk * jerk));
    put("jerk_rms_mps3", mean_square.unwrap_or(0.0).sqrt(), None);
    let jerk: Peak = jerks.into_iter().collect();
    put("jerk_max_mps3", jerk.value, jerk.at);
    let hips_offset = |at: usize| all[at].hips - all[at].capsule;
    let pop: Peak = ticks()
        .skip(1)
        .map(|at| (at, (hips_offset(at) - hips_offset(at - 1)).length()))
        .collect();
    put("body_pop_max_cm", pop.value * 100.0, pop.at);

    let knee: Peak = standing()
        .filter_map(|(at, side)| {
            let leg = &all[at].legs[side];
            let forward = foot_forward(leg)?;
            let bend = knee_bend(leg);
            let is_bent = bend.length() >= MIN_KNEE_BEND_M;
            is_bent.then(|| (at, angle_between_deg(bend, forward)))
        })
        .collect();
    put("knee_off_toe_direction_max_deg", knee.value, knee.at);
    let toe_out: Peak = standing()
        .filter_map(|(at, side)| Some((at, toe_out_deg(&all[at], side)?.abs())))
        .collect();
    put("toe_out_max_deg", toe_out.value, toe_out.at);

    if options.is_standing {
        let mean_of = |value: &dyn Fn(usize, usize) -> f64| {
            [0, 1].map(|side| mean(ticks().map(|at| value(at, side))).unwrap_or(0.0))
        };
        let toes_out_deg = mean_of(&|at, side| toe_out_deg(&all[at], side).unwrap_or(0.0));
        let ankles_m = mean_of(&foot_height_m);
        let palms_deg = mean_of(&|at, side| palm_off_thigh_deg(&all[at], side));
        for (side, name) in SIDES.into_iter().enumerate() {
            put(
                &format!("{name}_toe_out_deg"),
                toes_out_deg[side].abs(),
                None,
            );
            let ankle_cm = ankles_m[side].abs() * 100.0;
            put(&format!("{name}_ankle_above_rest_cm"), ankle_cm, None);
            put(&format!("{name}_palm_off_thigh_deg"), palms_deg[side], None);
        }
        let toes_apart_deg = (toes_out_deg[0] - toes_out_deg[1]).abs();
        put("toe_out_left_right_difference_deg", toes_apart_deg, None);
        let palms_apart_deg = (palms_deg[0] - palms_deg[1]).abs();
        put("palm_left_right_difference_deg", palms_apart_deg, None);
    }
    measured
}

fn time_until_sec(bodies: &[Body], first: usize, is_so: impl Fn(&Body) -> bool) -> Option<f64> {
    let ticks = bodies[first..].iter().position(is_so)?;
    Some((ticks + 1) as f64 * TICK_SEC)
}

pub fn time_to_speed_sec(bodies: &[Body], first: usize) -> f64 {
    let target_mps = bodies[bodies.len() - 1].capsule_speed_mps() * 0.9;
    let time_sec = time_until_sec(bodies, first, |body| body.capsule_speed_mps() >= target_mps);
    time_sec.expect("the capsule reaches its last speed")
}
pub fn time_to_stop_sec(bodies: &[Body], first: usize) -> f64 {
    let time_sec = time_until_sec(bodies, first, |body| {
        body.capsule_speed_mps() < STOPPED_SPEED_MPS
    });
    time_sec.expect("the capsule stops")
}
pub fn time_to_face_sec(bodies: &[Body], first: usize) -> f64 {
    let target = flat(bodies[bodies.len() - 1].capsule_velocity_mps);
    assert!(target.length() > 0.5, "the player still moves at the end");
    let time_sec = time_until_sec(bodies, first, |body| {
        angle_between_deg(body.pelvis_forward(), target) <= FACING_TOLERANCE_DEG
    });
    time_sec.expect("the body faces the new direction")
}

/// Until the body stands still for the rest of the time, on both feet.
pub fn time_to_settle_sec(bodies: &[Body], first: usize, rest: &Rest) -> f64 {
    let moves = |at: usize| {
        let hips_mps = flat(bodies[at].hips - bodies[at - 1].hips).length() / TICK_SEC;
        let is_up = |side| rest.foot_height_m(&bodies[at], side) > CONTACT_HEIGHT_M;
        hips_mps >= STOPPED_SPEED_MPS || is_up(0) || is_up(1)
    };
    let last_move = (first + 1..bodies.len()).rev().find(|&at| moves(at));
    let settled = last_move.map_or(first + 1, |at| at + 1);
    (settled - first) as f64 * TICK_SEC
}
