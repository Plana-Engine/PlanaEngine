//! Lights with a size, and lights that shine from a mesh that glows.

use std::f32::consts::PI;

use plana_asset::format::{
    LodSlice, MaterialRecord, MeshEmission, MeshHeader, OctahedralNormal, StaticVertex,
    SubmeshRecord,
};
use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::scene_files::write_scene;
use plana_platform::file_system::{Access, FileSystem};
use plana_playtest::drawn::DrawnScene;
use plana_world::components::{PointLight, RectLight};
use tempfile::TempDir;

use plana_playtest::pictures::mean_luma_of;

const SQUARE: &str = "engine://test/glowing_square";
const GLOW: &str = "engine://test/glow";
const SQUARE_NITS: f32 = 20.0;

/// From both sides of the square, in the red and green that it glows.
fn square_lumens() -> f64 {
    f64::from(2.0 * PI * SQUARE_NITS * (0.2126 + 0.7152))
}

/// 1 m wide in the plane of X and Y, and seen from both sides.
fn glowing_square() -> (Mesh, Material) {
    let corner = |[x, y]: [f32; 2]| StaticVertex {
        position: [x, y, 0.0],
        normal: OctahedralNormal::new(Vec3::Z),
        ..StaticVertex::default()
    };
    let bounding_sphere = [0.0, 0.0, 0.0, 0.71];
    let mut submesh = SubmeshRecord {
        vertex_count: 4,
        bounding_sphere,
        ..SubmeshRecord::default()
    };
    submesh.lods[0] = LodSlice {
        index_count: 6,
        ..submesh.lods[0]
    };
    let mesh = Mesh {
        header: MeshHeader {
            total_vertex_count: 4,
            total_index_count: 6,
            submesh_count: 1,
            bounding_sphere,
            ..MeshHeader::default()
        },
        submeshes: vec![submesh],
        material_paths: vec![GLOW.to_owned()],
        vertices: [[-0.5, -0.5], [0.5, -0.5], [0.5, 0.5], [-0.5, 0.5]]
            .map(corner)
            .to_vec(),
        indices: vec![0, 1, 2, 0, 2, 3],
        emission: Some(MeshEmission {
            nits_m2: [2.0 * SQUARE_NITS, 2.0 * SQUARE_NITS, 0.0],
            area_m2: 2.0,
        }),
        ..Mesh::default()
    };
    let material = Material {
        record: MaterialRecord {
            base_color: [0.0, 0.0, 0.0, 1.0],
            emissive_nits: [SQUARE_NITS, SQUARE_NITS, 0.0],
            double_sided: 1,
            ..MaterialRecord::default()
        },
        ..Material::default()
    };
    (mesh, material)
}

fn list(values: [f64; 3]) -> Json {
    Json::from(values.map(Json::from).to_vec())
}
fn at(position: [f64; 3]) -> Json {
    json_object! { "position": list(position) }
}
fn square_at(position: [f64; 3]) -> Json {
    json_object! { "Mesh": json_object! { "mesh_asset_path": SQUARE }, "Transform": at(position) }
}

/// What a field that points at this entity holds.
fn link(scene: &DrawnScene, name: Option<&str>) -> Json {
    let uuid = name.map(|name| scene.world.entities().uuid(scene.named(name)).unwrap());
    Json::from(uuid.unwrap_or(plana_core::uuid::Uuid::NIL).to_string())
}

/// Under a black sky a floor lies 2 m below the origin, where the lights and the square go. The camera looks down at the
/// floor from beside them.
struct DarkRoom {
    scene: DrawnScene,
    _square: (Lease<Mesh>, Lease<Material>),
    _content: TempDir,
}

const ROOM: &str = r#"{
  "schema_version": 5, "scene_name": "room",
  "entities": [
    {"name": "Sky", "components": {"Environment": {"sky_luminance_nits": 0.0}}},
    {"name": "Sun", "components": {"DirectionalLight": {"illuminance_lux": 0.0}, "Transform": {}}},
    {"name": "Camera", "components": {
      "Camera": {}, "Exposure": {"ev100": 4.0}, "Projection": {},
      "Transform": {"position": [0.0, 0.5, 1.5], "rotation": [-60.0, 0.0, 0.0]}}},
    {"name": "Floor", "components": {
      "Mesh": {"mesh_asset_path": "engine://primitives/box"},
      "Transform": {"position": [0.0, -2.05, 0.0], "scale": [40.0, 0.1, 40.0]}}}
  ]
}"#;

impl DarkRoom {
    fn open() -> Option<Self> {
        let content = tempfile::tempdir().unwrap();
        let path = "game://scenes/room.scene.json";
        let mut files = FileSystem::default();
        files.mount_folder("game", content.path(), 0, Access::ReadWrite);
        write_scene(&files, path, &Json::parse(ROOM.as_bytes()).unwrap()).unwrap();
        let mut scene = DrawnScene::open_in(content.path(), path, (320, 240))?;
        scene.change_rendering(&json_object! { "auto_exposure_enabled": false });
        let (mesh, material) = glowing_square();
        let square = (
            scene.assets().add_made(SQUARE, mesh),
            scene.assets().add_made(GLOW, material),
        );
        Some(Self {
            scene,
            _square: square,
            _content: content,
        })
    }

    /// Of the floor in the middle of the picture, and nearer to the camera.
    fn floor_luma(&mut self) -> [f64; 2] {
        self.scene.frames(8);
        let picture = self.scene.draw();
        [
            mean_luma_of(&picture, 140..180, 110..130),
            mean_luma_of(&picture, 130..190, 190..230),
        ]
    }
}

