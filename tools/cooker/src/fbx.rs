//! Turns an FBX file into a binary glTF file in memory, so that both formats cook the same way. Joints rest in the bind
//! pose of their skin and have unit scale; textures are embedded.

use std::path::{Path, PathBuf};

use crate::files::{self, path_text};
use crate::glb_writer::GlbWriter;
use crate::ufbx::{self, BlendChannel, Element, Matrix, Mesh, Scene, TextureFile, Transform};
use crate::{fbx_animations, fbx_materials, fbx_meshes};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::{bail, json_object};

/// The scene's nodes as glTF nodes. ufbx node N is glTF node N - 1: the scene's root node is left out.
pub struct FbxNodes<'a> {
    pub scene: &'a Scene,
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
    mesh.blend_deformers
        .objects()
        .flat_map(|deformer| deformer.channels.objects())
        .filter(|channel| channel.target_shape().is_some())
        .map(|channel| FbxMorph {
            channel,
            name: channel.name(),
        })
        .collect()
}

fn load_scene(file: &Path) -> Result<Scene> {
    let bytes = files::read_file(file)?;
    match Scene::load(&bytes) {
        Ok(scene) => Ok(scene),
        Err(fault) => bail!("'{}' is not a readable FBX file: {fault}", path_text(file)),
    }
}

fn scale_of(matrix: &Matrix) -> f64 {
    let volume = matrix.determinant().abs();
    if volume > 1e-18 { volume.cbrt() } else { 1.0 }
}

fn without_scale(mut matrix: Matrix, scale: f64) -> Matrix {
    for axis in &mut matrix.columns[..3] {
        axis.x /= scale;
        axis.y /= scale;
        axis.z /= scale;
    }
    matrix
}

/// The bind pose, by node: from the skins, or, in a file of motion alone, from its bind pose object.
fn place_bound_joints<'a>(scene: &'a Scene, is_joint: &mut [bool]) -> Vec<Option<&'a Matrix>> {
    let mut bind_world: Vec<Option<&Matrix>> = vec![None; is_joint.len()];
    for cluster in scene.skin_clusters().objects() {
        if let Some(bone) = cluster.bone_node() {
            let id = bone.id() as usize;
            bind_world[id] = bind_world[id].or(Some(&cluster.bind_to_world));
            is_joint[id] = true;
        }
    }
    if !scene.skin_clusters().is_empty() {
        return bind_world;
    }
    for pose in scene.poses().objects() {
        if pose.is_bind_pose {
            for bone in pose.bone_poses.iter() {
                bind_world[bone.bone_node().id() as usize] = Some(&bone.bone_to_world);
            }
        }
    }
    bind_world
}

