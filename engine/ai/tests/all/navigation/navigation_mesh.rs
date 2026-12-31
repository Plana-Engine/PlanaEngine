use std::collections::BTreeMap;
use std::sync::{Arc, Mutex};

use plana_ai::navigation::cooked::CookedTiles;
use plana_ai::navigation::navigation_mesh::{
    NavigationMesh, NavigationMeshConfig, ObstacleBox, Reuse, Triangle,
};
use plana_ai::navigation::navigation_state::NavigationState;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::Files;
use plana_core::math::{Vec3, WorldPosition};

use super::{add_box, add_quad, boxes};

fn build(triangles: &[Triangle]) -> NavigationMesh {
    build_with(triangles, Reuse::Nothing)
}
fn build_with(triangles: &[Triangle], reuse: Reuse) -> NavigationMesh {
    NavigationMesh::build(triangles, NavigationMeshConfig::default(), reuse).unwrap()
}

/// Cooked files in memory.
#[derive(Default)]
struct CookedFiles(Mutex<BTreeMap<String, Vec<u8>>>);
impl Files for CookedFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let files = self.0.lock().unwrap();
        files
            .get(path)
            .cloned()
            .ok_or_else(|| Error::not_found(path))
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("tiles are not text")
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        self.all().into_keys().collect()
    }
}
impl CookedFiles {
    fn all(&self) -> BTreeMap<String, Vec<u8>> {
        self.0.lock().unwrap().clone()
    }
    fn has(&self, files: &BTreeMap<String, Vec<u8>>) -> bool {
        self.all() == *files
    }
    fn tiles(self: &Arc<Self>) -> CookedTiles {
        CookedTiles::new(self.clone(), "level/".to_owned())
    }
    fn cook(self: &Arc<Self>, level: &[Triangle], obstacles: &[ObstacleBox]) {
        let write = |path: &str, bytes: &[u8]| {
            self.0
                .lock()
                .unwrap()
                .insert(path.to_owned(), bytes.to_vec());
            Ok(())
        };
        let config = NavigationMeshConfig::default();
        let cooked = self
            .tiles()
            .cook_triangles(level, &config, obstacles, &write);
        cooked.unwrap();
    }
    fn with_each(&self, change: impl Fn(&[u8]) -> Vec<u8>) -> Arc<Self> {
        let files = self.all().into_iter();
        let changed = files.map(|(path, bytes)| (path, change(&bytes)));
        Arc::new(Self(Mutex::new(changed.collect())))
    }
}

fn small_tiles() -> NavigationMeshConfig {
    NavigationMeshConfig {
        tile_size_cells: 32,
        ..Default::default()
    }
}
fn floor_with_wall(wall_end_z: f32) -> Vec<Triangle> {
    boxes(&[
        ([-5.0, -0.2, -5.0], [5.0, 0.0, 5.0]),
        ([-0.25, 0.0, -5.0], [0.25, 2.0, wall_end_z]),
    ])
}
fn obstacle(center: [f32; 3], half_extents: [f32; 3]) -> Vec<ObstacleBox> {
    let [[x, y, z], [hx, hy, hz]] = [center, half_extents];
    vec![ObstacleBox {
        center: Vec3::new(x, y, z),
        half_extents: Vec3::new(hx, hy, hz),
    }]
}
fn has_way(mesh: &NavigationMesh, from: Vec3, to: Vec3) -> bool {
    !mesh.find_path(from, to).is_empty()
}
fn path_length(path: &[Vec3]) -> f32 {
    path.windows(2)
        .map(|pair| (pair[1] - pair[0]).length())
        .sum()
}
fn distance_from_above(a: Vec3, b: Vec3) -> f32 {
    (a.x - b.x).hypot(a.z - b.z)
}

