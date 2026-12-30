use plana_anim::components::{Expression, LeaderPose, SkinnedMesh};
use plana_anim::runtime::{MorphWeight, SkinnedMeshRuntime};
use plana_anim::shown_pose::ShownPoses;
use plana_asset::asset_manager::AssetManager;
use plana_asset::humanoid::BoneId;
use plana_asset::manifest::CookedModel;
use plana_core::asset_path::MeshPath;
use plana_core::math::{Mat3, Mat4, Vec3};
use plana_core::sections;
use plana_core::string_id::StringId;
use plana_physics::ground_marks::GroundMarks;
use plana_physics::ragdoll::RagdollRuntime;
use plana_render::scene::{
    EyeLook, FaceFrame, MorphWeight as MorphChannel, ObjectShape, Poses, RenderScene, SceneObject,
    SkinnedBones,
};
use plana_render::settings::ToonFaceParams;
use plana_render::soft_ground::Coating;
use plana_world::SystemParam;
use plana_world::components::{GlobalTransform, GlobalVisibility, MaterialOverride, Mesh};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::params::Res;
use rustc_hash::FxHashMap;

use crate::frame::{Frame, Problems, placement_of};
use crate::meshes::{ObjectMaker, apply_material};
use crate::motion_history::MotionHistory;

type SkinnedPart = (
    EntityId,
    &'static GlobalTransform,
    &'static GlobalVisibility,
    &'static Mesh,
    &'static SkinnedMesh,
    Option<&'static MaterialOverride>,
);

#[derive(SystemParam)]
pub(crate) struct SkinnedMeshes<'w> {
    meshes: Query<'w, SkinnedPart>,
    skeletons: Query<'w, &'static SkinnedMesh>,
    leaders: Query<'w, &'static LeaderPose>,
    places: Query<'w, &'static GlobalTransform>,
    poses: ShownPoses<'w>,
    ragdolls: Query<'w, &'static RagdollRuntime>,
    expressions: Query<'w, &'static Expression>,
    marks: Option<Res<'w, GroundMarks>>,
}

struct Draw<'a> {
    entity: EntityId,
    mesh: &'a Mesh,
    mesh_path: &'a MeshPath,
    material: Option<&'a MaterialOverride>,
    /// The entity whose pose the mesh shows, and where that is drawn.
    owner: EntityId,
    shown: &'a SkinnedMeshRuntime,
    place: GlobalTransform,
}

/// One mesh of a model.
#[derive(PartialEq)]
struct Part {
    mesh: StringId,
    mesh_to_model: Option<Mat4>,
}

