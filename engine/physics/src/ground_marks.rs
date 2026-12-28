//! What feet and bodies leave behind in snow, mud and reeds. These records are the only source: the pictures are drawn
//! from them, so they are the same again after a rewind.

use std::collections::{BTreeMap, VecDeque};
use std::sync::Arc;

use plana_core::math::{FloatExt, Vec2, Vec3, WorldPosition};
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::weather::WeatherRuntime;
use plana_world::{Resource, SystemParam};

use crate::components::PhysicsKey;
use crate::queries::{MotionMask, Physics, PhysicsQueryFilter, Raycast};
use crate::surface::SurfaceType;
use crate::terrain::Terrain;

/// Snow under a weight packs to this share of its depth.
const PACKED_SHARE: f32 = 0.15;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MarkShape {
    /// The sole of a shoe, with the toes ahead.
    LeftFoot,
    RightFoot,
    /// A groove with round ends.
    Round,
}

/// A place where the ground was pressed down.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct GroundMark {
    /// On the firm ground below the snow.
    pub center: WorldPosition,
    /// Along x and z, from the center to the end ahead.
    pub half_along_m: Vec2,
    pub half_width_m: f32,
    /// Below the surface of the snow.
    pub snow_depth_m: f32,
    pub mud_depth_m: f32,
    /// `WeatherRuntime::fallen_snow_m` at the time: what fell since then fills the mark.
    pub fallen_snow_m: f32,
    pub shape: MarkShape,
}

/// Something that went through plants here.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PlantPush {
    pub mover: Mover,
    /// Its way over the ground.
    pub from: WorldPosition,
    pub to: WorldPosition,
    pub velocity_mps: Vec3,
    pub half_width_m: f32,
    pub height_m: f32,
    /// When it was at `to`.
    pub tick: u64,
}

/// A foot, a body or one of its limbs.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Mover {
    pub entity: EntityId,
    pub part: u32,
}

#[derive(Clone, Copy, Debug)]
struct Trail {
    at: WorldPosition,
    /// The deeper one of the depths.
    depth_m: f32,
    tick: u64,
}

#[derive(Clone, Copy, Debug)]
struct Foot {
    ankle: WorldPosition,
    is_planted: bool,
    tick: u64,
}

/// The last step of legs that are not shown.
#[derive(Clone, Copy, Debug)]
struct Stride {
    from: WorldPosition,
    is_left: bool,
    tick: u64,
}

/// A foot in its shoe, as it is shown.
#[derive(Clone, Copy, Debug)]
pub struct FootPose {
    pub is_left: bool,
    pub ankle: WorldPosition,
    pub toes: WorldPosition,
    /// Compared to somebody of 1.72 m.
    pub scale: f32,
}

impl FootPose {
    pub fn lowest_y(&self) -> f64 {
        const ANKLE_ABOVE_SOLE_M: f32 = 0.085;
        const TOES_ABOVE_SOLE_M: f32 = 0.02;
        let heel_y = self.ankle.y - f64::from(ANKLE_ABOVE_SOLE_M * self.scale);
        heel_y.min(self.toes.y - f64::from(TOES_ABOVE_SOLE_M * self.scale))
    }
}

/// The newest marks; the oldest go when there are too many.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = PhysicsKey)]
pub struct GroundMarks {
    /// Shared with the snapshots of a rewind.
    full_pages: VecDeque<Arc<[GroundMark]>>,
    newest_page: Vec<GroundMark>,
    /// Counts all since the scene began.
    made_count: u64,
    trails: BTreeMap<Mover, Trail>,
    feet: BTreeMap<Mover, Foot>,
    strides: BTreeMap<Mover, Stride>,
    /// Oldest first.
    plant_pushes: Vec<PlantPush>,
}

impl GroundMarks {
    pub const MAX_MARKS: usize = 4096;
    /// Plants stand still again this long after they were pushed.
    pub const PLANT_SWAY_TICKS: u64 = 240;
    const PAGE_MARKS: usize = 64;
    const MAX_PLANT_PUSHES: usize = 256;
    /// Feet and bodies that did not touch anything for so long begin a new trail.
    const TRAIL_TICKS: u64 = 12;

