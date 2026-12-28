//! Terrains and what grows on them.

use std::collections::BTreeMap;
use std::sync::Arc;

use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_asset::terrain::Terrain as TerrainAsset;
use plana_asset::texture::Texture;
use plana_core::math::{Mat4, Vec2, Vec3, Vec4};
use plana_core::string_id::StringId;
use plana_physics::components::{Collider, ColliderShapeKind};
use plana_physics::terrain::{GroundCover, Terrain, TerrainLayer};
use plana_render::scene::{MeshCopies, ObjectShape, SceneObject};
use plana_render::soft_ground::SnowGround;
use plana_world::SystemParam;
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::query::Query;

use crate::frame::{AssetAccess, Frame, Shown, each_visible, placement_of};
use crate::ground_cover::{GroundUnderCover, place_ground_cover};
use crate::meshes::ObjectMaker;
use crate::terrain_mesh::{
    is_same_tile, make_terrain_material, make_terrain_tile, make_weights_texture,
};

#[derive(SystemParam)]
pub(crate) struct Terrains<'w> {
    shown: Shown<'w, Terrain>,
    colliders: Query<'w, &'static Collider>,
    covers: Query<'w, &'static GroundCover>,
}

/// What was made for the terrains and what grows on them, kept until something under it changes.
#[derive(Default)]
pub(crate) struct DrawnTerrains {
    terrains: BTreeMap<EntityId, PlacedTerrain>,
    covers: BTreeMap<EntityId, DrawnCover>,
}

struct PlacedTerrain {
    drawn: DrawnTerrain,
    place: GlobalTransform,
}

struct DrawnCover {
    made_from: GroundCover,
    ground: Option<Ground>,
    copies: Arc<MeshCopies>,
}

struct Ground {
    terrain: Arc<TerrainAsset>,
    cover_to_terrain: Mat4,
}

impl Ground {
    fn is_same(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.terrain, &other.terrain)
            && self.cover_to_terrain == other.cover_to_terrain
    }
}

impl Terrains<'_> {
    pub fn extract_terrains(
        &self,
        frame: &Frame,
        drawn: &mut DrawnTerrains,
        make: &mut ObjectMaker,
    ) {
        for (entity, place, terrain) in each_visible!(self.shown) {
            let collider = self.colliders.get(entity);
            let collider = collider.filter(|collider| collider.shape == ColliderShapeKind::Terrain);
            let Some(path) = collider.and_then(|collider| collider.terrain_asset_path.as_ref())
            else {
                continue;
            };
            let entity_id = entity.to_bits();
            let placed = drawn
                .terrains
                .entry(entity)
                .or_insert_with(|| PlacedTerrain {
                    drawn: DrawnTerrain::default(),
                    place: place.clone(),
                });
            placed.place = place.clone();
            let name = format!("engine://drawn_terrains/{entity_id}");
            placed
                .drawn
                .update(make.assets, path.as_str(), &terrain.layers, &name);

            let place = frame.drawn_at(entity, place);
            let is_mud = |layer: usize| terrain.layers.get(layer).is_some_and(TerrainLayer::is_mud);
            let mud_layers = Vec4::from([0, 1, 2, 3].map(|layer| f32::from(is_mud(layer))));
            if let Some(ground) = &placed.drawn.shown {
                lay_snow(make, entity_id, ground, mud_layers, &place);
            }
            for (part, (path, _)) in (0..).zip(&placed.drawn.tiles) {
                let shape = ObjectShape::Cooked(*path);
                let mut object = SceneObject {
                    cast_shadows: terrain.cast_shadows,
                    lod_distance_scale: make.detail.lod_distance_scale,
                    forced_lod: make.detail.forced_lod,
                    shader_params: mud_layers,
                    ..SceneObject::new(entity_id, shape, placement_of(&place))
                };
                make.motion.track(&mut object, part);
                make.scene.objects.push(object);
            }
        }
    }

    /// The places of an entity's GroundCover; none without one.
    pub fn copies_of(
        &self,
        entity: EntityId,
        place: &GlobalTransform,
        drawn: &mut DrawnTerrains,
    ) -> Option<Arc<MeshCopies>> {
        let cover = self.covers.get(entity)?;
        let ground = drawn.find_ground(place);
        if let Some(kept) = drawn.covers.get(&entity) {
            let has_same_ground = match (&kept.ground, &ground) {
                (Some(kept), Some(ground)) => kept.is_same(ground),
                (None, None) => true,
                _ => false,
            };
            if has_same_ground && kept.made_from == *cover {
                return Some(kept.copies.clone());
            }
        }
        let under_cover = ground.as_ref().map(|ground| GroundUnderCover {
            terrain: &ground.terrain,
            cover_to_terrain: ground.cover_to_terrain,
        });
        let copies = Arc::new(place_ground_cover(cover, under_cover.as_ref()));
        let made = DrawnCover {
            made_from: cover.clone(),
            ground,
            copies: copies.clone(),
        };
        drawn.covers.insert(entity, made);
        Some(copies)
    }
}

