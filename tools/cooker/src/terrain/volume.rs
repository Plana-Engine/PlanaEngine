//! What is dug out of the ground or put on it: caves, tunnels and rocks that hang over. Around it the ground is cut into
//! tetrahedra, whose surface meets that of the cells beside them without a gap.

use std::collections::{BTreeMap, HashMap};

use plana_core::math::{Vec2, Vec3, Vec4};
use plana_core::reflect::NamedEnum;

use super::heights::Heights;

/// How far from a shape the ground is still made of tetrahedra, in cells.
const MARGIN_CELLS: f32 = 2.0;

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
pub enum ShapeChange {
    Dig,
    Fill,
}

#[derive(Clone, Copy, Debug)]
pub enum Section {
    /// A ball that rolls along the way.
    Round { radii_m: [f32; 2] },
    /// Walls with half a circle on top of them. The way is on the floor.
    Arch { half_width_m: f32, wall_m: f32 },
}

/// A short straight part of a cave, a tunnel or a rock.
#[derive(Clone, Copy, Debug)]
pub struct Piece {
    /// The number of the shape that it is a part of. Where two shapes meet, the edge between them is rounded.
    pub shape: usize,
    pub change: ShapeChange,
    pub from: Vec3,
    pub to: Vec3,
    pub section: Section,
    /// How far the surface strays from the shape, for a natural look.
    pub roughness_m: f32,
    pub layer: usize,
}

fn hash_corner(corner: [i32; 3]) -> f32 {
    let mut hash = 0x811C_9DC5_u32;
    for axis in corner {
        hash = (hash ^ axis.cast_unsigned()).wrapping_mul(0x0100_0193);
        hash ^= hash >> 15;
    }
    hash = hash.wrapping_mul(0x2C1B_3C6D);
    hash ^= hash >> 12;
    (hash & 0xFFFF) as f32 / 65535.0
}

/// Smooth noise from -1 to 1 with a wave of about two units.
fn noise(at: Vec3) -> f32 {
    let cell = at.floor();
    let within = at - cell;
    let smooth = within * within * (Vec3::splat(3.0) - within * 2.0);
    let corner = [cell.x as i32, cell.y as i32, cell.z as i32];
    let mut sum = 0.0;
    for step in 0..8 {
        let steps = [step & 1, step >> 1 & 1, step >> 2 & 1];
        let value = hash_corner([0, 1, 2].map(|axis| corner[axis] + steps[axis]));
        let shares = [0, 1, 2].map(|axis| {
            if steps[axis] == 1 {
                smooth[axis]
            } else {
                1.0 - smooth[axis]
            }
        });
        sum += value * shares[0] * shares[1] * shares[2];
    }
    2.0 * sum - 1.0
}

impl Piece {
    fn reach_m(&self) -> f32 {
        let widest = match self.section {
            Section::Round { radii_m } => radii_m[0].max(radii_m[1]),
            Section::Arch {
                half_width_m,
                wall_m,
            } => half_width_m + wall_m,
        };
        widest + self.roughness_m
    }

    /// Below zero inside.
    fn distance_m(&self, at: Vec3) -> f32 {
        let way = self.to - self.from;
        let distance_m = match self.section {
            Section::Round { radii_m } => {
                let along = (at - self.from).dot(way) / way.length_squared().max(1e-6);
                let along = along.clamp(0.0, 1.0);
                let radius_m = radii_m[0] + (radii_m[1] - radii_m[0]) * along;
                (at - self.from - way * along).length() - radius_m
            }
            Section::Arch {
                half_width_m,
                wall_m,
            } => {
                let flat_way = Vec2::new(way.x, way.z);
                let flat = Vec2::new(at.x - self.from.x, at.z - self.from.z);
                let along = flat.dot(flat_way) / flat_way.length_squared().max(1e-6);
                let along = along.clamp(0.0, 1.0);
                let aside_m = (flat - flat_way * along).length();
                let above_m = at.y - self.from.y - way.y * along;
                let arch_m = if above_m > wall_m {
                    aside_m.hypot(above_m - wall_m) - half_width_m
                } else {
                    aside_m - half_width_m
                };
                arch_m.max(-above_m)
            }
        };
        if self.roughness_m <= 0.0 {
            return distance_m;
        }
        let wave_m = 0.6 * self.reach_m();
        let rough = 0.7 * noise(at / wave_m) + 0.3 * noise(at * 2.7 / wave_m);
        distance_m + self.roughness_m * rough
    }

