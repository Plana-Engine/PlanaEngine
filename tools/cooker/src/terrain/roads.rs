//! Roads: strips of triangles over a bed that the ground makes for them. Where the ground is far above a road, it runs
//! through a tunnel.

use std::collections::{BTreeMap, HashMap};
use std::f32::consts::{PI, TAU};

use plana_core::Reflect;
use plana_core::asset_path::MaterialPath;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3};
use plana_core::reader::JsonObjectReader;

use super::heights::Heights;
use super::surface::tile_of;
use super::volume::{Piece, Section, ShapeChange};
use crate::format::{ExtraVertex, vertex_flag};
use crate::mesh::{RawMesh, RawVertex, Submesh};

/// Between two places that a road is worked out at.
const STEP_M: f32 = 2.0;
/// How far the ground lies below the road.
const BED_M: f32 = 0.12;
/// The ground stays flat this far beside the road.
const SHOULDER_M: f32 = 1.0;
/// Of the ground that is cut away or heaped up for the road.
const BANK_SLOPE: f32 = 1.0 / 1.5;
/// The edge of the road goes down into the ground over this width and depth.
const EDGE_M: Vec2 = Vec2::new(0.35, -0.3);
/// Waves of the ground shorter than about this are not in the road.
const SMOOTH_WAVE_M: f32 = 80.0;
/// Between the wall of a tunnel and the road.
const TUNNEL_SIDE_M: f32 = 0.8;
const TUNNEL_CLEARANCE_M: f32 = 5.0;
/// With less ground than this over a tunnel, the road runs in the open.
const LEAST_COVER_M: f32 = 3.0;
const SHORTEST_TUNNEL_M: f32 = 12.0;
const CORNER_RADIUS_M: f32 = 4.0;

/// A point that the middle of a road runs through
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct RoadPoint {
    /// From the middle of the terrain. Two roads with a point at the same place meet there
    #[field(required)]
    pub position_xz_m: Vec2,
    /// As the height image counts it. Without it the road lies on the ground; between two points with a height it runs
    /// from one to the other, through hills and over hollows
    pub height_m: Option<f32>,
}

/// A road
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct RoadLook {
    /// Its picture covers the width of the road from left to right, seen in the direction of its points
    #[field(required)]
    pub material_asset_path: MaterialPath,
    /// Where three or more ways meet, without lane markings; the road's own material when it is left out
    pub junction_material_asset_path: Option<MaterialPath>,
    /// How much of the road one repeat of the picture covers
    #[field(default = 8.0, at_least = 0.1)]
    pub texture_length_m: f32,
    #[field(default = 8.0, at_least = 1.0)]
    pub width_m: f32,
}

#[derive(Clone, Debug)]
pub struct RoadDescription {
    pub points: Vec<RoadPoint>,
    pub look: RoadLook,
    /// The name of a `SurfaceType`.
    pub surface: String,
    /// The ground material on the walls of its tunnels.
    pub tunnel_layer: usize,
}

impl RoadDescription {
    pub fn read(road: &JsonObjectReader, tunnel_layer: usize) -> Result<Self> {
        let points: Vec<RoadPoint> = road.array("points", JsonObjectReader::fields)?;
        let stands_still = |pair: &[RoadPoint]| {
            pair[0].position_xz_m.distance(pair[1].position_xz_m) < 0.5 * STEP_M
        };
        if points.len() < 2 || points.windows(2).any(stands_still) {
            let message = format_args!("needs 2 or more points, at least {STEP_M} m apart");
            return Err(road.error("points", message));
        }
        let look = RoadLook {
            material_asset_path: road.required("material_asset_path")?,
            junction_material_asset_path: road.get("junction_material_asset_path")?,
            texture_length_m: road.get_or("texture_length_m", 8.0)?,
            width_m: road.get_or("width_m", 8.0)?,
        };
        Ok(Self {
            points,
            look,
            surface: road.get_or("surface", "Asphalt".to_owned())?,
            tunnel_layer,
        })
    }
    fn half_width_m(&self) -> f32 {
        0.5 * self.look.width_m
    }
}

/// The middle of a road at one place.
#[derive(Clone, Copy, Debug)]
struct Station {
    at: Vec3,
    /// The direction of the road, seen from above.
    ahead: Vec2,
    /// From the start of the road.
    along_m: f32,
}

impl Station {
    fn between(a: &Self, b: &Self, share: f32) -> Self {
        Self {
            at: a.at.lerp(b.at, share),
            ahead: a.ahead.lerp(b.ahead, share).normalize_or(a.ahead),
            along_m: a.along_m + (b.along_m - a.along_m) * share,
        }
    }
    /// A place beside the middle, to the right when `aside_m` is above zero.
    fn beside(&self, aside_m: f32) -> Vec3 {
        let right = Vec2::new(-self.ahead.y, self.ahead.x);
        self.at + Vec3::new(right.x, 0.0, right.y) * aside_m
    }
}

