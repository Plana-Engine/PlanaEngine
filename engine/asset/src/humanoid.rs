//! The standard humanoid bones and the avatar that maps a skeleton to them.

use std::sync::LazyLock;

use crate::rig_names::map_bones_by_name;
use crate::skeleton::Skeleton;
use crate::spring_bones::SpringBoneSet;
use plana_core::NamedEnum;
use plana_core::math::{Mat4, Quat, Vec3, extract_rotation, max, min, shortest_arc_rotation};

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, NamedEnum)]
#[repr(u8)]
pub enum BoneId {
    Hips,
    Spine,
    Chest,
    UpperChest,
    Neck,
    Head,
    LeftEye,
    RightEye,
    Jaw,
    LeftUpperLeg,
    LeftLowerLeg,
    LeftFoot,
    LeftToes,
    RightUpperLeg,
    RightLowerLeg,
    RightFoot,
    RightToes,
    LeftShoulder,
    LeftUpperArm,
    LeftLowerArm,
    LeftHand,
    RightShoulder,
    RightUpperArm,
    RightLowerArm,
    RightHand,
    LeftThumbMetacarpal,
    LeftThumbProximal,
    LeftThumbDistal,
    LeftIndexProximal,
    LeftIndexIntermediate,
    LeftIndexDistal,
    LeftMiddleProximal,
    LeftMiddleIntermediate,
    LeftMiddleDistal,
    LeftRingProximal,
    LeftRingIntermediate,
    LeftRingDistal,
    LeftLittleProximal,
    LeftLittleIntermediate,
    LeftLittleDistal,
    RightThumbMetacarpal,
    RightThumbProximal,
    RightThumbDistal,
    RightIndexProximal,
    RightIndexIntermediate,
    RightIndexDistal,
    RightMiddleProximal,
    RightMiddleIntermediate,
    RightMiddleDistal,
    RightRingProximal,
    RightRingIntermediate,
    RightRingDistal,
    RightLittleProximal,
    RightLittleIntermediate,
    RightLittleDistal,
}
pub const BONE_COUNT: usize = BoneId::ALL.len();

const REQUIRED_BONES: [BoneId; 15] = [
    BoneId::Hips,
    BoneId::Spine,
    BoneId::Head,
    BoneId::LeftUpperLeg,
    BoneId::LeftLowerLeg,
    BoneId::LeftFoot,
    BoneId::RightUpperLeg,
    BoneId::RightLowerLeg,
    BoneId::RightFoot,
    BoneId::LeftUpperArm,
    BoneId::LeftLowerArm,
    BoneId::LeftHand,
    BoneId::RightUpperArm,
    BoneId::RightLowerArm,
    BoneId::RightHand,
];

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, NamedEnum)]
#[repr(u8)]
pub enum ExpressionPreset {
    Neutral,
    Happy,
    Angry,
    Sad,
    Relaxed,
    Surprised,
    Blink,
    BlinkLeft,
    BlinkRight,
    Aa,
    Ih,
    Ou,
    Ee,
    Oh,
    LookUp,
    LookDown,
    LookLeft,
    LookRight,
}

/// VRM writes its names in camel case ("leftUpperArm").
fn camel_case(pascal_case: &str) -> String {
    pascal_case[..1].to_ascii_lowercase() + &pascal_case[1..]
}
static BONE_NAMES: LazyLock<Vec<String>> = LazyLock::new(|| {
    BoneId::ALL
        .iter()
        .map(|(name, _)| camel_case(name))
        .collect()
});
static PRESET_NAMES: LazyLock<Vec<String>> = LazyLock::new(|| {
    ExpressionPreset::ALL
        .iter()
        .map(|(name, _)| camel_case(name))
        .collect()
});

pub fn lower_letters_and_digits(text: &str) -> String {
    text.chars()
        .filter(char::is_ascii_alphanumeric)
        .map(|c| c.to_ascii_lowercase())
        .collect()
}

impl BoneId {
    pub fn vrm_name(self) -> &'static str {
        &BONE_NAMES[self as usize]
    }

    /// Reads VRM 1.0 names without regard to case and separators.
    pub fn parse(name: &str) -> Option<Self> {
        if name.is_empty() {
            return None;
        }
        let clean = lower_letters_and_digits(name);
        let found = Self::ALL
            .iter()
            .find(|(known, _)| known.eq_ignore_ascii_case(&clean));
        match clean.as_str() {
            "leftthumbintermediate" => Some(Self::LeftThumbProximal),
            "rightthumbintermediate" => Some(Self::RightThumbProximal),
            _ => found.map(|&(_, bone)| bone),
        }
    }

    pub fn parse_vrm0(name: &str) -> Option<Self> {
        match lower_letters_and_digits(name).as_str() {
            "leftthumbproximal" => Some(Self::LeftThumbMetacarpal),
            "rightthumbproximal" => Some(Self::RightThumbMetacarpal),
            _ => Self::parse(name),
        }
    }

    pub fn is_upper_body(self) -> bool {
        self != Self::Hips && !(Self::LeftUpperLeg..=Self::RightToes).contains(&self)
    }
}

