//! Turns an FBX file into a binary glTF file in memory, so that both formats cook the same way. Joints rest in the bind
//! pose of their skin and have unit scale; textures are embedded.

use std::path::{Path, PathBuf};

use ufbx::{
    BlendChannel, Matrix, Mesh, Node, Quat, Real, SceneRoot, TextureFile, Transform, Vec3,
    matrix_determinant, matrix_invert, matrix_mul, matrix_to_transform,
};

use crate::glb_writer::GlbWriter;
use crate::{fbx_animations, fbx_materials, fbx_meshes};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::names::file_name;
use plana_core::{bail, json_object};
use plana_platform::disk::{normalize, path_text, read_file};

const IDENTITY: Transform = Transform {
    translation: Vec3 {
        x: 0.0,
        y: 0.0,
        z: 0.0,
    },
    rotation: Quat {
        x: 0.0,
        y: 0.0,
        z: 0.0,
        w: 1.0,
    },
    scale: Vec3 {
        x: 1.0,
        y: 1.0,
        z: 1.0,
    },
};

/// The scene's nodes as glTF nodes. ufbx node N is glTF node N - 1: the scene's root node is left out.
pub struct FbxNodes<'a> {
    pub scene: &'a SceneRoot,
    /// Rest pose in the world, by ufbx node: a joint's bind pose, any other node's own transform.
    pub rest_world: Vec<Matrix>,
    /// What `rest_world` scales by. The glTF nodes have unit scale; the scale goes into vertices and joint offsets.
    pub rest_scale: Vec<f64>,
    /// Rest pose under the parent, as the glTF nodes have it.
    pub rest_local: Vec<Transform>,
    pub is_joint: Vec<bool>,
    /// The nodes of the one glTF skin, by joint index, and back.
    pub joints: Vec<u32>,
    pub joint_of_node: Vec<u32>,
}

pub struct FbxMorph<'a> {
    pub channel: &'a BlendChannel,
    pub name: String,
}

pub fn list_morphs(mesh: &Mesh) -> Vec<FbxMorph<'_>> {
    (&mesh.blend_deformers)
        .into_iter()
        .flat_map(|deformer| &deformer.channels)
        .filter(|channel| channel.target_shape.is_some())
        .map(|channel| FbxMorph {
            channel,
            name: channel.element.name.to_string(),
        })
        .collect()
}

/// The node's place in the scene's list of nodes.
pub fn index_of(node: &Node) -> usize {
    node.element.typed_id as usize
}

pub fn scaled(value: Vec3, by: Real) -> Vec3 {
    Vec3 {
        x: value.x * by,
        y: value.y * by,
        z: value.z * by,
    }
}

pub fn vec3_array(value: Vec3) -> [Real; 3] {
    [value.x, value.y, value.z]
}

pub fn quat_array(value: Quat) -> [Real; 4] {
    [value.x, value.y, value.z, value.w]
}

/// Turns the file's axes and units into glTF's.
fn load_scene(file: &Path) -> Result<SceneRoot> {
    let options = ufbx::LoadOpts {
        target_axes: ufbx::CoordinateAxes::right_handed_y_up(),
        target_unit_meters: 1.0,
        space_conversion: ufbx::SpaceConversion::ModifyGeometry,
        geometry_transform_handling: ufbx::GeometryTransformHandling::ModifyGeometry,
        inherit_mode_handling: ufbx::InheritModeHandling::Compensate,
        use_blender_pbr_material: true,
        generate_missing_normals: true,
        normalize_normals: true,
        clean_skin_weights: true,
        ..ufbx::LoadOpts::default()
    };
    ufbx::load_memory(&read_file(file)?, options).or_else(|error| {
        let mut fault = [0; 512];
        let length = ufbx::format_error(&mut fault, &error);
        let fault = String::from_utf8_lossy(&fault[..length]);
        bail!("'{}' is not a readable FBX file: {fault}", path_text(file))
    })
}

fn scale_of(matrix: &Matrix) -> f64 {
    let volume = matrix_determinant(matrix).abs();
    if volume > 1e-18 { volume.cbrt() } else { 1.0 }
}

