//! Cooks one model file: its materials and textures, meshes, skeleton, avatar and animations, and its manifest entry.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use crate::body_shapes::{BodyPoint, measure_body_shapes};
use crate::files::{
    self, cooked_file_name, has_content_root, manifest_asset_entry, manifest_path_in, path_text,
    update_manifest, write_cooked_file, write_file_atomic,
};
use crate::format::{AssetKind, Cooked};
use crate::gltf::{Gltf, Node, uri_file};
use crate::gltf_materials::{CookedGltfMaterial, TextureRequests};
use crate::humanoid::Avatar;
use crate::mmd_rig::build_mmd_rig;
use crate::sidecar::{CookSidecar, parse_cook_sidecar};
use crate::skeleton::{
    Joint, NodeTree, Skeleton, build_joint_order, build_node_tree, cook_skeleton_data,
};
use crate::spring_bones::{build_spring_bones, extract_spring_bones};
use crate::vrm::{
    AvatarInput, CookedGltfMesh, VrmMetadata, build_avatar, extract_raw_gltf_json,
    extract_vrm_metadata, humanoid_faces_negative_z,
};
use crate::{axes, fbx};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat4, Quat, Vec3};
use plana_core::uuid::Uuid;

#[derive(Clone, Debug)]
pub struct GltfCookOptions {
    pub generate_lods: bool,
    pub generate_mipmaps: bool,
    pub force: bool,
    pub compress_textures: bool,
    pub key: String,
}

impl Default for GltfCookOptions {
    fn default() -> Self {
        Self {
            generate_lods: true,
            generate_mipmaps: true,
            force: false,
            compress_textures: false,
            key: String::new(),
        }
    }
}

pub struct Artifact {
    pub key: String,
    pub cooked_path: String,
    pub kind: AssetKind,
    pub skipped_up_to_date: bool,
}

pub struct ModelNode {
    pub name: String,
    pub mesh: String,
    /// Empty for a mesh that its node's own transform draws.
    pub skeleton: String,
    pub local_to_model: Mat4,
}

#[derive(Default)]
pub struct Model {
    pub nodes: Vec<ModelNode>,
    pub skeleton: String,
    pub avatar: String,
    pub animations: Vec<String>,
}

pub struct HumanoidSummary {
    pub model: String,
    pub mapped_bones: u32,
    pub missing_required_bones: Vec<String>,
}

#[derive(Default)]
pub struct GltfCookSummary {
    pub meshes: u32,
    pub textures: u32,
    pub materials: u32,
    pub skeletons: u32,
    pub animations: u32,
    pub skipped_up_to_date: u32,
    pub artifacts: Vec<Artifact>,
    pub model: Model,
    pub humanoid: Option<HumanoidSummary>,
    pub manifest_path: String,
    /// The files read besides the model itself.
    pub companion_files: Vec<String>,
}

pub struct WrittenCook {
    pub hash: Uuid,
    pub skipped_up_to_date: bool,
}

/// A glTF skin on the model's one skeleton.
pub struct SkinBinding {
    /// The skeleton joint of each entry of the skin's joints list.
    pub skeleton_joints: Vec<u16>,
    /// Per skeleton joint: from the skin's own vertex space to the model space that the skeleton's inverse bind
    /// matrices start from. Empty when the vertices are already there.
    pub joint_to_model: Vec<Mat4>,
}