impl ExpressionPreset {
    pub fn vrm_name(self) -> &'static str {
        &PRESET_NAMES[self as usize]
    }

    /// Reads the VRM 1.0 names and those of VRM 0.x.
    pub fn parse(name: &str) -> Option<Self> {
        const VRM0_NAMES: [(&str, ExpressionPreset); 10] = [
            ("joy", ExpressionPreset::Happy),
            ("sorrow", ExpressionPreset::Sad),
            ("fun", ExpressionPreset::Relaxed),
            ("blinkl", ExpressionPreset::BlinkLeft),
            ("blinkr", ExpressionPreset::BlinkRight),
            ("a", ExpressionPreset::Aa),
            ("i", ExpressionPreset::Ih),
            ("u", ExpressionPreset::Ou),
            ("e", ExpressionPreset::Ee),
            ("o", ExpressionPreset::Oh),
        ];
        let clean = lower_letters_and_digits(name);
        let mut known_names = Self::ALL.iter().chain(&VRM0_NAMES);
        known_names
            .find(|(known, _)| known.eq_ignore_ascii_case(&clean))
            .map(|&(_, preset)| preset)
    }
}

#[derive(Clone, Debug)]
pub struct MorphBind {
    pub mesh_path: String,
    pub morph_name: String,
    pub morph_index: Option<u32>,
    pub weight_scale: f32,
}