fn without_scale(matrix: &Matrix, scale: f64) -> Matrix {
    Matrix {
        m00: matrix.m00 / scale,
        m10: matrix.m10 / scale,
        m20: matrix.m20 / scale,
        m01: matrix.m01 / scale,
        m11: matrix.m11 / scale,
        m21: matrix.m21 / scale,
        m02: matrix.m02 / scale,
        m12: matrix.m12 / scale,
        m22: matrix.m22 / scale,
        ..*matrix
    }
}

/// The bind pose, by node: from the skins, or, in a file of motion alone, from its bind pose object.
fn place_bound_joints<'a>(scene: &'a SceneRoot, is_joint: &mut [bool]) -> Vec<Option<&'a Matrix>> {
    let mut bind_world: Vec<Option<&Matrix>> = vec![None; is_joint.len()];
    for cluster in &scene.skin_clusters {
        if let Some(bone) = &cluster.bone_node {
            let id = index_of(bone);
            bind_world[id] = bind_world[id].or(Some(&cluster.bind_to_world));
            is_joint[id] = true;
        }
    }
    if !scene.skin_clusters.is_empty() {
        return bind_world;
    }
    for pose in &scene.poses {
        if pose.is_bind_pose {
            for bone in &pose.bone_poses {
                bind_world[index_of(&bone.bone_node)] = Some(&bone.bone_to_world);
            }
        }
    }
    bind_world
}

impl<'a> FbxNodes<'a> {
    fn new(scene: &'a SceneRoot) -> Self {
        let nodes = &scene.nodes;
        let count = nodes.len();
        let mut is_joint = vec![false; count];
        let bind_world = place_bound_joints(scene, &mut is_joint);
        for node in nodes {
            if node.bone.is_some() || (scene.meshes.is_empty() && !node.is_root) {
                is_joint[index_of(node)] = true;
            }
        }
        // Everything above a joint is a joint too: motion on it moves the character.
        for index in (0..count).rev() {
            if let Some(parent) = &nodes[index].parent
                && is_joint[index]
                && !parent.is_root
            {
                is_joint[index_of(parent)] = true;
            }
        }
        let mut out = Self {
            scene,
            rest_world: vec![Matrix::default(); count],
            rest_scale: vec![1.0; count],
            rest_local: vec![IDENTITY; count],
            is_joint,
            joints: Vec::new(),
            joint_of_node: vec![0; count],
        };
        // ufbx lists parents before their children.
        for node in nodes {
            let id = index_of(node);
            let parent = node.parent.as_deref().map(index_of);
            out.rest_world[id] = match (bind_world[id], parent) {
                (Some(bind), _) if out.is_joint[id] => *bind,
                (_, Some(parent)) => matrix_mul(&out.rest_world[parent], &node.node_to_parent),
                (_, None) => node.node_to_parent,
            };
            out.rest_scale[id] = scale_of(&out.rest_world[id]);
            if let Some(parent) = parent {
                let to_parent = matrix_invert(&without_scale(
                    &out.rest_world[parent],
                    out.rest_scale[parent],
                ));
                let world = without_scale(&out.rest_world[id], out.rest_scale[id]);
                out.rest_local[id] = matrix_to_transform(&matrix_mul(&to_parent, &world));
            }
            if out.is_joint[id] {
                out.joint_of_node[id] = out.joints.len() as u32;
                out.joints.push(id as u32);
            }
        }
        out
    }
}

fn write_nodes(nodes: &FbxNodes, glb: &mut GlbWriter) {
    let mut roots = Json::array();
    for node in &nodes.scene.nodes {
        let Some(parent) = &node.parent else {
            continue;
        };
        let rest = &nodes.rest_local[index_of(node)];
        let mut out = json_object! {
            "name": &*node.element.name,
            "translation": vec3_array(rest.translation).to_vec(),
            "rotation": quat_array(rest.rotation).to_vec(),
            "scale": vec3_array(rest.scale).to_vec(),
        };
        if !node.children.is_empty() {
            out.set(
                "children",
                (&node.children)
                    .into_iter()
                    .map(|child| child.element.typed_id - 1)
                    .collect::<Vec<_>>(),
            );
        }
        glb.append("nodes", out);
        if parent.is_root {
            roots.push(node.element.typed_id - 1);
        }
    }
    glb.append("scenes", json_object! { "nodes": roots });
    glb.root.set("scene", 0);
    if nodes.joints.is_empty() {
        return;
    }

    let mut joints = Json::array();
    let mut inverse_binds = Vec::with_capacity(nodes.joints.len() * 16);
    for &joint in &nodes.joints {
        joints.push(joint - 1);
        let at = joint as usize;
        let m = matrix_invert(&without_scale(&nodes.rest_world[at], nodes.rest_scale[at]));
        inverse_binds.extend([m.m00 as f32, m.m10 as f32, m.m20 as f32, 0.0]);
        inverse_binds.extend([m.m01 as f32, m.m11 as f32, m.m21 as f32, 0.0]);
        inverse_binds.extend([m.m02 as f32, m.m12 as f32, m.m22 as f32, 0.0]);
        inverse_binds.extend([m.m03 as f32, m.m13 as f32, m.m23 as f32, 1.0]);
    }
    let accessor = glb.add_floats("MAT4", nodes.joints.len(), &inverse_binds);
    glb.append(
        "skins",
        json_object! { "joints": joints, "inverseBindMatrices": accessor },
    );
}

