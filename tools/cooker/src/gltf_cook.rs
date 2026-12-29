//! Cooks one model file: its materials and textures, meshes, skeleton, avatar and animations, and its manifest entry.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

use crate::body_shapes::{BodyPoint, measure_body_shapes};
use crate::cloth_folds::{Garment, cook_cloth_folds};
use crate::files::{
    self, cooked_file_name, manifest_asset_entry, manifest_path_in, update_manifest,
    write_cooked_file,
};
use crate::format::{AssetKind, Cooked};
use crate::fracture::SourceMesh;
use crate::gltf::{Gltf, uri_file};
use crate::gltf_materials::{CookedGltfMaterial, TextureRequests};
use crate::humanoid::Avatar;
use crate::mmd_rig::build_mmd_rig;
use crate::sidecar::{CookSidecar, parse_cook_sidecar};
use crate::skeleton::{NodeTree, build_joint_order, build_node_tree, cook_skeleton_data};
use crate::spring_bones::{build_spring_bones, extract_spring_bones};
use crate::vrm::{
    AvatarInput, CookedGltfMesh, VrmMetadata, build_avatar, extract_raw_gltf_json,
    extract_vrm_metadata, humanoid_faces_negative_z,
};
use crate::{axes, fbx};
use plana_asset::skeleton::{Joint, Skeleton};
use plana_asset::source_files::lower_extension;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat3, Mat4, Quat, Vec3};
use plana_core::uuid::Uuid;
use plana_platform::disk::{path_text, read_file, write_file_atomic};

#[derive(Clone, Debug, Default)]
pub struct GltfCookOptions {
    pub force: bool,
    pub compress_textures: bool,
    /// What the keys of its assets start with. `None` = "engine://models/<file name>".
    pub key: Option<String>,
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
    /// `None` for a mesh that its node's own transform draws.
    pub skeleton: Option<String>,
    pub local_to_model: Mat4,
}

#[derive(Default)]
pub struct Model {
    pub nodes: Vec<ModelNode>,
    pub skeleton: Option<String>,
    pub avatar: Option<String>,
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
    /// Of a mesh that hangs on a joint: all its vertices follow the first entry, whatever the file says of them.
    pub is_rigid: bool,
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
    pub node_to_mesh: Vec<Option<usize>>,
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
    /// Kept for a model that can break.
    pub source_meshes: Vec<SourceMesh>,
    pub body_points: Vec<BodyPoint>,
    /// By the key of their material.
    pub garments: BTreeMap<String, Garment>,
    /// For each root joint, what stands above it: its non-joint ancestors and the turn to the engine's forward.
    pub root_ancestors: BTreeMap<usize, Mat4>,
    pub avatar: Option<Avatar>,

    /// This model's own manifest entries. The manifest is read only when they are written into it, so that what another
    /// cook wrote meanwhile stays.
    cooked_assets: Json,
}

pub fn cloth_folds_key(material: &str) -> String {
    format!("{material}_folds")
}

pub fn decompose_trs(matrix: &Mat4) -> (Vec3, Quat, Vec3) {
    const TOO_SMALL: f32 = 1e-6;
    let translation = matrix.w_axis.truncate();
    let columns = [
        matrix.x_axis.truncate(),
        matrix.y_axis.truncate(),
        matrix.z_axis.truncate(),
    ];
    let mut scale = Vec3::new(
        columns[0].length(),
        columns[1].length(),
        columns[2].length(),
    );
    if scale.x <= TOO_SMALL || scale.y <= TOO_SMALL || scale.z <= TOO_SMALL {
        return (translation, Quat::IDENTITY, Vec3::splat(1.0));
    }
    let mut rotation = Mat3::from_cols(
        columns[0] / scale.x,
        columns[1] / scale.y,
        columns[2] / scale.z,
    );
    if rotation.determinant() < 0.0 {
        scale.x = -scale.x;
        rotation.x_axis = columns[0] / scale.x;
    }
    (translation, Quat::from_mat3(&rotation), scale)
}

fn is_invertible(matrix: &Mat4) -> bool {
    matrix.determinant().is_normal()
}