impl<'a> FbxNodes<'a> {
    fn new(scene: &'a Scene) -> Self {
        let nodes = scene.nodes();
        let count = nodes.len();
        let mut is_joint = vec![false; count];
        let bind_world = place_bound_joints(scene, &mut is_joint);
        for node in nodes.objects() {
            if node.has_bone() || (scene.mesh_count() == 0 && !node.is_root) {
                is_joint[node.id() as usize] = true;
            }
        }
        // Everything above a joint is a joint too: motion on it moves the character.
        for index in (0..count).rev() {
            if let Some(parent) = nodes.object(index).parent()
                && is_joint[index]
                && !parent.is_root
            {
                is_joint[parent.id() as usize] = true;
            }
        }
        let mut out = Self {
            scene,
            rest_world: vec![Matrix::default(); count],
            rest_scale: vec![1.0; count],
            rest_local: vec![Transform::IDENTITY; count],
            is_joint,
            joints: Vec::new(),
            joint_of_node: vec![0; count],
        };
        // ufbx lists parents before their children.
        for node in nodes.objects() {
            let id = node.id() as usize;
            let parent = node.parent().map(|parent| parent.id() as usize);
            out.rest_world[id] = match (bind_world[id], parent) {
                (Some(bind), _) if out.is_joint[id] => *bind,
                (_, Some(parent)) => out.rest_world[parent].multiply(&node.node_to_parent),
                (_, None) => node.node_to_parent,
            };
            out.rest_scale[id] = scale_of(&out.rest_world[id]);
            if let Some(parent) = parent {
                let to_parent =
                    without_scale(out.rest_world[parent], out.rest_scale[parent]).inverse();
                let world = without_scale(out.rest_world[id], out.rest_scale[id]);
                out.rest_local[id] = to_parent.multiply(&world).to_transform();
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
    for node in nodes.scene.nodes().objects() {
        let Some(parent) = node.parent() else {
            continue;
        };
        let rest = &nodes.rest_local[node.id() as usize];
        let mut out = json_object! {
            "name": node.name(),
            "translation": rest.translation.to_array().to_vec(),
            "rotation": rest.rotation.to_array().to_vec(),
            "scale": rest.scale.to_array().to_vec(),
        };
        if !node.children.is_empty() {
            out.set(
                "children",
                node.children
                    .objects()
                    .map(|child| child.id() - 1)
                    .collect::<Vec<_>>(),
            );
        }
        glb.append("nodes", out);
        if parent.is_root {
            roots.push(node.id() - 1);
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
        let inverse = without_scale(nodes.rest_world[at], nodes.rest_scale[at]).inverse();
        for (column, axis) in inverse.columns.iter().enumerate() {
            let last = if column == 3 { 1.0 } else { 0.0 };
            inverse_binds.extend([axis.x as f32, axis.y as f32, axis.z as f32, last]);
        }
    }
    let accessor = glb.add_floats("MAT4", nodes.joints.len(), &inverse_binds);
    glb.append(
        "skins",
        json_object! { "joints": joints, "inverseBindMatrices": accessor },
    );
}

pub fn convert_to_glb(file: &Path) -> Result<Vec<u8>> {
    let scene = load_scene(file)?;
    if scene.nodes().len() < 2 {
        bail!("'{}' is empty", path_text(file));
    }
    let nodes = FbxNodes::new(&scene);
    let mut glb = GlbWriter::default();
    write_nodes(&nodes, &mut glb);
    fbx_materials::write_materials(&scene, file, &mut glb);
    fbx_meshes::write_meshes(&nodes, &mut glb);
    fbx_animations::write_animations(&nodes, file, &mut glb);
    Ok(glb.finish())
}

/// The image file, when it is on this disk.
pub fn find_texture_file(texture: &TextureFile, fbx_file: &Path) -> Option<PathBuf> {
    let folder = fbx_file.parent().unwrap_or(Path::new(""));
    let embedded_folder = Path::new(fbx_file.file_name().unwrap_or_default()).with_extension("fbm");
    for named in [&texture.relative_filename, &texture.absolute_filename] {
        let named = ufbx::text(named).replace('\\', "/");
        if named.is_empty() {
            continue;
        }
        let name = named.rsplit('/').next().unwrap_or_default();
        for candidate in [
            folder.join(&named),
            folder.join(name),
            folder.join("textures").join(name),
            folder.join(&embedded_folder).join(name),
        ] {
            if candidate.is_file() {
                return Some(files::normalized(&candidate));
            }
        }
    }
    None
}

#[derive(Debug, Default)]
pub struct FbxTextureFiles {
    pub found: Vec<PathBuf>,
    pub missing: Vec<String>,
}

/// The image files the FBX names and does not embed. Copied into textures/ beside the FBX, they are found again there.
pub fn list_texture_files(file: &Path) -> Result<FbxTextureFiles> {
    let scene = load_scene(file)?;
    let mut files = FbxTextureFiles::default();
    for texture in scene.texture_files() {
        if !texture.embedded().is_empty() {
            continue;
        }
        match find_texture_file(texture, file) {
            None => files.missing.push(ufbx::text(&texture.filename)),
            Some(found) if !files.found.contains(&found) => files.found.push(found),
            Some(_) => {}
        }
    }
    Ok(files)
}