#[test]
fn a_rectangle_lights_the_floor_below_it_as_its_form_factor_says() {
    const RECTANGLE_LM: f64 = 60.0;
    let Some(mut room) = DarkRoom::open() else {
        return;
    };
    let rectangle = json_object! {
        "intensity_lm": RECTANGLE_LM, "size_m": vec![1.0, 1.0], "range_m": 50.0,
    };
    let place = json_object! { "rotation": list([-90.0, 0.0, 0.0]) };
    let components = json_object! { "RectLight": rectangle, "Transform": place };
    let light = room.scene.add("Light", &components);
    let [from_rectangle, _] = room.floor_luma();
    assert!(from_rectangle > 0.05, "{from_rectangle}");

    // The floor 2 m below the middle of a square of 1 m gets 4 L x / r atan(x / r) lux, with x = 0.5 / 2 and
    // r = sqrt(1 + x x), from a luminance of L = lumens / (pi * area).
    let x: f64 = 0.25;
    let share = x / (1.0 + x * x).sqrt();
    let lux = 4.0 * RECTANGLE_LM / f64::from(PI) * share * share.atan();
    room.scene.world.remove::<RectLight>(light);
    let point = PointLight {
        intensity_lm: lux as f32 * 4.0 * 4.0 * PI,
        range_m: 50.0,
        ..PointLight::default()
    };
    room.scene.world.insert(light, point);
    let [from_point, _] = room.floor_luma();
    let ratio = from_rectangle / from_point;
    assert!((ratio - 1.0).abs() < 0.05, "{ratio}");
}

#[test]
fn a_light_shines_through_its_source_and_sets_how_bright_it_glows() {
    let Some(mut room) = DarkRoom::open() else {
        return;
    };
    room.scene.add("Square", &square_at([0.0; 3]));
    let light =
        json_object! { "intensity_lm": square_lumens(), "range_m": 50.0, "cast_shadows": true };
    let light = json_object! { "PointLight": light, "Transform": at([0.0, 0.2, -0.3]) };
    room.scene.add("Light", &light);
    // The square glows by itself, and its glow must not hide what of the light comes past it.
    room.scene
        .change_rendering(&json_object! { "gi.enabled": false });
    let [_, blocked] = room.floor_luma();
    room.scene
        .change_rendering(&json_object! { "gi.enabled": true });
    let set_light = |room: &mut DarkRoom, source: Option<&str>, lumens: f64| {
        let light =
            json_object! { "source_mesh": link(&room.scene, source), "intensity_lm": lumens };
        room.scene
            .change("Light", &json_object! { "PointLight": light });
    };
    set_light(&mut room, Some("Square"), square_lumens());
    let [_, through] = room.floor_luma();
    assert!(through > blocked * 1.5 + 0.02, "{through} {blocked}");

    // Now the square fills the middle of the picture.
    let before_it = json_object! { "position": list([0.0, 0.0, 2.0]), "rotation": list([0.0; 3]) };
    room.scene
        .change("Camera", &json_object! { "Transform": before_it });
    let [glow, _] = room.floor_luma();
    set_light(&mut room, Some("Square"), square_lumens() * 0.25);
    let [glow_of_quarter, _] = room.floor_luma();
    set_light(&mut room, None, square_lumens());
    let [own_glow, _] = room.floor_luma();
    assert!((glow / own_glow - 1.0).abs() < 0.03, "{glow} {own_glow}");
    assert!(glow_of_quarter < glow * 0.8, "{glow_of_quarter} {glow}");
}

#[test]
fn a_reflection_probe_leaves_out_the_glow_of_the_source_of_a_light() {
    let Some(mut room) = DarkRoom::open() else {
        return;
    };
    // Probes give no light under a sky of exactly 0 nits.
    let sky = json_object! { "sky_luminance_nits": 0.1 };
    room.scene
        .change("Sky", &json_object! { "Environment": sky });
    let probe = json_object! { "half_extents_m": list([20.0, 4.0, 20.0]) };
    let probe = json_object! { "ReflectionProbe": probe, "Transform": at([0.0, -1.0, 0.0]) };
    // The light does not reach the floor, so only the probe can bring the glow there.
    let light = json_object! { "intensity_lm": square_lumens(), "range_m": 1.0 };
    let light = json_object! { "PointLight": light, "Transform": at([0.0, 0.0, -1.1]) };
    room.scene.add("Light", &light);
    let mut floor_with = |square_z: f64, source: Option<&str>| {
        let square = room.scene.add("Square", &square_at([0.0, 0.0, square_z]));
        // A new probe captures the room as it is now.
        let new_probe = room.scene.add("Probe", &probe);
        let light = json_object! { "source_mesh": link(&room.scene, source) };
        room.scene
            .change("Light", &json_object! { "PointLight": light });
        let [luma, _] = room.floor_luma();
        let light = json_object! { "source_mesh": link(&room.scene, None) };
        room.scene
            .change("Light", &json_object! { "PointLight": light });
        room.scene.world.despawn(square);
        room.scene.world.despawn(new_probe);
        room.scene.frames(1);
        luma
    };
    let own_glow = floor_with(-1.1, None);
    let glow_of_light = floor_with(-1.1, Some("Square"));
    let without = floor_with(500.0, None);
    assert!(own_glow > without * 1.5, "{own_glow} {without}");
    assert!(
        (glow_of_light - without).abs() < 0.01,
        "{glow_of_light} {without}"
    );
}