fn is_nearly_identity(matrix: &Mat4) -> bool {
    const TOLERANCE: f32 = 1e-4;
    let differences = matrix
        .to_cols_array()
        .into_iter()
        .zip(Mat4::IDENTITY.to_cols_array())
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
        self.cook_fracture()?;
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
        self.node_to_mesh = vec![None; gltf.nodes.len()];
        self.mesh_to_skin = vec![None; gltf.meshes.len()];
        for (index, node) in gltf.nodes.iter().enumerate() {
            self.node_names.push(if node.name.is_empty() {
                format!("node_{index}")
            } else {
                node.name.clone()
            });
            self.node_local.push(node.to_parent);
            if let Some(mesh) = node.mesh.filter(|&mesh| mesh < gltf.meshes.len()) {
                self.node_to_mesh[index] = Some(mesh);
                if let Some(skin) = node.skin.filter(|&skin| skin < gltf.skins.len()) {
                    self.mesh_to_skin[mesh] = Some(skin);
                }
            }
        }
        self.tree = build_node_tree(&children).context(path_text(self.model_path))?;
        self.node_global = self.node_local.clone();
        for &node in &self.tree.parents_first {
            if let Some(parent) = self.tree.parents[node] {
                self.node_global[node] = self.node_global[parent] * self.node_local[node];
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
                is_rigid: false,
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
        self.bind_hanging_meshes();
        Ok(())
    }

    /// A mesh without a skin on a joint, or somewhere below one, follows it: a hat, an eye, a part of a robot.
    fn bind_hanging_meshes(&mut self) {
        for node in 0..self.gltf.nodes.len() {
            let Some(mesh) =
                self.node_to_mesh[node].filter(|&mesh| self.mesh_to_skin[mesh].is_none())
            else {
                continue;
            };
            let mut above = Some(node);
            while let Some(candidate) = above
                && !self.node_to_joint.contains_key(&candidate)
            {
                above = self.tree.parents[candidate];
            }
            let Some(joint_node) = above else { continue };
            let joint = self.node_to_joint[&joint_node] as usize;
            let to_joint = self.node_global[joint_node].inverse() * self.node_global[node];
            // Undoes the turn that the vertices are read with.
            let to_joint = to_joint * self.axis_turn.inverse();
            let mut joint_to_model = vec![Mat4::IDENTITY; self.joint_nodes.len()];
            joint_to_model[joint] = self.node_inverse_bind[&joint_node].inverse() * to_joint;
            self.mesh_to_skin[mesh] = Some(self.skin_bindings.len());
            self.skin_bindings.push(SkinBinding {
                skeleton_joints: vec![joint as u16],
                joint_to_model,
                is_rigid: true,
            });
        }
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
                inverse_binds[joint] = Mat4::from_cols_array(&matrix);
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
        let parent = if let Some(ancestors) = self.root_ancestors.get(&node) {
            bind_local = *ancestors * bind_local;
            None
        } else {
            self.tree.parents[node].map(|parent| self.node_to_joint[&parent])
        };
        let (bind_translation, bind_rotation, bind_scale) = decompose_trs(&bind_local);
        Joint {
            name: self.node_names[node].clone(),
            parent,
            bind_translation,
            bind_rotation,
            bind_scale,
            inverse_bind_matrix: self.node_inverse_bind[&node],
        }
    }

    fn build_skeleton(&mut self) -> Result<Skeleton> {
        for &node in &self.joint_nodes {
            let above = match self.tree.parents[node] {
                None => self.axis_turn,
                Some(parent) if self.node_to_joint.contains_key(&parent) => continue,
                Some(parent) => self.axis_turn * self.node_global[parent],
            };
            self.root_ancestors.insert(node, above);
        }
        let joints: Vec<Joint> = self
            .joint_nodes
            .iter()
            .map(|&node| self.make_joint(node))
            .collect();
        let root = joints
            .iter()
            .position(|joint| joint.parent.is_none())
            .unwrap_or(joints.len());
        Ok(Skeleton {
            root_joint_index: root as u32,
            joints,
            // PMX conversions (scripts/content/convert_pmx_to_gltf.py) carry the MMD rig in the root extras.mmd.
            mmd_rig: build_mmd_rig(self.json, &self.node_to_joint)
                .context(path_text(self.model_path))?,
            logical_path: format!("{}/skeleton", self.prefix),
            ..Skeleton::default()
        })
    }

    fn save_skeleton(&mut self, skeleton: &Skeleton) -> Result<()> {
        let key = &skeleton.logical_path;
        let saved_key = format!("{key}_0");
        let cooked = cook_skeleton_data(skeleton, Uuid::from_name(&saved_key))?;
        self.save(&saved_key, AssetKind::Skeleton, &cooked)?;
        self.summary.skeletons += 1;

        // Every skin of the model names the one merged skeleton.
        let entry = self.cooked_assets[&saved_key].clone();
        self.cooked_assets.set(key, entry.clone());
        for skin in 0..self.gltf.skins.len() {
            self.cooked_assets
                .set(&format!("{key}_{skin}"), entry.clone());
        }
        self.summary.model.skeleton = Some(key.clone());
        Ok(())
    }

    /// Writes no file for a model without humanoid bones and expressions.
    fn cook_avatar(&mut self, skeleton: &Skeleton) -> Result<Avatar> {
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
            return Ok(avatar);
        }
        let text = avatar.to_json_text();
        // Named by its content like every cooked file, so a changed avatar changes the manifest a running engine
        // watches.
        let file_name = format!("{}.avatar.json", Uuid::from_name(&text));
        write_file_atomic(&self.output.join(&file_name), text.as_bytes())
            .context("Failed writing cooked .avatar.json")?;
        let key = format!("{}/avatar", self.prefix);
        self.cooked_assets.set(&key, format!("cooked/{file_name}"));
        self.summary.model.avatar = Some(key);
        self.avatar = Some(avatar.clone());
        Ok(avatar)
    }

    fn cook_skeleton_and_avatar(&mut self) -> Result<()> {
        if self.joint_nodes.is_empty() {
            if !self.sidecar.humanoid_bones.is_empty() {
                let model = path_text(self.model_path);
                bail!("the cook sidecar has humanoid_bones, but '{model}' has no skeleton");
            }
            return Ok(());
        }
        let skeleton = self.build_skeleton()?;
        let avatar = self.cook_avatar(&skeleton)?;
        self.cook_garments(&skeleton, &avatar)?;
        self.save_skeleton(&skeleton)
    }

    fn cook_garments(&mut self, skeleton: &Skeleton, avatar: &Avatar) -> Result<()> {
        for (material, garment) in std::mem::take(&mut self.garments) {
            let key = cloth_folds_key(&material);
            let cooked = cook_cloth_folds(&garment, skeleton, avatar, Uuid::from_name(&key))
                .context(format_args!("folds of '{material}'"))?;
            self.save(&key, AssetKind::ClothFolds, &cooked)?;
        }
        Ok(())
    }

    fn append_model_node(&mut self, index: usize) {
        let Some(mesh_index) = self.node_to_mesh[index] else {
            return;
        };
        let Some(mesh) = self.meshes[mesh_index].logical_path.clone() else {
            return;
        };
        let hangs_on_a_joint = self.mesh_to_skin[mesh_index]
            .is_some_and(|binding| self.skin_bindings[binding].is_rigid);
        let follows_joints = self.gltf.nodes[index].skin.is_some() || hangs_on_a_joint;
        let mut model_node = ModelNode {
            name: self.node_names[index].clone(),
            mesh,
            skeleton: None,
            local_to_model: Mat4::IDENTITY,
        };
        if follows_joints && self.summary.model.skeleton.is_some() {
            // Its vertices are in model space; glTF 2.0 §3.7.3.3 ignores the node transform of a skinned mesh.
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
                .filter(|&node| self.tree.parents[node].is_none())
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
                "matrix": node.local_to_model.to_cols_array().to_vec(),
            };
            if let Some(skeleton) = &node.skeleton {
                entry.set("skeleton", skeleton);
            }
            nodes.push(entry);
        }
        let mut entry = json_object! { "nodes": nodes };
        if let Some(skeleton) = &model.skeleton {
            entry.set("skeleton", skeleton);
        }
        if let Some(avatar) = &model.avatar {
            entry.set("avatar", avatar);
        }
        if !model.animations.is_empty() {
            entry.set("animations", model.animations.clone());
        }
        entry
    }

    fn write_manifest(&mut self) -> Result<()> {
        if let [only] = self.summary.model.nodes.as_slice() {
            let entry = self.cooked_assets[&only.mesh].clone();
            if !entry.is_null() {
                self.cooked_assets.set(&self.prefix, entry);
            }
        }
        let model_entry = self.model_entry();
        update_manifest(self.output, |manifest| {
            erase_assets_of_model(manifest, &self.prefix);
            for (key, entry) in self.cooked_assets.members() {
                manifest["assets"].set(key, entry.clone());
            }
            manifest["models"].set(&self.prefix, model_entry);
        })
        .context("Failed writing asset_manifest.json")
    }
}