/// One cook. The stages run in the order of `run` and share the state; the first failure stops it.
pub struct GltfCookJob<'a> {
    pub gltf: &'a Gltf,
    pub json: &'a Json,
    pub vrm: VrmMetadata,
    pub model_path: &'a Path,
    pub directory: &'a Path,
    pub output: &'a Path,
    pub options: &'a GltfCookOptions,
    pub prefix: String,
    pub summary: GltfCookSummary,
    pub sidecar: CookSidecar,

    pub tree: NodeTree,
    pub node_names: Vec<String>,
    pub node_local: Vec<Mat4>,
    pub node_global: Vec<Mat4>,
    pub node_to_mesh: Vec<i32>,
    pub mesh_to_skin: Vec<Option<usize>>,
    pub turned_to_engine_forward: bool,
    pub axis_turn: Mat4,
    pub joint_nodes: Vec<usize>,
    pub node_to_joint: BTreeMap<usize, u32>,
    pub node_inverse_bind: BTreeMap<usize, Mat4>,
    pub skin_bindings: Vec<SkinBinding>,

    pub textures: TextureRequests,
    pub materials: Vec<CookedGltfMaterial>,
    pub default_material: String,
    pub meshes: Vec<CookedGltfMesh>,
    pub body_points: Vec<BodyPoint>,
    /// For each root joint, what stands above it: its non-joint ancestors and the turn to the engine's forward.
    pub root_ancestors: BTreeMap<usize, Mat4>,
    pub avatar: Option<Avatar>,

    /// This model's own manifest entries. The manifest is read only when they are written into it, so that what another
    /// cook wrote meanwhile stays.
    cooked_assets: Json,
}

pub fn decompose_trs(matrix: &Mat4) -> (Vec3, Quat, Vec3) {
    const TOO_SMALL: f32 = 1e-6;
    let translation = matrix.0[3].xyz();
    let columns = [matrix.0[0].xyz(), matrix.0[1].xyz(), matrix.0[2].xyz()];
    let mut scale = Vec3::new(
        columns[0].length(),
        columns[1].length(),
        columns[2].length(),
    );
    if scale.x <= TOO_SMALL || scale.y <= TOO_SMALL || scale.z <= TOO_SMALL {
        return (translation, Quat::IDENTITY, Vec3::splat(1.0));
    }
    let mut rotation = plana_core::math::Mat3([
        columns[0] / scale.x,
        columns[1] / scale.y,
        columns[2] / scale.z,
    ]);
    if rotation.determinant() < 0.0 {
        scale.x = -scale.x;
        rotation.0[0] = columns[0] / scale.x;
    }
    (translation, rotation.to_quat().normalize(), scale)
}

fn node_local_matrix(node: &Node) -> Mat4 {
    let raw = Quat::from_xyzw(node.transform.rotation_xyzw);
    let rotation = if raw.dot(raw) > 1e-8 {
        raw.normalize()
    } else {
        Quat::IDENTITY
    };
    Mat4::compose(
        node.transform.translation.into(),
        rotation,
        node.transform.scale.into(),
    )
}

fn is_invertible(matrix: &Mat4) -> bool {
    matrix.determinant().is_normal()
}

fn is_nearly_identity(matrix: &Mat4) -> bool {
    const TOLERANCE: f32 = 1e-4;
    let differences = matrix
        .to_columns()
        .into_iter()
        .zip(Mat4::IDENTITY.to_columns())
        .map(|(a, b)| (a - b).abs());
    differences
        .into_iter()
        .all(|difference| difference <= TOLERANCE)
}

/// Where a skin's vertices stand in the model while the skeleton rests, by the skin's topmost joint. It holds the unit
/// and offset the file stores the vertices in.
fn find_skin_placement(
    skeleton_joints: &[u16],
    inverse_binds: &[Mat4],
    joint_rest: &[Mat4],
) -> Mat4 {
    let placement_of =
        |index: usize| joint_rest[skeleton_joints[index] as usize] * inverse_binds[index];
    let topmost = (0..skeleton_joints.len())
        .filter(|&index| is_invertible(&placement_of(index)))
        .min_by_key(|&index| skeleton_joints[index]);
    topmost
        .map(placement_of)
        .filter(|placement| !is_nearly_identity(placement))
        .unwrap_or(Mat4::IDENTITY)
}