#[test]
fn tiles_keep_seams_connected_and_reuse_only_unchanged_inputs() {
    let mut level = boxes(&[([-18.0, -0.2, 1.0], [18.0, 0.0, 5.0])]);
    let (from, to) = (Vec3::new(-16.0, 0.0, 3.0), Vec3::new(16.0, 0.0, 3.0));
    let initial = build(&level);
    assert_eq!((initial.tile_count(), initial.rebuilt_tile_count()), (6, 6));
    let way = initial.find_path(from, to);
    assert!((path_length(&way) - 32.0).abs() < 0.1);

    let files = Arc::new(CookedFiles::default());
    files.cook(&level, &[]);
    assert_eq!(files.all().len(), 2);
    let cooked = files.tiles();
    let loaded = build_with(&level, Reuse::Cooked(&cooked));
    assert_eq!(loaded.rebuilt_tile_count(), 0);
    assert_eq!(loaded.find_path(from, to), way);
    let damage = |bytes: &[u8]| {
        let mut damaged = bytes.to_vec();
        *damaged.last_mut().unwrap() ^= 1;
        damaged
    };
    let cut = |size: usize| files.with_each(|bytes| bytes[..size].to_vec());
    for unusable in [files.with_each(damage), cut(20), cut(3), cut(0)] {
        let recovered = build_with(&level, Reuse::Cooked(&unusable.tiles()));
        assert_eq!(recovered.rebuilt_tile_count(), 6);
    }
    let resized = NavigationMesh::build(&level, small_tiles(), Reuse::Cooked(&cooked)).unwrap();
    assert!(resized.rebuilt_tile_count() > 6);
    let same = build_with(&level, Reuse::Mesh(&initial));
    assert_eq!(same.rebuilt_tile_count(), 0);
    assert_eq!(same.find_path(from, to), way);

    // The wall touches the borders of both neighbors across x = 0.
    add_box(&mut level, [-0.1, 0.0, 1.0], [0.1, 2.0, 5.0]);
    for reuse in [Reuse::Cooked(&cooked), Reuse::Mesh(&initial)] {
        let changed = build_with(&level, reuse);
        assert_eq!(changed.rebuilt_tile_count(), 2);
        assert!(!has_way(&changed, from, to));
    }
    assert!(has_way(&initial, from, to));
    let changed = build_with(&level, Reuse::Mesh(&initial));
    let smaller = NavigationMesh::build(&level, small_tiles(), Reuse::Mesh(&changed)).unwrap();
    assert!(smaller.tile_count() > changed.tile_count());
    assert!(!has_way(&smaller, from, to));
    let no_tiles = NavigationMeshConfig {
        tile_size_cells: 0,
        ..Default::default()
    };
    assert!(NavigationMesh::build(&level, no_tiles, Reuse::Nothing).is_err());
}

#[test]
fn a_straight_path_keeps_no_corner_where_four_tiles_meet() {
    let mesh = build(&boxes(&[([-5.0, -0.2, -5.0], [5.0, 0.0, 5.0])]));
    assert_eq!(mesh.tile_count(), 4);
    for (from_z, to_z) in [(-0.01, 0.01), (-3.0, 3.0), (0.0, 0.0)] {
        let (from, to) = (Vec3::new(-3.0, 0.0, from_z), Vec3::new(3.0, 0.0, to_z));
        let path = mesh.find_path(from, to);
        assert_eq!(path.len(), 2, "{path:?}");
        assert!(distance_from_above(path[0], from) < 0.01);
        assert!(distance_from_above(path[1], to) < 0.01);
    }
}

#[test]
fn a_single_tile_and_distant_islands_share_the_same_grid() {
    let near = ([1.0, -0.2, 1.0], [5.0, 0.0, 5.0]);
    let far = ([1002.0, -0.2, 1.0], [1005.0, 0.0, 5.0]);
    let one = build(&boxes(&[near]));
    assert_eq!(one.tile_count(), 1);
    let islands = build_with(&boxes(&[near, far]), Reuse::Mesh(&one));
    assert_eq!((islands.tile_count(), islands.rebuilt_tile_count()), (2, 1));
    let removed = build_with(&boxes(&[near]), Reuse::Mesh(&islands));
    assert_eq!((removed.tile_count(), removed.rebuilt_tile_count()), (1, 0));
    let on_far = Vec3::new(1003.0, 0.0, 3.0);
    assert!(removed.find_nearest_point(on_far).is_none());
    assert!(islands.find_nearest_point(on_far).is_some());
    assert!(!has_way(&islands, Vec3::new(3.0, 0.0, 3.0), on_far));
}

#[test]
fn a_path_goes_around_a_wall_through_the_gap_at_its_end() {
    let level = floor_with_wall(3.0);
    let mesh = build(&level);
    assert!(mesh.polygon_count() > 0);
    let (from, to) = (Vec3::new(-3.0, 0.0, -3.0), Vec3::new(3.0, 0.0, -3.0));
    let path = mesh.find_path(from, to);
    assert!(path.len() >= 3);
    assert!((path[0] - from).length() < 0.2);
    assert!((path[path.len() - 1] - to).length() < 0.2);
    assert!(path.iter().any(|corner| corner.z > 3.3));
    assert!(path_length(&path) > 13.0);
    assert_eq!(build(&level).find_path(from, to), path);
}