fn erase_assets_of_model(manifest: &mut Json, model_key: &str) {
    let models = manifest["models"].clone();
    let is_of_model = |key: &str| {
        let part = key.strip_prefix(model_key);
        let part = part.and_then(|part| part.strip_prefix('/'));
        // A model of the folder below has a key of its own.
        key == model_key || part.is_some_and(|part| !part.contains('/')) && !models.contains(key)
    };
    let assets = manifest["assets"].members_mut();
    assets.retain(|key, _| !is_of_model(key));
}

fn list_buffers_and_images(json: &Json, directory: &Path) -> Vec<String> {
    let items = ["buffers", "images"]
        .into_iter()
        .flat_map(|list| json[list].elements());
    items
        .map(|item| item.str_or("uri", ""))
        .filter(|uri| !uri.is_empty() && !uri.starts_with("data:"))
        .map(|uri| path_text(&directory.join(uri_file(uri).unwrap_or_default())))
        .collect()
}

/// A cooked mesh follows one joint, so each node that hangs on a joint gets a mesh that no other node uses.
fn separate_hanging_meshes(gltf: &mut Gltf, vrm: &mut VrmMetadata) {
    let mut joints: BTreeSet<usize> = vrm.bone_nodes.iter().copied().flatten().collect();
    joints.extend(gltf.skins.iter().flat_map(|skin| skin.joints.iter()));
    let mut hanging = BTreeSet::new();
    let mut remaining: Vec<usize> = joints.into_iter().collect();
    while let Some(node) = remaining.pop() {
        if let Some(found) = gltf.nodes.get(node)
            && hanging.insert(node)
        {
            remaining.extend(&found.children);
        }
    }
    let mut users = vec![0; gltf.meshes.len()];
    for mesh in gltf.nodes.iter().filter_map(|node| node.mesh) {
        if let Some(count) = users.get_mut(mesh) {
            *count += 1;
        }
    }
    for index in hanging {
        let node = &mut gltf.nodes[index];
        let Some(mesh) = node.mesh.filter(|_| node.skin.is_none()) else {
            continue;
        };
        if users.get(mesh).is_none_or(|&count| count < 2) {
            continue;
        }
        users[mesh] -= 1;
        users.push(1);
        node.mesh = Some(gltf.meshes.len());
        let mut own = gltf.meshes[mesh].clone();
        if !node.name.is_empty() {
            own.name.clone_from(&node.name);
        }
        gltf.meshes.push(own);
        if let Some(names) = vrm.mesh_morph_names.get(mesh).cloned() {
            let weights = vrm.mesh_default_morph_weights[mesh].clone();
            vrm.mesh_morph_names.push(names);
            vrm.mesh_default_morph_weights.push(weights);
        }
    }
}

