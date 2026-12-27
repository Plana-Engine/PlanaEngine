//! The standard humanoid bones and the avatar that maps a skeleton to them.

use std::sync::LazyLock;

use crate::format::named_enum;
use crate::rig_names::map_bones_by_name;
use crate::skeleton::Skeleton;
use crate::spring_bones::SpringBoneSet;
use bytemuck::NoUninit;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat4, Quat, Vec3, extract_rotation, max, min, shortest_arc_rotation};

named_enum!(BoneId {
    Hips = 0, Spine = 1, Chest = 2, UpperChest = 3, Neck = 4, Head = 5, LeftEye = 6, RightEye = 7, Jaw = 8,
    LeftUpperLeg = 9, LeftLowerLeg = 10, LeftFoot = 11, LeftToes = 12,
    RightUpperLeg = 13, RightLowerLeg = 14, RightFoot = 15, RightToes = 16,
    LeftShoulder = 17, LeftUpperArm = 18, LeftLowerArm = 19, LeftHand = 20,
    RightShoulder = 21, RightUpperArm = 22, RightLowerArm = 23, RightHand = 24,
    LeftThumbMetacarpal = 25, LeftThumbProximal = 26, LeftThumbDistal = 27,
    LeftIndexProximal = 28, LeftIndexIntermediate = 29, LeftIndexDistal = 30,
    LeftMiddleProximal = 31, LeftMiddleIntermediate = 32, LeftMiddleDistal = 33,
    LeftRingProximal = 34, LeftRingIntermediate = 35, LeftRingDistal = 36,
    LeftLittleProximal = 37, LeftLittleIntermediate = 38, LeftLittleDistal = 39,
    RightThumbMetacarpal = 40, RightThumbProximal = 41, RightThumbDistal = 42,
    RightIndexProximal = 43, RightIndexIntermediate = 44, RightIndexDistal = 45,
    RightMiddleProximal = 46, RightMiddleIntermediate = 47, RightMiddleDistal = 48,
    RightRingProximal = 49, RightRingIntermediate = 50, RightRingDistal = 51,
    RightLittleProximal = 52, RightLittleIntermediate = 53, RightLittleDistal = 54,
});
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

named_enum!(ExpressionPreset {
    Neutral = 0, Happy = 1, Angry = 2, Sad = 3, Relaxed = 4, Surprised = 5, Blink = 6, BlinkLeft = 7, BlinkRight = 8,
    Aa = 9, Ih = 10, Ou = 11, Ee = 12, Oh = 13, LookUp = 14, LookDown = 15, LookLeft = 16, LookRight = 17,
});

/// VRM writes its names in camel case ("leftUpperArm").
fn camel_case(pascal_case: &str) -> String {
    pascal_case[..1].to_ascii_lowercase() + &pascal_case[1..]
}
static BONE_NAMES: LazyLock<Vec<String>> =
    LazyLock::new(|| BoneId::NAMES.iter().map(|name| camel_case(name)).collect());
