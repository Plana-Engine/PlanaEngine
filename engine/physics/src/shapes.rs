//! The shape that Rapier gets for a `Collider`.

use std::collections::{BTreeSet, HashMap};
use std::hash::Hash;
use std::sync::{Arc, Mutex, OnceLock, PoisonError, Weak};

use log::warn;
use plana_asset::asset_manager::AssetManager;
use plana_asset::lease::{Lease, LoadState};
use plana_asset::mesh::Mesh;
use plana_asset::mesh_geometry::MeshGeometry;
use plana_asset::terrain::{is_terrain, terrain_meshes};
use plana_core::math::{Quat, Vec3};
use plana_core::reflect::NamedEnum;
use rapier3d_f64::prelude::{
    Matrix, Pose, Real, Rotation, SharedShape, TriMeshBuilderError, TriMeshFlags, TypedShape,
    Vector,
};

use crate::components::{BodyMotionKind, Collider, ColliderShapeKind};
use crate::convert::{rotation, vector};
use crate::surface::{SurfaceMaterialsParams, SurfaceType};

/// Half the size of the largest collider.
const MAX_HALF_SIZE_M: f32 = 1.0e6;

/// The collision of a mesh as Rapier wants it: the hulls that the cooker made. Things with the same mesh and size share
/// it, and a thread in the background can make it before a body needs it.
pub struct MeshShape {
    path: String,
    scale: Vec3,
    stands: bool,
    made: OnceLock<MadeShape>,
}

struct MadeShape {
    /// Empty when the mesh cannot be used.
    shapes: Vec<PlacedShape>,
    problem: Option<String>,
    meshes: Vec<Lease<Mesh>>,
}

impl MeshShape {
    /// Waits for a thread that is at it already.
    pub fn make(&self, assets: Option<&AssetManager>) {
        self.made(assets);
    }

    fn made(&self, assets: Option<&AssetManager>) -> &MadeShape {
        self.made.get_or_init(|| {
            let geometry = MeshGeometry::load(assets, &self.path);
            let mut problem = None;
            let shapes = mesh_shapes(&geometry, self.scale, self.stands, &mut problem);
            MadeShape {
                shapes,
                problem,
                meshes: geometry.leases,
            }
        })
    }

    fn meshes(&self) -> &[Lease<Mesh>] {
        self.made.get().map_or(&[], |made| &made.meshes)
    }
}

/// A shape of a mesh that things of the same scale share, and that is slow to make.
pub(crate) trait PreparedShape {
    /// What else tells the shapes of a mesh apart.
    type Variant: Copy + Eq + Hash;
    /// Not made yet.
    fn new(path: &str, scale: Vec3, variant: Self::Variant) -> Self;
    /// Its asset changed on disk since it was made.
    fn is_outdated(&self) -> bool;
}

impl PreparedShape for MeshShape {
    /// Whether it stands still: only then it can have the triangles of a landscape.
    type Variant = bool;
    fn new(path: &str, scale: Vec3, stands: bool) -> Self {
        Self {
            path: path.to_owned(),
            scale,
            stands,
            made: OnceLock::new(),
        }
    }
    fn is_outdated(&self) -> bool {
        is_any_unloaded(self.meshes())
    }
}

type ShapeKey<T> = (String, [u32; 3], <T as PreparedShape>::Variant);

/// The shapes of one type that something uses.
pub(crate) struct ShapeLibrary<T: PreparedShape>(Arc<Mutex<HashMap<ShapeKey<T>, Weak<T>>>>);

impl<T: PreparedShape> Clone for ShapeLibrary<T> {
    fn clone(&self) -> Self {
        Self(self.0.clone())
    }
}

impl<T: PreparedShape> Default for ShapeLibrary<T> {
    fn default() -> Self {
        Self(Arc::default())
    }
}

impl<T: PreparedShape> ShapeLibrary<T> {
    pub fn find(&self, path: &str, scale: Vec3, variant: T::Variant) -> Arc<T> {
        let scale_bits = scale.to_array().map(f32::to_bits);
        let key = (path.to_owned(), scale_bits, variant);
        let mut known = self.0.lock().unwrap_or_else(PoisonError::into_inner);
        let shape = known.get(&key).and_then(Weak::upgrade);
        if let Some(shape) = shape.filter(|shape| !shape.is_outdated()) {
            return shape;
        }
        if known.len() == known.capacity() {
            known.retain(|_, shape| shape.strong_count() > 0);
        }
        let shape = Arc::new(T::new(path, scale, variant));
        known.insert(key, Arc::downgrade(&shape));
        shape
    }
}

fn is_any_unloaded(meshes: &[Lease<Mesh>]) -> bool {
    meshes
        .iter()
        .any(|mesh| mesh.state() == LoadState::Unloaded)
}

