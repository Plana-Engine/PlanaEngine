//! What stands under a pointer or inside a box on the 3D view.

use std::ops::Range;

use plana_asset::asset_manager::AssetManager;
use plana_asset::builtin_primitives::{BUILTIN_MATERIAL_PATHS, build_builtin_mesh};
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_core::math::{Mat3, Mat4, Vec2, Vec3, Vec4};
use plana_core::string_id::StringId;
use plana_render::scene::{ObjectShape, RenderScene, SceneObject};
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::prefab::authoring::find_instance_of;
use plana_world::world::World;

use crate::viewport_view::{ViewportView, WorldRay};

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SurfaceHit {
    pub entity: EntityId,
    pub distance_m: f32,
}

/// A world ray in the space of a mesh. Distances along it stay those of the world ray.
struct LocalRay {
    origin: Vec3,
    direction: Vec3,
    /// The mesh is mirrored on screen, which turns its triangles inside out.
    is_mirrored: bool,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Sides {
    Front,
    Both,
}

impl LocalRay {
    fn new(ray: &WorldRay, object: &SceneObject) -> Self {
        let to_local = object.camera_relative_model(ray.origin).inverse();
        Self {
            origin: to_local.transform_point3(Vec3::ZERO),
            direction: to_local.transform_vector3(ray.direction),
            is_mirrored: Mat3::from_mat4(to_local).determinant() < 0.0,
        }
    }

    /// How far along the ray it goes through the triangle (Moller-Trumbore).
    fn hit_triangle(&self, [a, b, c]: [Vec3; 3], sides: Sides) -> Option<f32> {
        let (edge1, edge2) = (b - a, c - a);
        let p = self.direction.cross(edge2);
        // Positive where the ray meets the counterclockwise side, 0 where it runs along the plane.
        let determinant = edge1.dot(p);
        let is_drawn = sides == Sides::Both || (determinant < 0.0) == self.is_mirrored;
        if determinant == 0.0 || !is_drawn {
            return None;
        }
        let from_a = self.origin - a;
        let q = from_a.cross(edge1);
        let u = from_a.dot(p) / determinant;
        let v = self.direction.dot(q) / determinant;
        let along = edge2.dot(q) / determinant;
        (u >= 0.0 && v >= 0.0 && u + v <= 1.0 && along > 0.0).then_some(along)
    }

    fn hit_triangles(&self, positions: &[Vec3], indices: &[u32], sides: Sides) -> Option<f32> {
        let corners = |triangle: &[u32; 3]| {
            let corner = |index: usize| positions.get(triangle[index] as usize).copied();
            Some([corner(0)?, corner(1)?, corner(2)?])
        };
        let triangles = indices.as_chunks::<3>().0.iter().filter_map(corners);
        nearest(triangles.filter_map(|corners| self.hit_triangle(corners, sides)))
    }