struct Course {
    stations: Vec<Station>,
    /// The station of each point of the road.
    points: Vec<usize>,
    /// Which stations are in a tunnel.
    is_under: Vec<bool>,
}

/// A curve through the points: centripetal Catmull-Rom, which makes no loops.
fn run_through(points: &[RoadPoint]) -> (Vec<Vec2>, Vec<usize>) {
    let at = |index: usize| points[index].position_xz_m;
    let last = points.len() - 1;
    let mut curve = vec![at(0)];
    let mut stations = vec![0];
    for part in 0..last {
        let (b, c) = (at(part), at(part + 1));
        let a = if part == 0 { b * 2.0 - c } else { at(part - 1) };
        let d = if part + 1 == last {
            c * 2.0 - b
        } else {
            at(part + 2)
        };
        let knot = |from: Vec2, to: Vec2| from.distance(to).sqrt().max(1e-3);
        let (ab, bc, cd) = (knot(a, b), knot(b, c), knot(c, d));
        let steps = (b.distance(c) / STEP_M).ceil().max(1.0) as u32;
        for step in 1..steps {
            let t = ab + bc * step as f32 / steps as f32;
            let mix = |from: Vec2, to: Vec2, start: f32, end: f32| {
                from.lerp(to, (t - start) / (end - start))
            };
            let first = mix(a, b, 0.0, ab);
            let second = mix(b, c, ab, ab + bc);
            let third = mix(c, d, ab + bc, ab + bc + cd);
            let near = mix(first, second, 0.0, ab + bc);
            let far = mix(second, third, ab, ab + bc + cd);
            curve.push(mix(near, far, ab, ab + bc));
        }
        curve.push(c);
        stations.push(curve.len() - 1);
    }
    (curve, stations)
}

/// Solves a system of equations in which each unknown meets only the two before and the two after it. `rows` holds the
/// factor of the unknown itself and of the next two.
fn solve_banded(rows: &[[f64; 3]], right: &[f64]) -> Vec<f64> {
    let count = rows.len();
    let mut pivots = vec![[0.0; 3]; count];
    let mut solved = right.to_vec();
    for row in 0..count {
        let [mut own, mut next, after] = rows[row];
        for (back, step) in [(1, 1), (2, 2)] {
            if row >= back {
                let above = pivots[row - back];
                let factor = above[step] / above[0];
                own -= factor * above[step];
                if step == 1 {
                    next -= factor * above[2];
                }
                solved[row] -= factor * solved[row - back];
            }
        }
        pivots[row] = [own, next, after];
    }
    for row in (0..count).rev() {
        let mut value = solved[row];
        for step in 1..=2 {
            if row + step < count {
                value -= pivots[row][step] * solved[row + step];
            }
        }
        solved[row] = value / pivots[row][0];
    }
    solved
}

/// Heights near `wanted_m` that bend little. `pull` says how much each counts; `held` ones are met.
fn smooth_heights(wanted_m: &[f32], pull: &[f64], held: &[(usize, f32)]) -> Vec<f32> {
    let stiffness = f64::from(SMOOTH_WAVE_M / (TAU * STEP_M)).powi(4);
    let mut rows = vec![[0.0; 3]; wanted_m.len()];
    let mut right = vec![0.0; wanted_m.len()];
    for (index, (&wanted, &pull)) in wanted_m.iter().zip(pull).enumerate() {
        rows[index][0] += pull;
        right[index] += pull * f64::from(wanted);
    }
    for &(index, height_m) in held {
        const HELD: f64 = 1e9;
        rows[index][0] += HELD;
        right[index] += HELD * f64::from(height_m);
    }
    for middle in 1..wanted_m.len().saturating_sub(1) {
        let bend = [1.0, -2.0, 1.0];
        for a in 0..3 {
            for b in a..3 {
                rows[middle - 1 + a][b - a] += stiffness * bend[a] * bend[b];
            }
        }
    }
    let solved = solve_banded(&rows, &right);
    solved.into_iter().map(|height| height as f32).collect()
}

type Place = [i64; 2];

fn place_of(point: &RoadPoint) -> Place {
    let centimeters = (point.position_xz_m * 100.0).round();
    [centimeters.x as i64, centimeters.y as i64]
}

/// The way of the road from a place where roads meet.
#[derive(Clone, Copy, Debug)]
struct Arm {
    road: usize,
    station: usize,
    /// 1 when it runs with the points of the road, -1 against them.
    step: isize,
}