/// Where it is in its mesh, and what it is.
type PlacedShape = (Pose, SharedShape);

/// One of the shapes of a `Collider`.
#[derive(Clone)]
pub(crate) struct ShapePart {
    pub shape: SharedShape,
    /// In the space of the entity.
    pub pose: Pose,
    /// Of a part that is made of something else than the rest, such as a road.
    pub surface: Option<SurfaceType>,
}

#[derive(Clone)]
pub(crate) struct ColliderShape {
    /// One; for a mesh its hulls and boxes, for a terrain one for each of its meshes.
    pub parts: Vec<ShapePart>,
    meshes: Vec<Arc<MeshShape>>,
}

impl ColliderShape {
    /// Its asset changed on disk since.
    pub fn is_outdated(&self) -> bool {
        self.meshes.iter().any(|shape| shape.is_outdated())
    }

    pub fn has_meshes(&self) -> bool {
        !self.meshes.is_empty()
    }
    /// The meshes that it was made of.
    pub fn meshes(&self) -> impl Iterator<Item = &Arc<Mesh>> {
        let meshes = self.meshes.iter().flat_map(|shape| shape.meshes());
        meshes.filter_map(Lease::get)
    }

    /// The part of the mass that each part of the shape has. They add up to 1.
    pub fn shares_of_mass(&self) -> Vec<Real> {
        let volumes = self
            .parts
            .iter()
            .map(|part| part.shape.mass_properties(1.0).mass());
        let volumes: Vec<Real> = volumes.collect();
        let whole: Real = volumes.iter().sum();
        if whole > 0.0 {
            volumes.iter().map(|volume| volume / whole).collect()
        } else {
            vec![1.0 / volumes.len() as Real; volumes.len()]
        }
    }
}

/// 1 or -1 per axis: which way a scale turns the shape round.
pub(crate) fn mirror_of(scale: Vec3) -> Vec3 {
    Vec3::new(
        1.0_f32.copysign(scale.x),
        1.0_f32.copysign(scale.y),
        1.0_f32.copysign(scale.z),
    )
}

fn mirrored_rotation(turn: Quat, mirror: Vec3) -> Quat {
    let axis = Vec3::new(turn.x, turn.y, turn.z) * mirror * (mirror.x * mirror.y * mirror.z);
    Quat::from_xyzw(axis.x, axis.y, axis.z, turn.w)
}

fn at_most_max_size(point: Vec3) -> Vec3 {
    let limit = Vec3::splat(MAX_HALF_SIZE_M);
    point.max(-limit).min(limit)
}

pub(crate) struct ShapeBuilder<'a> {
    pub assets: Option<&'a AssetManager>,
    /// The meshes that a warning named already.
    pub warned: &'a mut BTreeSet<String>,
    pub library: &'a ShapeLibrary<MeshShape>,
    pub surfaces: &'a SurfaceMaterialsParams,
}

/// The scale of an entity without what no shape can have.
pub(crate) fn scale_of_shape(scale: Vec3) -> Vec3 {
    mirror_of(scale) * scale.abs().max(Vec3::splat(0.001))
}

/// The meshes that a path means for a body: itself, or for a terrain each of its own. With what they are made of when
/// that is not the same for all.
pub(crate) fn collider_mesh_paths(
    assets: Option<&AssetManager>,
    path: &str,
) -> Vec<(String, Option<SurfaceType>)> {
    let Some(assets) = assets.filter(|_| is_terrain(path)) else {
        return vec![(path.to_owned(), None)];
    };
    let meshes = terrain_meshes(assets, path).into_iter();
    let model = assets.cooked_model(path);
    let surface_of = |mesh: &String| {
        let nodes = model.iter().flat_map(|model| &model.nodes);
        let mut nodes = nodes.filter(|node| node.mesh_path.as_ref() == Some(mesh));
        SurfaceType::from_name(nodes.next()?.surface.as_deref()?)
    };
    meshes
        .map(|mesh| {
            let surface = surface_of(&mesh);
            (mesh, surface)
        })
        .collect()
}

