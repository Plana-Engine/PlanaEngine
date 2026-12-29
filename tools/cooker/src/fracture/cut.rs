//! Cuts a model into pieces, each closed by the faces along which it broke.

use std::collections::BTreeMap;

use manifold_rust::linalg::Vec3 as ManifoldVec3;
use manifold_rust::manifold::Manifold;
use manifold_rust::types::Box as ManifoldBox;
use plana_asset::fracture::{Bond, FractureMaterial};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{DVec3, Vec3};
use rayon::prelude::*;

use crate::fracture::pattern::Pattern;
use crate::fracture::skin::{CutPlane, SkinTriangle, share_out};
use crate::fracture::solid::Solid;

/// A triangle that was inside the model.
#[derive(Clone, Copy)]
pub struct InnerTriangle {
    pub corners: [DVec3; 3],
    /// The triangles of one face have the same: the seed on its other side, or none for the inner side of a wall.
    pub face: Option<usize>,
}

pub struct CutPiece {
    pub skin: Vec<SkinTriangle>,
    pub inner: Vec<InnerTriangle>,
    pub center: DVec3,
    pub volume_m3: f64,
    pub hull: Hull,
}

/// From the center of the piece.
pub struct Hull {
    pub corners: Vec<DVec3>,
    pub triangles: Vec<[u32; 3]>,
}

pub struct CutModel {
    pub pieces: Vec<CutPiece>,
    pub bonds: Vec<Bond>,
    pub grain: DVec3,
}

fn to_manifold(point: DVec3) -> ManifoldVec3 {
    ManifoldVec3::new(point.x, point.y, point.z)
}
fn from_manifold(point: ManifoldVec3) -> DVec3 {
    DVec3::new(point.x, point.y, point.z)
}

struct ClosedMesh {
    points: Vec<DVec3>,
    /// With the number of the mesh that each came from.
    triangles: Vec<([usize; 3], u32)>,
}

impl ClosedMesh {
    fn of(body: &Manifold) -> Self {
        let mesh = body.get_mesh_gl64(-1);
        let stride = mesh.num_prop as usize;
        let points = mesh.vert_properties.chunks_exact(stride);
        let points = points.map(|point| DVec3::new(point[0], point[1], point[2]));
        let runs = mesh.run_original_id.iter().zip(mesh.run_index.windows(2));
        let triangles = runs.flat_map(|(&source, range)| {
            let corners = &mesh.tri_verts[range[0] as usize..range[1] as usize];
            corners
                .as_chunks::<3>()
                .0
                .iter()
                .map(move |corners| (corners.map(|corner| corner as usize), source))
        });
        Self {
            points: points.collect(),
            triangles: triangles.collect(),
        }
    }

    fn volume_and_center(&self) -> (f64, DVec3) {
        let origin = self.points.first().copied().unwrap_or_default();
        let mut volume_m3 = 0.0;
        let mut moment = DVec3::ZERO;
        for (corners, _) in &self.triangles {
            let [a, b, c] = corners.map(|corner| self.points[corner] - origin);
            let part = a.dot(b.cross(c)) / 6.0;
            volume_m3 += part;
            moment += (a + b + c) * (part / 4.0);
        }
        (volume_m3, origin + moment / volume_m3)
    }
}

/// Contacts cost time for every corner, so only those that lie farthest in some direction are kept.
fn hull_of(points: impl Iterator<Item = DVec3> + Clone, center: DVec3) -> Hull {
    const DIRECTIONS: u32 = 42;
    const GOLDEN_ANGLE_RAD: f64 = 2.399_963_229_728_653;
    let mut kept: Vec<DVec3> = Vec::new();
    for index in 0..DIRECTIONS {
        let y = 1.0 - (f64::from(index) + 0.5) * 2.0 / f64::from(DIRECTIONS);
        let around = (1.0 - y * y).sqrt();
        let angle_rad = f64::from(index) * GOLDEN_ANGLE_RAD;
        let up = DVec3::new(angle_rad.cos() * around, y, angle_rad.sin() * around);
        let farthest = points
            .clone()
            .max_by(|a, b| a.dot(up).total_cmp(&b.dot(up)));
        kept.extend(farthest.filter(|point| !kept.contains(point)));
    }
    let kept: Vec<_> = kept
        .iter()
        .map(|&point| to_manifold(point - center))
        .collect();
    let mesh = ClosedMesh::of(&Manifold::hull(&kept));
    let triangles = mesh.triangles.iter();
    Hull {
        triangles: triangles
            .map(|(corners, _)| corners.map(|corner| corner as u32))
            .collect(),
        corners: mesh.points,
    }
}

/// A part of the solid around one seed that hangs together.
struct Lump {
    seed: usize,
    mesh: ClosedMesh,
    inner: Vec<InnerTriangle>,
    volume_m3: f64,
    center: DVec3,
}