    /// Above zero is air.
    fn change_value(&self, value: f32, distance_m: f32, blend_m: f32) -> f32 {
        // A rounded edge would sink where the floor of a tunnel goes on in the ground before it.
        if matches!(self.section, Section::Arch { .. }) {
            return value.max(-distance_m);
        }
        match self.change {
            ShapeChange::Dig => smooth_max(value, -distance_m, blend_m),
            ShapeChange::Fill => -smooth_max(-value, -distance_m, blend_m),
        }
    }

    fn normal_out(&self, at: Vec3, step_m: f32) -> Vec3 {
        let slope = [Vec3::X, Vec3::Y, Vec3::Z]
            .map(|axis| self.distance_m(at + axis * step_m) - self.distance_m(at - axis * step_m));
        Vec3::from_array(slope).normalize_or(Vec3::Y)
    }
}

/// The larger of the two, with a rounded edge where they meet.
fn smooth_max(a: f32, b: f32, blend_m: f32) -> f32 {
    let overlap = (blend_m - (a - b).abs()).max(0.0) / blend_m;
    a.max(b) + overlap * overlap * blend_m * 0.25
}

#[derive(Clone, Copy, Debug)]
pub struct GroundVertex {
    pub position: Vec3,
    pub normal: Vec3,
    pub layer_weights: Vec4,
}

/// A corner of the cells, counted along +X, +Y and +Z.
type Node = [i32; 3];

/// Where the ground is made of tetrahedra.
#[derive(Default)]
pub struct Volume {
    /// Behind those of the corners of the height grid.
    pub vertices: Vec<GroundVertex>,
    /// By the cell, as `Heights::index_of` counts its lowest corner.
    pub cells: BTreeMap<usize, Vec<[u32; 3]>>,
    /// What lies on the edge of a cell, by its lowest corner and whether it runs along X. Between its ends.
    edge_vertices: HashMap<([i32; 2], bool), Vec<u32>>,
}

impl Volume {
    /// Along the edge between two neighboring corners, in this order.
    pub fn on_edge(&self, from: [u32; 2], to: [u32; 2], heights: &Heights) -> Vec<u32> {
        let lowest = [from[0].min(to[0]) as i32, from[1].min(to[1]) as i32];
        let runs_along_x = from[1] == to[1];
        let mut found = (self.edge_vertices.get(&(lowest, runs_along_x)))
            .cloned()
            .unwrap_or_default();
        let start = heights.corner_xz_m(from);
        let corner_count = heights.of_corners_m.len() as u32;
        let distance = |id: &u32| {
            let position = self.vertices[(id - corner_count) as usize].position;
            Vec2::new(position.x, position.z).distance_squared(start)
        };
        found.sort_by(|a, b| distance(a).total_cmp(&distance(b)));
        found
    }
}

struct VolumeMaker<'a> {
    heights: &'a Heights,
    pieces: &'a [Piece],
    /// Of each corner of the height grid that has a shape near it.
    near: HashMap<[i32; 2], Vec<usize>>,
    values: HashMap<Node, f32>,
    vertex_of: HashMap<(Node, Node), u32>,
    volume: Volume,
}