    fn hits_sphere(&self, center: Vec3, radius_m: f32) -> bool {
        let offset = center - self.origin;
        let length_squared = self.direction.dot(self.direction);
        if length_squared <= 0.0 {
            return false;
        }
        let along = (offset.dot(self.direction) / length_squared).max(0.0);
        let miss = offset - self.direction * along;
        miss.dot(miss) <= radius_m * radius_m
    }
}

fn nearest(distances: impl Iterator<Item = f32>) -> Option<f32> {
    distances.min_by(f32::total_cmp)
}

/// Where the bones hold the vertices now.
fn posed_positions(mesh: &Mesh, bones: &[Mat4]) -> Vec<Vec3> {
    let rest = mesh.vertices.iter().map(|vertex| vertex.position.into());
    let Some(last_bone) = bones.len().checked_sub(1) else {
        return rest.collect();
    };
    if mesh.skin_vertices.is_empty() {
        return rest.collect();
    }
    let posed = |(rest, skin): (Vec3, &plana_asset::format::SkinnedVertex)| {
        let mut sum = Vec4::ZERO;
        let mut total = 0.0;
        for (&joint, &weight) in skin.joints.iter().zip(&skin.weights) {
            let bone = bones[usize::from(joint).min(last_bone)];
            sum += bone * rest.extend(1.0) * f32::from(weight);
            total += f32::from(weight);
        }
        if total > 0.0 {
            sum.truncate() / total
        } else {
            rest
        }
    };
    rest.zip(&mesh.skin_vertices).map(posed).collect()
}

/// A material that is not loaded yet is hit on both sides.
fn drawn_sides(assets: &AssetManager, material: Option<&str>) -> Sides {
    let from_file = material.filter(|path| !BUILTIN_MATERIAL_PATHS.contains(path));
    let Some(path) = from_file else {
        return Sides::Front;
    };
    let is_one_sided = |material: &Material| material.record.double_sided == 0;
    match assets.load::<Material>(path).get() {
        Some(material) if is_one_sided(material) => Sides::Front,
        _ => Sides::Both,
    }
}

fn hit_mesh(
    ray: &LocalRay,
    mesh: &Mesh,
    bones: &[Mat4],
    assets: &AssetManager,
    material_override: Option<&str>,
) -> Option<f32> {
    let [x, y, z, radius_m] = mesh.header.bounding_sphere;
    // A pose can move a mesh out of the sphere it has at rest.
    if bones.is_empty() && !ray.hits_sphere(Vec3::new(x, y, z), radius_m) {
        return None;
    }
    let positions = posed_positions(mesh, bones);
    nearest(mesh.submeshes.iter().filter_map(|submesh| {
        let finest = &submesh.lods[0];
        let indices = slice(&mesh.indices, finest.first_index, finest.index_count);
        let own_material = mesh.material_paths.get(submesh.material_slot as usize);
        let material = material_override.or(own_material.map(String::as_str));
        let sides = drawn_sides(assets, material.filter(|path| !path.is_empty()));
        let vertices = slice(&positions, submesh.base_vertex, submesh.vertex_count);
        ray.hit_triangles(vertices, indices, sides)
    }))
}

fn slice<T>(items: &[T], first: u32, count: u32) -> &[T] {
    let range: Range<usize> = first as usize..first as usize + count as usize;
    items.get(range).unwrap_or_default()
}

fn hit_object(
    ray: &WorldRay,
    object: &SceneObject,
    scene: &RenderScene,
    assets: &AssetManager,
) -> Option<f32> {
    // Copies stand somewhere else than the object that they belong to.
    if object.copies.is_some() {
        return None;
    }
    let ray = LocalRay::new(ray, object);
    let material = object.material.map(StringId::text);
    match object.shape {
        ObjectShape::Sea | ObjectShape::Snow => None,
        ObjectShape::Builtin { mesh, .. } => {
            let mesh = build_builtin_mesh(mesh.path())?;
            let positions: Vec<Vec3> = mesh.vertices.iter().map(|v| v.position).collect();
            ray.hit_triangles(&positions, &mesh.indices, drawn_sides(assets, material))
        }
        ObjectShape::Cooked(path) => {
            let lease = assets.load::<Mesh>(path.text());
            let bones = match (&scene.poses, &object.bones) {
                (Some(poses), Some(bones)) => slice(&poses.to.matrices, bones.offset, bones.count),
                _ => &[],
            };
            hit_mesh(&ray, lease.get()?, bones, assets, material)
        }
    }
}

/// Every drawn surface that the ray hits, as posed now, the nearest first. An entity of several meshes can come more
/// than once.
pub fn surfaces_along_ray(
    scene: &RenderScene,
    assets: &AssetManager,
    ray: &WorldRay,
) -> Vec<SurfaceHit> {
    let hit = |object: &SceneObject| {
        Some(SurfaceHit {
            entity: EntityId::from_bits(object.entity_id)?,
            distance_m: hit_object(ray, object, scene, assets)?,
        })
    };
    let mut hits: Vec<SurfaceHit> = scene.objects.iter().filter_map(hit).collect();
    hits.sort_by(|a, b| a.distance_m.total_cmp(&b.distance_m));
    hits
}

/// The entities standing in the box between two corners on screen, each part of a prefab instance as the whole
/// instance.
pub fn entities_in_box(world: &World, view: &ViewportView, corners: [Vec2; 2]) -> Vec<EntityId> {
    let [a, b] = corners;
    let (min, max) = (a.min(b), a.max(b));
    let is_inside = |at: Vec2| at.x >= min.x && at.x <= max.x && at.y >= min.y && at.y <= max.y;
    let mut found = Vec::new();
    for entity in world.entities().all() {
        let pose = world.get::<GlobalTransform>(entity);
        let pixels = pose.and_then(|pose| view.to_pixels(pose.position));
        if !pixels.is_some_and(is_inside) || world.is_spawned_at_runtime(entity) {
            continue;
        }
        let whole = choose_clicked(world, entity, None);
        if !found.contains(&whole) {
            found.push(whole);
        }
    }
    found
}

/// A click on a part of a prefab instance selects the whole instance first, and the part itself when the instance or
/// one of its parts is already selected.
pub fn choose_clicked(world: &World, hit: EntityId, selected: Option<EntityId>) -> EntityId {
    let Some(clicked) = find_instance_of(world, hit) else {
        return hit;
    };
    let current = selected.and_then(|entity| find_instance_of(world, entity));
    if current.is_some_and(|current| current.root == clicked.root) {
        hit
    } else {
        clicked.root
    }
}
