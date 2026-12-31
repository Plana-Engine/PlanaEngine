//! Meshes without a skeleton.

use std::collections::BTreeSet;
use std::sync::Arc;

use plana_anim::components::SkinnedMesh;
use plana_asset::builtin_primitives::CHECKER_MATERIAL_PATH;
use plana_asset::fracture::{Fracture, fracture_key};
use plana_asset::mesh::Mesh as MeshAsset;
use plana_core::math::{Mat4, Vec3};
use plana_core::srgb;
use plana_core::string_id::StringId;
use plana_physics::breakable::Breakable;
use plana_physics::physics_world::{DrawnPiece, PhysicsWorld};
use plana_render::camera::{Camera as RenderCamera, Projection};
use plana_render::scene::{
    BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject, ShadingOverride,
};
use plana_world::SystemParam;
use plana_world::changes::SeenChanges;
use plana_world::components::{
    Camera, GlobalTransform, GlobalVisibility, MaterialOverride, Mesh, RuntimeSpawned,
    ShadingModelOverride,
};
use plana_world::debug_draw::DebugDraw;
use plana_world::entity::EntityId;
use plana_world::query::{Query, With, Without};
use plana_world::world::params::Res;
use rustc_hash::FxHashMap;

use crate::frame::{AssetAccess, Frame, MeshDetail, Problems, each_visible, placement_of};
use crate::ground_cover::GrowingThings;
use crate::lights::LightSources;
use crate::motion_history::MotionHistory;

type RigidMesh = (
    EntityId,
    &'static GlobalTransform,
    &'static GlobalVisibility,
    &'static Mesh,
    Option<&'static MaterialOverride>,
);
type Names = (&'static Mesh, Option<&'static MaterialOverride>);
type PlainCamera = (Without<RuntimeSpawned>, Without<Mesh>, Without<SkinnedMesh>);

#[derive(SystemParam)]
pub(crate) struct RigidMeshes<'w> {
    meshes: Query<'w, RigidMesh, Without<SkinnedMesh>>,
    names: Query<'w, Names>,
    cameras: Query<
        'w,
        (
            EntityId,
            &'static GlobalTransform,
            &'static GlobalVisibility,
            &'static Camera,
        ),
        PlainCamera,
    >,
    physics: Option<Res<'w, PhysicsWorld>>,
    breakables: Query<'w, (&'static GlobalVisibility, &'static Mesh), With<Breakable>>,
}

/// One of the meshes of a model, or the one mesh that a path names.
struct NamedPart {
    mesh: StringId,
    mesh_to_model: Option<Mat4>,
}

/// What the paths in the components of an entity name.
struct NamedMesh {
    model: Arc<NamedModel>,
    material: Option<StringId>,
}

struct NamedModel {
    path: StringId,
    builtin: Option<BuiltinMesh>,
    is_skinned: bool,
    parts: Arc<[NamedPart]>,
}

/// Remembers what paths name, as nearly all stay the same from frame to frame.
#[derive(Default)]
pub(crate) struct NamedMeshes {
    seen: SeenChanges,
    manifest_revision: u64,
    by_index: FxHashMap<u32, NamedMesh>,
    /// Far fewer than entities, of which many come at once in a large level.
    models: FxHashMap<StringId, Arc<NamedModel>>,
}

impl NamedMeshes {
    fn follow(&mut self, names: &Query<'_, Names>, assets: &AssetAccess) {
        let revision = assets.manager.manifest_revision();
        if std::mem::replace(&mut self.manifest_revision, revision) != revision {
            self.by_index.clear();
            self.models.clear();
        }
        for block in self.seen.take_changed(&[names]) {
            for index in block.indices() {
                self.by_index.remove(&index);
            }
        }
    }

    fn get(
        &mut self,
        entity: EntityId,
        path: &str,
        material: Option<&MaterialOverride>,
        assets: &AssetAccess,
    ) -> &NamedMesh {
        self.by_index.entry(entity.index).or_insert_with(|| {
            let path = StringId::new(path);
            let model = self.models.entry(path);
            NamedMesh {
                model: model.or_insert_with(|| name_model(path, assets)).clone(),
                material: material_of(material),
            }
        })
    }
}

fn name_model(path: StringId, assets: &AssetAccess) -> Arc<NamedModel> {
    let model = assets.manager.cooked_model(path.text());
    Arc::new(NamedModel {
        path,
        builtin: BuiltinMesh::from_path(path.text()),
        is_skinned: model.is_some_and(|model| model.skeleton_path.is_some()),
        parts: named_parts(assets, path.text()),
    })
}

fn material_of(material: Option<&MaterialOverride>) -> Option<StringId> {
    let path = material?.material_asset_path.as_ref()?;
    Some(StringId::new(path.as_str()))
}