    pub fn made_count(&self) -> u64 {
        self.made_count
    }
    /// Oldest first.
    pub fn iter(&self) -> impl Iterator<Item = &GroundMark> {
        let full = self.full_pages.iter().flat_map(|page| page.iter());
        full.chain(&self.newest_page)
    }
    pub fn newest(&self) -> Option<&GroundMark> {
        let full = self.full_pages.back().and_then(|page| page.last());
        self.newest_page.last().or(full)
    }
    pub fn plant_pushes(&self) -> &[PlantPush] {
        &self.plant_pushes
    }

    pub fn add(&mut self, mark: GroundMark) {
        self.newest_page.push(mark);
        self.made_count += 1;
        if self.newest_page.len() == Self::PAGE_MARKS {
            self.full_pages.push_back(self.newest_page.drain(..).collect());
            if self.full_pages.len() * Self::PAGE_MARKS > Self::MAX_MARKS {
                self.full_pages.pop_front();
            }
        }
    }

    /// Something of that width rests on the ground or goes through the snow above it. It leaves one mark per step of
    /// its way. `lifted_m` is from the firm ground to its lowest point. Returns whether this is a new touch.
    pub fn press(
        &mut self,
        mover: Mover,
        ground: &GroundUnder,
        half_width_m: f32,
        lifted_m: f32,
        tick: u64,
    ) -> bool {
        const LEAST_DEPTH_M: f32 = 0.004;
        const DEEPER_BY_M: f32 = 0.015;
        const MUD_TOUCH_M: f32 = 0.03;
        let packed_m = PACKED_SHARE * ground.snow_depth_m;
        let snow_depth_m = ground.snow_depth_m - lifted_m.max(packed_m);
        let mud_depth_m = if lifted_m < MUD_TOUCH_M {
            // A broad body sinks in less than a foot.
            ground.mud_depth_m * 0.5
        } else {
            0.0
        };
        let depth_m = snow_depth_m.max(mud_depth_m);
        if depth_m < LEAST_DEPTH_M {
            return false;
        }
        let trail = self.trails.get(&mover);
        let trail = trail.filter(|trail| tick.abs_diff(trail.tick) <= Self::TRAIL_TICKS);
        let is_new = trail.is_none();
        let from = trail.map_or(ground.position, |trail| trail.at);
        let moved_m = ground.position.offset_from(from).as_vec3();
        let step_m = (0.5 * half_width_m).max(0.05);
        let marks_step = moved_m.length() >= step_m;
        let is_deeper = trail.is_none_or(|trail| depth_m > trail.depth_m + DEEPER_BY_M);
        let trail = Trail {
            at: from,
            depth_m: trail.map_or(0.0, |trail| trail.depth_m),
            tick,
        };
        self.trails.insert(mover, trail);
        if marks_step || is_deeper {
            let half_along = moved_m * 0.5;
            self.add(GroundMark {
                center: from.translated(half_along),
                half_along_m: Vec2::new(half_along.x, half_along.z),
                half_width_m,
                snow_depth_m: snow_depth_m.max(0.0),
                mud_depth_m,
                fallen_snow_m: ground.fallen_snow_m,
                shape: MarkShape::Round,
            });
            let at = ground.position;
            self.trails.insert(mover, Trail { at, depth_m, tick });
        }
        is_new
    }

    /// The sole of a shoe, pressed down with the whole weight.
    pub fn add_footprint(
        &mut self,
        ground: &GroundUnder,
        is_left: bool,
        ahead: Vec2,
        scale: f32,
    ) -> bool {
        const HALF_LENGTH_M: f32 = 0.145;
        const HALF_WIDTH_M: f32 = 0.052;
        const LEAST_DEPTH_M: f32 = 0.004;
        let snow_depth_m = (1.0 - PACKED_SHARE) * ground.snow_depth_m;
        if snow_depth_m.max(ground.mud_depth_m) < LEAST_DEPTH_M {
            return false;
        }
        self.add(GroundMark {
            center: ground.position,
            half_along_m: ahead.normalize_or_zero() * (HALF_LENGTH_M * scale),
            half_width_m: HALF_WIDTH_M * scale,
            snow_depth_m,
            mud_depth_m: ground.mud_depth_m,
            fallen_snow_m: ground.fallen_snow_m,
            shape: if is_left {
                MarkShape::LeftFoot
            } else {
                MarkShape::RightFoot
            },
        });
        true
    }