impl SkinnedMeshes<'_> {
    pub fn extract(&self, frame: &Frame, face: &ToonFaceParams, make: &mut ObjectMaker) {
        sections::time("extract.characters", || self.add_meshes(frame, face, make));
    }

    fn add_meshes(&self, frame: &Frame, face: &ToonFaceParams, make: &mut ObjectMaker) {
        let assets = &make.assets.manager;
        let mut draws = Vec::new();
        // Several meshes may show one pose; it is listed once.
        let mut poses = Vec::new();
        for (entity, place, visibility, mesh, skeleton, material) in &self.meshes {
            let Some(mesh_path) = mesh.mesh_asset_path.as_ref().filter(|_| visibility.visible)
            else {
                continue;
            };
            let owner = self.poses.owner(entity);
            let shown = self.poses.find(owner);
            let Some(shown) = shown.filter(|shown| !shown.skinning_matrices.matrices().is_empty())
            else {
                continue;
            };
            if !self.can_show_pose(
                frame,
                assets,
                make.problems,
                (entity, mesh_path, skeleton),
                owner,
            ) {
                continue;
            }
            poses.push((owner, shown));
            draws.push(Draw {
                entity,
                mesh,
                mesh_path,
                material,
                owner,
                shown,
                place: frame.drawn_at(owner, self.places.get(owner).unwrap_or(place)),
            });
        }
        if draws.is_empty() {
            return;
        }
        poses.sort_unstable_by_key(|(owner, _)| owner.to_bits());
        poses.dedup_by_key(|(owner, _)| *owner);
        share_poses(frame, &poses, make.motion, make.scene);
        let mut parts_of_models = FxHashMap::default();
        for draw in &draws {
            let path = draw.mesh_path.as_str();
            let parts = parts_of_models
                .entry(path)
                .or_insert_with(|| parts_of(assets.cooked_model(path).as_deref(), path));
            self.add_parts(draw, parts, face, make);
        }
        for (owner, shown) in &poses {
            make.motion
                .record_morph_weights(owner.to_bits(), &shown.morph_weights);
        }
    }

    /// Reports a leader whose skeleton is another one. Without a skeleton of its own the mesh cannot be drawn then.
    fn can_show_pose(
        &self,
        frame: &Frame,
        assets: &AssetManager,
        problems: &mut Problems,
        (entity, mesh_path, skeleton): (EntityId, &MeshPath, &SkinnedMesh),
        owner: EntityId,
    ) -> bool {
        let is_rejected = if owner == entity {
            let leader = self.leaders.get(entity);
            let leader = leader.and_then(|follower| frame.entities.resolve(&follower.leader));
            leader.is_some_and(|leader| leader != entity)
        } else {
            let of_leader = self.skeletons.get(owner);
            skeleton.skeleton_asset_path.is_none()
                && of_leader
                    .and_then(|of_leader| of_leader.skeleton_asset_path.as_ref())
                    .zip(expected_skeleton(assets, mesh_path.as_str()))
                    .is_some_and(|(path, expected)| !assets.is_same_asset(&expected, path.as_str()))
        };
        if is_rejected {
            problems.report(format!(
                "Rejected LeaderPose palette sharing for entity '{}' due to incompatible skeleton",
                frame.name_of(entity)
            ));
        }
        !is_rejected || owner == entity
    }

    fn coating(&self, owner: EntityId) -> Coating {
        let marks = self.marks.as_ref();
        let coating = marks.and_then(|marks| marks.coating_of(owner));
        coating.map_or_else(Coating::default, |coating| Coating {
            snow: coating.snow,
            mud: coating.mud,
            height_m: coating.height_m,
        })
    }

    fn add_parts(
        &self,
        draw: &Draw,
        parts: &[Part],
        face: &ToonFaceParams,
        make: &mut ObjectMaker,
    ) {
        let pose_key = draw.owner.to_bits();
        let ragdoll = self.ragdolls.get(draw.owner);
        let bounds_radius_m = ragdoll.map(RagdollRuntime::draw_bounds_radius_m);
        let face = self.face_frame(draw, face);
        let bones = bones_of(make.scene, pose_key);
        let coating = self.coating(draw.owner);
        for (number, part) in (0..).zip(parts) {
            let channels = &mut make.scene.morph_channels;
            let first = channels.len() as u32;
            add_morph_channels(
                part.mesh.text(),
                &draw.shown.morph_weights,
                make.motion.previous_morph_weights(pose_key),
                channels,
            );
            let mut object = SceneObject {
                mesh_to_model: part.mesh_to_model,
                cast_shadows: draw.mesh.cast_shadows,
                bounds_radius_m: bounds_radius_m.filter(|&radius_m| radius_m > 0.0),
                lod_distance_scale: make.detail.lod_distance_scale,
                forced_lod: make.detail.forced_lod,
                character_id: Some(pose_key),
                face,
                bones,
                coating,
                morph_channels: first..channels.len() as u32,
                ..SceneObject::new(
                    draw.entity.to_bits(),
                    ObjectShape::Cooked(part.mesh),
                    placement_of(&draw.place),
                )
            };
            apply_material(draw.material, &mut object);
            make.motion.track(&mut object, number);
            make.scene.objects.push(object);
        }
    }

    /// None when the pose has no humanoid head.
    fn face_frame(&self, draw: &Draw, face: &ToonFaceParams) -> Option<FaceFrame> {
        let head = &draw.shown.avatar.as_ref()?.bones[BoneId::Head as usize];
        let to_model = draw.shown.model_matrices.get(head.joint_index? as usize)?;
        let place = &draw.place;
        let to_world =
            Mat4::from_scale_rotation_translation(place.scale, place.rotation, Vec3::ZERO)
                * *to_model;
        let to_bind = Mat3::from_quat(head.bind_model_rotation).transpose();
        let turn = |axis: Vec3| {
            let in_head = to_bind * axis;
            [Vec3::X, Vec3::Y, Vec3::Z]
                .into_iter()
                .zip(in_head.to_array())
                .map(|(column, share)| {
                    let turned = to_world.transform_vector3(column);
                    let length = turned.length();
                    let turned = if length > 1e-6 {
                        turned / length
                    } else {
                        column
                    };
                    turned * share
                })
                .fold(Vec3::ZERO, |sum, part| sum + part)
        };
        let up = turn(Vec3::Y);
        let up_length = up.length();
        if up_length <= 1e-6 {
            return None;
        }
        let scale = place.scale.y.abs().max(1e-4);
        let lift = up / up_length * (face.center_height_m * scale);
        let expression = self.expressions.get(draw.owner);
        Some(FaceFrame {
            center: place.position.translated(to_world.w_axis.truncate() + lift),
            forward: turn(Vec3::NEG_Z),
            right: turn(Vec3::X),
            radius_m: face.radius_m * scale,
            eye_look: expression.map_or_else(EyeLook::default, |expression| EyeLook {
                pupil_scale: expression.pupil_scale,
                catchlight: expression.eye_catchlight_strength,
                tremble: expression.eye_tremble_strength,
            }),
        })
    }
}