/// Puts the look of a MaterialOverride on an object.
pub fn apply_material(material: Option<&MaterialOverride>, object: &mut SceneObject) {
    let Some(material) = material else {
        return;
    };
    object.material = material_of(Some(material));
    apply_look(material, object);
}

fn apply_look(material: &MaterialOverride, object: &mut SceneObject) {
    object.tint_color = material.tint_color;
    object.shader_params = material.shader_params;
    object.uv_scale = material.uv_scale;
    object.shading = match material.shading_model {
        ShadingModelOverride::FromMaterial => ShadingOverride::FromMaterial,
        ShadingModelOverride::LitPbr => ShadingOverride::LitPbr,
        ShadingModelOverride::Unlit => ShadingOverride::Unlit,
        ShadingModelOverride::Toon => ShadingOverride::Toon,
    };
}

/// What the objects of a frame are made with.
pub(crate) struct ObjectMaker<'a> {
    pub assets: &'a AssetAccess,
    pub detail: MeshDetail,
    pub problems: &'a mut Problems,
    pub motion: &'a mut MotionHistory,
    pub scene: &'a mut RenderScene,
}

/// Where a frame that stands between two ticks draws the piece.
fn placement_between(piece: &DrawnPiece, alpha: f64) -> Placement {
    let ((from, turned_from), (to, turned_to)) = (piece.before, piece.now);
    Placement {
        position: from + to.offset_from(from) * alpha,
        rotation: turned_from.slerp(turned_to, alpha as f32),
        scale: piece.scale,
    }
}

impl RigidMeshes<'_> {
    pub fn extract(
        &self,
        frame: &Frame,
        lights: &LightSources,
        mut growing: GrowingThings,
        names: &mut NamedMeshes,
        make: &mut ObjectMaker,
    ) {
        names.follow(&self.names, make.assets);
        let mut cooked = Vec::with_capacity(make.motion.previous_object_count());
        for (entity, place, visibility, mesh, material) in &self.meshes {
            let Some(path) = mesh.mesh_asset_path.as_ref().filter(|_| visibility.visible) else {
                continue;
            };
            let path = path.as_str();
            let drawn_place = frame.drawn_at(entity, place);
            let id = entity.to_bits();
            let named = names.get(entity, path, material, make.assets);
            let shape = ObjectShape::Cooked(named.model.path);
            let mut object = SceneObject {
                cast_shadows: mesh.cast_shadows,
                material: named.material,
                ..SceneObject::new(id, shape, placement_of(&drawn_place))
            };
            if let Some(material) = material {
                apply_look(material, &mut object);
            }
            if let Some(pieces) = (self.physics.as_ref()).and_then(|it| it.drawn_pieces(entity)) {
                object.lod_distance_scale = make.detail.lod_distance_scale;
                object.forced_lod = make.detail.forced_lod;
                for piece in pieces {
                    let mut object = SceneObject {
                        shape: ObjectShape::Cooked(StringId::new(piece.mesh_path)),
                        placement: placement_between(&piece, frame.alpha()),
                        ..object.clone()
                    };
                    make.motion.track(&mut object, piece.piece);
                    make.scene.objects.push(object);
                }
                continue;
            }
            if let Some(copies) = growing.copies_of(entity, place) {
                object.copies = Some(make.scene.mesh_copies.len() as u32);
                make.scene.mesh_copies.push(copies);
            }
            if let Some(source) = lights.get(&id) {
                object.emission_scale = source.emission_scale;
                object.source_of_light = source.light;
            }

            if let Some(builtin) = named.model.builtin {
                let is_checker = object
                    .material
                    .is_some_and(|material| material.text() == CHECKER_MATERIAL_PATH);
                if is_checker {
                    object.material = None;
                }
                object.shape = ObjectShape::Builtin {
                    mesh: builtin,
                    checker: is_checker,
                };
                make.motion.track(&mut object, 0);
                make.scene.objects.push(object);
                continue;
            }
            object.lod_distance_scale = make.detail.lod_distance_scale;
            object.forced_lod = make.detail.forced_lod;
            if named.model.is_skinned {
                make.problems.report(format!(
                    "Entity '{}' draws the skinned model '{path}' with a Mesh alone: add a SkinnedMesh (its \
                     skeleton_asset_path) to pose it; it is not drawn until then",
                    frame.name_of(entity)
                ));
                continue;
            }
            for (index, part) in (0..).zip(&*named.model.parts) {
                let mut object = part.place(&object);
                make.motion.track(&mut object, index);
                cooked.push(object);
            }
        }
        make.scene.objects.append(&mut cooked);
    }

    /// The pieces of what can break: a hit shows them at once.
    pub fn extract_coming_pieces(&self, make: &mut ObjectMaker) {
        let mut models = BTreeSet::new();
        for (visibility, mesh) in &self.breakables {
            let path = mesh.mesh_asset_path.as_ref().filter(|_| visibility.visible);
            let Some(path) = path.filter(|path| models.insert(path.as_str())) else {
                continue;
            };
            let fracture = make.assets.load::<Fracture>(&fracture_key(path.as_str()));
            let pieces = fracture.get().into_iter().flat_map(|it| it.mesh_paths());
            (make.scene.coming_meshes).extend(pieces.map(|piece| StringId::new(piece)));
        }
    }

    /// Shows where the cameras of the scene are.
    pub fn extract_camera_previews(&self, frame: &Frame, make: &mut ObjectMaker) {
        const MODEL_PATH: &str = "engine://editor/models/editor_camera/editor_camera.gltf";
        for (entity, place, _) in each_visible!(self.cameras) {
            let place = frame.drawn_at(entity, place);
            let placement = Placement {
                scale: Vec3::splat(1.0),
                ..placement_of(&place)
            };
            let shape = ObjectShape::Cooked(StringId::new(MODEL_PATH));
            let object = SceneObject {
                cast_shadows: false,
                ..SceneObject::new(entity.to_bits(), shape, placement)
            };
            let parts = named_parts(make.assets, MODEL_PATH);
            let parts: Vec<_> = parts.iter().map(|part| part.place(&object)).collect();
            let view = &make.scene.camera;
            if !parts
                .iter()
                .all(|part| fits_in_view(make.assets, view, part))
            {
                continue;
            }
            for (index, mut part) in (0..).zip(parts) {
                make.motion.track(&mut part, index);
                make.scene.objects.push(part);
            }
        }
    }
}