    /// Follows a foot: it leaves a print where it is put down and a groove where it goes through deep snow. Returns
    /// whether it was put down now.
    pub fn follow_foot(
        &mut self,
        mover: Mover,
        foot: &FootPose,
        ground: &GroundUnder,
        time: &FixedTime,
    ) -> bool {
        const PLANTED_MPS: f32 = 0.6;
        const LIFTED_MPS: f32 = 1.2;
        const TOUCHES_M: f32 = 0.05;
        let tick = time.tick;
        let last = self.feet.get(&mover).copied();
        let last = last.filter(|last| tick.abs_diff(last.tick) <= Self::TRAIL_TICKS);
        let moved_m = last.map_or(Vec3::ZERO, |last| foot.ankle.offset_from(last.ankle).as_vec3());
        let speed_mps = Vec2::new(moved_m.x, moved_m.z).length() / time.delta_sec;
        let lifted_m = (foot.lowest_y() - ground.position.y) as f32;
        let was_planted = last.is_some_and(|last| last.is_planted);
        let limit_mps = if was_planted { LIFTED_MPS } else { PLANTED_MPS };
        let is_planted = lifted_m < TOUCHES_M * foot.scale && speed_mps < limit_mps;
        let is_put_down = is_planted && !was_planted;
        if is_put_down {
            let ahead = foot.toes.offset_from(foot.ankle).as_vec3();
            self.add_footprint(ground, foot.is_left, Vec2::new(ahead.x, ahead.z), foot.scale);
        } else if !is_planted && lifted_m < ground.snow_depth_m {
            const HALF_WIDTH_M: f32 = 0.045;
            self.press(mover, ground, HALF_WIDTH_M * foot.scale, lifted_m, tick);
        }
        let ankle = foot.ankle;
        let foot = Foot {
            ankle,
            is_planted,
            tick,
        };
        self.feet.insert(mover, foot);
        is_put_down
    }

    /// Prints for somebody whose legs are not shown: one per stride, left and right in turn. Returns where the foot
    /// was put down now.
    pub fn follow_unseen_feet(
        &mut self,
        mover: Mover,
        ground: &GroundUnder,
        velocity_mps: Vec3,
        tick: u64,
    ) -> Option<WorldPosition> {
        const WALKING_STRIDE_M: f32 = 0.45;
        const STRIDE_PER_SPEED_SEC: f32 = 0.16;
        const HALF_STANCE_M: f32 = 0.09;
        const JUMPED_M: f32 = 3.0;
        let speed_mps = velocity_mps.length();
        let stride_m = WALKING_STRIDE_M + STRIDE_PER_SPEED_SEC * speed_mps;
        let start = Stride {
            from: ground.position,
            is_left: false,
            tick,
        };
        let stride = self.strides.entry(mover).or_insert(start);
        stride.tick = tick;
        let came_m = ground.position.offset_from(stride.from).as_vec3().length();
        if came_m < stride_m {
            return None;
        }
        stride.from = ground.position;
        stride.is_left = !stride.is_left;
        let is_left = stride.is_left;
        if came_m > JUMPED_M {
            return None;
        }
        let ahead = Vec2::new(velocity_mps.x, velocity_mps.z).normalize_or_zero();
        let aside_m = if is_left { -HALF_STANCE_M } else { HALF_STANCE_M };
        let aside = Vec3::new(-ahead.y, 0.0, ahead.x) * aside_m;
        let position = ground.position.translated(aside);
        self.add_footprint(&GroundUnder { position, ..*ground }, is_left, ahead, 1.0);
        Some(position)
    }

    /// Something goes through plants. Its way goes on from where it was in the last tick.
    pub fn push_plants(&mut self, mut push: PlantPush) {
        const STEP_M: f32 = 0.2;
        const JUMPED_M: f32 = 1.0;
        let length_m = |from: WorldPosition, to: WorldPosition| to.offset_from(from).as_vec3().length();
        let is_same = |kept: &&mut PlantPush| kept.mover == push.mover;
        if let Some(last) = self.plant_pushes.iter_mut().rev().find(is_same)
            && push.tick.abs_diff(last.tick) <= 1
            && length_m(last.to, push.to) < JUMPED_M
        {
            if length_m(last.from, push.to) < STEP_M {
                let from = last.from;
                *last = PlantPush { from, ..push };
                return;
            }
            push.from = last.to;
        }
        if self.plant_pushes.len() == Self::MAX_PLANT_PUSHES {
            self.plant_pushes.remove(0);
        }
        self.plant_pushes.push(push);
    }