impl ShapeBuilder<'_> {
    pub fn build(
        &mut self,
        collider: &Collider,
        scale: Vec3,
        motion: BodyMotionKind,
    ) -> ColliderShape {
        let mirror = mirror_of(scale);
        let scale = scale_of_shape(scale);
        let size = scale.abs();
        let meters = |value: f32, smallest: f32| Real::from(value.clamp(smallest, MAX_HALF_SIZE_M));
        let radius = |scale: f32| meters(collider.radius_m * scale, 0.01);
        let half_height = |smallest| meters(collider.cylinder_half_height_m * size.y, smallest);
        let widest_xz = size.x.max(size.z);
        let path = collider.mesh_asset_path.as_deref().unwrap_or_default();
        let offset = at_most_max_size(collider.local_offset_m * scale);
        let turn = mirrored_rotation(collider.local_rotation, mirror);
        let pose = Pose::from_parts(vector(offset), rotation(turn));
        let mut parts = Vec::new();
        let mut meshes = Vec::new();
        let shape = match collider.shape {
            ColliderShapeKind::Sphere => Some(SharedShape::ball(radius(widest_xz.max(size.y)))),
            ColliderShapeKind::Capsule => Some(SharedShape::capsule_y(
                half_height(0.005),
                radius(widest_xz),
            )),
            ColliderShapeKind::Mesh => {
                for (path, surface) in collider_mesh_paths(self.assets, path) {
                    let mesh = self
                        .library
                        .find(&path, scale, motion == BodyMotionKind::Static);
                    let made = mesh.made(self.assets);
                    if let Some(problem) = &made.problem {
                        self.warn_once(&mesh.path, problem);
                    }
                    parts.extend(made.shapes.iter().map(|(in_mesh, shape)| ShapePart {
                        shape: shape.clone(),
                        pose: pose * *in_mesh,
                        surface,
                    }));
                    meshes.push(mesh);
                }
                None
            }
            ColliderShapeKind::Box => None,
        };
        if parts.is_empty() {
            let shape = shape.unwrap_or_else(|| {
                let half = collider.half_extents_m * size;
                let [x, y, z] = [half.x, half.y, half.z].map(|side| meters(side.abs(), 0.01));
                SharedShape::cuboid(x, y, z)
            });
            parts.push(ShapePart {
                shape,
                pose,
                surface: None,
            });
        }
        ColliderShape { parts, meshes }
    }

    fn warn_once(&mut self, path: &str, problem: &str) {
        if self.warned.insert(path.to_owned()) {
            warn!("Collider mesh '{path}' {problem}");
        }
    }
}

/// The hulls and boxes of each part of a model. A landscape has none that fit, so it gives its triangles to what stands and one
/// hull to what moves.
fn mesh_shapes(
    geometry: &MeshGeometry,
    scale: Vec3,
    stands: bool,
    problem: &mut Option<String>,
) -> Vec<PlacedShape> {
    let corners = scaled_points(&geometry.positions, scale);
    if corners.is_empty() {
        *problem = Some("could not be loaded; using a box collider".to_owned());
        return Vec::new();
    }
    let mut shapes = Vec::new();
    for part in &geometry.parts {
        let indices = &geometry.indices[part.indices.clone()];
        let needs_triangles = part.collision.needs_triangles;
        if needs_triangles && !stands {
            let reason = "is a landscape, which cannot move; using its convex hull";
            *problem = Some(reason.to_owned());
        }
        let before = shapes.len();
        if !(needs_triangles && stands) {
            let hulls = part.collision.hulls.iter();
            let hulls = hulls.map(|hull| scaled_points(hull, scale));
            shapes.extend(hulls.filter_map(|hull| hull_or_box(&hull)));
        }
        if shapes.len() == before && stands {
            match triangle_mesh(&corners, indices, scale, problem) {
                Ok(shape) => shapes.push((Pose::IDENTITY, shape)),
                Err(error) => *problem = Some(format!("failed as a triangle mesh ({error})")),
            }
        }
        if shapes.len() == before {
            shapes.extend(hull_or_box(&corners));
        }
    }
    if shapes.is_empty() {
        *problem = Some("is flat; using a box collider".to_owned());
    }
    shapes
}

fn hull_or_box(corners: &[Vector]) -> Option<PlacedShape> {
    box_with(corners).or_else(|| Some((Pose::IDENTITY, SharedShape::convex_hull(corners)?)))
}