fn find_meetings(roads: &[RoadDescription], courses: &[Course]) -> BTreeMap<Place, Vec<Arm>> {
    let mut meetings: BTreeMap<Place, Vec<Arm>> = BTreeMap::new();
    for (road, (description, course)) in roads.iter().zip(courses).enumerate() {
        for (point, &station) in description.points.iter().zip(&course.points) {
            let arms = meetings.entry(place_of(point)).or_default();
            if station > 0 {
                arms.push(Arm {
                    road,
                    station,
                    step: -1,
                });
            }
            if station + 1 < course.stations.len() {
                arms.push(Arm {
                    road,
                    station,
                    step: 1,
                });
            }
        }
    }
    meetings
}

fn plan_courses(roads: &[RoadDescription], heights: &Heights) -> Vec<Course> {
    let mut wanted_of = Vec::new();
    let mut curves = Vec::new();
    for road in roads {
        let (curve, points) = run_through(&road.points);
        let wanted: Vec<f32> = curve
            .iter()
            .map(|&at| heights.sample(at).height_m)
            .collect();
        let mut pull = vec![1.0; curve.len()];
        let ends = road.points.windows(2).zip(points.windows(2));
        for (pair, stations) in ends {
            if pair.iter().all(|point| point.height_m.is_some()) {
                pull[stations[0]..=stations[1]].fill(1e-6);
            }
        }
        wanted_of.push((wanted, pull));
        curves.push((curve, points));
    }
    // Roads that meet do so at one height: the given one, or the mean of what each would have alone.
    let mut met: BTreeMap<Place, Vec<(f32, bool)>> = BTreeMap::new();
    for ((road, (wanted, pull)), (_, points)) in roads.iter().zip(&wanted_of).zip(&curves) {
        let given = || road.points.iter().zip(points);
        let held: Vec<_> = given()
            .filter_map(|(point, &station)| Some((station, point.height_m?)))
            .collect();
        let alone = smooth_heights(wanted, pull, &held);
        for (point, &station) in given() {
            let height_m = point.height_m.unwrap_or(alone[station]);
            let entry = met.entry(place_of(point)).or_default();
            entry.push((height_m, point.height_m.is_some()));
        }
    }
    let height_at = |point: &RoadPoint| {
        let all = &met[&place_of(point)];
        let is_given = all.iter().any(|(_, is_given)| *is_given);
        let counted = all.iter().filter(|(_, given)| *given == is_given);
        let counted: Vec<f32> = counted.map(|(height_m, _)| *height_m).collect();
        (is_given || all.len() > 1).then(|| counted.iter().sum::<f32>() / counted.len() as f32)
    };
    let roads = roads.iter().zip(wanted_of).zip(curves);
    let courses = roads.map(|((road, (wanted, pull)), (curve, points))| {
        let held: Vec<_> = (road.points.iter().zip(&points))
            .filter_map(|(point, &station)| Some((station, height_at(point)?)))
            .collect();
        let heights_m = smooth_heights(&wanted, &pull, &held);
        let mut along_m = 0.0;
        let last = curve.len() - 1;
        let stations = curve.iter().zip(&heights_m).enumerate();
        let stations = stations.map(|(index, (&at, &height_m))| {
            let before = curve[index.saturating_sub(1)];
            along_m += at.distance(before);
            Station {
                at: Vec3::new(at.x, height_m, at.y),
                ahead: (curve[(index + 1).min(last)] - before).normalize_or(Vec2::X),
                along_m,
            }
        });
        let stations: Vec<_> = stations.collect();
        let is_under = find_tunnels(road, &stations, &wanted);
        Course {
            stations,
            points,
            is_under,
        }
    });
    courses.collect()
}

/// Half the width of a tunnel and the height of its straight walls.
fn tunnel_section(road: &RoadDescription) -> (f32, f32) {
    let half_width_m = road.half_width_m() + TUNNEL_SIDE_M;
    (half_width_m, (TUNNEL_CLEARANCE_M - half_width_m).max(1.5))
}

fn find_tunnels(road: &RoadDescription, stations: &[Station], ground_m: &[f32]) -> Vec<bool> {
    let (half_width_m, wall_m) = tunnel_section(road);
    let least_m = half_width_m + wall_m + LEAST_COVER_M;
    let places = stations.iter().zip(ground_m);
    let mut is_under: Vec<bool> = places
        .map(|(station, ground_m)| ground_m - station.at.y > least_m)
        .collect();
    // A short hollow over a tunnel does not open it, and a tunnel is not built for a few steps.
    for unwanted in [false, true] {
        let mut first = 0;
        while first < is_under.len() {
            let kind = is_under[first];
            let end = (first..is_under.len())
                .find(|&index| is_under[index] != kind)
                .unwrap_or(is_under.len());
            let length_m = stations[end - 1].along_m - stations[first].along_m;
            let is_inside = first > 0 && end < is_under.len();
            if kind == unwanted && is_inside && length_m < SHORTEST_TUNNEL_M {
                is_under[first..end].fill(!kind);
            }
            first = end;
        }
    }
    is_under
}