impl VolumeMaker<'_> {
    fn position(&self, [x, y, z]: Node) -> Vec3 {
        let xz = self.heights.corner_xz_m([x as u32, z as u32]);
        Vec3::new(xz.x, y as f32 * self.heights.cell_size_m, xz.y)
    }

    /// The nearest piece of each shape, in the order in which they change the ground.
    fn nearest_pieces(&self, at: Vec3, near: &[usize]) -> Vec<(Piece, f32)> {
        let mut nearest: Vec<(Piece, f32)> = Vec::new();
        for &index in near {
            let piece = self.pieces[index];
            let distance_m = piece.distance_m(at);
            match nearest.last_mut() {
                Some(last) if last.0.shape == piece.shape => {
                    if distance_m < last.1 {
                        *last = (piece, distance_m);
                    }
                }
                _ => nearest.push((piece, distance_m)),
            }
        }
        nearest
    }

    /// Above zero in the air, below zero in the ground.
    fn value(&mut self, node: Node) -> f32 {
        if let Some(&known) = self.values.get(&node) {
            return known;
        }
        let cell_m = self.heights.cell_size_m;
        let at = self.position(node);
        let [x, _, z] = node;
        let mut value = at.y - self.heights.height_m([x as u32, z as u32]);
        let near = self.near.get(&[x, z]).map_or(&[][..], Vec::as_slice);
        for (piece, distance_m) in self.nearest_pieces(at, near) {
            value = piece.change_value(value, distance_m, cell_m);
        }
        // A surface right through a node would make triangles without an area.
        let least = 1e-3 * cell_m;
        if value.abs() < least {
            value = least;
        }
        self.values.insert(node, value);
        value
    }

    fn look_at(&self, position: Vec3, near: &[usize]) -> GroundVertex {
        let cell_m = self.heights.cell_size_m;
        let ground = self.heights.sample(Vec2::new(position.x, position.z));
        let mut normal = ground.normal;
        let mut layer_weights = ground.layer_weights;
        let mut value = position.y - ground.height_m;
        for (piece, distance_m) in self.nearest_pieces(position, near) {
            let side = match piece.change {
                ShapeChange::Dig => -1.0,
                ShapeChange::Fill => 1.0,
            };
            let share = (0.5 + (side * value - distance_m) / (2.0 * cell_m)).clamp(0.0, 1.0);
            if share > 0.0 {
                let out = piece.normal_out(position, 0.25 * cell_m) * side;
                normal = normal.lerp(out, share).normalize_or(out);
                let own = [0, 1, 2, 3].map(|layer| f32::from(layer == piece.layer));
                layer_weights = layer_weights.lerp(Vec4::from_array(own), share);
            }
            value = piece.change_value(value, distance_m, cell_m);
        }
        GroundVertex {
            position,
            normal,
            layer_weights,
        }
    }

    /// Between a node in the ground and one in the air.
    fn vertex_between(&mut self, a: Node, b: Node) -> u32 {
        let (low, high) = if a < b { (a, b) } else { (b, a) };
        let corner_count = self.heights.of_corners_m.len() as u32;
        let stands = low[0] == high[0] && low[2] == high[2];
        if stands && !self.near.contains_key(&[low[0], low[2]]) {
            return (self.heights).index_of([low[0] as u32, low[2] as u32]) as u32;
        }
        if let Some(&known) = self.vertex_of.get(&(low, high)) {
            return known;
        }
        let (value_low, value_high) = (self.value(low), self.value(high));
        let share = value_low / (value_low - value_high);
        let position = self.position(low).lerp(self.position(high), share);
        let mut near: Vec<usize> = [low, high]
            .iter()
            .flat_map(|node| self.near.get(&[node[0], node[2]]).into_iter().flatten())
            .copied()
            .collect();
        near.sort_unstable();
        near.dedup();
        let id = corner_count + self.volume.vertices.len() as u32;
        self.volume.vertices.push(self.look_at(position, &near));
        self.vertex_of.insert((low, high), id);
        let runs_along_x = low[2] == high[2];
        if !stands && (runs_along_x || low[0] == high[0]) {
            let lowest = [low[0], low[2].min(high[2])];
            let edge = (self.volume.edge_vertices).entry((lowest, runs_along_x));
            edge.or_default().push(id);
        }
        id
    }

    fn cut_tetrahedron(&mut self, nodes: [Node; 4], triangles: &mut Vec<[u32; 3]>) {
        let is_air = nodes.map(|node| self.value(node) > 0.0);
        let of_kind = |air: bool| {
            let nodes = nodes.iter().zip(is_air);
            let found = nodes.filter(move |(_, is_air)| *is_air == air);
            found.map(|(node, _)| *node).collect::<Vec<_>>()
        };
        let (ground, air) = (of_kind(false), of_kind(true));
        let corners = match (&ground[..], &air[..]) {
            (&[alone], &[a, b, c]) | (&[a, b, c], &[alone]) => {
                vec![(alone, a), (alone, b), (alone, c)]
            }
            (&[a, b], &[c, d]) => vec![(a, c), (a, d), (b, d), (b, c)],
            _ => return,
        };
        let middle = |nodes: &[Node]| {
            let sum: Vec3 = nodes.iter().map(|&node| self.position(node)).sum();
            sum / nodes.len() as f32
        };
        let up = middle(&air) - middle(&ground);
        let nodes_m = corners
            .iter()
            .map(|&(a, b)| (self.position(a) + self.position(b)) * 0.5);
        let nodes_m: Vec<Vec3> = nodes_m.collect();
        let turn = (nodes_m[1] - nodes_m[0]).cross(nodes_m[2] - nodes_m[0]);
        let mut ids: Vec<u32> = corners
            .iter()
            .map(|&(a, b)| self.vertex_between(a, b))
            .collect();
        if turn.dot(up) < 0.0 {
            ids.reverse();
        }
        for second in 1..ids.len() - 1 {
            triangles.push([ids[0], ids[second], ids[second + 1]]);
        }
    }

    fn cut_cell(&mut self, [x, z]: [i32; 2], levels: [i32; 2]) -> Vec<[u32; 3]> {
        // From the lowest corner to the highest, over one step along each axis in every order.
        const ORDERS: [[usize; 3]; 6] = [
            [0, 1, 2],
            [0, 2, 1],
            [1, 0, 2],
            [1, 2, 0],
            [2, 0, 1],
            [2, 1, 0],
        ];
        let mut triangles = Vec::new();
        for y in levels[0]..levels[1] {
            for order in ORDERS {
                let mut nodes = [[x, y, z]; 4];
                for step in 0..3 {
                    nodes[step + 1] = nodes[step];
                    nodes[step + 1][order[step]] += 1;
                }
                self.cut_tetrahedron(nodes, &mut triangles);
            }
        }
        triangles
    }
}