/// Snow with a depth lies on the terrain that is above or below the camera.
fn lay_snow(
    make: &mut ObjectMaker,
    entity_id: u64,
    ground: &Arc<TerrainAsset>,
    mud_layers: Vec4,
    place: &GlobalTransform,
) {
    let scene = &mut *make.scene;
    let has_snow = scene.weather.snow_cover > 0.0 && scene.weather.snow_depth_m > 0.0;
    let camera = place.inverse_transform_point3(scene.camera.world_origin);
    let is_below = || ground.sample(Vec2::new(camera.x, camera.z)).is_some();
    if !has_snow || scene.snow_ground.is_some() || !is_below() {
        return;
    }
    let placement = placement_of(place);
    scene.snow_ground = Some(SnowGround {
        terrain: ground.clone(),
        mud_layers,
        placement,
    });
    scene.objects.push(SceneObject {
        cast_shadows: false,
        ..SceneObject::new(entity_id, ObjectShape::Snow, placement)
    });
}

impl DrawnTerrains {
    pub fn forget_removed(&mut self, present: &Terrains) {
        self.terrains
            .retain(|&entity, _| present.shown.contains(entity));
        self.covers
            .retain(|&entity, _| present.covers.contains(entity));
    }

    /// The terrain that has the middle of a cover above, on or below it.
    fn find_ground(&self, cover: &GlobalTransform) -> Option<Ground> {
        self.terrains.values().find_map(|placed| {
            let terrain = placed.drawn.shown.as_ref()?;
            let place = &placed.place;
            let between = cover.position.offset_from(place.position).as_vec3();
            let cover_to_world =
                Mat4::from_scale_rotation_translation(cover.scale, cover.rotation, between);
            let terrain_to_world =
                Mat4::from_scale_rotation_translation(place.scale, place.rotation, Vec3::ZERO);
            let cover_to_terrain = terrain_to_world.inverse() * cover_to_world;
            let middle = cover_to_terrain.transform_point3(Vec3::ZERO);
            terrain.sample(Vec2::new(middle.x, middle.z))?;
            Some(Ground {
                terrain: terrain.clone(),
                cover_to_terrain,
            })
        })
    }
}

/// What one Terrain is drawn with. Only the tiles that an edit changes are made again.
#[derive(Default)]
struct DrawnTerrain {
    layers: Vec<TerrainLayer>,
    source: Option<Lease<TerrainAsset>>,
    shown: Option<Arc<TerrainAsset>>,
    weights: Option<Lease<Texture>>,
    material: Option<Lease<Material>>,
    /// The path of each and its mesh, kept loaded.
    tiles: Vec<(StringId, Lease<Mesh>)>,
}

impl DrawnTerrain {
    /// The old terrain stays until the one of another path is loaded.
    fn update(&mut self, assets: &AssetAccess, path: &str, layers: &[TerrainLayer], name: &str) {
        let source: Lease<TerrainAsset> = assets.load(path);
        let loaded = source.get().cloned();
        self.source = Some(source);
        if self.material.is_none() || self.layers != layers {
            layers.clone_into(&mut self.layers);
            let material = make_terrain_material(layers, weights_name(name));
            let material = assets.manager.add_made(&material_name(name), material);
            self.material = Some(material);
        }
        let Some(loaded) = loaded else {
            return;
        };
        let before = self.shown.replace(loaded.clone());
        if before
            .as_ref()
            .is_some_and(|before| Arc::ptr_eq(before, &loaded))
        {
            return;
        }
        self.make_tiles(assets, name, before.as_deref(), &loaded);
        if before.is_none_or(|before| before.layer_weights_rgba8 != loaded.layer_weights_rgba8) {
            let weights = make_weights_texture(&loaded);
            self.weights = Some(assets.manager.add_made(&weights_name(name), weights));
        }
    }

    fn make_tiles(
        &mut self,
        assets: &AssetAccess,
        name: &str,
        before: Option<&TerrainAsset>,
        after: &TerrainAsset,
    ) {
        let before = before.filter(|before| before.header == after.header);
        let make = |tile: [u32; 2], index: u32| {
            let mesh = make_terrain_tile(after, tile, material_name(name));
            let name = format!("{name}/tile_{index}");
            (StringId::new(&name), assets.manager.add_made(&name, mesh))
        };
        let [columns, rows] = after.header.tile_counts();
        let tiles = (0..columns * rows).map(|index| ([index % columns, index / columns], index));
        if let Some(before) = before {
            for (shown, (tile, index)) in self.tiles.iter_mut().zip(tiles) {
                if !is_same_tile(before, after, tile) {
                    *shown = make(tile, index);
                }
            }
        } else {
            self.tiles = tiles.map(|(tile, index)| make(tile, index)).collect();
        }
    }
}

fn material_name(terrain: &str) -> String {
    format!("{terrain}/material")
}
fn weights_name(terrain: &str) -> String {
    format!("{terrain}/weights")
}