/// 180 m with a pillar every 6 m and a wall across it that leaves a gap at its far end.
fn pillars_and_wall(gap_m: f32) -> NavigationMesh {
    const HALF_M: f32 = 90.0;
    let mut level = boxes(&[
        ([-HALF_M, -0.2, -HALF_M], [HALF_M, 0.0, HALF_M]),
        ([-0.25, 0.0, -HALF_M], [0.25, 3.0, HALF_M - gap_m]),
    ]);
    let places = || (0..30_u8).map(|index| f32::from(index) * 6.0 - HALF_M + 3.0);
    for (x, z) in places().flat_map(|x| places().map(move |z| (x, z))) {
        add_box(&mut level, [x - 1.0, 0.0, z - 1.0], [x + 1.0, 3.0, z + 1.0]);
    }
    build(&level)
}

#[test]
fn a_way_around_a_long_wall_among_many_pillars_is_found_only_when_it_has_a_gap() {
    let (from, to) = (Vec3::new(-1.0, 0.0, -84.0), Vec3::new(1.0, 0.0, -84.0));
    let mesh = pillars_and_wall(4.0);
    assert!(has_way(&mesh, from, to) && has_way(&mesh, to, from));
    let mesh = pillars_and_wall(0.0);
    assert!(!has_way(&mesh, from, to) && !has_way(&mesh, to, from));
    assert!(has_way(&mesh, from, Vec3::new(-84.0, 0.0, 84.0)));
}

#[test]
fn no_path_crosses_a_wall_with_no_gap() {
    let mesh = build(&floor_with_wall(5.0));
    let from = Vec3::new(-3.0, 0.0, -3.0);
    assert!(!has_way(&mesh, from, Vec3::new(3.0, 0.0, -3.0)));
    assert!(has_way(&mesh, from, Vec3::new(-3.0, 0.0, 3.0)));
}

#[test]
fn a_winding_path_of_more_than_512_polygons_is_found() {
    let mut level = boxes(&[([0.0, -0.2, 0.0], [120.0, 0.0, 120.0])]);
    for row in 1..60 {
        let z = row as f32 * 2.0;
        let (low, high) = if row % 2 == 0 {
            (0.0, 118.0)
        } else {
            (2.0, 120.0)
        };
        add_box(&mut level, [low, 0.0, z - 0.1], [high, 2.0, z + 0.1]);
    }
    let mesh = build(&level);
    let path = mesh.find_path(Vec3::new(119.0, 0.0, 1.0), Vec3::new(119.0, 0.0, 119.0));
    assert!(path_length(&path) > 59.0 * 110.0);
}

#[test]
fn the_nearest_point_lies_on_the_floor_and_off_the_walls() {
    let mesh = build(&floor_with_wall(3.0));
    let on_floor = mesh.find_nearest_point(Vec3::new(-2.0, 0.5, 0.0)).unwrap();
    assert!(on_floor.y.abs() < 0.15);
    assert!((on_floor.x + 2.0).abs() < 0.05);
    let near_wall = mesh.find_nearest_point(Vec3::new(0.0, 0.0, -2.0)).unwrap();
    assert!((0.25 + 0.35 - 0.15..2.0).contains(&near_wall.x.abs()));
    assert!(
        mesh.find_nearest_point(Vec3::new(20.0, 0.0, 20.0))
            .is_none()
    );
}

#[test]
fn a_mesh_needs_a_walkable_floor_at_finite_places() {
    let build = |triangles: &[Triangle]| {
        NavigationMesh::build(triangles, NavigationMeshConfig::default(), Reuse::Nothing)
            .map_err(|error| error.code)
            .err()
    };
    assert_eq!(build(&[]), Some(ErrorCode::InvalidData));
    let mut wall = Vec::new();
    add_quad(
        &mut wall,
        [
            Vec3::ZERO,
            Vec3::new(4.0, 0.0, 0.0),
            Vec3::new(4.0, 3.0, 0.0),
            Vec3::new(0.0, 3.0, 0.0),
        ],
        Vec3::new(0.0, 0.0, 1.0),
    );
    assert_eq!(build(&wall), Some(ErrorCode::InvalidData));
    for bad in [f32::NAN, f32::INFINITY, 1.0e30] {
        let mut floor = boxes(&[([-5.0, -0.2, -5.0], [5.0, 0.0, 5.0])]);
        floor[0][0].x = bad;
        assert_eq!(build(&floor), Some(ErrorCode::Unsupported));
        floor[0][0] = Vec3::new(0.0, bad, 0.0);
        let _ = build(&floor);
    }
}

#[test]
fn a_long_floor_makes_a_few_polygons_and_the_mesh_follows_a_ridge() {
    let long = build(&boxes(&[([-20.0, -0.2, -2.0], [20.0, 0.0, 2.0])]));
    assert!((3..50).contains(&long.polygon_count()));

    let mut ridge = Vec::new();
    for side in [-5.0, 5.0] {
        let corners = [
            Vec3::new(side, 0.0, -2.0),
            Vec3::new(0.0, 0.5, -2.0),
            Vec3::new(0.0, 0.5, 2.0),
            Vec3::new(side, 0.0, 2.0),
        ];
        add_quad(&mut ridge, corners, Vec3::Y);
    }
    let top = build(&ridge)
        .find_nearest_point(Vec3::new(0.0, 1.0, 0.0))
        .unwrap();
    assert!((top.y - 0.5).abs() < 0.15);
}