/// The nearest place of a road in the open: how far it is, and the height of the road there.
struct Nearest {
    distance_m: f32,
    height_m: f32,
}

/// How far a place is from a triangle, seen from above, and the height of the triangle at the nearest point.
fn nearest_on(triangle: &[Vec3; 3], at: Vec2) -> Nearest {
    let flat = triangle.map(|corner| Vec2::new(corner.x, corner.z));
    let sides = [(0, 1), (1, 2), (2, 0)];
    let area = (flat[1] - flat[0]).perp_dot(flat[2] - flat[0]);
    let shares =
        sides.map(|(a, b)| (flat[b] - flat[a]).perp_dot(at - flat[a]) / area.abs().max(1e-6));
    let shares = shares.map(|share| share * area.signum());
    if shares.iter().all(|share| *share >= 0.0) {
        return Nearest {
            distance_m: 0.0,
            height_m: shares[1] * triangle[0].y
                + shares[2] * triangle[1].y
                + shares[0] * triangle[2].y,
        };
    }
    let on_side = |(a, b): (usize, usize)| {
        let way = flat[b] - flat[a];
        let share = (at - flat[a]).dot(way) / way.length_squared().max(1e-6);
        let share = share.clamp(0.0, 1.0);
        Nearest {
            distance_m: at.distance(flat[a] + way * share),
            height_m: triangle[a].y + (triangle[b].y - triangle[a].y) * share,
        }
    };
    let nearest = sides.map(on_side).into_iter();
    let nearest = nearest.min_by(|a, b| a.distance_m.total_cmp(&b.distance_m));
    nearest.expect("a triangle has sides")
}

/// Makes the bed of a place where roads meet.
fn shape_ground_of_meeting(paving: &[[Vec3; 3]], heights: &mut Heights) {
    const BANK_M: f32 = 12.0;
    let corners = || paving.iter().flatten().map(|at| Vec2::new(at.x, at.z));
    let low = corners().fold(Vec2::INFINITY, Vec2::min) - BANK_M;
    let high = corners().fold(Vec2::NEG_INFINITY, Vec2::max) + BANK_M;
    let last = heights.cell_counts().map(|count| count as f32);
    let last = Vec2::from_array(last);
    let low = heights.to_cells(low).ceil().clamp(Vec2::ZERO, last);
    let high = heights.to_cells(high).floor().clamp(Vec2::ZERO, last);
    let flat_m = SHOULDER_M.max(1.5 * heights.cell_size_m);
    for z in low.y as u32..=high.y as u32 {
        for x in low.x as u32..=high.x as u32 {
            let at = heights.corner_xz_m([x, z]);
            let nearest = paving.iter().map(|triangle| nearest_on(triangle, at));
            let nearest = nearest.min_by(|a, b| a.distance_m.total_cmp(&b.distance_m));
            let Some(nearest) = nearest.filter(|nearest| nearest.distance_m < BANK_M) else {
                continue;
            };
            let bank_m = (nearest.distance_m - flat_m).max(0.0) * BANK_SLOPE;
            let bed_m = nearest.height_m - BED_M;
            let index = heights.index_of([x, z]);
            let height_m = &mut heights.of_corners_m[index];
            *height_m = height_m.clamp(bed_m - bank_m, bed_m + bank_m);
        }
    }
}

