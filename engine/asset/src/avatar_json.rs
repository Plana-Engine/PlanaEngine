//! An avatar's JSON file (`<hash>.avatar.json`).

use crate::humanoid::{
    Avatar, BodyShape, BoneId, BoneMapping, Expression, ExpressionPreset, MorphBind, Socket,
};
use crate::skeleton::Skeleton;
use crate::spring_bones::SpringBoneSet;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3, Vec4, max, safe_normalize_quat};
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::NamedEnum;

const SCHEMA_VERSION: u32 = 1;

pub(crate) fn vec3_json(value: Vec3) -> Json {
    value.to_array().as_slice().into()
}

fn quat_json(value: Quat) -> Json {
    [value.w, value.x, value.y, value.z].as_slice().into()
}

fn read_quat(reader: &mut JsonObjectReader, key: &str, out: &mut Quat) {
    if let Some(Vec4 {
        x: w,
        y: x,
        z: y,
        w: z,
    }) = reader.read_optional(key)
    {
        *out = safe_normalize_quat(Quat { w, x, y, z });
    }
}

/// The file says -1 for none.
pub(crate) fn joint_index_json(index: Option<u32>) -> Json {
    index.map_or(-1, i64::from).into()
}

pub(crate) fn read_joint_index(reader: &mut JsonObjectReader, key: &str) -> Option<u32> {
    let mut index = -1_i32;
    reader.read(key, &mut index);
    u32::try_from(index).ok()
}

impl Avatar {
    pub fn to_json_text(&self) -> String {
        let mut root = json_object! {
            "SchemaVersion": SCHEMA_VERSION,
            "SkeletonPath": &self.skeleton_path,
            "ReferenceHipsHeightM": self.reference_hips_height_m,
            "TotalHeightM": self.total_height_m,
            "TurnedToEngineForward": self.turned_to_engine_forward,
            "Bones": bones_json(&self.bones),
            "Sockets": Json::Array(self.sockets.iter().map(socket_json).collect()),
            "Expressions": Json::Array(self.expressions.iter().map(expression_json).collect()),
        };
        if !self.spring_bones.springs.is_empty() {
            root.set("SpringBones", self.spring_bones.to_json());
        }
        if !self.body_shapes.is_empty() {
            root.set(
                "BodyShapes",
                Json::Array(self.body_shapes.iter().map(body_shape_json).collect()),
            );
        }
        root.to_canonical_text()
    }

    /// With a skeleton, finds the joints that the file names in it.
    pub fn from_json_text(text: &[u8], skeleton: Option<&Skeleton>) -> Result<Self> {
        let root = Json::parse(text).context("avatar")?;
        let mut reader = JsonObjectReader::new(&root, "avatar");
        let mut avatar = Self::default();
        let mut version = SCHEMA_VERSION;
        reader.read("SchemaVersion", &mut version);
        if version != SCHEMA_VERSION {
            reader.fail("SchemaVersion", format_args!("must be {SCHEMA_VERSION}"));
        }
        reader.read("SkeletonPath", &mut avatar.skeleton_path);
        reader.read("ReferenceHipsHeightM", &mut avatar.reference_hips_height_m);
        reader.read("TotalHeightM", &mut avatar.total_height_m);
        reader.read(
            "TurnedToEngineForward",
            &mut avatar.turned_to_engine_forward,
        );
        avatar.reference_hips_height_m = max(0.10, avatar.reference_hips_height_m);
        avatar.total_height_m = max(0.20, avatar.total_height_m);
        reader.read_object("Bones", |bones| read_bones(bones, &mut avatar.bones));
        reader.read_array("Sockets", |socket| avatar.sockets.push(read_socket(socket)));
        reader.read_array("Expressions", |expression| {
            avatar.expressions.push(read_expression(expression));
        });
        reader.read_array("BodyShapes", |shape| {
            avatar.body_shapes.extend(read_body_shape(shape));
        });
        reader.read_object("SpringBones", |springs| {
            avatar.spring_bones = SpringBoneSet::read(springs);
        });
        reader.finish()?;
        if let Some(skeleton) = skeleton {
            avatar.resolve_joints(skeleton);
        }
        avatar.add_default_sockets();
        Ok(avatar)
    }
}

fn bones_json(bones: &[BoneMapping]) -> Json {
    let mut out = Json::object();
    for (&(_, bone), mapping) in BoneId::ALL.iter().zip(bones) {
        if mapping.is_mapped() || !mapping.joint_name.is_empty() {
            let entry = json_object! {
                "JointIndex": joint_index_json(mapping.joint_index),
                "JointName": &mapping.joint_name,
                "BindModelRotation": quat_json(mapping.bind_model_rotation),
                "TPoseModelRotation": quat_json(mapping.t_pose_model_rotation),
            };
            out.set(bone.vrm_name(), entry);
        }
    }
    out
}