impl GltfCookJob<'_> {
    pub fn write_container(&self, cooked: &Cooked) -> Result<WrittenCook> {
        let skipped_up_to_date = write_cooked_file(self.output, cooked, self.options.force)
            .context("Failed writing cooked file")?;
        Ok(WrittenCook {
            hash: cooked.hash,
            skipped_up_to_date,
        })
    }

    pub fn record_artifact(&mut self, key: &str, kind: AssetKind, written: &WrittenCook) {
        self.summary.skipped_up_to_date += u32::from(written.skipped_up_to_date);
        self.summary.artifacts.push(Artifact {
            key: key.to_owned(),
            cooked_path: format!("cooked/{}", cooked_file_name(written.hash)),
            kind,
            skipped_up_to_date: written.skipped_up_to_date,
        });
        self.cooked_assets
            .set(key, manifest_asset_entry(written.hash, kind));
    }

    pub fn save(&mut self, key: &str, kind: AssetKind, cooked: &Cooked) -> Result<()> {
        let written = self.write_container(cooked)?;
        self.record_artifact(key, kind, &written);
        Ok(())
    }

    fn run(&mut self) -> Result<()> {
        self.load_sidecar()?;
        self.read_nodes()?;
        // glTF models face +Z; only humanoids found facing -Z (VRM 0.x, some Mixamo exports) already face the engine's
        // forward.
        self.turned_to_engine_forward = self.gltf.skins.is_empty()
            || !humanoid_faces_negative_z(
                &self.vrm,
                &self.sidecar.humanoid_bones,
                &self.node_names,
                &self.node_global,
            );
        if self.turned_to_engine_forward {
            self.axis_turn = axes::TURN_TO_ENGINE_FORWARD;
        }
        self.merge_skins()?;
        self.summary.manifest_path = path_text(&manifest_path_in(self.output));
        self.cook_materials()?;
        self.cook_meshes()?;
        self.cook_skeleton_and_avatar()?;
        self.cook_animations()?;
        self.build_model();
        self.write_manifest()
    }

    fn load_sidecar(&mut self) -> Result<()> {
        let Some(text) = files::read_sidecar_of(self.model_path)? else {
            return Ok(());
        };
        let sidecar = path_text(&files::sidecar_path_of(self.model_path));
        self.sidecar =
            parse_cook_sidecar(&text).context(format_args!("Invalid cook sidecar '{sidecar}'"))?;
        self.summary.companion_files.push(sidecar);
        Ok(())
    }

    fn read_nodes(&mut self) -> Result<()> {
        let gltf = self.gltf;
        let children: Vec<Vec<usize>> = gltf
            .nodes
            .iter()
            .map(|node| node.children.clone())
            .collect();
        self.node_to_mesh = vec![-1; gltf.nodes.len()];
        self.mesh_to_skin = vec![None; gltf.meshes.len()];
        for (index, node) in gltf.nodes.iter().enumerate() {
            self.node_names.push(if node.name.is_empty() {
                format!("node_{index}")
            } else {
                node.name.clone()
            });
            self.node_local.push(node_local_matrix(node));
            if let Some(mesh) = node.mesh.filter(|&mesh| mesh < gltf.meshes.len()) {
                self.node_to_mesh[index] = mesh as i32;
                if let Some(skin) = node.skin.filter(|&skin| skin < gltf.skins.len()) {
                    self.mesh_to_skin[mesh] = Some(skin);
                }
            }
        }
        self.tree = build_node_tree(&children).context(path_text(self.model_path))?;
        self.node_global = self.node_local.clone();
        for &node in &self.tree.parents_first {
            let parent = self.tree.parents[node];
            if parent >= 0 {
                self.node_global[node] = self.node_global[parent as usize] * self.node_local[node];
            }
        }
        Ok(())
    }

    fn merge_skins(&mut self) -> Result<()> {
        let skin_joints: Vec<Vec<usize>> = self
            .gltf
            .skins
            .iter()
            .map(|skin| skin.joints.clone())
            .collect();
        let order = build_joint_order(&self.tree, &skin_joints, &self.vrm.bone_nodes)
            .context(path_text(self.model_path))?;
        self.joint_nodes = order.joint_nodes;
        self.node_to_joint = order.joint_of_node;
        for joints in &skin_joints {
            self.skin_bindings.push(SkinBinding {
                skeleton_joints: joints
                    .iter()
                    .map(|node| self.node_to_joint[node] as u16)
                    .collect(),
                joint_to_model: Vec::new(),
            });
        }
        self.place_skins_in_model_space();
        // VRM humanoid bones and in-between nodes are in no skin.
        for &node in &self.joint_nodes {
            let (global, turn) = (&self.node_global, self.axis_turn);
            self.node_inverse_bind
                .entry(node)
                .or_insert_with(|| global[node].inverse() * turn);
        }
        Ok(())
    }

    /// One matrix per joint of the skin; identity when the file leaves them out, as glTF 2.0 section 3.7.3.1 says.
    fn read_inverse_binds(&self, skin: usize) -> Vec<Mat4> {
        let skin = &self.gltf.skins[skin];
        let mut inverse_binds = vec![Mat4::IDENTITY; skin.joints.len()];
        let accessor = skin
            .inverse_bind_matrices
            .and_then(|index| self.gltf.accessors.get(index));
        let is_usable = |matrices: &&crate::gltf::Accessor| {
            matrices.count == skin.joints.len() && Gltf::is_shaped::<16>(matrices)
        };
        if let Some(matrices) = accessor.filter(is_usable) {
            self.gltf.visit::<f32, 16>(matrices, |joint, matrix| {
                inverse_binds[joint] = Mat4::from_columns(&matrix)
            });
        }
        inverse_binds
    }

    /// The skeleton has one inverse bind matrix per joint, but every glTF skin brings its own, for vertices in its own
    /// unit and place. The skin with the most joints sets the skeleton's, moved to model space in metres; the vertices
    /// of every skin then move by the difference between its matrices and the skeleton's.
    fn place_skins_in_model_space(&mut self) {
        let joint_rest: Vec<Mat4> = self
            .joint_nodes
            .iter()
            .map(|&node| self.axis_turn * self.node_global[node])
            .collect();
        let mut largest_first: Vec<usize> = (0..self.gltf.skins.len()).collect();
        largest_first.sort_by_key(|&skin| std::cmp::Reverse(self.gltf.skins[skin].joints.len()));
        for skin in largest_first {
            let inverse_binds: Vec<Mat4> = self
                .read_inverse_binds(skin)
                .into_iter()
                .map(|inverse_bind| inverse_bind * self.axis_turn)
                .collect();
            let binding = &mut self.skin_bindings[skin];
            let from_placement =
                find_skin_placement(&binding.skeleton_joints, &inverse_binds, &joint_rest)
                    .inverse();
            let mut joint_to_model = vec![Mat4::IDENTITY; self.joint_nodes.len()];
            for (index, &node) in self.gltf.skins[skin].joints.iter().enumerate() {
                let kept = *self
                    .node_inverse_bind
                    .entry(node)
                    .or_insert_with(|| inverse_binds[index] * from_placement);
                if is_invertible(&kept) {
                    joint_to_model[binding.skeleton_joints[index] as usize] =
                        kept.inverse() * inverse_binds[index];
                }
            }
            if !joint_to_model.iter().all(is_nearly_identity) {
                binding.joint_to_model = joint_to_model;
            }
        }
    }

    fn make_joint(&self, node: usize) -> Joint {
        let mut bind_local = self.node_local[node];
        let mut parent_index = -1;
        if let Some(ancestors) = self.root_ancestors.get(&node) {
            bind_local = *ancestors * bind_local;
        } else {
            parent_index = self.node_to_joint[&(self.tree.parents[node] as usize)] as i32;
        }
        let (bind_translation, bind_rotation, bind_scale) = decompose_trs(&bind_local);
        Joint {
            name: self.node_names[node].clone(),
            parent_index,
            bind_translation,
            bind_rotation,
            bind_scale,
            inverse_bind_matrix: self.node_inverse_bind[&node],
        }
    }

    fn cook_skeleton(&mut self) -> Result<Skeleton> {
        for &node in &self.joint_nodes {
            let parent = self.tree.parents[node];
            if parent < 0 {
                self.root_ancestors.insert(node, self.axis_turn);
            } else if !self.node_to_joint.contains_key(&(parent as usize)) {
                self.root_ancestors
                    .insert(node, self.axis_turn * self.node_global[parent as usize]);
            }
        }
        let joints: Vec<Joint> = self
            .joint_nodes
            .iter()
            .map(|&node| self.make_joint(node))
            .collect();
        let root = joints
            .iter()
            .position(|joint| joint.parent_index < 0)
            .unwrap_or(joints.len());
        let first_key = format!("{}/skeleton_0", self.prefix);
        let mut skeleton = Skeleton {
            root_joint_index: root as u32,
            joints,
            // PMX conversions (scripts/content/convert_pmx_to_gltf.py) carry the MMD rig in the root extras.mmd.
            mmd_rig: build_mmd_rig(self.json, &self.node_to_joint)
                .context(path_text(self.model_path))?,
            logical_path: first_key.clone(),
        };
        let cooked = cook_skeleton_data(&skeleton, Uuid::from_name(&first_key))?;
        self.save(&first_key, AssetKind::Skeleton, &cooked)?;
        self.summary.skeletons += 1;

        // Every skin of the model names the one merged skeleton.
        let primary_key = format!("{}/skeleton", self.prefix);
        let entry = self.cooked_assets.get(&first_key).clone();
        self.cooked_assets.set(&primary_key, entry.clone());
        for skin in 0..self.gltf.skins.len() {
            self.cooked_assets
                .set(&format!("{}/skeleton_{skin}", self.prefix), entry.clone());
        }
        self.summary.model.skeleton.clone_from(&primary_key);
        skeleton.logical_path = primary_key;
        Ok(skeleton)
    }

    fn cook_avatar(&mut self, skeleton: &Skeleton) -> Result<()> {
        let input = AvatarInput {
            skeleton,
            meta: &self.vrm,
            node_to_joint: &self.node_to_joint,
            meshes: &self.meshes,
            node_to_mesh: &self.node_to_mesh,
            turned_to_engine_forward: self.turned_to_engine_forward,
            bone_overrides: &self.sidecar.humanoid_bones,
        };
        let mut avatar = build_avatar(&input).context(path_text(self.model_path))?;
        self.summary.humanoid = Some(HumanoidSummary {
            model: self.prefix.clone(),
            mapped_bones: avatar.mapped_bone_count(),
            missing_required_bones: avatar.missing_required_bones(),
        });
        // VRM 1.0 `VRMC_springBone` / VRM 0.x `secondaryAnimation` secondary physics.
        match extract_spring_bones(self.json) {
            Ok(raw) => {
                avatar.spring_bones = build_spring_bones(
                    &raw,
                    skeleton,
                    &self.node_to_joint,
                    self.turned_to_engine_forward,
                );
            }
            Err(error) => log::warn!("Spring bones skipped: {error}"),
        }
        avatar.body_shapes = measure_body_shapes(skeleton, &avatar, &self.body_points);
        if avatar.mapped_bone_count() == 0 && avatar.expressions.is_empty() {
            return Ok(());
        }
        let text = avatar.to_json_text();
        // Named by its content like every cooked file, so a changed avatar changes the manifest a running engine
        // watches.
        let file_name = format!("{}.avatar.json", Uuid::from_name(&text));
        write_file_atomic(&self.output.join(&file_name), text.as_bytes())
            .context("Failed writing cooked .avatar.json")?;
        let key = format!("{}/avatar", self.prefix);
        self.cooked_assets.set(&key, format!("cooked/{file_name}"));
        self.summary.model.avatar = key;
        self.avatar = Some(avatar);
        Ok(())
    }

    fn cook_skeleton_and_avatar(&mut self) -> Result<()> {
        if self.joint_nodes.is_empty() {
            if !self.sidecar.humanoid_bones.is_empty() {
                let model = path_text(self.model_path);
                bail!("the cook sidecar has humanoid_bones, but '{model}' has no skeleton");
            }
            return Ok(());
        }
        let skeleton = self.cook_skeleton()?;
        self.cook_avatar(&skeleton)
    }

    fn append_model_node(&mut self, index: usize) {
        let node = &self.gltf.nodes[index];
        let mesh = node
            .mesh
            .and_then(|mesh| self.meshes.get(mesh))
            .filter(|mesh| !mesh.logical_path.is_empty());
        let Some(mesh) = mesh else { return };
        let mut model_node = ModelNode {
            name: self.node_names[index].clone(),
            mesh: mesh.logical_path.clone(),
            skeleton: String::new(),
            local_to_model: Mat4::IDENTITY,
        };
        if node.skin.is_some() && !self.summary.model.skeleton.is_empty() {
            // Per glTF 2.0 §3.7.3.3, skinned mesh nodes ignore their own node transform.
            model_node.skeleton.clone_from(&self.summary.model.skeleton);
        } else {
            let global = self.node_global[index];
            let turned = || self.axis_turn * global * self.axis_turn;
            model_node.local_to_model = if self.turned_to_engine_forward {
                turned()
            } else {
                global
            };
        }
        self.summary.model.nodes.push(model_node);
    }

    fn build_model(&mut self) {
        let gltf = self.gltf;
        let mut remaining: Vec<usize> = if gltf.scenes.is_empty() {
            (0..gltf.nodes.len())
                .rev()
                .filter(|&node| self.tree.parents[node] < 0)
                .collect()
        } else {
            let scene = gltf.default_scene.unwrap_or(0).min(gltf.scenes.len() - 1);
            gltf.scenes[scene].iter().rev().copied().collect()
        };
        // Each node before its children, siblings in file order.
        while let Some(index) = remaining.pop() {
            let Some(node) = gltf.nodes.get(index) else {
                continue;
            };
            self.append_model_node(index);
            remaining.extend(node.children.iter().rev());
        }
    }

    fn model_entry(&self) -> Json {
        let model = &self.summary.model;
        let mut nodes = Json::array();
        for node in &model.nodes {
            let mut entry = json_object! {
                "name": node.name.as_str(),
                "mesh": node.mesh.as_str(),
                "matrix": node.local_to_model.to_columns().to_vec(),
            };
            if !node.skeleton.is_empty() {
                entry.set("skeleton", node.skeleton.as_str());
            }
            nodes.push(entry);
        }
        let mut entry = json_object! { "nodes": nodes };
        if !model.skeleton.is_empty() {
            entry.set("skeleton", model.skeleton.as_str());
        }
        if !model.avatar.is_empty() {
            entry.set("avatar", model.avatar.as_str());
        }
        if !model.animations.is_empty() {
            entry.set("animations", model.animations.clone());
        }
        entry
    }

    fn write_manifest(&mut self) -> Result<()> {
        if let [only] = self.summary.model.nodes.as_slice() {
            let entry = self.cooked_assets.get(&only.mesh).clone();
            if !entry.is_null() {
                self.cooked_assets.set(&self.prefix, entry);
            }
        }
        let model_entry = self.model_entry();
        update_manifest(self.output, |manifest| {
            erase_assets_of_model(manifest, &self.prefix);
            for (key, entry) in self.cooked_assets.members() {
                manifest.entry("assets").set(key, entry.clone());
            }
            manifest.entry("models").set(&self.prefix, model_entry);
        })
        .context("Failed writing asset_manifest.json")
    }
}