/// Cuts and heaps up the ground to a bed under the road.
fn shape_ground(roads: &[RoadDescription], courses: &[Course], heights: &mut Heights) {
    const MOST_BANK_M: f32 = 30.0;
    let mut nearest_of_roads = Vec::new();
    for (road, course) in roads.iter().zip(courses) {
        let flat_m = road.half_width_m() + SHOULDER_M;
        let mut nearest: HashMap<usize, Nearest> = HashMap::new();
        for index in 1..course.stations.len() {
            if course.is_under[index - 1] && course.is_under[index] {
                continue;
            }
            let (a, b) = (course.stations[index - 1].at, course.stations[index].at);
            let (from, to) = (Vec2::new(a.x, a.z), Vec2::new(b.x, b.z));
            let bank_m = [a, b].map(|at| {
                let ground_m = heights.sample(Vec2::new(at.x, at.z)).height_m;
                (ground_m - at.y).abs() + 0.5 * flat_m
            });
            let bank_m = (bank_m[0].max(bank_m[1]) / BANK_SLOPE).min(MOST_BANK_M);
            let reach_m = flat_m + bank_m + heights.cell_size_m;
            let low = heights.to_cells(from.min(to) - reach_m).ceil();
            let high = heights.to_cells(from.max(to) + reach_m).floor();
            let [last_x, last_z] = heights.cell_counts();
            let range = |low: f32, high: f32, last: u32| {
                low.max(0.0) as u32..=high.clamp(-1.0, last as f32) as i64 as u32
            };
            if high.x < 0.0 || high.y < 0.0 {
                continue;
            }
            for z in range(low.y, high.y, last_z) {
                for x in range(low.x, high.x, last_x) {
                    let at = heights.corner_xz_m([x, z]);
                    let way = to - from;
                    let share = (at - from).dot(way) / way.length_squared().max(1e-6);
                    let share = share.clamp(0.0, 1.0);
                    let distance_m = at.distance(from + way * share);
                    let found = Nearest {
                        distance_m,
                        height_m: a.y + (b.y - a.y) * share,
                    };
                    let known = nearest.entry(heights.index_of([x, z]));
                    let known = known.or_insert(Nearest {
                        distance_m: f32::MAX,
                        height_m: 0.0,
                    });
                    if found.distance_m < known.distance_m {
                        *known = found;
                    }
                }
            }
        }
        for (&index, nearest) in &nearest {
            let bank_m = (nearest.distance_m - flat_m).max(0.0) * BANK_SLOPE;
            let bed_m = nearest.height_m - BED_M;
            let height_m = &mut heights.of_corners_m[index];
            *height_m = height_m.clamp(bed_m - bank_m, bed_m + bank_m);
        }
        nearest_of_roads.push((road.half_width_m() + EDGE_M.x, nearest));
    }
    // The bank of one road does not reach through the surface of another.
    for (half_width_m, nearest) in &nearest_of_roads {
        for (&index, nearest) in nearest {
            if nearest.distance_m <= half_width_m + heights.cell_size_m {
                let height_m = &mut heights.of_corners_m[index];
                *height_m = height_m.min(nearest.height_m - BED_M);
            }
        }
    }
}

fn dig_tunnels(road: &RoadDescription, course: &Course, shape: usize) -> Vec<Piece> {
    let (half_width_m, wall_m) = tunnel_section(road);
    // Out to where the bank of the open road is lower than the tunnel.
    let beyond_m = (half_width_m + wall_m + LEAST_COVER_M) / BANK_SLOPE;
    let beyond = (beyond_m / STEP_M).ceil() as usize;
    let last = course.stations.len() - 1;
    let is_dug = |index: usize| {
        let around = index.saturating_sub(beyond)..=(index + beyond).min(last);
        course.is_under[around].contains(&true)
    };
    let low = Vec3::new(0.0, -BED_M, 0.0);
    let pieces = (1..=last).filter(|&index| is_dug(index - 1) && is_dug(index));
    pieces
        .map(|index| Piece {
            shape,
            change: ShapeChange::Dig,
            from: course.stations[index - 1].at + low,
            to: course.stations[index].at + low,
            section: Section::Arch {
                half_width_m,
                wall_m,
            },
            roughness_m: 0.0,
            layer: road.tunnel_layer,
        })
        .collect()
}

/// Triangles of a road, by their material.
#[derive(Default)]
pub struct RoadMesh {
    surface: String,
    of_material: BTreeMap<String, RoadSurface>,
}

#[derive(Default)]
struct RoadSurface {
    vertices: Vec<RawVertex>,
    triangles: Vec<[u32; 3]>,
}

impl RoadSurface {
    fn add(&mut self, position: Vec3, normal: Vec3, uv: Vec2) -> u32 {
        self.vertices.push(RawVertex {
            position: position.to_array(),
            normal: normal.normalize_or(Vec3::Y).to_array(),
            uv0: uv.to_array(),
            ..RawVertex::default()
        });
        self.vertices.len() as u32 - 1
    }
}

impl RoadMesh {
    pub fn split_into_tiles(self, tile_m: f32, tiles: &mut BTreeMap<([i32; 2], String), Self>) {
        for (material, surface) in self.of_material {
            let mut vertex_of: HashMap<([i32; 2], u32), u32> = HashMap::new();
            for corners in surface.triangles {
                let positions =
                    corners.map(|corner| Vec3::from(surface.vertices[corner as usize].position));
                let tile = tile_of(positions.into_iter().sum::<Vec3>() / 3.0, tile_m);
                let road = tiles.entry((tile, self.surface.clone())).or_default();
                let own = road.of_material.entry(material.clone()).or_default();
                let corners = corners.map(|corner| {
                    *vertex_of.entry((tile, corner)).or_insert_with(|| {
                        own.vertices.push(surface.vertices[corner as usize]);
                        own.vertices.len() as u32 - 1
                    })
                });
                own.triangles.push(corners);
            }
        }
    }