pub fn cook_gltf_file(
    input: &Path,
    output: &Path,
    options: &GltfCookOptions,
) -> Result<GltfCookSummary> {
    let prefix = files::choose_model_prefix(options.key.as_deref(), input)?;
    if !input.exists() {
        return Err(Error::not_found(format!(
            "Input glTF file does not exist: {}",
            path_text(input)
        )));
    }
    let is_fbx = lower_extension(input) == ".fbx";
    let (bytes, images_of_fbx) = if is_fbx {
        fbx::convert_to_glb(input)?
    } else {
        (read_file(input)?, Vec::new())
    };
    let parent = input
        .parent()
        .filter(|parent| !parent.as_os_str().is_empty());
    let directory = parent.map_or_else(|| PathBuf::from("."), Path::to_path_buf);
    let mut gltf = Gltf::parse(&bytes, &directory)?;
    let json = extract_raw_gltf_json(&bytes).context("glTF JSON")?;
    let mut vrm = extract_vrm_metadata(&json).unwrap_or_else(|error| {
        // A model whose VRM or morph metadata has a wrong type still cooks, without that metadata.
        log::warn!("VRM and morph metadata skipped: {error}");
        VrmMetadata::default()
    });
    separate_hanging_meshes(&mut gltf, &mut vrm);
    let mut companion_files = list_buffers_and_images(&json, &directory);
    companion_files.extend(images_of_fbx.iter().map(|image| path_text(image)));
    let mut job = GltfCookJob {
        gltf: &gltf,
        json: &json,
        vrm,
        model_path: input,
        directory: &directory,
        output,
        options,
        prefix,
        summary: GltfCookSummary {
            companion_files,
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
        source_meshes: Vec::new(),
        body_points: Vec::new(),
        garments: BTreeMap::new(),
        root_ancestors: BTreeMap::new(),
        avatar: None,
        cooked_assets: Json::object(),
    };
    job.run()?;
    Ok(job.summary)
}
