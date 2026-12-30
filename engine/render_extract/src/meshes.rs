//! Meshes without a skeleton.

use std::collections::BTreeSet;

use plana_anim::components::SkinnedMesh;
use plana_asset::builtin_primitives::CHECKER_MATERIAL_PATH;
use plana_asset::fracture::{Fracture, fracture_key};
use plana_asset::mesh::Mesh as MeshAsset;
use plana_core::math::Vec3;
use plana_core::string_id::StringId;
use plana_physics::breakable::Breakable;
use plana_physics::physics_world::{DrawnPiece, PhysicsWorld};
use plana_render::camera::{Camera as RenderCamera, Projection};
use plana_render::scene::{
    BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject, ShadingOverride,
};
use plana_world::SystemParam;
use plana_world::components::{
    Camera, GlobalTransform, GlobalVisibility, MaterialOverride, Mesh, RuntimeSpawned,
    ShadingModelOverride,
};
use plana_world::debug_draw::DebugDraw;
use plana_world::entity::EntityId;
use plana_world::query::{Query, With, Without};
use plana_world::world::params::Res;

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
type PlainCamera = (Without<RuntimeSpawned>, Without<Mesh>, Without<SkinnedMesh>);

#[derive(SystemParam)]
pub(crate) struct RigidMeshes<'w> {
    meshes: Query<'w, RigidMesh, Without<SkinnedMesh>>,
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

/// Puts the look of a MaterialOverride on an object.
pub fn apply_material(material: Option<&MaterialOverride>, object: &mut SceneObject) {
    let Some(material) = material else {
        return;
    };
    let path = material.material_asset_path.as_ref();
    object.material = path.map(|path| StringId::new(path.as_str()));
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
        make: &mut ObjectMaker,
    ) {
        let mut cooked = Vec::new();
        for (entity, place, visibility, mesh, material) in &self.meshes {
            let Some(path) = mesh.mesh_asset_path.as_ref().filter(|_| visibility.visible) else {
                continue;
            };
            let path = path.as_str();
            let drawn_place = frame.drawn_at(entity, place);
            let id = entity.to_bits();
            let shape = ObjectShape::Cooked(StringId::new(path));
            let mut object = SceneObject {
                cast_shadows: mesh.cast_shadows,
                ..SceneObject::new(id, shape, placement_of(&drawn_place))
            };
            apply_material(material, &mut object);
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

            if let Some(builtin) = BuiltinMesh::from_path(path) {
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
            let model = make.assets.manager.cooked_model(path);
            if model
                .as_ref()
                .is_some_and(|model| model.skeleton_path.is_some())
            {
                make.problems.report(format!(
                    "Entity '{}' draws the skinned model '{path}' with a Mesh alone: add a SkinnedMesh (its \
                     skeleton_asset_path) to pose it; it is not drawn until then",
                    frame.name_of(entity)
                ));
                continue;
            }
            let first = cooked.len();
            cooked.extend(parts_of(make.assets, path, &object));
            for (part, object) in (0..).zip(&mut cooked[first..]) {
                make.motion.track(object, part);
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
            let parts = parts_of(make.assets, MODEL_PATH, &object);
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
        let object = SceneObject {
            cast_shadows: false,
            tint_color: mesh.color,
            ..SceneObject::new(mesh.entity.to_bits(), shape, placement)
        };
        let parts = parts_of(make.assets, mesh.model, &object);
        make.scene.objects.extend(parts);
    }
}

/// One object for each mesh of the model at `path`, or the one mesh that the path names.
fn parts_of(assets: &AssetAccess, path: &str, object: &SceneObject) -> Vec<SceneObject> {
    let model = assets.manager.cooked_model(path);
    let Some(model) = model.filter(|model| !model.nodes.is_empty()) else {
        return vec![SceneObject {
            shape: ObjectShape::Cooked(StringId::new(path)),
            ..object.clone()
        }];
    };
    let parts = model.nodes.iter().filter_map(|node| {
        let mesh = StringId::new(node.mesh_path.as_deref()?);
        Some(SceneObject {
            shape: ObjectShape::Cooked(mesh),
            mesh_to_model: Some(node.local_to_model),
            ..object.clone()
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