/// `None` when the points are not the corners of a box. Contacts with a box cost less than with its hull.
fn box_with(points: &[Vector]) -> Option<PlacedShape> {
    let largest = points.iter().map(|point| point.abs().max_element());
    // Far more than what rounding does to the corners.
    let tolerance_m = largest.fold(0.0, Real::max) * 1e-5;
    let mut corners: Vec<Vector> = Vec::with_capacity(8);
    for point in points {
        if (corners.iter()).all(|corner| corner.distance(*point) > tolerance_m) {
            if corners.len() == 8 {
                return None;
            }
            corners.push(*point);
        }
    }
    let [first, others @ ..] = &corners[..] else {
        return None;
    };
    let to_others: Vec<Vector> = others.iter().map(|corner| corner - first).collect();
    let is_square =
        |a: Vector, b: Vector| a.dot(b).abs() <= tolerance_m * a.length().max(b.length());
    let numbers = || 0..to_others.len();
    // Of the ways from one corner to the others only the three edges are square to each other.
    let pairs = numbers().flat_map(|a| (a + 1..to_others.len()).map(move |b| (a, b)));
    let mut squares = pairs.flat_map(|(a, b)| (b + 1..to_others.len()).map(move |c| [a, b, c]));
    let edges = squares
        .find(|&[a, b, c]| {
            let [a, b, c] = [a, b, c].map(|number| to_others[number]);
            is_square(a, b) && is_square(b, c) && is_square(a, c)
        })?
        .map(|number| to_others[number]);
    let [x, y, z] = edges;
    let is_corner = |place: Vector| {
        let mut corners = corners.iter();
        corners.any(|corner| corner.distance(place) <= tolerance_m * 4.0)
    };
    let all = [x + y, y + z, x + z, x + y + z];
    if corners.len() != 8 || !all.into_iter().all(|way| is_corner(first + way)) {
        return None;
    }
    let right = x.try_normalize()?;
    let up = (y - right * y.dot(right)).try_normalize()?;
    let turn = Rotation::from_mat3(&Matrix::from_cols(right, up, right.cross(up)));
    let [x, y, z] = edges.map(|edge| edge.length() * 0.5);
    let middle = first + (edges[0] + edges[1] + edges[2]) * 0.5;
    Some((Pose::from_parts(middle, turn), SharedShape::cuboid(x, y, z)))
}

fn scaled_points(points: &[Vec3], scale: Vec3) -> Vec<Vector> {
    let scaled = (points.iter()).map(|point| vector(at_most_max_size(*point * scale)));
    scaled.collect()
}

fn triangle_mesh(
    points: &[Vector],
    indices: &[u32],
    scale: Vec3,
    problem: &mut Option<String>,
) -> Result<SharedShape, TriMeshBuilderError> {
    let is_mirrored = scale.x * scale.y * scale.z < 0.0;
    let count = indices.len() / 3;
    let triangles: Vec<[u32; 3]> = (indices.as_chunks::<3>().0.iter())
        .filter(|corners| {
            corners
                .iter()
                .all(|corner| (*corner as usize) < points.len())
        })
        // A mirrored triangle lists its corners the other way round, so that its front stays the front.
        .map(|&[a, b, c]| if is_mirrored { [a, c, b] } else { [a, b, c] })
        .collect();
    if triangles.len() < count {
        let skipped = count - triangles.len();
        *problem = Some(format!(
            "has {skipped} triangles with out-of-range indices (skipped)"
        ));
    }
    let (points, triangles) = without_unused_points(points, triangles);
    SharedShape::trimesh_with_flags(points, triangles, TriMeshFlags::FIX_INTERNAL_EDGES)
}

/// The simplified levels of a mesh have corners of their own.
fn without_unused_points(
    points: &[Vector],
    mut triangles: Vec<[u32; 3]>,
) -> (Vec<Vector>, Vec<[u32; 3]>) {
    let mut number_of = vec![u32::MAX; points.len()];
    let mut used = Vec::with_capacity(points.len());
    for corner in triangles.iter_mut().flatten() {
        let number = &mut number_of[*corner as usize];
        if *number == u32::MAX {
            *number = used.len() as u32;
            used.push(points[*corner as usize]);
        }
        *corner = *number;
    }
    (used, triangles)
}

/// The corners and the triangles of a closed or open surface.
pub(crate) fn triangles_of(
    shape: &dyn rapier3d_f64::prelude::Shape,
) -> Option<(Vec<Vector>, Vec<[u32; 3]>)> {
    const ROUND_SIDES: u32 = 16;
    Some(match shape.as_typed_shape() {
        TypedShape::Ball(shape) => shape.to_trimesh(ROUND_SIDES, ROUND_SIDES / 2),
        TypedShape::Capsule(shape) => shape.to_trimesh(ROUND_SIDES, ROUND_SIDES / 4),
        TypedShape::Cuboid(shape) => shape.to_trimesh(),
        TypedShape::ConvexPolyhedron(shape) => shape.to_trimesh(),
        TypedShape::TriMesh(shape) => (shape.vertices().to_vec(), shape.indices().to_vec()),
        _ => return None,
    })
}

/// The corners count from `origin`.
pub(crate) fn append_triangles(
    shape: &SharedShape,
    place: &Pose,
    origin: Vector,
    triangles: &mut Vec<[Vec3; 3]>,
) {
    let Some((corners, indices)) = triangles_of(&**shape) else {
        return;
    };
    let corners: Vec<Vec3> = (corners.iter())
        .map(|corner| (place.transform_point(*corner) - origin).as_vec3())
        .collect();
    let triangle = |indices: &[u32; 3]| indices.map(|index| corners[index as usize]);
    triangles.extend(indices.iter().map(triangle));
}
