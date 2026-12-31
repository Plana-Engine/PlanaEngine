//! Takes the ground of a large level apart, so that it comes and goes with what stands on it.

use plana_asset::asset_manager::AssetManager;
use plana_asset::terrain::is_terrain;
use plana_core::asset_path::MeshPath;
use plana_core::math::{Mat4, Vec2, Vec3};
use plana_core::random::RandomStream;
use plana_core::reflect::NamedEnum as _;
use plana_core::uuid::Uuid;
use plana_physics::components::Collider;
use plana_physics::ground_cover::GroundCover;
use plana_physics::surface::SurfaceType;
use plana_world::components::{MaterialOverride, Mesh, Transform, Visibility};
use plana_world::entity::EntityId;
use plana_world::pool::{Component, Open};
use plana_world::world::World;

/// A piece of ground takes about as much time and memory as so many small things.
const THINGS_PER_PIECE: usize = 40;
/// As large as the meshes of a terrain.
const COVER_PIECE_M: f32 = 64.0;
const MOST_COVER_PER_PIECE: f32 = 1_000_000.0;

/// A mesh of a terrain.
struct GroundMesh {
    name: String,
    path: String,
    to_terrain: Mat4,
    surface: Option<SurfaceType>,
}

fn list_ground_meshes(assets: &AssetManager, mesh: &Mesh) -> Vec<GroundMesh> {
    let path = mesh.mesh_asset_path.as_deref();
    let terrain = path.filter(|path| is_terrain(path));
    let model = terrain.and_then(|path| assets.cooked_model(path));
    let nodes = model.iter().flat_map(|model| &model.nodes);
    let meshes = nodes.filter_map(|node| {
        Some(GroundMesh {
            name: node.name.clone(),
            path: node.mesh_path.clone()?,
            to_terrain: node.local_to_model,
            surface: node.surface.as_deref().and_then(SurfaceType::from_name),
        })
    });
    meshes.collect()
}

/// How large a level is, the same before and after its ground is taken apart.
pub(crate) fn count_things(world: &World, assets: &AssetManager) -> usize {
    let meshes = world.query::<&Mesh>();
    let grounds = meshes.iter().filter_map(|mesh| {
        let path = mesh.mesh_asset_path.as_deref();
        path.filter(|path| is_terrain(path))?;
        Some(list_ground_meshes(assets, mesh).len().max(1))
    });
    world.entities().count() + THINGS_PER_PIECE * grounds.sum::<usize>()
}

fn spawn_piece(
    world: &mut World,
    whole: EntityId,
    name: &str,
    place: Transform,
) -> Option<EntityId> {
    let whole_name = world.name_of(whole).to_owned();
    let uuid = Uuid::from_name(&format!("{}/{name}", world.entities().expect_uuid(whole)));
    let piece = world.spawn_with_uuid(&format!("{whole_name} {name}"), uuid)?;
    world.insert(piece, place);
    copy::<Visibility>(world, whole, piece);
    copy::<MaterialOverride>(world, whole, piece);
    Some(piece)
}

fn copy<T: Component<Key = Open> + Clone>(world: &mut World, from: EntityId, to: EntityId) {
    if let Some(value) = world.get::<T>(from).cloned() {
        world.insert(to, value);
    }
}

/// Gives each mesh of a terrain, and each part of a wide `GroundCover`, an entity of its own. What they came from stays,
/// for whoever has a link to it. Returns the pieces.
pub(crate) fn take_ground_apart(world: &mut World, assets: &AssetManager) -> Vec<EntityId> {
    let meshes = world.query::<(EntityId, &Mesh)>();
    let is_at_top = |entity: EntityId| world.parent_of(entity).is_none();
    let terrains = meshes.iter().filter(|(entity, _)| is_at_top(*entity));
    let terrains = terrains.map(|(entity, mesh)| (entity, list_ground_meshes(assets, mesh)));
    let terrains: Vec<_> = terrains.filter(|(_, pieces)| pieces.len() > 1).collect();
    let covers = world.query::<(EntityId, &GroundCover)>();
    let covers = covers
        .iter()
        .filter(|(entity, cover)| is_at_top(*entity) && cover.size_m.max_element() > COVER_PIECE_M);
    let covers: Vec<_> = covers.map(|(entity, _)| entity).collect();
    let mut made = Vec::new();
    for (terrain, pieces) in terrains {
        made.extend(take_terrain_apart(world, terrain, pieces));
    }
    for cover in covers {
        made.extend(take_cover_apart(world, cover));
    }
    made
}