fn socket_json(socket: &Socket) -> Json {
    let mut json = json_object! {
        "Name": &socket.name,
        "JointName": &socket.joint_name,
        "JointIndex": joint_index_json(socket.joint_index),
        "LocalOffset": vec3_json(socket.local_offset),
        "LocalRotation": quat_json(socket.local_rotation),
        "LocalScale": vec3_json(socket.local_scale),
    };
    if let Some(bone) = socket.parent_bone {
        json.set("ParentBone", bone.vrm_name());
    }
    json
}

fn expression_json(expression: &Expression) -> Json {
    let bind_json = |bind: &MorphBind| {
        json_object! {
            "Mesh": &bind.mesh_path,
            "MorphName": &bind.morph_name,
            "MorphIndex": joint_index_json(bind.morph_index),
            "WeightScale": bind.weight_scale,
        }
    };
    let preset = expression.preset.map(ExpressionPreset::vrm_name);
    json_object! {
        "Preset": preset.unwrap_or(&expression.custom_name),
        "IsBinary": expression.is_binary,
        "MorphBinds": Json::Array(expression.morph_binds.iter().map(bind_json).collect()),
    }
}

fn body_shape_json(shape: &BodyShape) -> Json {
    json_object! {
        "Bone": shape.bone.vrm_name(),
        "StartM": vec3_json(shape.start_m),
        "EndM": vec3_json(shape.end_m),
        "StartRadiusM": shape.start_radius_m,
        "EndRadiusM": shape.end_radius_m,
        "FlatEnds": shape.flat_ends,
    }
}

fn read_bones(reader: &mut JsonObjectReader, bones: &mut [BoneMapping]) {
    for key in reader.keys() {
        let Some(bone) = BoneId::parse(key) else {
            reader.fail(key, "is not a humanoid bone name");
            return;
        };
        let mapping = &mut bones[bone as usize];
        if reader.find(key).is_some_and(Json::is_string) {
            reader.read(key, &mut mapping.joint_name);
            continue;
        }
        reader.read_object(key, |entry| {
            mapping.joint_index = read_joint_index(entry, "JointIndex");
            entry.read("JointName", &mut mapping.joint_name);
            read_quat(entry, "BindModelRotation", &mut mapping.bind_model_rotation);
            mapping.t_pose_model_rotation = mapping.bind_model_rotation;
            read_quat(
                entry,
                "TPoseModelRotation",
                &mut mapping.t_pose_model_rotation,
            );
        });
    }
}

/// None for an empty name; another name that no bone has is a fault.
fn read_bone_name(reader: &mut JsonObjectReader, key: &str) -> Option<BoneId> {
    let mut name = String::new();
    reader.read(key, &mut name);
    let bone = BoneId::parse(&name);
    if bone.is_none() && !name.is_empty() {
        reader.fail(key, "is not a humanoid bone name");
    }
    bone
}

fn read_socket(reader: &mut JsonObjectReader) -> Socket {
    let mut socket = Socket::default();
    reader.read_required("Name", &mut socket.name);
    socket.parent_bone = read_bone_name(reader, "ParentBone");
    reader.read("JointName", &mut socket.joint_name);
    socket.joint_index = read_joint_index(reader, "JointIndex");
    reader.read("LocalOffset", &mut socket.local_offset);
    read_quat(reader, "LocalRotation", &mut socket.local_rotation);
    reader.read("LocalScale", &mut socket.local_scale);
    socket
}

fn read_expression(reader: &mut JsonObjectReader) -> Expression {
    let mut expression = Expression::default();
    reader.read("Preset", &mut expression.custom_name);
    expression.preset = ExpressionPreset::parse(&expression.custom_name);
    reader.read("IsBinary", &mut expression.is_binary);
    reader.read_array("MorphBinds", |bind| {
        let mut parsed = MorphBind::default();
        bind.read("Mesh", &mut parsed.mesh_path);
        bind.read("MorphName", &mut parsed.morph_name);
        parsed.morph_index = read_joint_index(bind, "MorphIndex");
        bind.read("WeightScale", &mut parsed.weight_scale);
        expression.morph_binds.push(parsed);
    });
    expression
}

fn read_body_shape(reader: &mut JsonObjectReader) -> Option<BodyShape> {
    let bone = read_bone_name(reader, "Bone");
    if bone.is_none() {
        reader.fail("Bone", "is required");
    }
    let mut shape = BodyShape {
        bone: bone?,
        start_m: Vec3::ZERO,
        end_m: Vec3::ZERO,
        start_radius_m: 0.0,
        end_radius_m: 0.0,
        flat_ends: false,
    };
    reader.read("StartM", &mut shape.start_m);
    reader.read("EndM", &mut shape.end_m);
    reader.read("StartRadiusM", &mut shape.start_radius_m);
    reader.read("EndRadiusM", &mut shape.end_radius_m);
    reader.read("FlatEnds", &mut shape.flat_ends);
    Some(shape)
}
