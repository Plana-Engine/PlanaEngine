//! An agent does not see what it places, so it is told what floats or overlaps.

use plana_agent::EditSource;
use plana_asset::format::{MeshHeader, OctahedralNormal, StaticVertex, SubmeshRecord};
use plana_asset::mesh::Mesh;
use plana_core::math::Vec3;
use serde_json::{Value, json};

use crate::yard::{Yard, agent, text};

const BOX: &str = "engine://primitives/box";
const NOWHERE: [f64; 3] = [0.0; 3];
const ONE: [f64; 3] = [1.0; 3];

struct Room {
    yard: Yard,
    source: EditSource,
}

fn problems(answer: &Value) -> Vec<&str> {
    let told = answer.get("placement_problems").and_then(Value::as_array);
    told.into_iter().flatten().map(text).collect()
}

impl Room {
    fn new() -> Self {
        let empty = json!({ "schema_version": 5, "entities": [] });
        Self {
            yard: Yard::of_scene(&empty),
            source: agent(),
        }
    }
    fn with_floor() -> Self {
        let mut room = Self::new();
        room.fits("Floor", [0.0, -0.1, 0.0], [10.0, 0.2, 10.0]);
        room
    }
    fn spawn_shape(&mut self, shape: &str, name: &str, components: Value) -> Value {
        let params = json!({ "name": name, "primitive": shape, "components": components });
        self.yard.run_as(&self.source, "entity_spawn", params)
    }
    fn spawn(&mut self, name: &str, position: [f64; 3], size_m: [f64; 3]) -> Value {
        self.spawn_shape(BOX, name, placed(position, size_m))
    }
    fn spawn_part(
        &mut self,
        parent: &str,
        name: &str,
        position: [f64; 3],
        size_m: [f64; 3],
    ) -> Value {
        let mut components = placed(position, size_m);
        components["ChildOf"] = json!({ "parent": parent });
        self.spawn_shape(BOX, name, components)
    }
    #[track_caller]
    fn fits(&mut self, name: &str, position: [f64; 3], size_m: [f64; 3]) {
        assert_eq!(problems(&self.spawn(name, position, size_m)), NONE);
    }
    #[track_caller]
    fn has_problem(&mut self, name: &str, position: [f64; 3], size_m: [f64; 3], told: &str) {
        assert_eq!(problems(&self.spawn(name, position, size_m)), [told]);
    }
}

const NONE: [&str; 0] = [];

fn placed(position: [f64; 3], size_m: [f64; 3]) -> Value {
    json!({ "Transform": { "position": position, "scale": size_m } })
}

#[test]
fn a_thing_that_stands_on_the_floor_or_against_a_wall_has_no_problem() {
    let mut room = Room::with_floor();
    room.fits("Crate", [0.0, 0.5, 0.0], ONE);
    room.fits("Wall", [2.0, 1.5, 0.0], [0.2, 3.0, 4.0]);
    room.fits("Shelf", [1.75, 1.2, 0.0], [0.3, 0.04, 1.0]);
    let place = placed([-2.0, 0.5, 0.0], ONE);
    let ball = room.spawn_shape("engine://primitives/sphere", "Ball", place);
    assert_eq!(problems(&ball), NONE);
}

#[test]
fn a_thing_that_touches_nothing_is_told_how_high_it_floats() {
    let mut room = Room::with_floor();
    let chair = room.spawn("Chair", [0.0, 0.62, 0.0], ONE);
    assert_eq!(problems(&chair), ["floats 0.12 m above 'Floor'"]);

    let uuid = text(&chair["uuid"]);
    let mut patch = |mut changes: Value| {
        changes["uuid"] = json!(uuid);
        room.yard.agent_runs("entity_patch", changes)
    };
    assert_eq!(problems(&patch(json!({ "name": "Stool" }))), NONE);
    for (position, told) in [
        ([0.0, 0.5, 0.0], None),
        ([0.0, 1.5, 0.0], Some("floats 1.00 m above 'Floor'")),
        ([20.0, 0.5, 0.0], Some("floats, with nothing below it")),
    ] {
        let moved = json!({ "components": { "Transform": { "position": position } } });
        assert_eq!(problems(&patch(moved)), Vec::from_iter(told));
    }
}

