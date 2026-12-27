//! Which water is at a place, and how it moves there.

use plana_asset::sea_shore::SeaShoreMap;
use plana_core::math::{DVec2, Vec2, Vec3, WorldPosition, smoothstep};
use plana_world::SystemParam;
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::{Entities, World};

use crate::components::{RiverRuntime, Sea, SeaRuntime, SeaShoreRuntime, StillWater};
use crate::sea_waves::{GRAVITY_MPS2, SeaPoint};
use crate::shore_waves::{ShoreWater, ShoreWaveTrain, find_shore_water, wind_waves_left};

#[derive(Clone, Copy, Debug)]
pub struct WaterInfo {
    pub water: EntityId,
    /// The point of the surface above or below the position asked for.
    pub surface: WorldPosition,
    pub depth_m: f32,
    pub velocity_mps: Vec3,
    pub normal: Vec3,
    /// The surface goes up and down.
    pub has_waves: bool,
    /// How hard the water breaks up here, 0 to 1.
    pub breaking: f32,
}

type MovingSea = (
    EntityId,
    &'static Sea,
    &'static SeaRuntime,
    &'static GlobalTransform,
);

/// All waters of the world, as the parameter of a system.
#[derive(SystemParam)]
pub struct Waters<'w> {
    entities: &'w Entities,
    rivers: Query<'w, (EntityId, &'static RiverRuntime, &'static GlobalTransform)>,
    pools: Query<'w, (EntityId, &'static StillWater, &'static GlobalTransform)>,
    seas: Query<'w, MovingSea>,
    beaches: Query<'w, (&'static SeaShoreRuntime, &'static GlobalTransform)>,
}

/// Water at a place, in the space of its entity.
struct LocalWater {
    surface_m: Vec3,
    depth_m: f32,
    velocity_mps: Vec3,
    normal: Vec3,
    has_waves: bool,
    breaking: f32,
}

impl<'w> Waters<'w> {
    /// Outside systems.
    pub fn of(world: &'w World) -> Self {
        Self {
            entities: world.entities(),
            rivers: world.query(),
            pools: world.query(),
            seas: world.query(),
            beaches: world.query(),
        }
    }

    /// The water above or below the position; none over dry ground and below the bottom of the water. Where waters lie
    /// over each other, the one whose surface is nearest.
    pub fn find(&self, position: WorldPosition) -> Option<WaterInfo> {
        // The baked bottom is an average over each cell, so what lies on the real ground can be a little below it.
        const BOTTOM_TOLERANCE_M: f32 = 0.5;
        let rivers = (self.rivers.iter()).map(|(entity, river, place)| {
            (entity, place, river_at(river, to_local(place, position)))
        });
        let pools = (self.pools.iter())
            .map(|(entity, pool, place)| (entity, place, pool_at(pool, to_local(place, position))));
        let seas = (self.seas.iter()).map(|(entity, sea, moving, place)| {
            (entity, place, self.sea_at(sea, moving, place, position))
        });
        let distance_m = |water: &WaterInfo| (water.surface.y - position.y).abs();
        rivers
            .chain(pools)
            .chain(seas)
            .filter_map(|(entity, place, water)| {
                let water = water?;
                Some(WaterInfo {
                    water: entity,
                    surface: place.transform_point3(water.surface_m),
                    depth_m: water.depth_m * place.scale.y,
                    velocity_mps: place.transform_vector(water.velocity_mps),
                    normal: place.rotation * water.normal,
                    has_waves: water.has_waves,
                    breaking: water.breaking,
                })
            })
            .filter(|water| {
                position.y >= water.surface.y - f64::from(water.depth_m + BOTTOM_TOLERANCE_M)
            })
            .reduce(|nearest, water| {
                if distance_m(&water) < distance_m(&nearest) {
                    water
                } else {
                    nearest
                }
            })
    }

    fn sea_at(
        &self,
        sea: &Sea,
        moving: &SeaRuntime,
        place: &GlobalTransform,
        position: WorldPosition,
    ) -> Option<LocalWater> {
        let local = to_local(place, position);
        let (surface, waves) = (moving.surface.as_ref()?, moving.waves.as_ref()?);
        if !is_inside(local, sea.half_extents_xz_m) {
            return None;
        }
        let at = DVec2::new(local.x.into(), local.z.into());
        let beach = self.entities.resolve(&moving.beach);
        let beach = beach.and_then(|beach| self.beaches.get(beach));
        let ashore = beach.and_then(|(beach, beach_place)| {
            let shore = Shore {
                map: beach.map.as_ref()?,
                place: beach_place,
                waves: waves.shore_waves(),
                sea_level_y: place.position.y,
            };
            Some((shore.find(position, surface.time_sec)?, beach_place))
        });
        let Some((shore, beach_place)) = ashore else {
            let point = surface.find_at(at, Vec3::splat(1.0));
            return Some(sea_water(local, &point, sea.depth_m));
        };
        if !shore.water.is_wet() {
            return None;
        }
        let point = surface.find_at(at, wind_waves_left(shore.water.depth_m));
        let height_m = shore.water.surface_height_m(point.offset_m.y);
        let to_sea = place.rotation.inverse() * beach_place.rotation;
        let climb = climb_of(point.slope) - to_sea * Vec3::new(shore.slope.x, 0.0, shore.slope.y);
        Some(LocalWater {
            surface_m: Vec3::new(local.x, height_m, local.z),
            depth_m: shore.water.depth_m + height_m,
            velocity_mps: point.velocity_mps + to_sea * shore.velocity_mps,
            normal: climb.normalize(),
            has_waves: true,
            breaking: shore.water.breaking,
        })
    }
}

