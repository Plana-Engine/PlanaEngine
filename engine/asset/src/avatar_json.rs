//! An avatar's JSON file (`<hash>.avatar.json`).

use crate::humanoid::{
    Avatar, BONE_COUNT, BodyShape, BoneId, BoneMapping, Expression, ExpressionPreset, MorphBind,
    Socket,
};
use crate::skeleton::Skeleton;
use crate::spring_bones::SpringBoneSet;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3, Vec4, max, safe_normalize_quat};
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::NamedEnum;

const SCHEMA_VERSION: u32 = 1;

pub(crate) fn vec3_json(value: Vec3) -> Json {
    value.to_array().as_slice().into()
}

fn quat_json(value: Quat) -> Json {
    [value.w, value.x, value.y, value.z].as_slice().into()
}

fn read_quat(reader: &JsonObjectReader, key: &str) -> Result<Option<Quat>> {
    let wxyz: Option<Vec4> = reader.get_nullable(key)?;
    Ok(wxyz.map(
        |Vec4 {
             x: w,
             y: x,
             z: y,
             w: z,
         }| safe_normalize_quat(Quat { w, x, y, z }),
    ))
}

/// The file says -1 for none.
pub(crate) fn joint_index_json(index: Option<u32>) -> Json {
    index.map_or(-1, i64::from).into()
}

pub(crate) fn read_joint_index(reader: &JsonObjectReader, key: &str) -> Result<Option<u32>> {
    let index: Option<i32> = reader.get(key)?;
    Ok(index.and_then(|index| u32::try_from(index).ok()))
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
        let mut avatar = read_object(&root, "avatar", Self::read)?;
        if let Some(skeleton) = skeleton {
            avatar.resolve_joints(skeleton);
        }
        avatar.add_default_sockets();
        Ok(avatar)
    }

    fn read(avatar: &JsonObjectReader) -> Result<Self> {
        if avatar.get_or("SchemaVersion", SCHEMA_VERSION)? != SCHEMA_VERSION {
            let message = format_args!("must be {SCHEMA_VERSION}");
            return Err(avatar.error("SchemaVersion", message));
        }
        let empty = Self::default();
        let skeleton_path = avatar.get_or_default("SkeletonPath")?;
        let hips_height_m = avatar.get_or("ReferenceHipsHeightM", empty.reference_hips_height_m)?;
        let total_height_m = avatar.get_or("TotalHeightM", empty.total_height_m)?;
        Ok(Self {
            skeleton_path,
            reference_hips_height_m: max(0.10, hips_height_m),
            total_height_m: max(0.20, total_height_m),
            turned_to_engine_forward: avatar
                .get_or("TurnedToEngineForward", empty.turned_to_engine_forward)?,
            bones: avatar.object("Bones", read_bones)?.unwrap_or(empty.bones),
            sockets: avatar.array("Sockets", read_socket)?,
            expressions: avatar.array("Expressions", read_expression)?,
            body_shapes: avatar.array("BodyShapes", read_body_shape)?,
            spring_bones: avatar
                .object("SpringBones", SpringBoneSet::read)?
                .unwrap_or_default(),
            logical_path: empty.logical_path,
        })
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

fn read_bones(bones: &JsonObjectReader) -> Result<[BoneMapping; BONE_COUNT]> {
    let mut mappings = std::array::from_fn(|_| BoneMapping::default());
    for key in bones.keys() {
        let Some(bone) = BoneId::parse(key) else {
            return Err(bones.error(key, "is not a humanoid bone name"));
        };
        let mapping = &mut mappings[bone as usize];
        if bones.find(key).is_some_and(Json::is_string) {
            mapping.joint_name = bones.required(key)?;
        } else if let Some(read) = bones.object(key, read_bone_mapping)? {
            *mapping = read;
        }
    }
    Ok(mappings)
}

fn read_bone_mapping(bone: &JsonObjectReader) -> Result<BoneMapping> {
    let joint_index = read_joint_index(bone, "JointIndex")?;
    let joint_name = bone.get_or_default("JointName")?;
    let bind_model_rotation = read_quat(bone, "BindModelRotation")?.unwrap_or(Quat::IDENTITY);
    Ok(BoneMapping {
        joint_index,
        joint_name,
        bind_model_rotation,
        t_pose_model_rotation: read_quat(bone, "TPoseModelRotation")?
            .unwrap_or(bind_model_rotation),
    })
}

/// None for an empty name; another name that no bone has is a fault.
fn read_bone_name(reader: &JsonObjectReader, key: &str) -> Result<Option<BoneId>> {
    let name: String = reader.get_or_default(key)?;
    match BoneId::parse(&name) {
        None if !name.is_empty() => Err(reader.error(key, "is not a humanoid bone name")),
        bone => Ok(bone),
    }
}

fn read_socket(socket: &JsonObjectReader) -> Result<Socket> {
    let plain = Socket::default();
    Ok(Socket {
        name: socket.required("Name")?,
        parent_bone: read_bone_name(socket, "ParentBone")?,
        joint_name: socket.get_or_default("JointName")?,
        joint_index: read_joint_index(socket, "JointIndex")?,
        local_offset: socket.get_or("LocalOffset", plain.local_offset)?,
        local_rotation: read_quat(socket, "LocalRotation")?.unwrap_or(plain.local_rotation),
        local_scale: socket.get_or("LocalScale", plain.local_scale)?,
    })
}

fn read_expression(expression: &JsonObjectReader) -> Result<Expression> {
    let custom_name: String = expression.get_or_default("Preset")?;
    Ok(Expression {
        preset: ExpressionPreset::parse(&custom_name),
        custom_name,
        is_binary: expression.get_or_default("IsBinary")?,
        morph_binds: expression.array("MorphBinds", |bind| {
            Ok(MorphBind {
                mesh_path: bind.get_or_default("Mesh")?,
                morph_name: bind.get_or_default("MorphName")?,
                morph_index: read_joint_index(bind, "MorphIndex")?,
                weight_scale: bind.get_or("WeightScale", 1.0)?,
            })
        })?,
    })
}

fn read_body_shape(shape: &JsonObjectReader) -> Result<BodyShape> {
    Ok(BodyShape {
        bone: read_bone_name(shape, "Bone")?.ok_or_else(|| shape.error("Bone", "is required"))?,
        start_m: shape.get_or_default("StartM")?,
        end_m: shape.get_or_default("EndM")?,
        start_radius_m: shape.get_or_default("StartRadiusM")?,
        end_radius_m: shape.get_or_default("EndRadiusM")?,
        flat_ends: shape.get_or_default("FlatEnds")?,
    })
}