#[test]
fn obstacles_cover_many_tiles_and_leave_the_original_mesh_when_they_go() {
    let level = boxes(&[([-10.0, -0.2, -10.0], [10.0, 0.0, 10.0])]);
    let base = build(&level);
    assert!(base.tile_count() > 8);
    let (from, to) = (Vec3::new(-8.0, 0.0, 2.0), Vec3::new(8.0, 0.0, 2.0));
    let straight = base.find_path(from, to);
    assert_eq!(straight.len(), 2);
    let everywhere = || obstacle([0.0, 1.0, 0.0], [11.0, 1.0, 11.0]);

    let blocked = base.with_obstacles(everywhere()).unwrap();
    assert_eq!(blocked.rebuilt_tile_count(), base.tile_count());
    assert_eq!(blocked.tile_count(), 0);
    assert!(!has_way(&blocked, from, to));
    let files = Arc::new(CookedFiles::default());
    let size = || files.all().values().map(Vec::len).sum::<usize>();
    files.cook(&level, &[]);
    let size_without_obstacles = size();
    files.cook(&level, &everywhere());
    assert!(size() > size_without_obstacles);
    let cooked = files.all();
    let loaded = build_with(&level, Reuse::Cooked(&files.tiles()));
    assert_eq!(loaded.rebuilt_tile_count(), 0);
    assert_eq!(loaded.find_path(from, to), straight);
    files.cook(&level, &everywhere());
    assert!(files.has(&cooked));
    assert_eq!(loaded.with_obstacles(everywhere()).unwrap().tile_count(), 0);

    let wall = blocked
        .with_obstacles(obstacle([0.0, 1.0, 0.0], [0.1, 1.0, 11.0]))
        .unwrap();
    assert!(!has_way(&wall, from, to));
    let moved = wall
        .with_obstacles(obstacle([0.0, 1.0, 2.0], [0.1, 1.0, 1.0]))
        .unwrap();
    assert!(path_length(&moved.find_path(from, to)) > path_length(&straight));
    assert!(moved.rebuilt_tile_count() < base.tile_count());
    let restored = moved.with_obstacles(Vec::new()).unwrap();
    assert_eq!(restored.find_path(from, to), straight);
    assert_eq!(base.find_path(from, to), straight);
}

#[test]
fn obstacles_leave_the_floor_above_them_connected() {
    let base = build(&boxes(&[
        ([1.0, -0.2, 1.0], [6.0, 0.0, 6.0]),
        ([1.0, 3.8, 1.0], [6.0, 4.0, 6.0]),
    ]));
    let wall = base
        .with_obstacles(obstacle([3.5, 1.0, 3.5], [0.2, 1.0, 4.0]))
        .unwrap();
    let across = |y| has_way(&wall, Vec3::new(2.0, y, 3.0), Vec3::new(5.0, y, 3.0));
    assert!(!across(0.0));
    assert!(across(4.0));
}

#[test]
fn a_copy_reads_its_tiles_again_and_goes_on_as_the_original() {
    let level = floor_with_wall(3.0);
    let files = Arc::new(CookedFiles::default());
    files.cook(&level, &[]);
    let mut played = NavigationState::default();
    played.set_cooked_tiles(files.tiles());
    played.build(WorldPosition::default(), &level);
    let find_way = |state: &NavigationState| {
        let mesh = state.mesh().unwrap();
        mesh.find_path(Vec3::new(-3.0, 0.0, -3.0), Vec3::new(3.0, 0.0, -3.0))
    };
    let way = find_way(&played);
    assert!(way.len() > 2, "around the wall: {way:?}");
    played.begin_rebuild(WorldPosition::default(), move || level);
    let saved = played.clone();
    played.finish_rebuild();
    let version = played.mesh_version();
    drop(played);

    let baked_tiles = || {
        let copy = saved.clone();
        assert_eq!(find_way(&copy), way);
        copy.mesh().unwrap().rebuilt_tile_count()
    };
    let content = std::mem::take(&mut *files.0.lock().unwrap());
    // The mesh is freed in the background.
    while baked_tiles() == 0 {
        std::thread::yield_now();
    }
    *files.0.lock().unwrap() = content;
    assert_eq!(baked_tiles(), 0, "the file has them");
    let mut copy = saved.clone();
    copy.finish_rebuild();
    assert_eq!(copy.mesh_version(), version);
    assert_eq!(find_way(&copy), way);
}