#[test]
fn a_thin_leg_between_the_measured_rays_still_holds_a_wide_thing_up() {
    let mut room = Room::with_floor();
    let beam = room.spawn("Beam", [0.0, 1.0, 0.0], [9.0, 0.1, 9.0]);
    assert_eq!(problems(&beam), ["floats 0.95 m above 'Floor'"]);
    // It ends 5 cm above the floor.
    let post = room.spawn_part("Beam", "Post", [0.03, 0.475, 0.03], [0.02, 0.95, 0.02]);
    assert_eq!(problems(&post).len(), 1);
}

#[test]
fn an_overlap_is_told_with_the_shortest_way_out() {
    let mut room = Room::with_floor();
    room.fits("Wall", [2.0, 1.5, 0.0], [0.2, 3.0, 4.0]);
    let out_of_wall = "overlaps 'Wall'; moving it by [-0.08, 0.00, 0.00] takes it out";
    room.has_problem("Crate", [1.48, 0.5, 0.0], ONE, out_of_wall);
    let up = "overlaps 'Floor'; moving it by [0.00, 0.15, 0.00] takes it out";
    room.has_problem("Buried", [-2.0, 0.35, 0.0], ONE, up);
    room.has_problem("Mirrored", [-2.0, 0.35, 3.0], [-1.0, 1.0, 1.0], up);
}

#[test]
fn a_thing_sunk_into_a_floor_without_thickness_is_told_the_way_up() {
    let mut room = Room::new();
    let place = placed(NOWHERE, [10.0, 1.0, 10.0]);
    let ground = room.spawn_shape("engine://primitives/plane", "Ground", place);
    assert_eq!(problems(&ground), NONE);
    room.fits("Crate", [0.0, 0.5, 0.0], ONE);
    let mut turned = placed([3.0, 0.2, 0.0], ONE);
    turned["Transform"]["rotation"] = json!([0.0, 30.0, 0.0]);
    let buried = room.spawn_shape(BOX, "Buried", turned);
    let up = "overlaps 'Ground'; moving it by [0.00, 0.30, 0.00] takes it out";
    assert_eq!(problems(&buried), [up]);
}

#[test]
fn only_the_drawn_shape_counts_and_not_the_empty_room_under_a_desk() {
    let mut room = Room::with_floor();
    let desk = json!({ "name": "Desk", "components": { "Transform": {} } });
    let desk = room.yard.agent_runs("entity_spawn", desk);
    assert_eq!(problems(&desk), NONE);
    // 1.6 m wide, 0.75 m high: a board on four legs.
    for (x, z) in [(-0.75, -0.35), (-0.75, 0.35), (0.75, -0.35), (0.75, 0.35)] {
        room.spawn_part("Desk", "Leg", [x, 0.35, z], [0.05, 0.7, 0.05]);
    }
    let board = room.spawn_part("Desk", "Board", [0.0, 0.725, 0.0], [1.6, 0.05, 0.8]);
    assert_eq!(problems(&board), NONE);

    room.fits("Bin", [0.0, 0.2, 0.0], [0.3, 0.4, 0.3]);
    let down = "overlaps 'Desk'; moving it by [0.00, -0.04, 0.00] takes it out";
    room.has_problem("Tall bin", [0.5, 0.37, 0.0], [0.3, 0.74, 0.3], down);
    let above = "floats 0.15 m above 'Desk'";
    room.has_problem("Mug", [0.0, 0.95, 0.0], [0.1; 3], above);
}