    /// It has a Uv1 and no colors: there is no mud on it, and nothing grows.
    pub fn into_raw_mesh(self) -> RawMesh {
        let mut mesh = RawMesh {
            vertex_flags: vertex_flag::HAS_EXTRA_STREAM | vertex_flag::HAS_TEXTURE_COORDINATE1,
            ..RawMesh::default()
        };
        for (material, surface) in self.of_material {
            let base = mesh.vertices.len() as u32;
            mesh.submeshes.push(Submesh {
                first_index: mesh.indices.len() as u32,
                index_count: 3 * surface.triangles.len() as u32,
                material_slot: mesh.material_paths.len() as u32,
                needs_tangents: true,
            });
            mesh.material_paths.push(material);
            mesh.vertices.extend(surface.vertices);
            let indices = surface.triangles.as_flattened().iter();
            mesh.indices.extend(indices.map(|index| base + index));
        }
        mesh.extra_vertices = vec![ExtraVertex::default(); mesh.vertices.len()];
        mesh
    }
}

/// The part of the road between two distances from its start.
fn cut_out(stations: &[Station], from_m: f32, to_m: f32) -> Vec<Station> {
    let at = |along_m: f32| {
        let next = stations.partition_point(|station| station.along_m < along_m);
        let next = next.clamp(1, stations.len() - 1);
        let (a, b) = (&stations[next - 1], &stations[next]);
        let share = (along_m - a.along_m) / (b.along_m - a.along_m).max(1e-3);
        Station::between(a, b, share.clamp(0.0, 1.0))
    };
    let inside = stations
        .iter()
        .filter(|station| station.along_m > from_m + 0.1 && station.along_m < to_m - 0.1);
    let mut cut = vec![at(from_m)];
    cut.extend(inside.copied());
    cut.push(at(to_m));
    cut
}

fn add_strip(road: &RoadDescription, stations: &[Station], surface: &mut RoadSurface) {
    let half_width_m = road.half_width_m();
    // The texture is mirrored there, as it may end with the road.
    let edge_u = EDGE_M.length() / (2.0 * half_width_m);
    let columns = [
        (-half_width_m - EDGE_M.x, EDGE_M.y, edge_u, -0.6),
        (-half_width_m, 0.0, 0.0, 0.0),
        (half_width_m, 0.0, 1.0, 0.0),
        (half_width_m + EDGE_M.x, EDGE_M.y, 1.0 - edge_u, 0.6),
    ];
    let mut before: Option<[u32; 4]> = None;
    for (index, station) in stations.iter().enumerate() {
        let behind = stations[index.saturating_sub(1)].at;
        let ahead = stations[(index + 1).min(stations.len() - 1)].at;
        let right = station.beside(1.0) - station.at;
        let up = right.cross(ahead - behind).normalize_or(Vec3::Y);
        let v = -station.along_m / road.look.texture_length_m;
        let row = columns.map(|(aside_m, down_m, u, lean)| {
            let position = station.beside(aside_m) + Vec3::Y * down_m;
            surface.add(position, up + right * lean, Vec2::new(u, v))
        });
        if let Some(before) = before {
            for column in 0..3 {
                let (a, b) = (before[column], before[column + 1]);
                let (c, d) = (row[column], row[column + 1]);
                surface.triangles.extend([[a, b, d], [a, d, c]]);
            }
        }
        before = Some(row);
    }
}

/// An arm seen from the middle of the meeting.
struct Way {
    arm: Arm,
    angle: f32,
    half_width_m: f32,
    trim_m: f32,
}

fn follow_arm(course: &Course, arm: Arm, distance_m: f32) -> Station {
    let start_m = course.stations[arm.station].along_m;
    let along_m = start_m + distance_m * arm.step as f32;
    let mut station = cut_out(&course.stations, along_m, along_m)[0];
    station.ahead *= arm.step as f32;
    station
}

/// Where the edges of two neighboring ways meet, as the distance from the middle along each.
fn corner_between(a: &Way, b: &Way) -> [f32; 2] {
    let turn = (b.angle - a.angle).rem_euclid(TAU);
    // Nearly straight on, or a way that the next one opens away from.
    if turn > 0.94 * PI {
        return [0.0; 2];
    }
    let (sine, cosine) = turn.max(0.2).sin_cos();
    [
        (b.half_width_m + a.half_width_m * cosine) / sine,
        (a.half_width_m + b.half_width_m * cosine) / sine,
    ]
}

struct Paving {
    /// How far each way is cut back.
    trims: Vec<(Arm, f32)>,
    triangles: Vec<[Vec3; 3]>,
}

