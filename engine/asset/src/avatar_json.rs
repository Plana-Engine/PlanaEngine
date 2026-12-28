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
use plana_core::math::{Quat, Vec3, Vec4, normalize_or_identity};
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
         }| normalize_or_identity(Quat { w, x, y, z }),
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
            "schema_version": SCHEMA_VERSION,
            "skeleton_path": &self.skeleton_path,
            "reference_hips_height_m": self.reference_hips_height_m,
            "total_height_m": self.total_height_m,
            "turned_to_engine_forward": self.turned_to_engine_forward,
            "bones": bones_json(&self.bones),
            "sockets": Json::Array(self.sockets.iter().map(socket_json).collect()),
            "expressions": Json::Array(self.expressions.iter().map(expression_json).collect()),
        };
        if !self.spring_bones.springs.is_empty() {
            root.set("spring_bones", self.spring_bones.to_json());
        }
        if !self.body_shapes.is_empty() {
            root.set(
                "body_shapes",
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
        if avatar.get_or("schema_version", SCHEMA_VERSION)? != SCHEMA_VERSION {
            let message = format_args!("must be {SCHEMA_VERSION}");
            return Err(avatar.error("schema_version", message));
        }
        let empty = Self::default();
        let skeleton_path = avatar.get_or_default("skeleton_path")?;
        let hips_height_m =
            avatar.get_or("reference_hips_height_m", empty.reference_hips_height_m)?;
        let total_height_m = avatar.get_or("total_height_m", empty.total_height_m)?;
        Ok(Self {
            skeleton_path,
            reference_hips_height_m: hips_height_m.max(0.10),
            total_height_m: total_height_m.max(0.20),
            turned_to_engine_forward: avatar
                .get_or("turned_to_engine_forward", empty.turned_to_engine_forward)?,
            bones: avatar.object("bones", read_bones)?.unwrap_or(empty.bones),
            sockets: avatar.array("sockets", read_socket)?,
            expressions: avatar.array("expressions", read_expression)?,
            body_shapes: avatar.array("body_shapes", read_body_shape)?,
            spring_bones: avatar
                .object("spring_bones", SpringBoneSet::read)?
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
                "joint_index": joint_index_json(mapping.joint_index),
                "joint_name": &mapping.joint_name,
                "bind_model_rotation": quat_json(mapping.bind_model_rotation),
                "t_pose_model_rotation": quat_json(mapping.t_pose_model_rotation),
            };
            out.set(bone.vrm_name(), entry);
        }
    }
    out
}

fn socket_json(socket: &Socket) -> Json {
    let mut json = json_object! {
        "name": &socket.name,
        "joint_name": &socket.joint_name,
        "joint_index": joint_index_json(socket.joint_index),
        "local_offset": vec3_json(socket.local_offset),
        "local_rotation": quat_json(socket.local_rotation),
        "local_scale": vec3_json(socket.local_scale),
    };
    if let Some(bone) = socket.parent_bone {
        json.set("parent_bone", bone.vrm_name());
    }
    json
}

fn expression_json(expression: &Expression) -> Json {
    let bind_json = |bind: &MorphBind| {
        json_object! {
            "mesh": &bind.mesh_path,
            "morph_name": &bind.morph_name,
            "morph_index": joint_index_json(bind.morph_index),
            "weight_scale": bind.weight_scale,
        }
    };
    let preset = expression.preset.map(ExpressionPreset::vrm_name);
    json_object! {
        "preset": preset.unwrap_or(&expression.custom_name),
        "is_binary": expression.is_binary,
        "morph_binds": Json::Array(expression.morph_binds.iter().map(bind_json).collect()),
    }
}

fn body_shape_json(shape: &BodyShape) -> Json {
    json_object! {
        "bone": shape.bone.vrm_name(),
        "start_m": vec3_json(shape.start_m),
        "end_m": vec3_json(shape.end_m),
        "start_radius_m": shape.start_radius_m,
        "end_radius_m": shape.end_radius_m,
        "flat_ends": shape.flat_ends,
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
    let joint_index = read_joint_index(bone, "joint_index")?;
    let joint_name = bone.get_or_default("joint_name")?;
    let bind_model_rotation = read_quat(bone, "bind_model_rotation")?.unwrap_or(Quat::IDENTITY);
    Ok(BoneMapping {
        joint_index,
        joint_name,
        bind_model_rotation,
        t_pose_model_rotation: read_quat(bone, "t_pose_model_rotation")?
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
        name: socket.required("name")?,
        parent_bone: read_bone_name(socket, "parent_bone")?,
        joint_name: socket.get_or_default("joint_name")?,
        joint_index: read_joint_index(socket, "joint_index")?,
        local_offset: socket.get_or("local_offset", plain.local_offset)?,
        local_rotation: read_quat(socket, "local_rotation")?.unwrap_or(plain.local_rotation),
        local_scale: socket.get_or("local_scale", plain.local_scale)?,
    })
}

fn read_expression(expression: &JsonObjectReader) -> Result<Expression> {
    let custom_name: String = expression.get_or_default("preset")?;
    Ok(Expression {
        preset: ExpressionPreset::parse(&custom_name),
        custom_name,
        is_binary: expression.get_or_default("is_binary")?,
        morph_binds: expression.array("morph_binds", |bind| {
            Ok(MorphBind {
                mesh_path: bind.get_or_default("mesh")?,
                morph_name: bind.get_or_default("morph_name")?,
                morph_index: read_joint_index(bind, "morph_index")?,
                weight_scale: bind.get_or("weight_scale", 1.0)?,
            })
        })?,
    })
}

fn read_body_shape(shape: &JsonObjectReader) -> Result<BodyShape> {
    Ok(BodyShape {
        bone: read_bone_name(shape, "bone")?.ok_or_else(|| shape.error("bone", "is required"))?,
        start_m: shape.get_or_default("start_m")?,
        end_m: shape.get_or_default("end_m")?,
        start_radius_m: shape.get_or_default("start_radius_m")?,
        end_radius_m: shape.get_or_default("end_radius_m")?,
        flat_ends: shape.get_or_default("flat_ends")?,
    })
}