static PRESET_NAMES: LazyLock<Vec<String>> = LazyLock::new(|| {
    ExpressionPreset::NAMES
        .iter()
        .map(|name| camel_case(name))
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
        let found = Self::NAMES
            .iter()
            .position(|known| known.eq_ignore_ascii_case(&clean));
        match clean.as_str() {
            "leftthumbintermediate" => Some(Self::LeftThumbProximal),
            "rightthumbintermediate" => Some(Self::RightThumbProximal),
            _ => found.map(|index| Self::ALL[index]),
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
        let found = Self::NAMES
            .iter()
            .position(|known| known.eq_ignore_ascii_case(&clean));
        found.map(|index| Self::ALL[index]).or_else(|| {
            VRM0_NAMES
                .iter()
                .find(|(known, _)| *known == clean)
                .map(|&(_, preset)| preset)
        })
    }
}

#[derive(Clone, Debug)]
pub struct MorphBind {
    pub mesh_path: String,
    pub morph_name: String,
    pub morph_index: i32,
    pub weight_scale: f32,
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
    pub name: &'static str,
    pub parent_bone: BoneId,
    pub joint_name: String,
    pub joint_index: i32,
    pub local_offset: Vec3,
    pub local_rotation: Quat,
}

#[derive(Clone, Debug)]
pub struct BoneMapping {
    pub joint_index: i32,
    pub joint_name: String,
    pub bind_model_rotation: Quat,
    pub t_pose_model_rotation: Quat,
}

impl Default for BoneMapping {
    fn default() -> Self {
        Self {
            joint_index: -1,
            joint_name: String::new(),
            bind_model_rotation: Quat::IDENTITY,
            t_pose_model_rotation: Quat::IDENTITY,
        }
    }
}

impl BoneMapping {
    pub fn is_mapped(&self) -> bool {
        self.joint_index >= 0
    }

    pub fn to_joint(skeleton: &Skeleton, bind_model: &[Mat4], joint: usize) -> Self {
        let rotation = extract_rotation(&bind_model[joint]);
        Self {
            joint_index: joint as i32,
            joint_name: skeleton.joints[joint].name.clone(),
            bind_model_rotation: rotation,
            t_pose_model_rotation: rotation,
        }
    }
}

/// A capsule on a bone, in the space of the bone's joint, that stands for the body and its clothes around it.
#[derive(Clone, Debug)]
pub struct BodyShape {
    pub bone: BoneId,
    pub start_m: Vec3,
    pub end_m: Vec3,
    pub start_radius_m: f32,
    pub end_radius_m: f32,
    pub flat_ends: bool,
}

#[derive(Clone)]
pub struct Avatar {
    pub skeleton_path: String,
    pub reference_hips_height_m: f32,
    pub total_height_m: f32,
    pub turned_to_engine_forward: bool,
    pub bones: Vec<BoneMapping>,
    pub sockets: Vec<Socket>,
    pub expressions: Vec<Expression>,
    pub spring_bones: SpringBoneSet,
    pub body_shapes: Vec<BodyShape>,
}

impl Default for Avatar {
    fn default() -> Self {
        Self {
            skeleton_path: String::new(),
            reference_hips_height_m: 0.94,
            total_height_m: 1.72,
            turned_to_engine_forward: false,
            bones: vec![BoneMapping::default(); BONE_COUNT],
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

    /// -1 for a bone without a joint.
    pub fn joint_index(&self, bone: BoneId) -> i32 {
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
            .position(|bone| bone.joint_index >= 0 && bone.joint_index as u32 == joint);
        found.map(|index| BoneId::ALL[index])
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
        let parent_joint = self.joint_index(parent);
        let child_joint = self.joint_index(child);
        if parent_joint < 0
            || child_joint < 0
            || parent_joint as usize >= bind_model.len()
            || child_joint as usize >= bind_model.len()
        {
            return parent_swing;
        }
        let mapping = &mut self.bones[parent as usize];
        let raw_segment = bind_model[child_joint as usize].0[3].xyz()
            - bind_model[parent_joint as usize].0[3].xyz();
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
                -Vec3::RIGHT,
            ),
            (
                [B::RightUpperArm, B::RightLowerArm, B::RightHand],
                B::RightThumbMetacarpal,
                B::RightLittleDistal,
                Vec3::RIGHT,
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
                self.calibrate_segment(bind_model, (upper, lower), -Vec3::UP, Quat::IDENTITY);
            self.calibrate_segment(bind_model, (lower, foot), -Vec3::UP, thigh_swing);
        }
    }

    /// The hips and total heights, from the lowest foot joint up. A missing bone leaves its height as it was.
    pub fn measure_heights(&mut self, bind_model: &[Mat4]) {
        const HEAD_JOINT_TO_CROWN_M: f32 = 0.18;
        let height_m = |bone: BoneId| {
            let joint = self.joint_index(bone);
            (joint >= 0).then(|| bind_model[joint as usize].0[3].y)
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
            if self.sockets.iter().any(|socket| socket.name == name) {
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
                name,
                parent_bone: bone,
                joint_name: mapping.joint_name.clone(),
                joint_index: mapping.joint_index,
                local_offset: inverse_t_pose * offset,
                local_rotation: inverse_t_pose,
            };
            self.sockets.push(socket);
        }
    }

    fn bones_json(&self) -> Json {
        let mut bones = Json::object();
        for (&bone, mapping) in BoneId::ALL.iter().zip(&self.bones) {
            if !mapping.is_mapped() && mapping.joint_name.is_empty() {
                continue;
            }
            let entry = json_object! {
                "joint_index": mapping.joint_index,
                "joint_name": &mapping.joint_name,
                "bind_model_rotation": quat_json(mapping.bind_model_rotation),
                "tpose_model_rotation": quat_json(mapping.t_pose_model_rotation),
            };
            bones.set(bone.vrm_name(), entry);
        }
        bones
    }

    fn expressions_json(&self) -> Json {
        let bind_json = |bind: &MorphBind| {
            json_object! {
                "mesh": &bind.mesh_path,
                "morph_name": &bind.morph_name,
                "morph_index": bind.morph_index,
                "weight_scale": bind.weight_scale,
            }
        };
        let expression_json = |expression: &Expression| {
            let preset = expression
                .preset
                .map_or(expression.custom_name.clone(), |preset| {
                    preset.vrm_name().to_owned()
                });
            json_object! {
                "preset": preset,
                "is_binary": expression.is_binary,
                "morph_binds": Json::Array(expression.morph_binds.iter().map(bind_json).collect()),
            }
        };
        Json::Array(self.expressions.iter().map(expression_json).collect())
    }

    pub fn to_json_text(&self) -> String {
        let socket_json = |socket: &Socket| {
            json_object! {
                "name": socket.name,
                "joint_name": &socket.joint_name,
                "joint_index": socket.joint_index,
                "local_offset": vec3_json(socket.local_offset),
                "local_rotation": quat_json(socket.local_rotation),
                "local_scale": vec3_json(Vec3::splat(1.0)),
                "parent_bone": socket.parent_bone.vrm_name(),
            }
        };
        let shape_json = |shape: &BodyShape| {
            json_object! {
                "bone": shape.bone.vrm_name(),
                "start_m": vec3_json(shape.start_m),
                "end_m": vec3_json(shape.end_m),
                "start_radius_m": shape.start_radius_m,
                "end_radius_m": shape.end_radius_m,
                "flat_ends": shape.flat_ends,
            }
        };
        let mut root = json_object! {
            "schema_version": 1,
            "skeleton_path": &self.skeleton_path,
            "reference_hips_height_m": self.reference_hips_height_m,
            "total_height_m": self.total_height_m,
            "turned_to_engine_forward": self.turned_to_engine_forward,
            "bones": self.bones_json(),
            "sockets": Json::Array(self.sockets.iter().map(socket_json).collect()),
            "expressions": self.expressions_json(),
        };
        if !self.spring_bones.springs.is_empty() {
            root.set("spring_bones", self.spring_bones.to_json());
        }
        if !self.body_shapes.is_empty() {
            root.set(
                "body_shapes",
                Json::Array(self.body_shapes.iter().map(shape_json).collect()),
            );
        }
        root.to_canonical_text()
    }
}

pub fn vec3_json(value: Vec3) -> Json {
    value.to_array().as_slice().into()
}

fn quat_json(value: Quat) -> Json {
    [value.w, value.x, value.y, value.z].as_slice().into()
}