pub(crate) fn extract_debug_meshes(debug: &DebugDraw, make: &mut ObjectMaker) {
    for mesh in debug.meshes() {
        let placement = Placement {
            position: mesh.position,
            rotation: mesh.rotation,
            scale: Vec3::splat(mesh.scale),
        };
        let shape = ObjectShape::Cooked(StringId::new(mesh.model));
        let linear = Vec3::from_array(mesh.color.truncate().to_array().map(srgb::to_linear));
        let object = SceneObject {
            cast_shadows: false,
            tint_color: linear.extend(mesh.color.w),
            ..SceneObject::new(mesh.entity.to_bits(), shape, placement)
        };
        let parts = named_parts(make.assets, mesh.model);
        let parts = parts.iter().map(|part| part.place(&object));
        make.scene.objects.extend(parts);
    }
}

impl NamedPart {
    /// `model` is the object that the whole model is.
    fn place(&self, model: &SceneObject) -> SceneObject {
        SceneObject {
            shape: ObjectShape::Cooked(self.mesh),
            mesh_to_model: self.mesh_to_model,
            ..model.clone()
        }
    }
}

/// Each mesh of the model at `path`, or the one mesh that the path names.
fn named_parts(assets: &AssetAccess, path: &str) -> Arc<[NamedPart]> {
    let model = assets.manager.cooked_model(path);
    let Some(model) = model.filter(|model| !model.nodes.is_empty()) else {
        let whole = NamedPart {
            mesh: StringId::new(path),
            mesh_to_model: None,
        };
        return Arc::new([whole]);
    };
    let parts = model.nodes.iter().filter_map(|node| {
        Some(NamedPart {
            mesh: StringId::new(node.mesh_path.as_deref()?),
            mesh_to_model: Some(node.local_to_model),
        })
    });
    parts.collect()
}

/// False while the mesh reaches past the view's edges, up to a view inside it. A mesh that is still loading has no size
/// yet and does not fit either.
fn fits_in_view(assets: &AssetAccess, view: &RenderCamera, object: &SceneObject) -> bool {
    // Just under the distance that focusing the Editor's camera backs off to, so a focused mesh always fits.
    const FIT_RATIO: f32 = 0.95;
    let ObjectShape::Cooked(path) = object.shape else {
        return false;
    };
    let lease = assets.load::<MeshAsset>(path.text());
    let Some(mesh) = lease.get() else {
        return false;
    };
    let [x, y, z, radius_m] = mesh.header.bounding_sphere;
    match view.projection {
        Projection::Perspective { fov_y_radians } => {
            let model = object.camera_relative_model(view.world_origin);
            let distance_m = model.transform_point3(Vec3::new(x, y, z)).length();
            distance_m >= FIT_RATIO * radius_m / (0.5 * fov_y_radians).sin()
        }
        Projection::Orthographic { height_m } => 0.5 * height_m >= FIT_RATIO * radius_m,
    }
}