/// `pieces` change the ground one after another.
pub fn make_volume(heights: &Heights, pieces: &[Piece]) -> Volume {
    let cell_m = heights.cell_size_m;
    let margin_m = MARGIN_CELLS * cell_m;
    let [last_x, last_z] = heights.cell_counts().map(|cells| cells as i32);
    let mut near: HashMap<[i32; 2], Vec<usize>> = HashMap::new();
    let bounds_of = |piece: &Piece| {
        let reach = Vec3::splat(piece.reach_m() + margin_m);
        (
            piece.from.min(piece.to) - reach,
            piece.from.max(piece.to) + reach,
        )
    };
    for (index, piece) in pieces.iter().enumerate() {
        let (low, high) = bounds_of(piece);
        let low = heights.to_cells(Vec2::new(low.x, low.z)).ceil();
        let high = heights.to_cells(Vec2::new(high.x, high.z)).floor();
        for z in (low.y as i32).max(0)..=(high.y as i32).min(last_z) {
            for x in (low.x as i32).max(0)..=(high.x as i32).min(last_x) {
                near.entry([x, z]).or_default().push(index);
            }
        }
    }
    let mut levels_of: BTreeMap<[i32; 2], [i32; 2]> = BTreeMap::new();
    for (&[x, z], pieces_here) in &near {
        let ranges = pieces_here.iter().map(|&index| {
            let (low, high) = bounds_of(&pieces[index]);
            [low.y, high.y]
        });
        let range = ranges
            .reduce(|a, b| [a[0].min(b[0]), a[1].max(b[1])])
            .unwrap_or_default();
        for cell in [[x - 1, z - 1], [x, z - 1], [x - 1, z], [x, z]] {
            if cell[0] < 0 || cell[1] < 0 || cell[0] >= last_x || cell[1] >= last_z {
                continue;
            }
            let corners = [[0, 0], [1, 0], [0, 1], [1, 1]];
            let grounds = corners.map(|[right, down]| {
                heights.height_m([(cell[0] + right) as u32, (cell[1] + down) as u32])
            });
            let low = grounds.into_iter().fold(range[0], f32::min);
            let high = grounds.into_iter().fold(range[1], f32::max);
            let levels = [
                (low / cell_m).floor() as i32 - 1,
                (high / cell_m).ceil() as i32 + 1,
            ];
            let known = levels_of.entry(cell).or_insert(levels);
            *known = [known[0].min(levels[0]), known[1].max(levels[1])];
        }
    }
    let mut maker = VolumeMaker {
        heights,
        pieces,
        near,
        values: HashMap::new(),
        vertex_of: HashMap::new(),
        volume: Volume::default(),
    };
    for (cell, levels) in levels_of {
        let triangles = maker.cut_cell(cell, levels);
        let index = heights.index_of([cell[0] as u32, cell[1] as u32]);
        maker.volume.cells.insert(index, triangles);
    }
    maker.volume
}
