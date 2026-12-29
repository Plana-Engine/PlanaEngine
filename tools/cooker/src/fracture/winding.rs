//! How often a mesh goes round a point. About one inside, also for meshes that have holes or consist of open and
//! overlapping parts.

use std::f64::consts::PI;

use plana_core::math::DVec3;

struct Node {
    middle: DVec3,
    /// The sum of the normals times the areas.
    area_normal: DVec3,
    radius_m: f64,
    first: usize,
    count: usize,
    /// Of the first of its two children, which lie side by side; none for a leaf.
    child: Option<usize>,
}

/// "Fast Winding Numbers for Soups and Clouds", Barill et al. 2018: what is far away counts as one small face.
pub struct Winding {
    triangles: Vec<[DVec3; 3]>,
    nodes: Vec<Node>,
}

fn solid_angle(point: DVec3, corners: &[DVec3; 3]) -> f64 {
    let [a, b, c] = corners.map(|corner| corner - point);
    let (la, lb, lc) = (a.length(), b.length(), c.length());
    let below = la * lb * lc + a.dot(b) * lc + b.dot(c) * la + c.dot(a) * lb;
    2.0 * a.dot(b.cross(c)).atan2(below)
}

fn middle_of(corners: &[DVec3; 3]) -> DVec3 {
    corners.iter().sum::<DVec3>() / 3.0
}

impl Winding {
    pub fn new(triangles: &[[DVec3; 3]]) -> Self {
        let mut winding = Self {
            triangles: triangles.to_vec(),
            nodes: Vec::new(),
        };
        let root = winding.node(0, triangles.len());
        winding.nodes.push(root);
        winding.divide(0);
        winding
    }

    fn node(&self, first: usize, count: usize) -> Node {
        let triangles = &self.triangles[first..first + count];
        let (mut area_m2, mut middle, mut area_normal) = (0.0, DVec3::ZERO, DVec3::ZERO);
        for corners in triangles {
            let [a, b, c] = *corners;
            let normal = (b - a).cross(c - a) * 0.5;
            area_m2 += normal.length();
            middle += middle_of(corners) * normal.length();
            area_normal += normal;
        }
        let middle = if area_m2 > 0.0 {
            middle / area_m2
        } else {
            triangles.first().map_or(DVec3::ZERO, middle_of)
        };
        let distances = triangles
            .iter()
            .flatten()
            .map(|corner| corner.distance(middle));
        Node {
            middle,
            area_normal,
            radius_m: distances.fold(0.0, f64::max),
            first,
            count,
            child: None,
        }
    }

    fn divide(&mut self, index: usize) {
        const LEAF: usize = 8;
        let Node { first, count, .. } = self.nodes[index];
        if count <= LEAF {
            return;
        }
        let triangles = &mut self.triangles[first..first + count];
        let middles = || triangles.iter().map(middle_of);
        let low = middles().fold(DVec3::INFINITY, DVec3::min);
        let size = middles().fold(DVec3::NEG_INFINITY, DVec3::max) - low;
        let axis = size.max_position();
        let half = count / 2;
        triangles.select_nth_unstable_by(half, |a, b| {
            middle_of(a)[axis].total_cmp(&middle_of(b)[axis])
        });
        let child = self.nodes.len();
        self.nodes[index].child = Some(child);
        for (first, count) in [(first, half), (first + half, count - half)] {
            let node = self.node(first, count);
            self.nodes.push(node);
        }
        self.divide(child);
        self.divide(child + 1);
    }

    pub fn is_inside(&self, point: DVec3) -> bool {
        /// So many times its radius away, a group of triangles counts as one face.
        const FAR: f64 = 2.0;
        let mut angle = 0.0;
        let mut waiting = vec![0];
        while let Some(index) = waiting.pop() {
            let node = &self.nodes[index];
            let to_node = node.middle - point;
            let distance_m = to_node.length();
            if distance_m > FAR * node.radius_m && distance_m > 0.0 {
                angle += node.area_normal.dot(to_node) / distance_m.powi(3);
            } else if let Some(child) = node.child {
                waiting.extend([child, child + 1]);
            } else {
                let triangles = &self.triangles[node.first..node.first + node.count];
                angle += triangles
                    .iter()
                    .map(|corners| solid_angle(point, corners))
                    .sum::<f64>();
            }
        }
        angle / (4.0 * PI) > 0.5
    }
}
