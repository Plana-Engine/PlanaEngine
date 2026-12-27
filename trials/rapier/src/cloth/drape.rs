//! How the bones hold the cloth.

use super::Vec3;
use super::recording::{Cloth, Tick};

#[derive(Clone, Copy, Debug)]
pub struct Edge {
    pub ends: [usize; 2],
    pub length: f32,
}

#[derive(Clone, Copy, Debug)]
pub struct PlacedCapsule {
    pub start: Vec3,
    pub end: Vec3,
    pub start_radius: f32,
    pub end_radius: f32,
}

/// Where the bones hold the cloth at one moment.
#[derive(Clone, Debug)]
pub struct Held {
    pub places: Vec<Vec3>,
    pub capsules: Vec<PlacedCapsule>,
}

pub struct Drape<'a> {
    pub cloth: &'a Cloth,
    pub edges: Vec<Edge>,
}

impl<'a> Drape<'a> {
    pub fn new(cloth: &'a Cloth) -> Self {
        let position = |vertex: usize| cloth.vertices[vertex].position;
        let sides = cloth.triangles.iter().flat_map(|t| [[t[0], t[1]], [t[1], t[2]], [t[2], t[0]]]);
        let mut sides: Vec<[usize; 2]> = sides.map(|[a, b]| [a.min(b), a.max(b)]).collect();
        sides.sort_unstable();
        sides.dedup();
        let edges = sides.into_iter().map(|ends| Edge { ends, length: position(ends[0]).distance(position(ends[1])) });
        Self { cloth, edges: edges.collect() }
    }

    pub fn is_sewn(&self, vertex: usize) -> bool {
        self.cloth.vertices[vertex].hanging_length <= 0.0
    }

    pub fn held(&self, tick: &Tick) -> Held {
        let places: Vec<Vec3> = self
            .cloth
            .vertices
            .iter()
            .map(|v| tick.turn * v.skin.blend(&tick.skinning).transform_point3(v.position))
            .collect();
        let capsules = self
            .cloth
            .capsules
            .iter()
            .map(|capsule| {
                let place = |point: Vec3| tick.turn * tick.model[capsule.joint].transform_point3(point);
                PlacedCapsule {
                    start: place(capsule.start),
                    end: place(capsule.end),
                    start_radius: capsule.start_radius,
                    end_radius: capsule.end_radius,
                }
            })
            .collect();
        Held { places, capsules }
    }
}

impl PlacedCapsule {
    /// How to move a point that is inside the capsule out of it.
    pub fn way_out(&self, point: Vec3) -> Option<Vec3> {
        let axis = self.end - self.start;
        let along = ((point - self.start).dot(axis) / axis.length_squared().max(1e-8)).clamp(0.0, 1.0);
        let radius = self.start_radius + (self.end_radius - self.start_radius) * along;
        let out = point - (self.start + axis * along);
        let distance_squared = out.length_squared();
        (distance_squared < radius * radius && distance_squared > 1e-12).then(|| {
            let distance = distance_squared.sqrt();
            out * ((radius - distance) / distance)
        })
    }
}
