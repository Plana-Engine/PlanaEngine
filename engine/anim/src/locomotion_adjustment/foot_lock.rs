//! Holds planted feet where they stand and keeps swinging ones off the floor.

use plana_asset::skeleton::Skeleton;
use plana_core::math::{FloatExt, Quat, Vec3, WorldPosition};

use super::{
    FootOnGround, HipsMove, Leg, LocomotionAdjustmentState, LocomotionFrame, LocomotionJoints,
    ankle_to_ball, leg_length_m, move_hips_over_feet, soft_reach_m, solve_leg,
};
use crate::inertialization::{damp_spring, decay_spring, share_left};
use crate::pose::{PoseEdit, bind_model_rotation};

#[derive(Clone, Copy, Debug)]
pub struct FootLockSettings {
    pub ball_contact_height_m: f32,
    pub ankle_contact_height_m: f32,
    pub contact_speed_mps: f32,
    pub unlock_distance_m: f32,
    pub release_half_life_sec: f32,
    /// Height of the ball joint, or of the ankle on a foot without toes.
    pub swing_clearance_m: f32,
    pub settle_step_distance_m: f32,
    pub settle_lift_m: f32,

    pub locked_speed_ratio: f32,

    pub full_swing_speed_ratio: f32,
    pub lift_half_life_sec: f32,
    pub out_of_floor_half_life_sec: f32,
    pub lift_lookahead_sec: f32,

    pub standing_speed_mps: f32,
    pub settle_delay_sec: f32,
    pub settle_base_sec: f32,
    pub settle_sec_per_m: f32,
    pub settle_lift_fraction: f32,
    pub settle_travel_start_fraction: f32,

    pub flatten_half_life_sec: f32,
    pub pinned_reach_ratio: f32,
    pub pinned_hips_half_life_sec: f32,
    pub pin_stop_half_life_sec: f32,
    pub swing_half_life_sec: f32,
}