impl Default for MorphBind {
    fn default() -> Self {
        Self {
            mesh_path: String::new(),
            morph_name: String::new(),
            morph_index: None,
            weight_scale: 1.0,
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct Expression {
    pub preset: Option<ExpressionPreset>,
    pub custom_name: String,
    pub is_binary: bool,
    pub morph_binds: Vec<MorphBind>,
}

#[derive(Clone, Debug)]
pub struct Socket {
    pub name: String,
    pub parent_bone: Option<BoneId>,
    pub joint_name: String,
    pub joint_index: Option<u32>,
    pub local_offset: Vec3,
    pub local_rotation: Quat,
    pub local_scale: Vec3,
}

impl Default for Socket {
    fn default() -> Self {
        Self {
            name: String::new(),
            parent_bone: None,
            joint_name: String::new(),
            joint_index: None,
            local_offset: Vec3::ZERO,
            local_rotation: Quat::IDENTITY,
            local_scale: Vec3::splat(1.0),
        }
    }
}

#[derive(Clone, Debug)]
pub struct BoneMapping {
    pub joint_index: Option<u32>,
    pub joint_name: String,
    pub bind_model_rotation: Quat,
    pub t_pose_model_rotation: Quat,
}

impl Default for BoneMapping {
    fn default() -> Self {
        Self {
            joint_index: None,
            joint_name: String::new(),
            bind_model_rotation: Quat::IDENTITY,
            t_pose_model_rotation: Quat::IDENTITY,
        }
    }
}

impl BoneMapping {
    pub fn is_mapped(&self) -> bool {
        self.joint_index.is_some()
    }

    pub fn to_joint(skeleton: &Skeleton, bind_model: &[Mat4], joint: usize) -> Self {
        let rotation = extract_rotation(&bind_model[joint]);
        Self {
            joint_index: Some(joint as u32),
            joint_name: skeleton.joints[joint].name.clone(),
            bind_model_rotation: rotation,
            t_pose_model_rotation: rotation,
        }
    }
}

/// A capsule on a bone, in the space of the bone's joint, that stands for the body and its clothes around it.
/// It may be thicker at one end, like a skirt.
#[derive(Clone, Debug)]
pub struct BodyShape {
    pub bone: BoneId,
    pub start_m: Vec3,
    pub end_m: Vec3,
    pub start_radius_m: f32,
    pub end_radius_m: f32,
    /// The ends bulge only a little, so that a wide skirt does not reach far past its hem.
    pub flat_ends: bool,
}

#[derive(Clone, Debug)]
pub struct Avatar {
    pub logical_path: String,
    pub skeleton_path: String,
    pub reference_hips_height_m: f32,
    pub total_height_m: f32,
    pub turned_to_engine_forward: bool,
    pub bones: [BoneMapping; BONE_COUNT],
    pub sockets: Vec<Socket>,
    pub expressions: Vec<Expression>,
    pub spring_bones: SpringBoneSet,
    pub body_shapes: Vec<BodyShape>,
}

impl Default for Avatar {
    fn default() -> Self {
        Self {
            logical_path: String::new(),
            skeleton_path: String::new(),
            reference_hips_height_m: 0.94,
            total_height_m: 1.72,
            turned_to_engine_forward: false,
            bones: std::array::from_fn(|_| BoneMapping::default()),
            sockets: Vec::new(),
            expressions: Vec::new(),
            spring_bones: SpringBoneSet::default(),
            body_shapes: Vec::new(),
        }
    }
}

impl Avatar {
    /// Maps the bones whose joints have a common rig's names.
    pub fn from_joint_names(skeleton: &Skeleton) -> Self {
        let mut avatar = Self {
            skeleton_path: skeleton.logical_path.clone(),
            ..Self::default()
        };
        if skeleton.joints.is_empty() {
            return avatar;
        }
        let bind_model = skeleton.bind_model_matrices();
        map_bones_by_name(skeleton, &bind_model, &mut avatar);
        avatar.measure_heights(&bind_model);
        avatar.calibrate_t_pose(&bind_model);
        avatar.add_default_sockets();
        avatar
    }

    pub fn bone(&self, bone: BoneId) -> &BoneMapping {
        &self.bones[bone as usize]
    }

    pub fn joint_index(&self, bone: BoneId) -> Option<u32> {
        self.bone(bone).joint_index
    }

    pub fn mapped_bone_count(&self) -> u32 {
        self.bones.iter().filter(|bone| bone.is_mapped()).count() as u32
    }

    pub fn missing_required_bones(&self) -> Vec<String> {
        let missing = REQUIRED_BONES
            .iter()
            .filter(|&&bone| !self.bone(bone).is_mapped());
        missing.map(|bone| bone.vrm_name().to_owned()).collect()
    }

    pub fn bone_of_joint(&self, joint: u32) -> Option<BoneId> {
        let found = self
            .bones
            .iter()
            .position(|bone| bone.joint_index == Some(joint));
        found.map(|index| BoneId::ALL[index].1)
    }

    pub fn socket(&self, name: &str) -> Option<&Socket> {
        self.sockets.iter().find(|socket| socket.name == name)
    }

    /// Whether a bone names a joint that no skeleton has given an index yet.
    pub fn has_unresolved_joint(&self) -> bool {
        self.bones
            .iter()
            .any(|bone| !bone.joint_name.is_empty() && !bone.is_mapped())
    }

    pub fn expression(&self, preset: ExpressionPreset) -> Option<&Expression> {
        self.expressions
            .iter()
            .find(|expression| expression.preset == Some(preset))
    }

    /// Turns `parent` so that the way to `child` points along `ideal`; returns the turn so far.
    fn calibrate_segment(
        &mut self,
        bind_model: &[Mat4],
        (parent, child): (BoneId, BoneId),
        ideal: Vec3,
        parent_swing: Quat,
    ) -> Quat {
        let place = |bone| {
            Some(
                bind_model
                    .get(self.joint_index(bone)? as usize)?
                    .w_axis
                    .truncate(),
            )
        };
        let (Some(parent_place), Some(child_place)) = (place(parent), place(child)) else {
            return parent_swing;
        };
        let mapping = &mut self.bones[parent as usize];
        let raw_segment = child_place - parent_place;
        let segment_length = raw_segment.length();
        if segment_length <= 1e-4 {
            mapping.t_pose_model_rotation =
                (parent_swing * mapping.bind_model_rotation).normalize();
            return parent_swing;
        }
        let direction = (parent_swing * (raw_segment / segment_length)).normalize();
        let cos_angle = direction.dot(ideal).clamp(-1.0, 1.0);
        let mut total_swing = parent_swing;
        if cos_angle < (4.0_f32 * 0.017_453_292).cos() {
            total_swing = (shortest_arc_rotation(direction, ideal) * parent_swing).normalize();
        }
        mapping.t_pose_model_rotation = (total_swing * mapping.bind_model_rotation).normalize();
        total_swing
    }

    /// The rotations that the bones would have if arms and legs stood in the T pose.
    pub fn calibrate_t_pose(&mut self, bind_model: &[Mat4]) {
        use BoneId as B;
        let arms = [
            (
                [B::LeftUpperArm, B::LeftLowerArm, B::LeftHand],
                B::LeftThumbMetacarpal,
                B::LeftLittleDistal,
                Vec3::NEG_X,
            ),
            (
                [B::RightUpperArm, B::RightLowerArm, B::RightHand],
                B::RightThumbMetacarpal,
                B::RightLittleDistal,
                Vec3::X,
            ),
        ];
        for ([upper, lower, hand], first_finger, last_finger, axis) in arms {
            let upper_swing =
                self.calibrate_segment(bind_model, (upper, lower), axis, Quat::IDENTITY);
            let lower_swing = self.calibrate_segment(bind_model, (lower, hand), axis, upper_swing);
            for index in
                std::iter::once(hand as usize).chain(first_finger as usize..=last_finger as usize)
            {
                let mapping = &mut self.bones[index];
                if mapping.is_mapped() {
                    mapping.t_pose_model_rotation =
                        (lower_swing * mapping.bind_model_rotation).normalize();
                }
            }
        }
        for [upper, lower, foot] in [
            [B::LeftUpperLeg, B::LeftLowerLeg, B::LeftFoot],
            [B::RightUpperLeg, B::RightLowerLeg, B::RightFoot],
        ] {
            let thigh_swing =
                self.calibrate_segment(bind_model, (upper, lower), Vec3::NEG_Y, Quat::IDENTITY);
            self.calibrate_segment(bind_model, (lower, foot), Vec3::NEG_Y, thigh_swing);
        }
    }

    /// The hips and total heights, from the lowest foot joint up. A missing bone leaves its height as it was.
    pub fn measure_heights(&mut self, bind_model: &[Mat4]) {
        const HEAD_JOINT_TO_CROWN_M: f32 = 0.18;
        let height_m = |bone: BoneId| {
            self.joint_index(bone)
                .map(|joint| bind_model[joint as usize].w_axis.y)
        };
        let mut ground_y = 0.0_f32;
        for foot in [
            BoneId::LeftToes,
            BoneId::RightToes,
            BoneId::LeftFoot,
            BoneId::RightFoot,
        ] {
            ground_y = min(ground_y, height_m(foot).unwrap_or(0.0));
        }
        let hips_y = height_m(BoneId::Hips);
        let head_y = height_m(BoneId::Head);
        if let Some(hips_y) = hips_y {
            self.reference_hips_height_m = max(0.15, hips_y - ground_y);
        }
        if let Some(head_y) = head_y {
            self.total_height_m = max(
                self.reference_hips_height_m + 0.3,
                head_y + HEAD_JOINT_TO_CROWN_M - ground_y,
            );
        }
    }

    pub fn add_default_sockets(&mut self) {
        let sockets = [
            (
                "RightHandSocket",
                BoneId::RightHand,
                Some(BoneId::RightLowerArm),
                Vec3::new(0.06, 0.0, -0.02),
            ),
            (
                "LeftHandSocket",
                BoneId::LeftHand,
                Some(BoneId::LeftLowerArm),
                Vec3::new(-0.06, 0.0, -0.02),
            ),
            (
                "BackSocket",
                BoneId::Chest,
                Some(BoneId::Spine),
                Vec3::new(0.0, 0.12, 0.14),
            ),
            (
                "HeadSocket",
                BoneId::Head,
                Some(BoneId::Neck),
                Vec3::new(0.0, 0.12, 0.0),
            ),
            ("PelvisSocket", BoneId::Hips, None, Vec3::ZERO),
        ];
        for (name, primary, fallback, offset) in sockets {
            if self.socket(name).is_some() {
                continue;
            }
            let Some(bone) = [Some(primary), fallback]
                .into_iter()
                .flatten()
                .find(|&bone| self.bone(bone).is_mapped())
            else {
                continue;
            };
            let mapping = self.bone(bone);
            let inverse_t_pose = mapping.t_pose_model_rotation.inverse().normalize();
            let socket = Socket {
                name: name.to_owned(),
                parent_bone: Some(bone),
                joint_name: mapping.joint_name.clone(),
                joint_index: mapping.joint_index,
                local_offset: inverse_t_pose * offset,
                local_rotation: inverse_t_pose,
                ..Socket::default()
            };
            self.sockets.push(socket);
        }
    }

    /// Finds the joints by their names in this skeleton. A bone whose name the skeleton lacks keeps the index that the
    /// file gave.
    pub fn resolve_joints(&mut self, skeleton: &Skeleton) {
        self.spring_bones.resolve_joints(skeleton);
        let inside = |index: &u32| (*index as usize) < skeleton.joints.len();
        for bone in &mut self.bones {
            let named = if bone.joint_name.is_empty() {
                None
            } else {
                skeleton.find_joint(&bone.joint_name)
            };
            bone.joint_index = named.or(bone.joint_index).filter(inside);
            if let (Some(joint), true) = (bone.joint_index, bone.joint_name.is_empty()) {
                bone.joint_name
                    .clone_from(&skeleton.joints[joint as usize].name);
            }
        }
        for socket in &mut self.sockets {
            socket.joint_index = skeleton.resolve_joint(&socket.joint_name, socket.joint_index);
            if socket.joint_index.is_none()
                && let Some(joint) = socket
                    .parent_bone
                    .and_then(|bone| self.bones[bone as usize].joint_index)
            {
                socket.joint_index = Some(joint);
                socket
                    .joint_name
                    .clone_from(&skeleton.joints[joint as usize].name);
            }
        }
    }
}
