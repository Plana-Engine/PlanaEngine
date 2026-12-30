use plana_asset::format::{
    ExtraVertex, MeshHeader, OctahedralNormal, StaticVertex, SubmeshRecord, vertex_flag,
};
use plana_asset::mesh::Mesh;
use plana_asset::terrain::is_terrain;
use plana_core::math::{Vec2, Vec3};

const CELLS_X: u32 = 64;
const CELLS_Z: u32 = 128;

fn height_m(x: f32, z: f32) -> f32 {
    5.0 + 7.0 * (x * 0.13).sin() * (z * 0.09).cos()
}

/// 64 m by 128 m of round hills up to 12 m high; the first ground material changes to the second from West to East. Below
/// lies the flat floor of a cave.
fn hills() -> Mesh {
    let mut mesh = Mesh {
        logical_path: "game://hills.terrain.json/tile_0_0".to_owned(),
        header: MeshHeader {
            vertex_flags: vertex_flag::HAS_EXTRA_STREAM | vertex_flag::HAS_COLOR0,
            ..MeshHeader::default()
        },
        ..Mesh::default()
    };
    for is_cave in [false, true] {
        let first = mesh.vertices.len() as u32;
        for corner in 0..(CELLS_X + 1) * (CELLS_Z + 1) {
            let (column, row) = (corner % (CELLS_X + 1), corner / (CELLS_X + 1));
            let (x, z) = (column as f32 - 32.0, row as f32 - 64.0);
            let y = if is_cave { -20.0 } else { height_m(x, z) };
            mesh.vertices.push(StaticVertex {
                position: [x, y, z],
                normal: OctahedralNormal::new(Vec3::Y),
                ..StaticVertex::default()
            });
            let second = column * 255 / CELLS_X;
            mesh.extra_vertices.push(ExtraVertex {
                color0_rgba8: (255 - second) | (second << 8),
                uv1: [0.1, if is_cave { 1.0 } else { 0.0 }],
                ..ExtraVertex::default()
            });
            if column < CELLS_X && row < CELLS_Z {
                let corners = [0, CELLS_X + 1, 1, 1, CELLS_X + 1, CELLS_X + 2];
                mesh.indices
                    .extend(corners.map(|corner_of_cell| first + corner + corner_of_cell));
            }
        }
    }
    let mut submesh = SubmeshRecord {
        vertex_count: mesh.vertices.len() as u32,
        ..SubmeshRecord::default()
    };
    submesh.lods[0].index_count = mesh.indices.len() as u32;
    mesh.submeshes = vec![submesh];
    mesh
}

#[track_caller]
fn assert_near(value: f32, expected: f32) {
    assert!(
        (value - expected).abs() <= 1e-4,
        "{value} is not {expected}"
    );
}

#[test]
fn a_terrain_and_each_of_its_meshes_are_ground() {
    assert!(is_terrain("game://terrains/marsh.terrain.json"));
    assert!(is_terrain("game://terrains/marsh.terrain.json/tile_0_0"));
    assert!(!is_terrain("game://terrains/marsh.gltf/tile_0_0"));
}

#[test]
fn the_ground_is_known_on_the_corners_and_between_them() {
    let hills = hills();
    let top = |x: f32, z: f32| {
        let points = hills.ground_at(Vec2::new(x, z));
        points.max_by(|a, b| a.height_m.total_cmp(&b.height_m))
    };
    let corner = top(-22.0, -44.0).unwrap();
    assert_near(corner.height_m, height_m(-22.0, -44.0));

    // On the edge between the two triangles of a cell.
    let between = top(-21.5, -43.5).unwrap();
    let ends = [height_m(-21.0, -44.0), height_m(-22.0, -43.0)];
    assert_near(between.height_m, f32::midpoint(ends[0], ends[1]));
    assert_near(between.normal.length(), 1.0);
    assert_near(between.layer_weights.element_sum(), 1.0);
    assert!(between.layer_weights.x > 4.0 * between.layer_weights.y);
    assert_near(between.mud_share, 0.0);

    assert!(top(32.0, 64.0).is_some());
    assert!(top(32.1, 0.0).is_none());
}

#[test]
fn a_cave_has_a_floor_below_the_ground_above_it() {
    let hills = hills();
    let mut points: Vec<_> = hills.ground_at(Vec2::new(3.3, 7.2)).collect();
    points.sort_by(|a, b| a.height_m.total_cmp(&b.height_m));
    let [floor, roof] = points[..] else {
        panic!("{} places", points.len());
    };
    assert_near(floor.height_m, -20.0);
    assert_near(floor.mud_depth_m, 0.1);
    assert_near(floor.mud_share, 1.0);
    assert!(roof.height_m > -2.1);
    assert!(hills.has_mud());
}