/// With the image files that it read, or would have read if they were there.
pub fn convert_to_glb(file: &Path) -> Result<(Vec<u8>, Vec<PathBuf>)> {
    let scene = load_scene(file)?;
    if scene.nodes.len() < 2 {
        bail!("'{}' is empty", path_text(file));
    }
    let is_root = |bone: &ufbx::Ref<Node>| bone.is_root;
    if scene
        .skin_clusters
        .iter()
        .any(|cluster| cluster.bone_node.as_ref().is_some_and(is_root))
    {
        bail!("'{}' has a skin that follows no bone", path_text(file));
    }
    let nodes = FbxNodes::new(&scene);
    let mut glb = GlbWriter::default();
    write_nodes(&nodes, &mut glb);
    fbx_materials::write_materials(&scene, file, &mut glb);
    fbx_meshes::write_meshes(&nodes, &mut glb);
    fbx_animations::write_animations(&nodes, file, &mut glb);
    Ok((glb.finish(), list_places_of_textures(&scene, file)))
}

/// Where the image file may be on this disk, the first one that is there counts.
fn places_of_texture(texture: &TextureFile, fbx_file: &Path) -> Vec<PathBuf> {
    let folder = fbx_file.parent().unwrap_or(Path::new(""));
    let embedded_folder = Path::new(fbx_file.file_name().unwrap_or_default()).with_extension("fbm");
    let mut places = Vec::new();
    for named in [&texture.relative_filename, &texture.absolute_filename] {
        let named = named.replace('\\', "/");
        if named.is_empty() {
            continue;
        }
        let name = file_name(&named);
        places.extend([
            normalize(&folder.join(&named)),
            normalize(&folder.join(name)),
            normalize(&folder.join("textures").join(name)),
            normalize(&folder.join(&embedded_folder).join(name)),
        ]);
    }
    places
}

pub fn find_texture_file(texture: &TextureFile, fbx_file: &Path) -> Option<PathBuf> {
    let mut places = places_of_texture(texture, fbx_file).into_iter();
    places.find(|place| place.is_file())
}

/// An image that comes to one of these places changes what the FBX shows.
fn list_places_of_textures(scene: &SceneRoot, file: &Path) -> Vec<PathBuf> {
    let not_embedded = (&scene.texture_files)
        .into_iter()
        .filter(|texture| texture.content.is_empty());
    let mut looked_at = Vec::new();
    for texture in not_embedded {
        for place in places_of_texture(texture, file) {
            let is_there = place.is_file();
            looked_at.push(place);
            if is_there {
                break;
            }
        }
    }
    looked_at
}

#[derive(Debug, Default)]
pub struct FbxTextureFiles {
    pub found: Vec<PathBuf>,
    pub missing: Vec<String>,
}

/// The image files the FBX names and does not embed. Copied into textures/ beside the FBX, they are found again there.
pub fn list_texture_files(file: &Path) -> Result<FbxTextureFiles> {
    Ok(find_texture_files(&load_scene(file)?, file))
}

fn find_texture_files(scene: &SceneRoot, file: &Path) -> FbxTextureFiles {
    let mut files = FbxTextureFiles::default();
    for texture in &scene.texture_files {
        if !texture.content.is_empty() {
            continue;
        }
        match find_texture_file(texture, file) {
            None => files.missing.push(texture.filename.to_string()),
            Some(found) if !files.found.contains(&found) => files.found.push(found),
            Some(_) => {}
        }
    }
    files
}