fn erase_assets_of_model(manifest: &mut Json, model_key: &str) {
    let model = manifest.get("models").get(model_key).clone();
    if model.is_null() {
        return;
    }
    let assets = manifest.entry("assets");
    assets.erase(model_key);
    let nodes = model
        .get("nodes")
        .elements()
        .iter()
        .flat_map(|node| [node.get("mesh"), node.get("skeleton")]);
    let own = [model.get("skeleton"), model.get("avatar")];
    for key in own
        .into_iter()
        .chain(nodes)
        .chain(model.get("animations").elements())
        .filter_map(Json::as_str)
    {
        assets.erase(key);
    }
}

fn list_buffers_and_images(json: &Json, directory: &Path) -> Vec<String> {
    let items = ["buffers", "images"]
        .into_iter()
        .flat_map(|list| json.get(list).elements());
    items
        .map(|item| item.str_or("uri", ""))
        .filter(|uri| !uri.is_empty() && !uri.starts_with("data:"))
        .map(|uri| path_text(&directory.join(uri_file(uri).unwrap_or_default())))
        .collect()
}

pub fn cook_gltf_file(
    input: &Path,
    output: &Path,
    options: &GltfCookOptions,
) -> Result<GltfCookSummary> {
    if !options.key.is_empty() && !has_content_root(&options.key) {
        files::check_content_root(&options.key)?;
    }
    if !input.exists() {
        return Err(Error::new(
            ErrorCode::NotFound,
            format!("Input glTF file does not exist: {}", path_text(input)),
        ));
    }
    // A folder that cannot be made shows when the first file is written.
    let _ = std::fs::create_dir_all(output);
    let is_fbx = files::lower_extension(input) == ".fbx";
    let bytes = if is_fbx {
        fbx::convert_to_glb(input)?
    } else {
        files::read_file(input)?
    };
    let parent = input
        .parent()
        .filter(|parent| !parent.as_os_str().is_empty());
    let directory = parent.map_or_else(|| PathBuf::from("."), Path::to_path_buf);
    let gltf = Gltf::parse(&bytes, &directory)?;
    let json = extract_raw_gltf_json(&bytes).context("glTF JSON")?;
    let vrm = extract_vrm_metadata(&json).unwrap_or_else(|error| {
        // A model whose VRM or morph metadata has a wrong type still cooks, without that metadata.
        log::warn!("VRM and morph metadata skipped: {error}");
        VrmMetadata::default()
    });
    let mut job = GltfCookJob {
        gltf: &gltf,
        json: &json,
        vrm,
        model_path: input,
        directory: &directory,
        output,
        options,
        prefix: files::resolve_model_prefix(&options.key, input),
        summary: GltfCookSummary {
            companion_files: list_buffers_and_images(&json, &directory),
            ..GltfCookSummary::default()
        },
        sidecar: CookSidecar::default(),
        tree: NodeTree::default(),
        node_names: Vec::new(),
        node_local: Vec::new(),
        node_global: Vec::new(),
        node_to_mesh: Vec::new(),
        mesh_to_skin: Vec::new(),
        turned_to_engine_forward: false,
        axis_turn: Mat4::IDENTITY,
        joint_nodes: Vec::new(),
        node_to_joint: BTreeMap::new(),
        node_inverse_bind: BTreeMap::new(),
        skin_bindings: Vec::new(),
        textures: TextureRequests::default(),
        materials: Vec::new(),
        default_material: String::new(),
        meshes: Vec::new(),
        body_points: Vec::new(),
        root_ancestors: BTreeMap::new(),
        avatar: None,
        cooked_assets: Json::object(),
    };
    job.run()?;
    Ok(job.summary)
}