fn to_local(place: &GlobalTransform, position: WorldPosition) -> Vec3 {
    let offset = place.rotation.inverse() * position.offset_from(place.position).as_vec3();
    Vec3::new(
        offset.x / place.scale.x,
        offset.y / place.scale.y,
        offset.z / place.scale.z,
    )
}

fn is_inside(local: Vec3, half_extents_xz_m: Vec2) -> bool {
    local.x.abs() <= half_extents_xz_m.x && local.z.abs() <= half_extents_xz_m.y
}

fn river_at(river: &RiverRuntime, local: Vec3) -> Option<LocalWater> {
    let sample = (river.flow.as_ref()?.map).sample(Vec2::new(local.x, local.z))?;
    let speed_mps = sample.velocity_xz_mps.length();
    Some(LocalWater {
        surface_m: Vec3::new(local.x, sample.surface_height_m, local.z),
        depth_m: sample.depth_m,
        velocity_mps: Vec3::new(sample.velocity_xz_mps.x, 0.0, sample.velocity_xz_mps.y),
        normal: Vec3::UP,
        has_waves: false,
        breaking: smoothstep(0.25, 0.7, sample.foam) * smoothstep(1.0, 2.4, speed_mps),
    })
}

fn pool_at(pool: &StillWater, local: Vec3) -> Option<LocalWater> {
    is_inside(local, pool.half_extents_xz_m).then(|| LocalWater {
        surface_m: Vec3::new(local.x, 0.0, local.z),
        depth_m: pool.depth_m,
        velocity_mps: Vec3::ZERO,
        normal: Vec3::UP,
        has_waves: false,
        breaking: 0.0,
    })
}

fn sea_water(local: Vec3, point: &SeaPoint, depth_m: f32) -> LocalWater {
    LocalWater {
        surface_m: Vec3::new(local.x, point.offset_m.y, local.z),
        depth_m: depth_m + point.offset_m.y,
        velocity_mps: point.velocity_mps,
        normal: climb_of(point.slope).normalize(),
        has_waves: true,
        breaking: 0.0,
    }
}

/// Out of a surface that climbs this much along x and z.
fn climb_of(slope: Vec2) -> Vec3 {
    Vec3::new(-slope.x, 1.0, -slope.y)
}

struct Shore<'a> {
    map: &'a SeaShoreMap,
    place: &'a GlobalTransform,
    waves: ShoreWaveTrain,
    sea_level_y: f64,
}

/// In the space of the beach.
struct MovingShore {
    water: ShoreWater,
    /// Of the water the shore waves carry.
    velocity_mps: Vec3,
    slope: Vec2,
}

impl Shore<'_> {
    /// None where the sea is open.
    fn find(&self, position: WorldPosition, time_sec: f64) -> Option<MovingShore> {
        const STEP_M: f32 = 0.1;
        const STEP_SEC: f32 = 0.05;
        let local = to_local(self.place, position);
        let level_m = (self.sea_level_y - self.place.position.y) as f32;
        let find = |x: f32, z: f32, later_sec: f32| {
            let place = Vec2::new(local.x + x, local.z + z);
            let time_sec = time_sec + f64::from(later_sec);
            find_shore_water(self.map, self.waves, place, level_m, time_sec)
        };
        let now = find(0.0, 0.0, 0.0)?;
        let still = MovingShore {
            water: now,
            velocity_mps: Vec3::ZERO,
            slope: Vec2::ZERO,
        };
        if !now.is_wet() {
            return Some(still);
        }
        let beside = (
            find(STEP_M, 0.0, 0.0),
            find(0.0, STEP_M, 0.0),
            find(0.0, 0.0, STEP_SEC),
        );
        let (Some(along_x), Some(along_z), Some(later)) = beside else {
            return Some(still);
        };
        let height_m = now.surface_height_m(0.0);
        let travel = Vec3::new(now.travel_xz.x, 0.0, now.travel_xz.y);
        let velocity_mps = if now.sheet_height_m > now.height_m {
            travel * ((later.run_up_m - now.run_up_m) / STEP_SEC)
        } else {
            const LEAST_DEPTH_M: f32 = 0.05;
            let along_mps = height_m * (GRAVITY_MPS2 / now.depth_m.max(LEAST_DEPTH_M)).sqrt();
            let rise_mps = (later.surface_height_m(0.0) - height_m) / STEP_SEC;
            travel * along_mps + Vec3::UP * rise_mps
        };
        let slope = if along_x.is_wet() && along_z.is_wet() {
            let climb = |beside: ShoreWater| (beside.surface_height_m(0.0) - height_m) / STEP_M;
            Vec2::new(climb(along_x), climb(along_z))
        } else {
            Vec2::ZERO
        };
        Some(MovingShore {
            water: now,
            velocity_mps,
            slope,
        })
    }
}