#[test]
fn a_thing_that_falls_by_itself_does_not_float() {
    let mut room = Room::with_floor();
    let mut body = |x, motion| {
        let mut components = placed([x, 1.0, 0.0], ONE);
        components["RigidBody"] = json!({ "motion_kind": motion });
        problems(&room.spawn_shape(BOX, motion, components)).len()
    };
    assert_eq!(body(0.0, "Dynamic"), 0);
    assert_eq!(body(3.0, "Kinematic"), 1);
}

#[test]
fn the_edits_of_a_person_are_not_checked() {
    let mut room = Room::with_floor();
    room.source = EditSource::Person;
    room.fits("Chair", [0.0, 0.62, 0.0], ONE);
}

#[test]
fn walls_that_meet_in_a_corner_are_no_overlap_but_two_things_in_one_place_are() {
    let mut room = Room::with_floor();
    room.fits("Wall", [2.0, 1.5, 0.0], [0.2, 3.0, 4.0]);
    room.fits("Side", [0.1, 1.5, 1.9], [4.0, 3.0, 0.2]);
    room.fits("Crate", [-2.0, 0.5, -2.0], ONE);
    let copy = room.spawn("Copy", [-2.0, 0.5, -2.0], ONE);
    assert_eq!(problems(&copy).len(), 1);
}

#[test]
fn a_thing_in_many_others_is_told_of_the_deepest_and_how_many_more_there_are() {
    let mut room = Room::with_floor();
    for x in [-3.0, -2.0, -1.0, 0.0, 1.0, 2.0, 3.0] {
        room.fits("Pole", [x, 1.0, 0.0], [0.1, 2.0, 0.1]);
    }
    let beam = room.spawn("Beam", [0.0, 1.0, 0.0], [8.0, 0.2, 0.2]);
    let problems = problems(&beam);
    assert_eq!(problems.len(), 6);
    assert_eq!(problems[5], "overlaps 2 more");
}

#[test]
fn a_thing_on_a_terrain_may_stand_on_a_slope_but_not_float_or_be_buried() {
    const PATH: &str = "game://test/slope.terrain.json";
    let mut room = Room::new();
    // Its middle is 16 m high and it rises 0.5 m per meter along +X.
    let corner = |[x, z]: [f32; 2]| StaticVertex {
        position: [x, 16.0 + 0.5 * x, z],
        normal: OctahedralNormal::new(Vec3::new(-0.5, 1.0, 0.0)),
        ..StaticVertex::default()
    };
    let corners = [[-32.0, -32.0], [-32.0, 32.0], [32.0, -32.0], [32.0, 32.0]];
    let mut submesh = SubmeshRecord {
        vertex_count: 4,
        ..SubmeshRecord::default()
    };
    submesh.lods[0].index_count = 6;
    let slope = Mesh {
        header: MeshHeader {
            bounds_min: [-32.0, 0.0, -32.0],
            bounds_max: [32.0, 32.0, 32.0],
            ..MeshHeader::default()
        },
        submeshes: vec![submesh],
        vertices: corners.map(corner).to_vec(),
        indices: vec![0, 1, 2, 2, 1, 3],
        ..Mesh::default()
    };
    let _terrain = room.yard.runtime().assets().add_made(PATH, slope);
    let hill = json!({ "name": "Hill", "components": {
        "Transform": { "position": [0.0, -16.0, 0.0] }, "Mesh": { "mesh_asset_path": PATH },
        "Collider": { "shape": "StaticTriangleMesh", "mesh_asset_path": PATH },
    } });
    let hill = room.yard.agent_runs("entity_spawn", hill);
    assert_eq!(problems(&hill), NONE);

    room.fits("Crate", [0.0, 0.5, 0.0], ONE);
    room.has_problem("High", [0.0, 1.05, 5.0], ONE, "floats 0.30 m above 'Hill'");
    let up = "overlaps 'Hill'; moving it by [0.00, 0.30, 0.00] takes it out";
    room.has_problem("Buried", [0.0, -0.05, 10.0], ONE, up);
    let nothing = "floats, with nothing below it";
    room.has_problem("Beside", [50.0, 40.0, 0.0], ONE, nothing);
}