    pub fn forget_old(&mut self, tick: u64) {
        self.trails
            .retain(|_, trail| tick.abs_diff(trail.tick) <= Self::TRAIL_TICKS);
        self.feet
            .retain(|_, foot| tick.abs_diff(foot.tick) <= Self::TRAIL_TICKS);
        self.strides
            .retain(|_, stride| tick.abs_diff(stride.tick) <= Self::TRAIL_TICKS);
        self.plant_pushes
            .retain(|push| tick.abs_diff(push.tick) <= Self::PLANT_SWAY_TICKS);
    }
}

/// What somebody stands on.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct GroundUnder {
    /// On the firm ground below the snow.
    pub position: WorldPosition,
    pub surface: SurfaceType,
    pub snow_depth_m: f32,
    pub fallen_snow_m: f32,
    /// How deep a foot sinks into the mud here.
    pub mud_depth_m: f32,
    /// From 0 to 1.
    pub wetness: f32,
}

/// The ground below a place with what the weather made of it.
#[derive(SystemParam)]
pub struct Grounds<'w> {
    physics: Physics<'w>,
    weathers: Query<'w, &'static WeatherRuntime>,
    terrains: Query<'w, (&'static Terrain, &'static GlobalTransform)>,
}

impl Grounds<'_> {
    /// Else nothing leaves marks in this scene.
    pub fn can_be_soft(&self) -> bool {
        let is_snowy = |weather: &WeatherRuntime| weather.snow_depth_m() > 0.0;
        self.weathers.first().is_some_and(is_snowy)
            || (self.terrains.iter())
                .any(|(terrain, _)| terrain.layers.iter().any(|layer| layer.mud_depth_m > 0.0))
    }

    /// Nothing over a hole and over what moves.
    pub fn below(
        &self,
        from: WorldPosition,
        reach_m: f32,
        ignore: &[EntityId],
    ) -> Option<GroundUnder> {
        const ROOF_M: f64 = 40.0;
        let filter = PhysicsQueryFilter {
            layers: self.physics.world().wall_layers(),
            motions: MotionMask::STATIC,
            ignore,
            ..PhysicsQueryFilter::default()
        };
        let hit = self.physics.raycast_closest(&Raycast {
            origin: from,
            max_distance_m: f64::from(reach_m),
            filter,
            ..Raycast::default()
        })?;
        let mut ground = GroundUnder {
            position: hit.position,
            surface: hit.surface,
            snow_depth_m: 0.0,
            fallen_snow_m: 0.0,
            mud_depth_m: 0.0,
            wetness: 0.0,
        };
        let sinks_m = self.sinking_depth_m(hit.entity, hit.position);
        let weather = self.weathers.first();
        if sinks_m <= 0.0 && weather.is_none() {
            return Some(ground);
        }
        let is_open = || {
            let roof = Raycast {
                origin: from,
                direction: Vec3::Y,
                max_distance_m: ROOF_M,
                filter,
            };
            self.physics.raycast_closest(&roof).is_none()
        };
        if let Some(weather) = weather.filter(|_| is_open()) {
            let upward = hit.normal.y.smoothstep(0.5, 0.8);
            ground.snow_depth_m = weather.snow_depth_m() * upward;
            ground.fallen_snow_m = weather.fallen_snow_m;
            ground.wetness = weather.ground_wetness_ratio;
        }
        const DRY_SHARE: f32 = 0.25;
        ground.mud_depth_m = sinks_m * DRY_SHARE.lerp(1.0, ground.wetness);
        Some(ground)
    }

    fn sinking_depth_m(&self, entity: EntityId, at: WorldPosition) -> f32 {
        let Some((terrain, place)) = self.terrains.get(entity) else {
            return 0.0;
        };
        if terrain.layers.iter().all(|layer| layer.mud_depth_m <= 0.0) {
            return 0.0;
        }
        let in_terrain = place.inverse_transform_point3(at);
        let form = self.physics.world().terrain_of(entity);
        let sample = form.and_then(|form| form.sample(Vec2::new(in_terrain.x, in_terrain.z)));
        sample.map_or(0.0, |sample| {
            let layers = terrain.layers.iter().zip(sample.layer_weights);
            layers
                .map(|(layer, weight)| layer.mud_depth_m * weight)
                .sum()
        })
    }
}