/// Paves the place where three or more ways meet, with rounded corners.
fn pave_meeting(
    roads: &[RoadDescription],
    courses: &[Course],
    arms: &[Arm],
    meshes: &mut [RoadMesh],
) -> Paving {
    let mut ways: Vec<Way> = arms
        .iter()
        .map(|&arm| {
            let ahead = follow_arm(&courses[arm.road], arm, 2.0 * STEP_M);
            let middle = courses[arm.road].stations[arm.station].at;
            let toward = ahead.at - middle;
            Way {
                arm,
                angle: toward.z.atan2(toward.x),
                half_width_m: roads[arm.road].half_width_m(),
                trim_m: 0.0,
            }
        })
        .collect();
    ways.sort_by(|a, b| a.angle.total_cmp(&b.angle));
    let count = ways.len();
    for index in 0..count {
        let next = (index + 1) % count;
        let [own_m, next_m] = corner_between(&ways[index], &ways[next]);
        ways[index].trim_m = ways[index].trim_m.max(own_m + CORNER_RADIUS_M);
        ways[next].trim_m = ways[next].trim_m.max(next_m + CORNER_RADIUS_M);
    }
    let widest = ways
        .iter()
        .max_by(|a, b| a.half_width_m.total_cmp(&b.half_width_m))
        .map_or(0, |way| way.arm.road);
    let look = &roads[widest].look;
    let material = look.junction_material_asset_path.as_ref();
    let material = material.unwrap_or(&look.material_asset_path).as_str();
    let middle = courses[arms[0].road].stations[arms[0].station].at;
    // The angle grows from +X to +Z, which is clockwise seen from above: a way's right edge comes after its left one.
    let ends = ways
        .iter()
        .map(|way| follow_arm(&courses[way.arm.road], way.arm, way.trim_m));
    let ends: Vec<Station> = ends.collect();
    let mut rim: Vec<Vec3> = Vec::new();
    for index in 0..count {
        let next = (index + 1) % count;
        let (way, end) = (&ways[index], &ends[index]);
        rim.push(end.beside(-way.half_width_m));
        let from = end.beside(way.half_width_m);
        rim.push(from);
        let to = ends[next].beside(-ways[next].half_width_m);
        let [own_m, next_m] = corner_between(way, &ways[next]);
        let is_straight = own_m == 0.0 && next_m == 0.0;
        let bend = if is_straight {
            (from + to) * 0.5
        } else {
            let direction = Vec3::new(way.angle.cos(), 0.0, way.angle.sin());
            let right = Vec3::new(-direction.z, 0.0, direction.x);
            let corner = middle + direction * own_m + right * way.half_width_m;
            Vec3::new(corner.x, f32::midpoint(from.y, to.y), corner.z)
        };
        const CORNER_STEPS: u32 = 6;
        for step in 1..CORNER_STEPS {
            let share = step as f32 / CORNER_STEPS as f32;
            let (first, second) = (from.lerp(bend, share), bend.lerp(to, share));
            rim.push(first.lerp(second, share));
        }
    }
    let surface = meshes[widest]
        .of_material
        .entry(material.to_owned())
        .or_default();
    let uv_of = |at: Vec3| Vec2::new(at.x, at.z) / look.width_m;
    let center = surface.add(middle, Vec3::Y, uv_of(middle));
    let corners: Vec<[u32; 2]> = rim
        .iter()
        .map(|&at| {
            let out = (at - middle).with_y(0.0).normalize_or(Vec3::X);
            let below = at + out * EDGE_M.x + Vec3::Y * EDGE_M.y;
            [
                surface.add(at, Vec3::Y, uv_of(at)),
                surface.add(below, Vec3::Y + out * 0.6, uv_of(below)),
            ]
        })
        .collect();
    let per_way = rim.len() / count;
    let mut triangles = Vec::new();
    for index in 0..corners.len() {
        let [a, below_a] = corners[index];
        let [b, below_b] = corners[(index + 1) % corners.len()];
        surface.triangles.push([center, b, a]);
        triangles.push([middle, rim[(index + 1) % rim.len()], rim[index]]);
        // The end of a way goes on in its road.
        if !index.is_multiple_of(per_way) {
            surface
                .triangles
                .extend([[a, b, below_b], [a, below_b, below_a]]);
        }
    }
    Paving {
        trims: ways.iter().map(|way| (way.arm, way.trim_m)).collect(),
        triangles,
    }
}

