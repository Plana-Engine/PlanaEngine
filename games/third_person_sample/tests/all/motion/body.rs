use plana_anim::motion::CostBreakdown;
use plana_anim::runtime::{AnimationCacheRuntime, AnimatorRuntime};
use plana_asset::humanoid::BoneId;
use plana_core::math::{DVec3, WorldPosition};
use plana_core::reflect::NamedEnum;

use crate::session::Session;

pub const TRACED_BONES: [BoneId; 22] = [
    BoneId::Hips,
    BoneId::Spine,
    BoneId::Chest,
    BoneId::UpperChest,
    BoneId::Neck,
    BoneId::Head,
    BoneId::LeftShoulder,
    BoneId::LeftUpperArm,
    BoneId::LeftLowerArm,
    BoneId::LeftHand,
    BoneId::RightShoulder,
    BoneId::RightUpperArm,
    BoneId::RightLowerArm,
    BoneId::RightHand,
    BoneId::LeftUpperLeg,
    BoneId::LeftLowerLeg,
    BoneId::LeftFoot,
    BoneId::LeftToes,
    BoneId::RightUpperLeg,
    BoneId::RightLowerLeg,
    BoneId::RightFoot,
    BoneId::RightToes,
];

pub struct Leg {
    pub hip: DVec3,
    pub knee: DVec3,
    pub ankle: DVec3,
    pub toes: DVec3,
    pub ankle_above_ground_m: f64,
    pub toes_above_ground_m: f64,
}

pub struct Palm {
    hand: DVec3,
    index: DVec3,
    middle: DVec3,
    little: DVec3,
}

/// Where the parts of the character are in one tick, left before right.
pub struct Body {
    pub hips: DVec3,
    pub head: DVec3,
    pub hands: [DVec3; 2],
    pub legs: [Leg; 2],
    pub palms: [Palm; 2],
    pub capsule: DVec3,
    pub capsule_velocity_mps: DVec3,
    pub is_grounded: bool,
    pub animation: String,
    pub motion_clip: Option<usize>,
    /// Of the frame that plays, and of the best one that the search found.
    pub search_costs: [CostBreakdown; 2],
    pub traced: [DVec3; TRACED_BONES.len()],
}

pub fn flat(v: DVec3) -> DVec3 {
    DVec3::new(v.x, 0.0, v.z)
}

fn place_of(session: &Session, bone: BoneId) -> DVec3 {
    session.bone(bone).offset_from(WorldPosition::default())
}
fn height_above_ground_m(session: &Session, at: DVec3) -> (f64, f64) {
    let ground = session.ground_below(WorldPosition::default() + at);
    let ground = ground.unwrap_or_else(|| panic!("no ground under {at:?}"));
    (at.y - ground, ground)
}

impl Leg {
    fn read(session: &Session, bones: [BoneId; 4]) -> Self {
        let [hip, knee, ankle, toes] = bones.map(|bone| place_of(session, bone));
        let (toes_above_ground_m, toes_ground) = height_above_ground_m(session, toes);
        let (_, ankle_ground) = height_above_ground_m(session, ankle);
        Self {
            hip,
            knee,
            ankle,
            toes,
            ankle_above_ground_m: ankle.y - ankle_ground.max(toes_ground),
            toes_above_ground_m,
        }
    }
}

impl Palm {
    fn read(session: &Session, bones: [BoneId; 4]) -> Self {
        let [hand, index, middle, little] = bones.map(|bone| place_of(session, bone));
        Self {
            hand,
            index,
            middle,
            little,
        }
    }
    /// Which way a left palm looks; a right one looks the other way.
    pub fn left_normal(&self) -> DVec3 {
        (self.middle - self.hand).cross(self.index - self.little)
    }
}

impl Body {
    pub fn read(session: &Session) -> Self {
        let place = |bone| place_of(session, bone);
        let character = session.character();
        let motion = &session
            .get::<AnimatorRuntime>(session.player)
            .motion_matching;
        Self {
            hips: place(BoneId::Hips),
            head: place(BoneId::Head),
            hands: [BoneId::LeftHand, BoneId::RightHand].map(place),
            legs: [
                [
                    BoneId::LeftUpperLeg,
                    BoneId::LeftLowerLeg,
                    BoneId::LeftFoot,
                    BoneId::LeftToes,
                ],
                [
                    BoneId::RightUpperLeg,
                    BoneId::RightLowerLeg,
                    BoneId::RightFoot,
                    BoneId::RightToes,
                ],
            ]
            .map(|bones| Leg::read(session, bones)),
            palms: [
                [
                    BoneId::LeftHand,
                    BoneId::LeftIndexProximal,
                    BoneId::LeftMiddleProximal,
                    BoneId::LeftLittleProximal,
                ],
                [
                    BoneId::RightHand,
                    BoneId::RightIndexProximal,
                    BoneId::RightMiddleProximal,
                    BoneId::RightLittleProximal,
                ],
            ]
            .map(|bones| Palm::read(session, bones)),
            capsule: session.at().offset_from(WorldPosition::default()),
            capsule_velocity_mps: character.velocity_mps.as_dvec3(),
            is_grounded: character.is_grounded,
            animation: shown_animation(session),
            motion_clip: motion.playing.map(|playing| playing.clip),
            search_costs: [motion.current_breakdown, motion.best_breakdown].map(|cost| {
                cost.filter(|_| motion.playing.is_some())
                    .unwrap_or_default()
            }),
            traced: TRACED_BONES.map(place),
        }
    }

    pub fn pelvis_forward(&self) -> DVec3 {
        let to_left = flat(self.legs[0].hip - self.legs[1].hip);
        to_left.cross(DVec3::new(0.0, 1.0, 0.0)).normalize()
    }
    pub fn capsule_speed_mps(&self) -> f64 {
        flat(self.capsule_velocity_mps).length()
    }
}

/// The state and the clip that shows most: `Grounded: engine://...`.
pub fn shown_animation(session: &Session) -> String {
    let run = session.get::<AnimatorRuntime>(session.player);
    let cache = session.get::<AnimationCacheRuntime>(session.player);
    let state = if run.active_custom_state_name.is_empty() {
        run.active_state.name()
    } else {
        run.active_custom_state_name.text()
    };
    let mut clip = cache.last_active_clip_path.as_str();
    if let (None, Some(graph_use)) = (run.motion_matching.playing, &cache.graph_use) {
        let samples = graph_use.graph.locomotion_samples.iter();
        let weighed = samples.zip(&cache.last_blend_weights);
        let heaviest = weighed.max_by(|(_, one), (_, other)| one.total_cmp(other));
        if let Some((sample, _)) = heaviest.filter(|&(_, &weight)| weight > 0.0) {
            clip = sample.clip_path.as_str();
        }
    }
    let landing = cache.last_landing_clip_path.as_str();
    if landing.is_empty() {
        format!("{state}: {clip}")
    } else {
        format!("{state}: {clip} + landing: {landing}")
    }
}