fn has_room_beyond(body: &Manifold, plane: &CutPlane) -> bool {
    let bounds = body.bounding_box();
    let (low, high) = (from_manifold(bounds.min), from_manifold(bounds.max));
    let farthest = DVec3::select(plane.normal.cmpge(DVec3::ZERO), high, low);
    plane.height(farthest) > 0.0
}

fn cut_lumps(
    core: &Manifold,
    seeds: &[DVec3],
    own: usize,
    solid: &Solid,
    pattern: &Pattern,
) -> Vec<Lump> {
    /// Of the distance between seeds. Triangles that show less than this are joined.
    const SMALLEST_BUMP: f64 = 0.006;
    let core_source = core.original_id() as u32;
    let mut others: Vec<usize> = (0..seeds.len()).filter(|&seed| seed != own).collect();
    others.sort_by(|&a, &b| {
        let distance = |seed: usize| seeds[seed].distance_squared(seeds[own]);
        distance(a).total_cmp(&distance(b))
    });
    let mut body = core.clone();
    let mut planes = Vec::new();
    for other in others {
        let plane = CutPlane::between(seeds[own], seeds[other]);
        if body.is_empty() || !has_room_beyond(&body, &plane) {
            continue;
        }
        body = body.trim_by_plane(to_manifold(-plane.normal), -plane.offset);
        planes.push((other, plane));
    }
    let lumps = body.decompose().into_iter().filter(|lump| !lump.is_empty());
    lumps
        .map(|lump| {
            let unbent = lump
                .refine_to_length(pattern.finest_edge_m())
                .warp(|point| {
                    *point = to_manifold(solid.keep_inside(pattern.unbend(from_manifold(*point))));
                });
            let mesh = ClosedMesh::of(&unbent.simplify(pattern.spacing_m * SMALLEST_BUMP));
            let inner = mesh.triangles.iter().filter_map(|&(corners, source)| {
                let corners = corners.map(|corner| mesh.points[corner]);
                let middle = corners.iter().sum::<DVec3>() / 3.0;
                let face = if source == core_source {
                    if !solid.is_on_inner_side(middle) {
                        return None;
                    }
                    None
                } else {
                    let bent = pattern.bend(middle);
                    let height = |plane: &CutPlane| plane.height(bent).abs();
                    let nearest = planes
                        .iter()
                        .min_by(|(_, a), (_, b)| height(a).total_cmp(&height(b)));
                    nearest.map(|&(other, _)| other)
                };
                Some(InnerTriangle { corners, face })
            });
            let inner = inner.collect();
            let (volume_m3, center) = mesh.volume_and_center();
            Lump {
                seed: own,
                mesh,
                inner,
                volume_m3,
                center,
            }
        })
        .collect()
}

/// Two lumps hold on to each other where they share enough of a face.
fn find_bonds(lumps: &[Lump], pattern: &Pattern) -> Vec<Bond> {
    let least_area_m2 = 0.02 * pattern.spacing_m * pattern.spacing_m;
    let mut areas_m2: BTreeMap<Bond, f64> = BTreeMap::new();
    let middle_of = |triangle: &InnerTriangle| triangle.corners.iter().sum::<DVec3>() / 3.0;
    for (index, lump) in lumps.iter().enumerate() {
        for triangle in &lump.inner {
            let Some(seed) = triangle.face.filter(|&seed| seed > lump.seed) else {
                continue;
            };
            let middle = middle_of(triangle);
            let distance_to = |other: usize| {
                let faces = lumps[other].inner.iter();
                let faces = faces.filter(|face| face.face == Some(lump.seed));
                let distances = faces.map(|face| middle_of(face).distance_squared(middle));
                distances.fold(f64::INFINITY, f64::min)
            };
            let beyond: Vec<usize> = (0..lumps.len())
                .filter(|&other| lumps[other].seed == seed)
                .collect();
            let other = match beyond[..] {
                [] => continue,
                [only] => only,
                _ => {
                    let nearer = |&a: &usize, &b: &usize| distance_to(a).total_cmp(&distance_to(b));
                    let Some(nearest) = beyond.into_iter().min_by(nearer) else {
                        continue;
                    };
                    nearest
                }
            };
            let [a, b, c] = triangle.corners;
            let bond = Bond {
                pieces: [index.min(other) as u32, index.max(other) as u32],
            };
            *areas_m2.entry(bond).or_default() += 0.5 * (b - a).cross(c - a).length();
        }
    }
    let held = areas_m2
        .into_iter()
        .filter(|&(_, area_m2)| area_m2 > least_area_m2);
    held.map(|(bond, _)| bond).collect()
}