fn take_terrain_apart(
    world: &mut World,
    terrain: EntityId,
    pieces: Vec<GroundMesh>,
) -> Vec<EntityId> {
    let place = world.get::<Transform>(terrain).cloned().unwrap_or_default();
    let mut made = Vec::new();
    let Some(mesh) = world.get::<Mesh>(terrain).cloned() else {
        return made;
    };
    let collider = world.get::<Collider>(terrain).cloned();
    for piece in pieces {
        let (_, _, offset) = piece.to_terrain.to_scale_rotation_translation();
        let own_place = moved(&place, offset);
        let Some(entity) = spawn_piece(world, terrain, &piece.name, own_place) else {
            continue;
        };
        let path = MeshPath::from_text(&piece.path);
        if let Some(collider) = &collider {
            let mut collider = collider.clone();
            collider.surface = piece.surface.unwrap_or(collider.surface);
            if collider.mesh_asset_path == mesh.mesh_asset_path {
                collider.mesh_asset_path = Some(path.clone());
                world.insert(entity, collider);
            }
        }
        let mesh = Mesh {
            mesh_asset_path: Some(path),
            ..mesh.clone()
        };
        world.insert(entity, mesh);
        made.push(entity);
    }
    if collider.is_some_and(|collider| collider.mesh_asset_path == mesh.mesh_asset_path) {
        world.remove::<Collider>(terrain);
    }
    world.remove::<MaterialOverride>(terrain);
    world.remove::<Mesh>(terrain);
    made
}

fn moved(place: &Transform, offset: Vec3) -> Transform {
    Transform {
        position: place.position + (place.rotation * (place.scale * offset)).as_dvec3(),
        ..place.clone()
    }
}

fn take_cover_apart(world: &mut World, whole: EntityId) -> Vec<EntityId> {
    let mut made = Vec::new();
    let place = world.get::<Transform>(whole).cloned().unwrap_or_default();
    let (Some(mesh), Some(cover)) = (
        world.get::<Mesh>(whole).cloned(),
        world.get::<GroundCover>(whole).cloned(),
    ) else {
        return made;
    };
    let counts = (cover.size_m / COVER_PIECE_M).ceil().max(Vec2::ONE);
    let size_m = cover.size_m / counts;
    // As sparse as the whole is.
    let least_spacing_m = (cover.size_m.x * cover.size_m.y / MOST_COVER_PER_PIECE).sqrt();
    for z in 0..counts.y as u32 {
        for x in 0..counts.x as u32 {
            let middle = (Vec2::new(x as f32, z as f32) + 0.5) * size_m - cover.size_m * 0.5;
            let own_place = moved(&place, Vec3::new(middle.x, 0.0, middle.y));
            let Some(entity) = spawn_piece(world, whole, &format!("{x} {z}"), own_place) else {
                continue;
            };
            world.insert(entity, mesh.clone());
            let keys = [u64::from(cover.seed), u64::from(x), u64::from(z)];
            let piece = GroundCover {
                size_m,
                spacing_m: cover.spacing_m.max(least_spacing_m),
                seed: RandomStream::from_keys(&keys).next_u64() as u32,
                ..cover.clone()
            };
            world.insert(entity, piece);
            made.push(entity);
        }
    }
    world.remove::<GroundCover>(whole);
    world.remove::<MaterialOverride>(whole);
    world.remove::<Mesh>(whole);
    made
}