fn share_poses(
    frame: &Frame,
    poses: &[(EntityId, &SkinnedMeshRuntime)],
    motion: &mut MotionHistory,
    scene: &mut RenderScene,
) {
    // The pose to blend from while the frame lies between two ticks; the latest one when that is drawn as it is.
    let from = poses.iter().map(|&(owner, shown)| {
        let latest = &shown.skinning_matrices;
        let before = frame.poses().tick_before(owner);
        let before = before.map(|before| &before.skinning_matrices);
        let before = before.filter(|before| {
            before.matrices().len() == latest.matrices().len() && !frame.has_appeared(owner)
        });
        (owner.to_bits(), before.unwrap_or(latest))
    });
    let to = poses
        .iter()
        .map(|&(owner, shown)| (owner.to_bits(), &shown.skinning_matrices));
    let poses = Poses {
        from: motion.share_palettes(&from.collect::<Vec<_>>()),
        to: motion.share_palettes(&to.collect::<Vec<_>>()),
        alpha: frame.alpha() as f32,
    };
    scene.previous_poses = motion.previous_poses().cloned();
    motion.record_poses(&poses);
    scene.poses = Some(poses);
}

fn bones_of(scene: &RenderScene, pose_key: u64) -> Option<SkinnedBones> {
    let slice = scene.poses.as_ref()?.to.find(pose_key)?;
    let previous = scene.previous_poses.as_ref();
    let previous = previous.and_then(|poses| poses.to.find(pose_key));
    Some(SkinnedBones {
        offset: slice.offset,
        count: slice.count,
        previous_offset: previous
            .filter(|previous| previous.count == slice.count)
            .map(|previous| previous.offset),
    })
}

/// The skeleton that a mesh was cooked for; none when no manifest tells.
fn expected_skeleton(assets: &AssetManager, mesh_path: &str) -> Option<String> {
    let own = assets.cooked_model(mesh_path);
    if let Some(skeleton) = own.and_then(|model| model.skeleton_path.clone()) {
        return Some(skeleton);
    }
    let (model, _) = mesh_path.rsplit_once('/')?;
    let model = assets.cooked_model(model)?;
    let mut nodes = model.nodes.iter();
    let of_mesh = nodes.find_map(|node| {
        let is_mesh = node.mesh_path.as_deref() == Some(mesh_path);
        node.skeleton_path.as_ref().filter(|_| is_mesh)
    });
    of_mesh.or(model.skeleton_path.as_ref()).cloned()
}

/// Each mesh of the model once at each place; the path itself when it names one mesh. A mesh that follows the joints is
/// in the space of the model, any other one is placed by its node.
fn parts_of(model: Option<&CookedModel>, path: &str) -> Vec<Part> {
    let nodes = model.map_or(&[][..], |model| &model.nodes);
    if nodes.is_empty() {
        return vec![Part {
            mesh: StringId::new(path),
            mesh_to_model: None,
        }];
    }
    let mut parts = Vec::new();
    for node in nodes {
        let Some(path) = &node.mesh_path else {
            continue;
        };
        let part = Part {
            mesh: StringId::new(path),
            mesh_to_model: Some(node.local_to_model),
        };
        if !parts.contains(&part) {
            parts.push(part);
        }
    }
    parts
}

/// Without weights of the last frame the morphs count as not moving.
fn add_morph_channels(
    mesh_path: &str,
    current: &[MorphWeight],
    previous: Option<&[MorphWeight]>,
    channels: &mut Vec<MorphChannel>,
) {
    let is_of_mesh =
        |morph: &&MorphWeight| morph.mesh_path.is_empty() || morph.mesh_path == mesh_path;
    let is_same = |one: &MorphWeight, other: &MorphWeight| {
        if one.name.is_empty() && other.name.is_empty() {
            one.index == other.index
        } else {
            one.name == other.name
        }
    };
    let weight_in = |morphs: &[MorphWeight], wanted: &MorphWeight| {
        let mut morphs = morphs.iter().filter(is_of_mesh);
        let found = morphs.find(|morph| is_same(morph, wanted));
        found.map(|morph| morph.weight)
    };
    let channel = |morph: &MorphWeight, weight: f32, previous_weight: f32| MorphChannel {
        target_name: morph.name.clone(),
        target_index: morph.index,
        weight,
        previous_weight,
    };
    for morph in current.iter().filter(is_of_mesh) {
        let before = previous.map_or(morph.weight, |previous| {
            weight_in(previous, morph).unwrap_or(0.0)
        });
        channels.push(channel(morph, morph.weight, before));
    }
    for morph in previous.unwrap_or_default().iter().filter(is_of_mesh) {
        if morph.weight.abs() > 1e-4 && weight_in(current, morph).is_none() {
            channels.push(channel(morph, 0.0, morph.weight));
        }
    }
}