/// Two roads that cross have to share a point, or one has to be in a tunnel below the other.
fn check_crossings(
    roads: &[RoadDescription],
    courses: &[Course],
    meetings: &BTreeMap<Place, Vec<Arm>>,
) -> Result<()> {
    const SQUARE_M: f32 = 8.0;
    let mut squares: HashMap<[i32; 2], Vec<(usize, usize)>> = HashMap::new();
    let ends = |road: usize, index: usize| {
        let stations = &courses[road].stations;
        [stations[index - 1].at, stations[index].at].map(|at| Vec2::new(at.x, at.z))
    };
    for road in 0..roads.len() {
        for index in 1..courses[road].stations.len() {
            let [a, b] = ends(road, index);
            let middle = (a + b) * 0.5;
            let square = (middle / SQUARE_M).floor();
            let [x, z] = [square.x as i32, square.y as i32];
            for (other, other_index) in (-1..=1)
                .flat_map(|down| (-1..=1).map(move |right| [x + right, z + down]))
                .filter_map(|square| squares.get(&square))
                .flatten()
                .copied()
            {
                if other == road && index.abs_diff(other_index) < 3 {
                    continue;
                }
                let [c, d] = ends(other, other_index);
                let is_left =
                    |from: Vec2, to: Vec2, at: Vec2| (to - from).perp_dot(at - from) > 0.0;
                let crosses =
                    is_left(a, b, c) != is_left(a, b, d) && is_left(c, d, a) != is_left(c, d, b);
                let is_tunnel =
                    courses[road].is_under[index] || courses[other].is_under[other_index];
                let meets = || {
                    meetings.iter().any(|(place, arms)| {
                        let at = Vec2::new(place[0] as f32, place[1] as f32) / 100.0;
                        arms.len() > 1 && at.distance(middle) < 2.0 * STEP_M
                    })
                };
                if crosses && !is_tunnel && !meets() {
                    bail!(
                        "roads[{other}] and roads[{road}] cross at ({:.0}, {:.0}) without a point that both have; give \
                         both a point there, or heights that lead one through a tunnel below the other",
                        middle.x,
                        middle.y
                    );
                }
            }
            squares.entry([x, z]).or_default().push((road, index));
        }
    }
    Ok(())
}

pub struct Roads {
    pub meshes: Vec<RoadMesh>,
    pub tunnels: Vec<Piece>,
}

/// Changes the ground around the roads. The shapes of the tunnels count from `first_shape`.
pub fn lay_roads(
    roads: &[RoadDescription],
    first_shape: usize,
    heights: &mut Heights,
) -> Result<Roads> {
    let half_size_m = heights.half_size_m();
    for (index, road) in roads.iter().enumerate() {
        let is_beside =
            |point: &&RoadPoint| point.position_xz_m.abs().cmpgt(half_size_m + 0.01).any();
        if let Some(point) = road.points.iter().find(is_beside) {
            bail!(
                "roads[{index}] has a point at {} beside the terrain, which reaches to {half_size_m}",
                point.position_xz_m
            );
        }
    }
    let courses = plan_courses(roads, heights);
    let meetings = find_meetings(roads, &courses);
    check_crossings(roads, &courses, &meetings)?;
    shape_ground(roads, &courses, heights);
    let tunnels = roads.iter().zip(&courses).enumerate();
    let tunnels =
        tunnels.flat_map(|(index, (road, course))| dig_tunnels(road, course, first_shape + index));
    let tunnels = tunnels.collect();

    let surfaces = roads.iter().map(|road| RoadMesh {
        surface: road.surface.clone(),
        ..RoadMesh::default()
    });
    let mut meshes: Vec<RoadMesh> = surfaces.collect();
    // By the road and the station of a meeting: how far the strips before and after it are cut back.
    let mut trims: BTreeMap<(usize, usize), [f32; 2]> = BTreeMap::new();
    for arms in meetings.values().filter(|arms| arms.len() > 2) {
        let paving = pave_meeting(roads, &courses, arms, &mut meshes);
        shape_ground_of_meeting(&paving.triangles, heights);
        for (arm, trim_m) in paving.trims {
            let trim = trims.entry((arm.road, arm.station)).or_default();
            trim[usize::from(arm.step > 0)] = trim_m;
        }
    }
    for (index, ((road, course), mesh)) in roads.iter().zip(&courses).zip(&mut meshes).enumerate() {
        let stations = &course.stations;
        let mut start_m = 0.0;
        let mut ends = Vec::new();
        for (&(_, station), [before_m, after_m]) in trims.range((index, 0)..=(index, usize::MAX)) {
            let along_m = stations[station].along_m;
            ends.push((start_m, along_m - before_m));
            start_m = along_m + after_m;
        }
        ends.push((start_m, stations[stations.len() - 1].along_m));
        let material = road.look.material_asset_path.as_str().to_owned();
        let surface = mesh.of_material.entry(material).or_default();
        for (from_m, to_m) in ends {
            if to_m - from_m > 0.2 {
                add_strip(road, &cut_out(stations, from_m, to_m), surface);
            }
        }
    }
    for mesh in &mut meshes {
        mesh.of_material
            .retain(|_, surface| !surface.triangles.is_empty());
    }
    Ok(Roads { meshes, tunnels })
}
