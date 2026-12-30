//! The pieces that a model breaks into, as shapes for Rapier.

use std::sync::{Arc, OnceLock};

use plana_asset::asset_manager::AssetManager;
use plana_asset::fracture::{Fracture, Piece, fracture_key};
use plana_asset::lease::{Lease, LoadState};
use plana_core::math::Vec3;
use rapier3d_f64::prelude::{Real, SharedShape, Vector};

use crate::convert::vector;
use crate::shapes::PreparedShape;

/// Pieces fit so closely that they would wedge each other in.
const FALLING_HULL: f32 = 0.92;

/// The hulls of a model with one stretch, whatever its size, so that stones of many sizes share them.
pub(crate) struct Pieces {
    pub fracture: Arc<Fracture>,
    standing_hulls: Vec<SharedShape>,
    falling_hulls: Vec<SharedShape>,
}

impl Pieces {
    /// From the center of the piece.
    pub fn standing_hull(&self, piece: u32, size: f32) -> SharedShape {
        resized(&self.standing_hulls[piece as usize], size)
    }
    pub fn falling_hull(&self, piece: u32, size: f32) -> SharedShape {
        resized(&self.falling_hulls[piece as usize], size)
    }
}

fn resized(hull: &SharedShape, size: f32) -> SharedShape {
    let other_size = hull.as_convex_polyhedron().filter(|_| size != 1.0);
    let made = other_size.and_then(|it| it.clone().scaled(Vector::splat(Real::from(size))));
    made.map_or_else(|| hull.clone(), SharedShape::new)
}

/// How large a scale makes a thing, and how it stretches it besides.
pub(crate) fn size_and_stretch(scale: Vec3) -> (f32, Vec3) {
    let size = scale.abs().max_element();
    if size > 0.0 {
        (size, scale / size)
    } else {
        (1.0, scale)
    }
}

/// The `Pieces` of a mesh. A thread in the background makes them before the first hit needs them.
pub(crate) struct PreparedPieces {
    mesh: String,
    stretch: Vec3,
    made: OnceLock<(Lease<Fracture>, Option<Arc<Pieces>>)>,
}

impl PreparedShape for PreparedPieces {
    type Variant = ();
    fn new(mesh: &str, stretch: Vec3, (): ()) -> Self {
        Self {
            mesh: mesh.to_owned(),
            stretch,
            made: OnceLock::new(),
        }
    }
    fn is_outdated(&self) -> bool {
        let made = self.made.get();
        made.is_some_and(|(lease, _)| lease.state() != LoadState::Ready)
    }
}

impl PreparedPieces {
    /// Waits for a thread that is at it already. `None` when the mesh has no fracture.
    pub fn make(&self, assets: &AssetManager) -> Option<&Arc<Pieces>> {
        let (_, pieces) = self.made.get_or_init(|| {
            let lease = assets.load_now::<Fracture>(&fracture_key(&self.mesh));
            let pieces = lease.get().map(|fracture| {
                Arc::new(Pieces {
                    fracture: fracture.clone(),
                    standing_hulls: hulls_of(fracture, self.stretch),
                    falling_hulls: hulls_of(fracture, self.stretch * FALLING_HULL),
                })
            });
            (lease, pieces)
        });
        pieces.as_ref()
    }
}

fn hulls_of(fracture: &Fracture, stretch: Vec3) -> Vec<SharedShape> {
    let is_mirrored = stretch.element_product() < 0.0;
    let hull = |piece: Piece| {
        let corners = piece
            .hull_corners
            .iter()
            .map(|&corner| vector(Vec3::from(corner) * stretch));
        let corners: Vec<Vector> = corners.collect();
        let triangles = piece.hull_triangles.iter();
        let triangles: Vec<_> = triangles
            .map(|&[a, b, c]| if is_mirrored { [a, c, b] } else { [a, b, c] })
            .collect();
        SharedShape::convex_mesh(corners.clone(), &triangles)
            .or_else(|| SharedShape::convex_hull(&corners))
            .unwrap_or_else(|| SharedShape::ball(0.02))
    };
    fracture.pieces().map(hull).collect()
}