/// Each triangle of the model goes to the nearest lump around its seed; what is too thin to have one, to the nearest of
/// all.
fn give_skin(lumps: &[Lump], skins: Vec<Vec<SkinTriangle>>) -> Vec<Vec<SkinTriangle>> {
    let mut given = vec![Vec::new(); lumps.len()];
    for (seed, skin) in skins.into_iter().enumerate() {
        let own: Vec<usize> = (0..lumps.len())
            .filter(|&lump| lumps[lump].seed == seed)
            .collect();
        if let [only] = own[..] {
            given[only] = skin;
            continue;
        }
        for triangle in skin {
            let corners = triangle
                .corners
                .map(|corner| Vec3::from(corner.raw.position).as_dvec3());
            let middle = corners.iter().sum::<DVec3>() / 3.0;
            let nearest = if own.is_empty() {
                let distance = |lump: &Lump| lump.center.distance_squared(middle);
                (0..lumps.len())
                    .min_by(|&a, &b| distance(&lumps[a]).total_cmp(&distance(&lumps[b])))
            } else {
                let distance = |lump: usize| {
                    let points = lumps[lump].mesh.points.iter();
                    points
                        .map(|point| point.distance_squared(middle))
                        .fold(f64::INFINITY, f64::min)
                };
                own.iter()
                    .copied()
                    .min_by(|&a, &b| distance(a).total_cmp(&distance(b)))
            };
            given[nearest.expect("a model has lumps")].push(triangle);
        }
    }
    given
}

/// `skin` holds the triangles of the model, not bent yet.
pub fn cut_model(
    mut skin: Vec<SkinTriangle>,
    material: FractureMaterial,
    wall_thickness_m: Option<f64>,
) -> Result<CutModel> {
    /// A smaller lump beside the others of a seed is a crumb that nobody misses.
    const SMALLEST_SHARE: f64 = 0.02;
    let triangles: Vec<[DVec3; 3]> = skin
        .iter()
        .map(|triangle| {
            triangle
                .corners
                .map(|corner| Vec3::from(corner.raw.position).as_dvec3())
        })
        .collect();
    let Some(solid) = Solid::new(&triangles, wall_thickness_m) else {
        bail!("the model has no size");
    };
    let mut pattern = Pattern::new(material, solid.high() - solid.low);
    let seeds = pattern.place_seeds(&solid.inner_points(), solid.step_m);
    if seeds.len() < 2 {
        bail!("the model encloses nothing that could break");
    }
    let bounds = ManifoldBox {
        min: to_manifold(solid.low),
        max: to_manifold(solid.high()),
    };
    // A little inside of the skin, which hides it.
    let core = Manifold::level_set_with_level(
        |point| -solid.distance_m(from_manifold(point)),
        bounds,
        solid.step_m * 1.3,
        solid.step_m * 0.05,
    );
    let core = core.simplify(solid.step_m * 0.15);
    // Bent, a flat face has bumps, so its triangles have to be short enough to follow them.
    let core = core.warp(|point| *point = to_manifold(pattern.stretch(from_manifold(*point))));
    let core = core.refine_to_length(pattern.finest_edge_m());
    let core =
        core.warp(|point| *point = to_manifold(pattern.bend_stretched(from_manifold(*point))));
    let core = core.as_original();
    let lumps = (0..seeds.len())
        .into_par_iter()
        .map(|seed| cut_lumps(&core, &seeds, seed, &solid, &pattern));
    let lumps: Vec<Vec<Lump>> = lumps.collect();
    let mut lumps: Vec<Lump> = lumps.into_iter().flatten().collect();
    let mean_m3 = lumps.iter().map(|lump| lump.volume_m3).sum::<f64>() / seeds.len() as f64;
    lumps.retain(|lump| {
        lump.volume_m3 > SMALLEST_SHARE * mean_m3 && !lump.mesh.triangles.is_empty()
    });
    if lumps.len() < 2 {
        bail!("the model encloses too little to break into pieces");
    }
    for corner in skin.iter_mut().flat_map(|triangle| &mut triangle.corners) {
        corner.bent = pattern.bend(Vec3::from(corner.raw.position).as_dvec3());
    }
    let bonds = find_bonds(&lumps, &pattern);
    let mut skins = give_skin(&lumps, share_out(&skin, &seeds, &pattern));
    for corner in skins
        .iter_mut()
        .flatten()
        .flat_map(|triangle| &mut triangle.corners)
    {
        // The corners at a cut lie on the bent face; the others stay where they were to a hair.
        corner.raw.position = pattern.unbend(corner.bent).as_vec3().to_array();
    }
    let pieces = lumps.into_par_iter().zip(skins).map(|(lump, skin)| {
        let of_skin = skin.iter().flat_map(|triangle| &triangle.corners);
        let of_skin = of_skin.map(|corner| Vec3::from(corner.raw.position).as_dvec3());
        let points = lump.mesh.points.iter().copied().chain(of_skin);
        CutPiece {
            hull: hull_of(points, lump.center),
            skin,
            inner: lump.inner,
            center: lump.center,
            volume_m3: lump.volume_m3,
        }
    });
    Ok(CutModel {
        pieces: pieces.collect(),
        bonds,
        grain: pattern.grain(),
    })
}
