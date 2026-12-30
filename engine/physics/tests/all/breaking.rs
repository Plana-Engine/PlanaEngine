//! A wall of bricks, a meter each, that loses some of them.

use std::sync::Arc;
use std::time::{Duration, Instant};

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{AssetKind, Chunk, chunk, serialize_container};
use plana_asset::fracture::{
    Bond, Fracture, FractureHeader, FractureMaterial, PieceRecord, fracture_key,
};
use plana_core::asset_path::MeshPath;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::uuid::Uuid;
use plana_physics::breakable::{BreakRequest, Breakable, BreakableRuntime, BrokenMessage};
use plana_physics::components::{BodyMotionKind, PHYSICS_WRITE, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::queries::Raycast;
use plana_world::components::{Mesh, Transform};
use plana_world::entity::EntityId;

use crate::colliders::NoFiles;
use crate::{Stage, box_of, place};

const WALL: &str = "game://wall.glb";
const COLUMNS: u32 = 3;
const ROWS: u32 = 4;

/// Bricks of a meter, by rows from the ground on, each held by those beside, above and below it.
fn wall_of_bricks() -> Fracture {
    let mut pieces = Vec::new();
    let mut bonds = Vec::new();
    let mut corners: Vec<[f32; 3]> = Vec::new();
    let mut triangles: Vec<[u32; 3]> = Vec::new();
    for piece in 0..COLUMNS * ROWS {
        let (column, row) = (piece % COLUMNS, piece / COLUMNS);
        pieces.push(PieceRecord {
            center_m: [column as f32 - 1.0, row as f32 + 0.5, 0.0],
            volume_m3: 1.0,
            first_corner: corners.len() as u32,
            corner_count: 8,
            first_index: triangles.len() as u32 * 3,
            index_count: 36,
        });
        let side = |corner: u32, bit: u32| if corner >> bit & 1 == 0 { -0.5 } else { 0.5 };
        corners.extend((0..8).map(|corner| [side(corner, 0), side(corner, 1), side(corner, 2)]));
        let sides = [
            [0, 2, 3, 1],
            [4, 5, 7, 6],
            [0, 1, 5, 4],
            [2, 6, 7, 3],
            [0, 4, 6, 2],
            [1, 3, 7, 5],
        ];
        triangles.extend(
            sides
                .iter()
                .flat_map(|&[a, b, c, d]| [[a, b, c], [a, c, d]]),
        );
        if column + 1 < COLUMNS {
            bonds.push(Bond {
                pieces: [piece, piece + 1],
            });
        }
        if row + 1 < ROWS {
            bonds.push(Bond {
                pieces: [piece, piece + COLUMNS],
            });
        }
    }
    let header = FractureHeader {
        material: FractureMaterial::Stone,
        piece_count: pieces.len() as u32,
        bond_count: bonds.len() as u32,
        corner_count: corners.len() as u32,
        index_count: triangles.len() as u32 * 3,
    };
    let names: Vec<String> = (0..pieces.len())
        .map(|piece| format!("{WALL}/piece_{piece}"))
        .collect();
    let names = json_object! {"mesh_paths": names, "dust": "engine://prefabs/effects/break_stone.prefab.json"}.to_compact_text();
    let chunks = [
        Chunk::new(chunk::FRACTURE_HEADER, bytemuck::bytes_of(&header)),
        Chunk::new(chunk::FRACTURE_PIECES, bytemuck::cast_slice(&pieces)),
        Chunk::new(chunk::FRACTURE_BONDS, bytemuck::cast_slice(&bonds)),
        Chunk::new(chunk::FRACTURE_CORNERS, bytemuck::cast_slice(&corners)),
        Chunk::new(chunk::FRACTURE_INDICES, bytemuck::cast_slice(&triangles)),
        Chunk::new(chunk::JSON_METADATA, names.as_bytes()),
    ];
    let cooked = serialize_container(AssetKind::Fracture, Uuid::from_name(WALL), &chunks).unwrap();
    Fracture::read(&fracture_key(WALL), &cooked.bytes).unwrap()
}

struct Site {
    assets: Arc<AssetManager>,
    stage: Stage,
    wall: EntityId,
}

fn set_runtime(site: &mut Site, runtime: BreakableRuntime) {
    site.stage
        .world
        .insert_with(&PHYSICS_WRITE, site.wall, runtime);
}

impl Site {
    fn new() -> Self {
        Self::with(None)
    }

    fn with(body: Option<RigidBody>) -> Self {
        let assets = Arc::new(AssetManager::new(Arc::new(NoFiles)));
        assets.add_made(&fracture_key(WALL), wall_of_bricks());
        let mut stage = Stage::with(PhysicsWorld::new(Some(assets.clone())));
        stage.floor();
        let mut collider = box_of([1.5, 2.0, 0.5]);
        collider.local_offset_m = Vec3::Y * 2.0;
        let wall = stage.spawn([0.0; 3], collider);
        if let Some(body) = body {
            stage.world.insert(wall, body);
        }
        let mesh = Mesh {
            mesh_asset_path: Some(MeshPath::new(WALL)),
            ..Mesh::default()
        };
        stage.world.insert(wall, mesh);
        stage.world.insert(wall, Breakable::default());
        stage.step(1);
        Self {
            assets,
            stage,
            wall,
        }
    }

    fn hit(&mut self, at: [f64; 3], radius_m: f32) {
        self.push(at, radius_m, 12_000.0);
    }

    fn push(&mut self, at: [f64; 3], radius_m: f32, impulse_ns: f32) {
        let request = BreakRequest {
            target: self.stage.world.entities().make_ref(self.wall),
            position: place(at),
            radius_m,
            impulse_ns: Vec3::Z * -impulse_ns,
        };
        self.stage.world.send_request(request);
        self.stage.step(1);
    }

    fn loose(&self) -> Vec<u32> {
        let runtime = self.stage.world.expect::<BreakableRuntime>(self.wall);
        runtime.loose_pieces.clone()
    }

    fn piece_now(&self, piece: u32) -> Option<WorldPosition> {
        let physics = self.stage.physics();
        let mut pieces = physics.world().drawn_pieces(self.wall)?;
        pieces
            .find(|drawn| drawn.piece == piece)
            .map(|drawn| drawn.now.0)
    }

    fn sees_through(&self, x: f64, y: f64) -> bool {
        let ray = Raycast {
            origin: place([x, y, 5.0]),
            direction: Vec3::NEG_Z,
            max_distance_m: 10.0,
            ..Raycast::default()
        };
        self.stage.physics().raycast_closest(&ray).is_none()
    }
}

#[test]
fn a_hit_knocks_a_hole_into_a_wall_that_goes_on_standing() {
    let mut site = Site::new();
    assert!(!site.sees_through(0.0, 1.5));
    site.hit([0.0, 1.5, 0.5], 0.0);
    assert_eq!(site.loose(), [4]);
    let message = site.stage.world.messages::<BrokenMessage>()[0].clone();
    assert_eq!((message.positions.len(), message.standing_count), (1, 11));
    site.stage.step(60);
    assert!(site.sees_through(0.0, 1.5));
    assert!(!site.sees_through(0.0, 2.5));
    assert!(!site.sees_through(1.0, 1.5));
    assert!(site.piece_now(4).unwrap().z < -1.0);
}

/// The rotation is rounded where it is normalized, which must not look as if the wall had been put somewhere else.
#[test]
fn the_pieces_of_a_turned_wall_go_on_falling() {
    for degrees in (0..360).step_by(7) {
        let mut site = Site::new();
        let turn = Quat::from_rotation_y((degrees as f32).to_radians());
        let mut place = site.stage.world.expect::<Transform>(site.wall).clone();
        place.rotation = turn * 1.01;
        site.stage.world.insert(site.wall, place);
        site.stage.step(1);
        site.hit([0.0, 1.5, 0.0], 0.0);
        assert_eq!(site.loose(), [4]);
        site.stage.step(3);
        assert!(site.piece_now(4).is_some(), "{degrees} degrees");
    }
}

#[test]
fn what_nothing_holds_up_any_more_falls_as_one_part() {
    let mut site = Site::new();
    // The whole second row, and the brick on it.
    site.hit([0.0, 1.6, 0.5], 0.55);
    assert_eq!(site.loose(), [3, 4, 5, 6, 7, 8, 9, 10, 11]);
    let message = site.stage.world.messages::<BrokenMessage>()[0].clone();
    assert_eq!((message.positions.len(), message.standing_count), (4, 3));
    let gap = |site: &Site| {
        let [a, b] = [6, 11].map(|piece| site.piece_now(piece).unwrap());
        a.distance_to(b)
    };
    let before = gap(&site);
    site.stage.step(12);
    assert!((gap(&site) - before).abs() < 1e-4);
    assert!(site.piece_now(10).unwrap().y < 3.45);
}

#[test]
fn a_part_that_lands_hard_breaks_up() {
    let mut site = Site::new();
    // The two rows in the middle fly off, and the top one drops two meters.
    site.push([0.0, 2.0, 0.5], 0.7, 200_000.0);
    let pieces = [9, 10, 11];
    let spread = |site: &Site| {
        let [a, _, c] = pieces.map(|piece| site.piece_now(piece).unwrap());
        a.distance_to(c)
    };
    assert!((spread(&site) - 2.0).abs() < 1e-4);
    site.stage.step(60);
    assert!((spread(&site) - 2.0).abs() > 0.01, "{}", spread(&site));
}

#[test]
fn rubble_is_gone_after_a_while_and_the_rest_stays() {
    let mut site = Site::new();
    site.hit([0.0, 1.5, 0.5], 0.0);
    site.stage.step(60 * 15);
    assert_eq!(site.piece_now(4), None);
    assert!(site.piece_now(7).is_some());
    assert_eq!(site.loose(), [4]);
}

#[test]
fn a_body_that_moves_breaks_altogether() {
    let body = RigidBody {
        motion_kind: BodyMotionKind::Dynamic,
        mass_kg: 60.0,
        ..RigidBody::default()
    };
    let mut site = Site::with(Some(body));
    site.hit([0.0, 1.5, 0.5], 0.0);
    assert_eq!(site.loose().len(), 12);
    let transform = site.stage.world.expect::<Transform>(site.wall).clone();
    site.stage.step(5);
    assert_eq!(*site.stage.world.expect::<Transform>(site.wall), transform);
}

#[test]
fn what_was_broken_before_it_loaded_has_only_what_still_stands() {
    let runtime = BreakableRuntime {
        loose_pieces: vec![4],
        ..BreakableRuntime::default()
    };
    let mut fresh = Site::new();
    // A machine that saw the wall whole lets the brick fall; one that did not has a hole.
    set_runtime(&mut fresh, runtime);
    fresh.stage.step(1);
    assert!(fresh.piece_now(4).is_some());
    fresh
        .stage
        .world
        .resource_mut::<PhysicsWorld>()
        .unwrap()
        .reset();
    fresh.stage.step(1);
    assert_eq!(fresh.piece_now(4), None);
    assert!(fresh.sees_through(0.0, 1.5));
    // Whole again, as after a restart.
    set_runtime(&mut fresh, BreakableRuntime::default());
    fresh.stage.step(1);
    assert!(!fresh.sees_through(0.0, 1.5));
}

#[test]
fn the_pieces_of_a_resized_and_stretched_wall_fit_together() {
    let mut site = Site::new();
    let mut place = site.stage.world.expect::<Transform>(site.wall).clone();
    place.scale = Vec3::new(3.0, 1.5, 1.5);
    site.stage.world.insert(site.wall, place);
    site.stage.step(1);
    // The brick in the lower left corner: from -4.5 to -1.5, and 1.5 high.
    site.hit([-3.0, 0.75, 0.75], 0.0);
    assert_eq!(site.loose(), [0]);
    site.stage.step(60);
    assert!(site.sees_through(-1.6, 1.4));
    for (x, y) in [(-1.4, 1.4), (-1.6, 1.6), (4.4, 5.9)] {
        assert!(!site.sees_through(x, y), "{x} {y}");
    }
    assert!(site.sees_through(4.6, 5.9));
}

#[test]
fn the_pieces_are_made_in_the_background_before_the_first_hit() {
    let site = Site::new();
    let until = Instant::now() + Duration::from_secs(20);
    // The one who asks here is the first to use the fracture, the pieces the second.
    while site
        .assets
        .load::<Fracture>(&fracture_key(WALL))
        .user_count()
        < 2
    {
        assert!(Instant::now() < until, "nothing made them");
        std::thread::sleep(Duration::from_millis(1));
    }
    assert_eq!(site.loose(), [] as [u32; 0]);
}