impl Default for FootLockSettings {
    fn default() -> Self {
        Self {
            ball_contact_height_m: 0.05,
            ankle_contact_height_m: 0.13,
            contact_speed_mps: 0.9,
            unlock_distance_m: 0.16,
            release_half_life_sec: 0.06,
            swing_clearance_m: 0.06,
            settle_step_distance_m: 0.12,
            settle_lift_m: 0.06,
            locked_speed_ratio: 1.5,
            full_swing_speed_ratio: 1.4,
            lift_half_life_sec: 0.025,
            out_of_floor_half_life_sec: 0.008,
            lift_lookahead_sec: 0.05,
            standing_speed_mps: 0.1,
            settle_delay_sec: 0.1,
            settle_base_sec: 0.24,
            settle_sec_per_m: 0.6,
            settle_lift_fraction: 0.35,
            settle_travel_start_fraction: 0.25,
            flatten_half_life_sec: 0.06,
            pinned_reach_ratio: 0.985,
            pinned_hips_half_life_sec: 0.05,
            pin_stop_half_life_sec: 0.025,
            swing_half_life_sec: 0.04,
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum FootPhase {
    #[default]
    Free,
    /// Held at its lock position.
    Locked,
    /// On the step that closes a wide stance.
    Settling,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct FootLock {
    pub phase: FootPhase,
    pub lock_position: WorldPosition,
    pub release_offset_m: Vec3,
    pub lift_m: f32,
    lock_floor_y: f64,
    lock_height_m: f32,
    heel_rise: Quat,
    /// 0 for a foot that stands, 1 for one that has left the ground for a moment.
    swing_weight: f32,
    pin_velocity_mps: Vec3,
    release_velocity_mps: Vec3,
    lift_velocity_mps: f32,
    settle_duration_sec: f32,
    settle_height_m: f32,
    settle_progress: f32,
    flatten_weight: f32,
    previous: Option<PreviousFoot>,
}

#[derive(Clone, Copy, Debug)]
struct PreviousFoot {
    shown: WorldPosition,
    shown_velocity_mps: Vec3,
    animated: WorldPosition,
    posed: WorldPosition,
    height_m: f32,
}

impl FootLock {
    pub fn is_locked(&self) -> bool {
        self.phase == FootPhase::Locked
    }
}

fn smooth_ramp(x: f32) -> f32 {
    let p = x.clamp(0.0, 1.0);
    p * p * p * (p * (p * 6.0 - 15.0) + 10.0)
}
fn smooth_ramp_rate(x: f32) -> f32 {
    let p = x.clamp(0.0, 1.0);
    30.0 * p * p * (p - 1.0) * (p - 1.0)
}

fn settle_height(progress: f32, lift_fraction: f32) -> f32 {
    smooth_ramp(progress / lift_fraction).min(smooth_ramp((1.0 - progress) / lift_fraction))
}
fn settle_height_rate(progress: f32, lift_fraction: f32) -> f32 {
    if progress < 0.5 {
        smooth_ramp_rate(progress / lift_fraction) / lift_fraction
    } else {
        -smooth_ramp_rate((1.0 - progress) / lift_fraction) / lift_fraction
    }
}

fn level_offset(to: WorldPosition, from: WorldPosition) -> Vec3 {
    let offset = to.offset_from(from).as_vec3();
    Vec3::new(offset.x, 0.0, offset.z)
}

impl LocomotionAdjustmentState {
    /// Holds planted feet where they stand and keeps swinging ones off the floor.
    pub fn lock_feet(
        &mut self,
        settings: &FootLockSettings,
        frame: &LocomotionFrame,
        joints: &LocomotionJoints,
        pose: &mut PoseEdit,
    ) {
        let body_standing = frame.grounded
            && !frame.uses_clip_contacts
            && self
                .last_velocity_mps
                .is_some_and(|velocity| velocity.length() < settings.standing_speed_mps);
        if frame.time_passes() {
            self.start_settling_step(settings, frame, body_standing);
            damp_spring(
                &mut self.pinned_hips_drop_m,
                &mut self.pinned_hips_drop_velocity_mps,
                self.pinned_hips_goal_m,
                settings.pinned_hips_half_life_sec,
                frame.delta_sec,
            );
            self.pinned_hips_drop_m = self.pinned_hips_drop_m.max(0.0);
        }
        if self.pinned_hips_drop_m > 1e-4 {
            let hips_move = HipsMove {
                offset: Vec3::Y * -self.pinned_hips_drop_m,
                ..HipsMove::default()
            };
            move_hips_over_feet(&hips_move, joints, pose);
        }
        let mut needed_drop_m = f32::NEG_INFINITY;
        for (side, leg) in joints.legs.iter().enumerate() {
            let Some(leg) = leg else {
                continue;
            };
            let foot = &mut self.feet[side];
            let ankle = pose.model_position(leg.foot);
            let raised_thigh = pose.model_position(leg.thigh) + Vec3::Y * self.pinned_hips_drop_m;
            let animated = AnimatedFoot {
                stands_in_clip: frame.clip_contacts[side],
                body_standing,
                leg_reach_m: leg_reach_m(leg, settings, pose).max((raised_thigh - ankle).length()),
                ..AnimatedFoot::measure(leg, frame, side, foot, pose)
            };
            let mut step = FootStep {
                settings,
                frame,
                animated,
                foot,
            };
            if frame.time_passes() {
                step.advance(step.is_in_reach(leg, pose));
            }
            if let Some(drop_m) = step.place(leg, pose) {
                needed_drop_m = needed_drop_m.max(self.pinned_hips_drop_m + drop_m);
            }
        }
        if frame.time_passes() {
            self.pinned_hips_goal_m = needed_drop_m.max(0.0);
        }
    }

    /// A body that has stood for a moment with a foot far from its place in the clip takes a step to it.
    fn start_settling_step(
        &mut self,
        settings: &FootLockSettings,
        frame: &LocomotionFrame,
        body_standing: bool,
    ) {
        if !body_standing {
            self.standing_sec = 0.0;
            for foot in &mut self.feet {
                if foot.phase == FootPhase::Settling {
                    foot.phase = FootPhase::Free;
                }
            }
            return;
        }
        self.standing_sec += frame.delta_sec;
        if self.standing_sec < settings.settle_delay_sec
            || !self.feet.iter().all(FootLock::is_locked)
            || settings.settle_step_distance_m <= 0.0
        {
            return;
        }
        let offsets_m = self.feet.map(|foot| {
            foot.previous.map_or(Vec3::ZERO, |previous| {
                level_offset(foot.lock_position, previous.animated)
            })
        });
        let side = usize::from(offsets_m[0].length() < offsets_m[1].length());
        if offsets_m[side].length() <= settings.settle_step_distance_m {
            return;
        }
        let foot = &mut self.feet[side];
        foot.phase = FootPhase::Settling;
        foot.release_offset_m = offsets_m[side];
        foot.release_velocity_mps = Vec3::ZERO;
        foot.settle_progress = 0.0;
    }
}

/// Where the clip puts a foot this tick.
#[derive(Clone, Copy)]
struct AnimatedFoot {
    stands_in_clip: bool,
    body_standing: bool,
    has_ball: bool,
    finds_ground: bool,
    leg_reach_m: f32,
    ankle: Vec3,
    rotation: Quat,
    /// The ball of the foot, or the ankle of a foot without toes.
    support: Vec3,
    position: WorldPosition,
    /// The support before the ground tilts the foot: rough ground must not make a standing foot look fast.
    posed: WorldPosition,
    floor_y: f64,
    height_m: f32,
    speed_mps: f32,
}

impl AnimatedFoot {
    fn measure(
        leg: &Leg,
        frame: &LocomotionFrame,
        side: usize,
        foot: &FootLock,
        pose: &PoseEdit,
    ) -> Self {
        let floor_m = frame.foot_floor_m[side];
        let FootOnGround { ankle, rotation } =
            frame.foot_on_ground[side].unwrap_or_else(|| FootOnGround {
                ankle: pose.model_position(leg.foot),
                rotation: pose.model_rotation(leg.foot),
            });
        let support = ankle + ankle_to_ball(leg, rotation, pose);
        let position = frame.world_position(support);
        let posed = frame.world_position(pose.model_position(leg.toes.unwrap_or(leg.foot)));
        let speed_mps = match &foot.previous {
            Some(previous) if frame.time_passes() => {
                level_offset(posed, previous.posed).length() / frame.delta_sec
            }
            _ => f32::INFINITY,
        };
        Self {
            stands_in_clip: false,
            body_standing: false,
            has_ball: leg.toes.is_some(),
            finds_ground: frame.foot_on_ground[side].is_some(),
            leg_reach_m: 0.0,
            ankle,
            rotation,
            support,
            position,
            posed,
            floor_y: frame.entity_position.y + f64::from(floor_m * frame.entity_scale.y),
            height_m: support.y - floor_m,
            speed_mps,
        }
    }
}

struct FootStep<'a> {
    settings: &'a FootLockSettings,
    frame: &'a LocomotionFrame,
    animated: AnimatedFoot,
    foot: &'a mut FootLock,
}

impl FootStep<'_> {
    fn advance(&mut self, is_in_reach: bool) {
        let (settings, delta_sec) = (self.settings, self.frame.delta_sec);
        let contact = is_in_reach && self.touches_ground();
        match self.foot.phase {
            FootPhase::Locked => self.keep_or_release_lock(contact, is_in_reach),
            FootPhase::Free if contact => self.lock_where_shown(),
            _ => {}
        }
        match self.foot.phase {
            FootPhase::Settling => self.advance_settling(),
            FootPhase::Locked => {
                let foot = &mut *self.foot;
                foot.pin_velocity_mps *= share_left(delta_sec, settings.pin_stop_half_life_sec);
                foot.lock_position = foot
                    .lock_position
                    .translated(foot.pin_velocity_mps * delta_sec);
                self.damp_lift(false);
            }
            FootPhase::Free => {
                decay_spring(
                    &mut self.foot.release_offset_m,
                    &mut self.foot.release_velocity_mps,
                    settings.release_half_life_sec,
                    delta_sec,
                );
                self.damp_lift(true);
                let left = share_left(delta_sec, settings.swing_half_life_sec);
                self.foot.heel_rise = Quat::IDENTITY.slerp(self.foot.heel_rise, left);
            }
        }
        let swings = f32::from(self.foot.phase == FootPhase::Free && self.animated.finds_ground);
        let left = share_left(delta_sec, settings.swing_half_life_sec);
        self.foot.swing_weight = swings.lerp(self.foot.swing_weight, left);
        self.remember_shown();
    }

    /// Whether a leg that walks gets the ball of its foot to where it stands. Only a foot that stands already lifts its
    /// heel for it.
    fn is_in_reach(&self, leg: &Leg, pose: &PoseEdit) -> bool {
        const SLACK_M: f32 = 0.02;
        let animated = &self.animated;
        let mut ankle = self.shown_ankle();
        if self.foot.is_locked() {
            let ball_to_ankle = -ankle_to_ball(leg, animated.rotation, pose);
            let heel_rise = self.needed_heel_rise(leg, ankle, ball_to_ankle, pose);
            ankle += heel_rise * ball_to_ankle - ball_to_ankle;
        }
        let away_m = (ankle - pose.model_position(leg.thigh)).length();
        animated.body_standing || away_m < animated.leg_reach_m + SLACK_M
    }

    /// Turn about the ball of a planted foot that lifts the heel until the leg reaches the ankle.
    fn needed_heel_rise(
        &self,
        leg: &Leg,
        ankle: Vec3,
        ball_to_ankle: Vec3,
        pose: &PoseEdit,
    ) -> Quat {
        const LEAST_ANKLE_BEND_RAD: f32 = 0.45;
        let reach_m = self.animated.leg_reach_m;
        let ball_to_thigh = pose.model_position(leg.thigh) - (ankle - ball_to_ankle);
        let (foot_m, thigh_m) = (ball_to_ankle.length(), ball_to_thigh.length());
        let axis = ball_to_ankle.cross(ball_to_thigh);
        if (ball_to_ankle - ball_to_thigh).length() <= reach_m || axis.length() < 1e-5 {
            return Quat::IDENTITY;
        }
        let reached_cos =
            (foot_m * foot_m + thigh_m * thigh_m - reach_m * reach_m) / (2.0 * foot_m * thigh_m);
        let posed_cos = ball_to_ankle.dot(ball_to_thigh) / (foot_m * thigh_m);
        let reached_rad = reached_cos.clamp(-1.0, 1.0).acos();
        let turn_rad = posed_cos.clamp(-1.0, 1.0).acos() - reached_rad.max(LEAST_ANKLE_BEND_RAD);
        Quat::from_axis_angle(axis.normalize(), turn_rad.max(0.0))
    }

    fn touches_ground(&self) -> bool {
        let (settings, animated) = (self.settings, &self.animated);
        if !self.frame.grounded {
            return false;
        }
        if self.frame.uses_clip_contacts {
            return animated.stands_in_clip;
        }
        let contact_height_m = if animated.has_ball {
            settings.ball_contact_height_m
        } else {
            settings.ankle_contact_height_m
        };
        let speed_ratio = if self.foot.is_locked() {
            settings.locked_speed_ratio
        } else {
            1.0
        };
        animated.height_m <= contact_height_m
            && (animated.body_standing
                || animated.speed_mps <= settings.contact_speed_mps * speed_ratio)
    }

    fn keep_or_release_lock(&mut self, contact: bool, is_in_reach: bool) {
        let (settings, frame, animated) = (self.settings, self.frame, &self.animated);
        let foot = &mut *self.foot;
        let offset_m = level_offset(foot.lock_position, animated.position);
        let unlock_distance_m = if animated.body_standing {
            f32::INFINITY
        } else {
            settings.unlock_distance_m
        };
        let holds = contact || is_in_reach && animated.stands_in_clip;
        if !holds || offset_m.length() > unlock_distance_m {
            foot.phase = FootPhase::Free;
            let mut release_m = foot.previous.map_or(offset_m, |previous| {
                level_offset(foot.lock_position, previous.animated)
            });
            foot.release_velocity_mps = (offset_m - release_m) / frame.delta_sec;
            release_m.y = (foot.lock_floor_y - animated.floor_y) as f32;
            foot.release_offset_m = release_m;
        }
    }

    fn lock_where_shown(&mut self) {
        let animated = &self.animated;
        let foot = &mut *self.foot;
        foot.phase = FootPhase::Locked;
        (foot.lock_position, foot.pin_velocity_mps) = match &foot.previous {
            Some(previous) if animated.body_standing => {
                (previous.shown, previous.shown_velocity_mps)
            }
            _ => (
                animated.position.translated(foot.release_offset_m),
                Vec3::ZERO,
            ),
        };
        foot.lock_floor_y = animated.floor_y + f64::from(foot.release_offset_m.y);
        foot.lock_height_m = animated.height_m;
        foot.release_offset_m = Vec3::ZERO;
        foot.release_velocity_mps = Vec3::ZERO;
    }

    fn advance_settling(&mut self) {
        let (settings, animated) = (self.settings, &self.animated);
        let delta_sec = self.frame.delta_sec;
        let foot = &mut *self.foot;
        let to_lock_m = level_offset(foot.lock_position, animated.position);
        if foot.settle_progress <= 0.0 {
            foot.settle_duration_sec =
                settings.settle_base_sec + settings.settle_sec_per_m * to_lock_m.length();
            foot.settle_height_m = settings.settle_lift_m;
        }
        foot.settle_progress =
            (foot.settle_progress + delta_sec / foot.settle_duration_sec).min(1.0);
        let progress = foot.settle_progress;
        let start = settings.settle_travel_start_fraction;
        let travel = smooth_ramp((progress - start) / (1.0 - start));
        let previous_offset_m = foot.release_offset_m;
        foot.release_offset_m = to_lock_m * (1.0 - travel);
        foot.release_velocity_mps = (foot.release_offset_m - previous_offset_m) / delta_sec;
        let height = settle_height(progress, settings.settle_lift_fraction);
        let height_rate = settle_height_rate(progress, settings.settle_lift_fraction);
        foot.lift_m = (foot.settle_height_m * height).max(-animated.height_m);
        foot.lift_velocity_mps = foot.settle_height_m * height_rate / foot.settle_duration_sec;
        if progress >= 1.0 {
            foot.phase = FootPhase::Locked;
            foot.lock_position = animated.position;
            foot.lock_floor_y = animated.floor_y;
            foot.lock_height_m = animated.height_m;
            foot.pin_velocity_mps = Vec3::ZERO;
            foot.release_offset_m = Vec3::ZERO;
            foot.release_velocity_mps = Vec3::ZERO;
        }
    }

    fn damp_lift(&mut self, is_off_ground: bool) {
        let (settings, height_m) = (self.settings, self.animated.height_m);
        // A foot sinks into the edge of a box before the body lands beside it.
        let over_ground = self.frame.grounded || self.animated.finds_ground;
        let swing_lift_m = match &self.foot.previous {
            Some(previous) if over_ground && is_off_ground => self.swing_lift_m(previous),
            _ => 0.0,
        };
        let foot = &mut *self.foot;
        let goal_m = if over_ground {
            swing_lift_m.max(-height_m)
        } else {
            swing_lift_m
        };
        let half_life_sec = if over_ground && height_m + foot.lift_m < 0.0 {
            settings.out_of_floor_half_life_sec
        } else {
            settings.lift_half_life_sec
        };
        damp_spring(
            &mut foot.lift_m,
            &mut foot.lift_velocity_mps,
            goal_m,
            half_life_sec,
            self.frame.delta_sec,
        );
        foot.lift_m = foot.lift_m.max(0.0);
    }

    /// How far a foot that moves fast over the ground has to rise to clear it.
    fn swing_lift_m(&self, previous: &PreviousFoot) -> f32 {
        let (settings, animated) = (self.settings, &self.animated);
        let delta_sec = self.frame.delta_sec;
        let release_mps = self.foot.release_velocity_mps * Vec3::new(1.0, 0.0, 1.0);
        let animated_mps = level_offset(animated.position, previous.animated) / delta_sec;
        let shown_speed_mps = animated
            .speed_mps
            .max((animated_mps + release_mps).length());
        let swing = shown_speed_mps.smoothstep(
            settings.contact_speed_mps,
            settings.contact_speed_mps * settings.full_swing_speed_ratio,
        );
        let sink_mps = (animated.height_m - previous.height_m).min(0.0) / delta_sec;
        let height_ahead_m = (animated.height_m + sink_mps * settings.lift_lookahead_sec).max(0.0);
        (settings.swing_clearance_m * swing - animated.height_m.min(height_ahead_m)).max(0.0)
    }

    fn remember_shown(&mut self) {
        let (animated, delta_sec) = (&self.animated, self.frame.delta_sec);
        let foot = &mut *self.foot;
        let shown = if foot.is_locked() {
            foot.lock_position
        } else {
            animated.position.translated(foot.release_offset_m)
        };
        foot.previous = Some(PreviousFoot {
            shown,
            shown_velocity_mps: foot.previous.map_or(Vec3::ZERO, |previous| {
                level_offset(shown, previous.shown) / delta_sec
            }),
            animated: animated.position,
            posed: animated.posed,
            height_m: animated.height_m,
        });
        let goal = f32::from(foot.is_locked() && animated.body_standing && animated.has_ball);
        let left = share_left(delta_sec, self.settings.flatten_half_life_sec);
        foot.flatten_weight = goal.lerp(foot.flatten_weight, left);
    }

    fn shown_ankle(&self) -> Vec3 {
        let (animated, foot, frame) = (&self.animated, &*self.foot, self.frame);
        let mut offset_m = foot.release_offset_m;
        if foot.is_locked() {
            offset_m = level_offset(foot.lock_position, animated.position);
            offset_m.y = (foot.lock_floor_y - animated.floor_y) as f32;
        }
        offset_m.y += foot.lift_m;
        frame.model_position(frame.world_position(animated.ankle).translated(offset_m))
    }

    /// Moves the leg to where the foot is shown. Returns how far the hips have to sink for the leg to reach a foot that is
    /// pinned while the body stands.
    fn place(&mut self, leg: &Leg, pose: &mut PoseEdit) -> Option<f32> {
        let (animated, foot) = (self.animated, *self.foot);
        let locked = foot.is_locked();
        let flattens = animated.has_ball && foot.flatten_weight > 1e-3;
        let released = foot.release_offset_m.length() < 1e-4 && foot.lift_m < 1e-4;
        if !animated.finds_ground && !locked && !flattens && released {
            return None;
        }
        let mut ankle = self.shown_ankle();
        let mut foot_rotation = animated.rotation;
        if flattens {
            let weight = foot.flatten_weight.min(1.0);
            let ankle_to_ball = animated.support - animated.ankle;
            let flat_rotation = flat_foot_rotation(pose.skeleton(), leg, ankle_to_ball);
            let flat = Quat::IDENTITY.slerp(flat_rotation, weight);
            let mut ball = ankle + ankle_to_ball;
            ball.y -= weight * (animated.height_m - foot.lock_height_m).max(0.0);
            ankle = ball - flat * ankle_to_ball;
            foot_rotation = flat * foot_rotation;
        }

        let thigh = pose.model_position(leg.thigh);
        let reach_m = animated.leg_reach_m;
        let mut hips_drop_m = None;
        if locked && animated.body_standing {
            let level_m = (ankle.x - thigh.x).hypot(ankle.z - thigh.z);
            let reached_height_m = (reach_m * reach_m - level_m * level_m).max(0.0).sqrt();
            hips_drop_m = Some(thigh.y - ankle.y - reached_height_m);
        }
        let ball_to_ankle = -ankle_to_ball(leg, foot_rotation, pose);
        if locked {
            self.foot.heel_rise = self.needed_heel_rise(leg, ankle, ball_to_ankle, pose);
        }
        let heel_rise = self.foot.heel_rise;
        ankle += heel_rise * ball_to_ankle - ball_to_ankle;
        let posed_m = (pose.model_position(leg.foot) - thigh).length();
        let wanted = ankle - thigh;
        let wanted_m = wanted.length().max(1e-4);
        let shown_m = wanted_m.lerp(soft_reach_m(wanted_m, posed_m, reach_m), foot.swing_weight);
        ankle = thigh + wanted * (shown_m / wanted_m);
        if let Some(toes) = leg.toes {
            pose.turn(toes, heel_rise.inverse());
        }
        solve_leg(leg, ankle, heel_rise * foot_rotation, pose);
        hips_drop_m
    }
}

fn leg_reach_m(leg: &Leg, settings: &FootLockSettings, pose: &PoseEdit) -> f32 {
    leg_length_m(leg, pose) * settings.pinned_reach_ratio
}

/// Turns a foot to the pitch that it has in the bind pose.
fn flat_foot_rotation(skeleton: &Skeleton, leg: &Leg, ankle_to_ball: Vec3) -> Quat {
    let toes = leg
        .toes
        .map(|toes| &skeleton.joints[toes as usize])
        .filter(|toes| toes.parent == Some(leg.foot));
    let Some(toes) = toes else {
        return Quat::IDENTITY;
    };
    let bind_ankle_to_ball = bind_model_rotation(skeleton, leg.foot) * toes.bind_translation;
    let heading_m = ankle_to_ball.x.hypot(ankle_to_ball.z);
    let bind_heading_m = bind_ankle_to_ball.x.hypot(bind_ankle_to_ball.z);
    if heading_m <= 1e-4 || bind_heading_m <= 1e-4 {
        return Quat::IDENTITY;
    }
    let pitch_rad = ankle_to_ball.y.atan2(heading_m);
    let bind_pitch_rad = bind_ankle_to_ball.y.atan2(bind_heading_m);
    let heading = Vec3::new(ankle_to_ball.x, 0.0, ankle_to_ball.z) / heading_m;
    Quat::from_axis_angle(heading.cross(Vec3::Y), bind_pitch_rad - pitch_rad)
}
