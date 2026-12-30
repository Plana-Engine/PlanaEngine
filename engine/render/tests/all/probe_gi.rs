use std::collections::BTreeMap;
use std::sync::{Arc, MutexGuard};

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{
    AlphaMode, ExtraVertex, MaterialRecord, MeshHeader, OctahedralNormal, StaticVertex,
    SubmeshRecord, TextureSlot, vertex_flag,
};
use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_core::asset_path::MeshPath;
use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_render::gpu_types::GI_MAX_RAYS_PER_PROBE;
use plana_render::probe_grids::{
    AxisBox, DueProbe, ProbeGrid, ProbeSchedule, ProbeUpdate, count_settle_frames,
    history_weight_of_update, round_rays_per_probe,
};
use plana_render::scene::{
    BuiltinMesh, GiGrid, LocalLight, LocalLightShape, ObjectShape, ParticleShape, Placement,
    RenderScene, SceneObject, ShadingOverride, SpotLight,
};
use plana_render::settings::{
    AntiAliasingMode, GiSettings, ScreenReflectionQuality, SkyAtmosphereSettings,
};
use plana_render::{Picture, Renderer};
use tempfile::TempDir;

use crate::particles::emitter;
use crate::pictures::{
    MadeMaterial, assert_no_complaints, engine_and_game_assets, engine_assets, made_texture,
    mean_difference, open_renderer,
};

use crate::shader_files::paint;
const SIZE: (u32, u32) = (64, 48);
/// Of the probes that `two_rooms` makes.
const FRAMES_TO_SETTLE: u32 = 30;
/// Of probes that keep as much of their old light as in games.
const FRAMES_TO_SETTLE_IN_GAMES: u32 = 90;
/// Of the probes around the camera.
const FRAMES_AROUND: u32 = 100;

/// Holds the room that the camera is in.
pub const AROUND_ROOM: GiGrid = GiGrid {
    probe_counts: [12, 10, 12],
    spacing_m: 1.0,
};

#[test]
fn probes_trace_whole_groups_of_rays() {
    let rounded = [0, 128, 143, 144, 5000].map(round_rays_per_probe);
    assert_eq!(rounded, [32, 128, 128, 160, GI_MAX_RAYS_PER_PROBE]);
}

#[test]
fn updates_walk_around_all_probes() {
    let nothing = ProbeUpdate::default();
    assert_eq!(ProbeUpdate::of_frame(0, 64, 3), nothing);
    assert_eq!(ProbeUpdate::of_frame(100, 0, 3), nothing);
    let update = |first_probe, probe_count| ProbeUpdate {
        first_probe,
        probe_count,
    };
    assert_eq!(ProbeUpdate::of_frame(100, 2048, 7), update(0, 100));
    let frames = [0, 1, 2, 3].map(|frame| ProbeUpdate::of_frame(1000, 300, frame));
    assert_eq!(frames, [0, 300, 600, 900].map(|first| update(first, 300)));
}

#[test]
fn a_probe_is_the_mean_of_its_updates_until_it_has_settled() {
    let weights = [0, 16, 23, 24].map(|updates| history_weight_of_update(updates, 0.98));
    assert_eq!(weights, [0.0, 0.5, 1.0 - 16.0 / 39.0, 0.98]);
    assert_eq!(history_weight_of_update(16, 0.3), 0.3);
}

#[test]
fn light_has_settled_after_some_updates_of_every_probe() {
    let frames = [(0, 64), (100, 0), (100, 2048), (1000, 300)]
        .map(|(probes, per_frame)| count_settle_frames(probes, per_frame));
    assert_eq!(frames, [0, 0, 24, 96]);
}

pub fn solid_box(center: [f32; 3], size: [f32; 3]) -> SceneObject {
    let [x, y, z] = center.map(f64::from);
    let shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Box,
        checker: false,
    };
    let placement = Placement {
        position: WorldPosition::new(x, y, z),
        scale: size.into(),
        ..Placement::default()
    };
    SceneObject {
        tint_color: Vec4::new(0.8, 0.8, 0.8, 1.0),
        ..SceneObject::new(0, shape, placement)
    }
}

const CEILING: usize = 1;
const DAYLIGHT_WALL: usize = 5;
const LIT_ROOM_X: f64 = 0.0;
const DARK_ROOM_X: f64 = 6.2;

/// Two closed rooms beside each other, a lamp in the first one that shines on its floor, and a camera that looks at the
/// ceiling, which only bounced light reaches. The probes settle fast.
fn two_rooms(camera_x: f64) -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::new(camera_x, 1.0, 0.0);
    scene.camera.forward = Vec3::new(0.2, 1.0, 0.3).normalize();
    scene.camera.up = Vec3::NEG_Z;
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.auto_exposure_enabled = false;
    scene.environment.sun_intensity = 0.0;
    scene.environment.sky_intensity = 0.0;
    scene.objects = vec![
        solid_box([3.1, -0.1, 0.0], [12.6, 0.2, 6.4]),
        solid_box([3.1, 3.1, 0.0], [12.6, 0.2, 6.4]),
        solid_box([-3.1, 1.5, 0.0], [0.2, 3.4, 6.4]),
        solid_box([3.1, 1.5, 0.0], [0.2, 3.4, 6.4]),
        solid_box([9.3, 1.5, 0.0], [0.2, 3.4, 6.4]),
        solid_box([3.1, 1.5, 3.1], [12.6, 3.4, 0.2]),
        solid_box([3.1, 1.5, -3.1], [12.6, 3.4, 0.2]),
    ];
    let lamp = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 0.4,
        outer_cone_radians: 0.6,
        ..SpotLight::default()
    });
    scene.local_lights = vec![LocalLight {
        direction: Vec3::NEG_Y,
        intensity: 40.0,
        range_m: 10.0,
        volumetric_scale: 0.0,
        ..LocalLight::new(lamp, WorldPosition::new(0.0, 2.8, 0.0))
    }];
    scene.gi_grids = vec![AROUND_ROOM];
    scene.post_process.gi.history_weight = 0.9;
    scene
}

fn with_probes_as_in_games(mut scene: RenderScene) -> RenderScene {
    scene.post_process.gi = GiSettings::default();
    scene
}

fn cover(scene: &mut RenderScene, material: &str) {
    for object in &mut scene.objects {
        object.material = Some(StringId::new(material));
    }
}

fn mean_luma(picture: &Picture) -> f64 {
    let luma = |pixel: &[u8]| {
        0.2126 * f64::from(pixel[0]) + 0.7152 * f64::from(pixel[1]) + 0.0722 * f64::from(pixel[2])
    };
    let pixels = picture.rgba8.chunks(4);
    let count = pixels.len() as f64;
    pixels.map(luma).sum::<f64>() / (255.0 * count)
}

struct Rooms {
    renderer: MutexGuard<'static, Renderer>,
    assets: AssetManager,
    materials: Vec<Lease<Material>>,
    meshes: Vec<Lease<Mesh>>,
}

impl Rooms {
    fn open() -> Option<Self> {
        let renderer = open_renderer()?;
        if !renderer.traces_rays() {
            println!("SKIP: the graphics device traces no rays");
            return None;
        }
        Some(Self {
            renderer,
            assets: engine_assets(),
            materials: Vec::new(),
            meshes: Vec::new(),
        })
    }

    fn add_material(&mut self, path: &str, record: MaterialRecord) {
        let material = Material {
            record,
            ..Material::default()
        };
        self.materials.push(self.assets.add_made(path, material));
    }

    fn draw(&mut self, scene: &RenderScene, frames: u32) -> Picture {
        for _ in 0..frames {
            self.renderer.draw(scene, &self.assets, SIZE).unwrap();
        }
        self.renderer.read_picture().unwrap()
    }

    fn settle(&mut self, scene: &RenderScene) -> u32 {
        self.renderer.settle(scene, &self.assets, SIZE).unwrap()
    }

    fn draw_settled(&mut self, scene: &RenderScene) -> Picture {
        self.settle(scene);
        self.draw(scene, 1)
    }

    /// With dark probes at the start, so that nothing is left of the scene before.
    fn ceiling_luma(&mut self, scene: RenderScene) -> f64 {
        self.ceiling_luma_after(scene, FRAMES_TO_SETTLE)
    }

    fn ceiling_luma_after(&mut self, scene: RenderScene, frames: u32) -> f64 {
        self.renderer.forget_light_probes();
        mean_luma(&self.draw(&scene, frames))
    }
}

#[test]
fn bounced_light_fills_a_room_and_none_goes_through_its_wall() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let [mut without_gi, lit, dark] = [LIT_ROOM_X, LIT_ROOM_X, DARK_ROOM_X].map(two_rooms);
    without_gi.post_process.gi.enabled = false;
    let [off, lit, dark] = [without_gi, lit, dark].map(|scene| rooms.ceiling_luma(scene));
    println!("lit room without probes {off}, with {lit}, dark room {dark}");
    assert!(off < 0.01 && lit > off + 0.05 && dark < 0.01);
    assert_no_complaints();
}

#[test]
fn a_settled_picture_has_the_light_of_a_long_wait() {
    const LONG_WAIT_FRAMES: u32 = 300;
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    // White walls, as the light goes back and forth between them for the longest time.
    let mut scene = with_probes_as_in_games(two_rooms(LIT_ROOM_X));
    let bright = rooms.draw_settled(&scene);
    scene.local_lights[0].intensity *= 0.6;
    let settled = rooms.draw_settled(&scene);
    rooms.renderer.forget_light_probes();
    let later = rooms.draw(&scene, LONG_WAIT_FRAMES);
    let left = mean_difference(&settled, &later);
    let change = mean_difference(&bright, &later);
    assert!(left < change * 0.15, "{left} is left of {change}");
    assert_no_complaints();
}

/// Only a machine with the validation layer of Vulkan notices when the smaller scene for rays is freed too early.
#[test]
fn more_objects_come_right_after_frames_that_traced_no_rays() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let mut scene = two_rooms(LIT_ROOM_X);
    let wall = scene.objects[DAYLIGHT_WALL].clone();
    for count in [200, 300, 600] {
        scene.objects.resize(count, wall.clone());
        rooms.draw_settled(&scene);
        rooms
            .renderer
            .draw(&scene, &rooms.assets, (640, 360))
            .unwrap();
    }
    assert_no_complaints();
}

#[test]
fn a_picture_with_changed_surface_code_keeps_the_light_that_was_gathered() {
    const CODE: &str = "game://shaders/KeepsLight.slang";
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let game = TempDir::new().unwrap();
    std::fs::create_dir(game.path().join("shaders")).unwrap();
    let file = game.path().join("shaders/KeepsLight.slang");
    std::fs::write(&file, paint("float4(0.8, 0.0, 0.0, 1.0)")).unwrap();
    rooms.assets = engine_and_game_assets(game.path());
    let code = Some(CODE.to_owned());
    let painted = MadeMaterial::with_code(&rooms.assets, MaterialRecord::default(), code);
    let mut scene = with_probes_as_in_games(two_rooms(LIT_ROOM_X));
    painted.cover(&mut scene);
    let red = rooms.draw_settled(&scene);

    std::fs::write(&file, paint("float4(0.0, 0.8, 0.0, 1.0)")).unwrap();
    rooms.renderer.reload_surface_code(CODE.to_owned());
    let files = rooms.assets.files();
    rooms.renderer.finish_passes(files.as_ref()).unwrap();
    assert!(rooms.renderer.take_reloaded_shaders().unwrap().is_ok());
    let frames = rooms.settle(&scene);
    assert!(frames < rooms.renderer.count_settle_frames(&scene));
    let green = rooms.draw(&scene, 1);
    assert!(mean_difference(&red, &green) > 0.05);

    rooms.renderer.forget_light_probes();
    let gathered_anew = rooms.draw_settled(&scene);
    assert!(mean_difference(&green, &gathered_anew) < 0.002);
    assert_no_complaints();
}

#[test]
fn a_still_picture_waits_for_no_probes_but_those_it_reads() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let mut scene = two_rooms(LIT_ROOM_X);
    scene.gi_grids = [1.0, 8.0]
        .map(|spacing_m| GiGrid {
            probe_counts: [12, 8, 12],
            spacing_m,
        })
        .to_vec();
    let probes = 2 * 12 * 8 * 12;
    let probes_per_frame = probes * 3 / 4;
    scene.post_process.gi.probes_per_frame = probes_per_frame;
    let of_all = count_settle_frames(probes, probes_per_frame);
    let settled = rooms.draw_settled(&scene);
    let frames = rooms.renderer.count_settle_frames(&scene);
    assert!(frames < of_all, "{frames} of {of_all} frames");
    rooms.renderer.forget_light_probes();
    let later = rooms.draw(&scene, of_all);
    let difference = mean_difference(&settled, &later);
    assert!(difference < 0.002, "{difference}");

    // What is in the air reads them everywhere, but particles without a mesh read none.
    let mut foggy = scene.clone();
    foggy.volumetrics.enabled = true;
    let mut sparks = scene.clone();
    sparks.particle_emitters = vec![emitter(1, WorldPosition::new(0.0, 1.0, 0.0))];
    let mut shards = sparks.clone();
    shards.particle_emitters[0].shape =
        ParticleShape::Mesh(MeshPath::from_text("engine://primitives/box"));
    for (scene, waits_for_all) in [(foggy, true), (sparks, false), (shards, true)] {
        rooms.settle(&scene);
        let frames = rooms.renderer.count_settle_frames(&scene);
        assert_eq!(frames == of_all, waits_for_all, "{frames} of {of_all}");
    }
    assert_no_complaints();
}

#[test]
fn a_still_picture_waits_for_the_light_only_when_it_changed() {
    const WALL: &str = "engine://test/wall";
    struct Still {
        rooms: Rooms,
        cut: u64,
    }
    impl Still {
        /// The picture, and how many frames it took.
        fn draw(&mut self, scene: &RenderScene) -> (Picture, u32) {
            self.cut += 1;
            let mut scene = scene.clone();
            scene.camera_cut_key = self.cut;
            let frames = self.rooms.settle(&scene);
            (self.rooms.draw(&scene, 1), frames + 1)
        }

        /// Goes on from the last picture with every pass in every frame, until nothing that it lacked is missing.
        fn draw_all_frames(&mut self, scene: &RenderScene) -> Picture {
            let frames = self.rooms.renderer.count_settle_frames(scene);
            self.rooms.draw(scene, frames)
        }
    }

    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    rooms.add_material(WALL, MaterialRecord::default());
    let mut scene = two_rooms(LIT_ROOM_X);
    scene.post_process.gi.history_weight = 0.87;
    cover(&mut scene, WALL);
    for object in &mut scene.objects {
        object.tint_color = Vec4::new(0.5, 0.5, 0.5, 1.0);
    }
    let mut still = Still { rooms, cut: 0 };
    let (first, first_frames) = still.draw(&scene);
    let frames_for_light = still.rooms.renderer.count_settle_frames(&scene);
    assert!(first_frames >= frames_for_light);
    let (again, frames) = still.draw(&scene);
    assert!(frames < frames_for_light);
    assert!(mean_difference(&first, &again) < 0.0005);

    let mut dimmed = scene.clone();
    dimmed.local_lights[0].intensity *= 0.6;
    let mut other_view = scene.clone();
    other_view.camera.world_origin.z += 0.7;
    other_view.camera.forward = Vec3::new(0.5, 1.0, -0.3).normalize();
    let (picture, frames) = still.draw(&other_view);
    assert!(frames < frames_for_light);
    let expected = still.draw_all_frames(&other_view);
    assert!(mean_difference(&picture, &expected) < 0.002);

    let mut lightning = scene.clone();
    lightning.weather.lightning_illuminance = 0.5;
    let mut cloudy = scene.clone();
    cloudy.environment.sky_atmosphere = Some(SkyAtmosphereSettings::default());
    cloudy.environment.cloud_cover = 0.5;
    let mut with_box = scene.clone();
    with_box
        .objects
        .push(solid_box([-2.0, 1.0, 2.0], [0.6, 2.0, 0.6]));
    let mut with_moved_box = with_box.clone();
    with_moved_box.objects[7].placement.position.x = 2.0;
    let mut glowing = scene.clone();
    let glow = Material {
        record: MaterialRecord {
            emissive_nits: [0.4, 0.1, 0.0],
            ..MaterialRecord::default()
        },
        ..Material::default()
    };
    glowing.material_overrides = Arc::new(BTreeMap::from([(WALL.to_owned(), glow)]));
    for (change, changed) in [
        ("a dimmed lamp", &dimmed),
        ("a flash of lightning", &lightning),
        ("clouds that come up", &cloudy),
        ("a new object", &with_box),
        ("a moved object", &with_moved_box),
        ("a glowing material", &glowing),
    ] {
        still.draw(&scene);
        let (picture, frames) = still.draw(changed);
        assert!(frames >= frames_for_light, "{change}: {frames} frames");
        let expected = still.draw_all_frames(changed);
        let difference = mean_difference(&picture, &expected);
        assert!(difference < 0.002, "{change}: {difference}");
    }
    still.draw(&cloudy);
    cloudy.weather.cloud_travel_m = Vec3::new(30.0, 0.0, -20.0);
    assert!(still.draw(&cloudy).1 < frames_for_light);

    // A frame between two pictures, as in the running game.
    still.draw(&scene);
    still.rooms.draw(&dimmed, 1);
    assert!(still.draw(&scene).1 >= frames_for_light);
    assert_no_complaints();
}

#[test]
fn toon_surfaces_get_the_light_of_their_own_room() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let [lit, dark] = [LIT_ROOM_X, DARK_ROOM_X].map(|camera_x| {
        [false, true].map(|gi_enabled| {
            let mut scene = two_rooms(camera_x);
            scene.post_process.gi.enabled = gi_enabled;
            for object in &mut scene.objects {
                object.shading = ShadingOverride::Toon;
            }
            rooms.ceiling_luma(scene)
        })
    });
    println!("without and with probes: lit room {lit:?}, dark room {dark:?}");
    assert!(lit[1] > lit[0] + 0.05);
    assert!((dark[1] - dark[0]).abs() < 0.01);
    assert_no_complaints();
}

#[test]
fn light_bounces_off_metal_and_off_what_other_surfaces_reflect() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    // Blue is the metallic part.
    let not_metal = made_texture(1, 1, vec![vec![255, 255, 0, 255]]);
    let _texture = rooms.assets.add_made("engine://test/not_metal", not_metal);
    let metallic = |metallic| MaterialRecord {
        metallic,
        ..MaterialRecord::default()
    };
    let black = |specular_factor| MaterialRecord {
        base_color: [0.0, 0.0, 0.0, 1.0],
        specular_factor,
        ..metallic(0.0)
    };
    rooms.add_material("engine://test/plain", metallic(0.0));
    rooms.add_material("engine://test/metal", metallic(1.0));
    rooms.add_material("engine://test/black", black(1.0));
    rooms.add_material("engine://test/absorbing", black(0.0));
    let mut textured = Material {
        record: metallic(1.0),
        ..Material::default()
    };
    textured.textures[TextureSlot::Orm] = Some("engine://test/not_metal".to_owned());
    let textured = rooms.assets.add_made("engine://test/textured", textured);
    rooms.materials.push(textured);

    // The ceiling stays plain, so only the light that the rest throws at it can differ.
    let [plain, textured, metal, black, absorbing] =
        ["plain", "textured", "metal", "black", "absorbing"].map(|name| {
            let mut scene = two_rooms(LIT_ROOM_X);
            cover(&mut scene, &format!("engine://test/{name}"));
            scene.objects[CEILING].material = Some(StringId::new("engine://test/plain"));
            rooms.ceiling_luma(scene)
        });
    println!(
        "plain {plain}, textured {textured}, metal {metal}, black {black}, absorbing {absorbing}"
    );
    assert!(plain > metal + 0.05 && metal > black + 0.05 && black > absorbing + 0.01);
    assert!((textured - plain).abs() < 0.01);
    assert_no_complaints();
}

#[test]
fn a_dark_closed_room_does_not_reflect_the_sky_outside() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    for roughness in [0.6, 0.1] {
        let path = format!("engine://test/metal_{roughness}");
        let metal = MaterialRecord {
            metallic: 1.0,
            roughness,
            ..MaterialRecord::default()
        };
        rooms.add_material(&path, metal);
        let [without_probes, with_probes] = [false, true].map(|enabled| {
            let mut scene = two_rooms(DARK_ROOM_X);
            scene.environment.sky_intensity = 1.0;
            scene.post_process.gi.enabled = enabled;
            cover(&mut scene, &path);
            rooms.ceiling_luma(scene)
        });
        println!("roughness {roughness}: without probes {without_probes}, with {with_probes}");
        assert!(without_probes > 0.1 && with_probes < 0.01);
    }
    assert_no_complaints();
}

#[test]
fn a_dark_closed_room_under_a_bright_sky_is_dark_from_the_first_frame() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let mut scene = two_rooms(DARK_ROOM_X);
    scene.local_lights.clear();
    scene.environment.sky_intensity = 50.0;
    for frames in [1, 9] {
        assert!(mean_luma(&rooms.draw(&scene, frames)) < 0.01);
    }
    assert_no_complaints();
}

#[test]
fn light_passes_through_the_cut_out_parts_of_a_surface() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let cut_away = MaterialRecord {
        alpha_mode: AlphaMode::Mask,
        base_color: [1.0, 1.0, 1.0, 0.0],
        ..MaterialRecord::default()
    };
    rooms.add_material("engine://test/cut_away", cut_away);
    // A sheet above the lamp and the camera.
    let [without_sheet, with_sheet] = [false, true].map(|has_sheet| {
        let mut scene = two_rooms(LIT_ROOM_X);
        scene.local_lights[0].position.y = 1.8;
        if has_sheet {
            let mut sheet = solid_box([0.0, 2.0, 0.0], [6.0, 0.02, 6.0]);
            sheet.material = Some(StringId::new("engine://test/cut_away"));
            scene.objects.push(sheet);
        }
        rooms.ceiling_luma(scene)
    });
    assert!(without_sheet > 0.05);
    assert!((with_sheet - without_sheet).abs() < 0.01);
    assert_no_complaints();
}

#[test]
fn the_light_is_the_same_with_fewer_or_more_rays_for_each_probe() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let [normal, fewest, most] = [128, 32, GI_MAX_RAYS_PER_PROBE].map(|rays| {
        let mut scene = two_rooms(LIT_ROOM_X);
        scene.post_process.advanced.gi_rays_per_probe = rays;
        rooms.ceiling_luma(scene)
    });
    println!("128 rays {normal}, 32 rays {fewest}, most rays {most}");
    assert!(normal > 0.05);
    assert!((fewest - normal).abs() < normal * 0.15 && (most - normal).abs() < normal * 0.15);
    assert_no_complaints();
}

#[test]
fn a_rare_ray_to_a_tiny_bright_mesh_makes_no_flash() {
    const SMALL_M: f32 = 0.08;
    const LARGE_M: f32 = 0.8;
    const PICTURES: u32 = 60;
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    // Both give the same light, but far fewer rays hit the small one.
    let [small, large] = [(SMALL_M, "small"), (LARGE_M, "large")].map(|(size_m, name)| {
        let path = format!("engine://test/{name}_glow");
        let glow = MaterialRecord {
            emissive_nits: [(LARGE_M / size_m).powi(2); 3],
            ..MaterialRecord::default()
        };
        rooms.add_material(&path, glow);
        let mut scene = with_probes_as_in_games(two_rooms(LIT_ROOM_X));
        scene.local_lights.clear();
        let mut lamp = solid_box([0.4, 0.5, 0.3], [size_m; 3]);
        lamp.material = Some(StringId::new(&path));
        scene.objects.push(lamp);
        rooms.renderer.forget_light_probes();
        rooms.draw(&scene, FRAMES_TO_SETTLE_IN_GAMES);
        let lumas: Vec<_> = (0..PICTURES)
            .map(|_| mean_luma(&rooms.draw(&scene, 5)))
            .collect();
        let mean = lumas.iter().sum::<f64>() / f64::from(PICTURES);
        (mean, lumas.into_iter().fold(0.0, f64::max))
    });
    println!("small lamp {small:?}, large lamp {large:?}");
    assert!(large.0 > 0.05);
    assert!(small.1 < small.0 * 1.3);
    assert!((small.0 - large.0).abs() < large.0 * 0.15);
    assert_no_complaints();
}

#[test]
fn probes_follow_light_that_changes_for_good() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    // Frames until the ceiling has made nine tenths of the change to its new brightness.
    let mut frames_to_follow = |before: &RenderScene, after: &RenderScene| {
        let target = rooms.ceiling_luma_after(after.clone(), FRAMES_TO_SETTLE_IN_GAMES);
        let start = rooms.ceiling_luma_after(before.clone(), FRAMES_TO_SETTLE_IN_GAMES);
        assert!((target - start).abs() > 0.05, "{start} to {target}");
        let mut frames = 0;
        let mut luma = start;
        while (luma - target).abs() > 0.1 * (target - start).abs() && frames < 150 {
            luma = mean_luma(&rooms.draw(after, 2));
            frames += 2;
        }
        frames
    };
    let lit = with_probes_as_in_games(two_rooms(LIT_ROOM_X));
    let mut dark = lit.clone();
    dark.local_lights.clear();
    let mut closed = dark.clone();
    closed.direction_to_sun = Vec3::new(0.0, 1.0, 1.0).normalize();
    closed.environment.sun_intensity = 10.0;
    let mut open = closed.clone();
    open.objects.remove(DAYLIGHT_WALL);
    let light_off = frames_to_follow(&lit, &dark);
    let light_on = frames_to_follow(&dark, &lit);
    let door_open = frames_to_follow(&closed, &open);
    println!("light off {light_off}, light on {light_on}, door open {door_open}");
    // Light goes on bouncing in a closed room, so the ceiling darkens much slower than a probe follows.
    assert!(light_off < 120 && light_on < 50 && door_open < 38);

    // A lamp that crosses the room in a second: the ceiling may lag, but not by a visible step.
    let mut moving = lit;
    moving.local_lights[0].position.x = -2.0;
    rooms.draw(&moving, FRAMES_TO_SETTLE_IN_GAMES);
    let mut arrived = 0.0;
    for frame in 1..=60 {
        moving.local_lights[0].position.x = -2.0 + 2.0 * f64::from(frame) / 60.0;
        arrived = mean_luma(&rooms.draw(&moving, 1));
    }
    let settled = mean_luma(&rooms.draw(&moving, FRAMES_TO_SETTLE_IN_GAMES));
    assert!((arrived - settled).abs() < settled * 0.1);
    assert_no_complaints();
}

#[test]
fn the_light_follows_the_exposure_of_the_camera_at_once() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let mut ceiling_at = |ev100: f32, frames| {
        // The light in a scene is already multiplied by the camera's exposure.
        let mut scene = two_rooms(LIT_ROOM_X);
        scene.post_process.camera_exposure_ev100 = ev100;
        scene.local_lights[0].intensity *= (-ev100).exp2();
        mean_luma(&rooms.draw(&scene, frames))
    };
    let dark = ceiling_at(4.0, 2 * FRAMES_TO_SETTLE);
    let first_bright = ceiling_at(0.0, 1);
    let settled = ceiling_at(0.0, FRAMES_TO_SETTLE);
    println!("before {dark}, first bright frame {first_bright}, settled {settled}");
    assert!(settled > dark + 0.05);
    assert!((first_bright - settled).abs() < settled * 0.05);
    assert_no_complaints();
}

/// 6 x 6 m with an upper and a lower side and one color on all its vertices.
fn colored_sheet(color0_rgba8: u32) -> Mesh {
    let mut mesh = Mesh::default();
    for side in [1.0, -1.0] {
        let first = mesh.vertices.len() as u32;
        for (x, z) in [(-3.0, -3.0), (-3.0, 3.0), (3.0, 3.0), (3.0, -3.0)] {
            mesh.vertices.push(StaticVertex {
                position: [x * side, side * 0.005, z],
                normal: OctahedralNormal::new(Vec3::Y * side),
                ..StaticVertex::default()
            });
            mesh.extra_vertices.push(ExtraVertex {
                color0_rgba8,
                ..ExtraVertex::default()
            });
        }
        let corners = [0, 1, 2, 0, 2, 3].map(|corner| first + corner);
        mesh.indices.extend(corners);
    }
    let bounding_sphere = [0.0, 0.0, 0.0, 4.5];
    let mut submesh = SubmeshRecord {
        vertex_count: mesh.vertices.len() as u32,
        bounding_sphere,
        ..SubmeshRecord::default()
    };
    submesh.lods[0].index_count = mesh.indices.len() as u32;
    mesh.header = MeshHeader {
        total_vertex_count: mesh.vertices.len() as u32,
        total_index_count: mesh.indices.len() as u32,
        submesh_count: 1,
        vertex_flags: vertex_flag::HAS_EXTRA_STREAM | vertex_flag::HAS_COLOR0,
        bounding_sphere,
        ..MeshHeader::default()
    };
    mesh.submeshes = vec![submesh];
    mesh
}

#[test]
fn probes_see_the_colors_and_the_alpha_of_vertices() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    rooms.add_material("engine://test/plain", MaterialRecord::default());
    let mask = MaterialRecord {
        alpha_mode: AlphaMode::Mask,
        ..MaterialRecord::default()
    };
    rooms.add_material("engine://test/mask", mask);
    for (name, color) in [
        ("white", 0xFFFF_FFFF),
        ("black", 0xFF00_0000),
        ("clear", 0x00FF_FFFF),
    ] {
        let path = format!("engine://test/{name}_sheet");
        rooms
            .meshes
            .push(rooms.assets.add_made(&path, colored_sheet(color)));
    }
    let mut ceiling_luma = |sheet: Option<(&str, &str)>, sheet_y, lamp_y| {
        let mut scene = two_rooms(LIT_ROOM_X);
        scene.local_lights[0].position.y = lamp_y;
        if let Some((mesh, material)) = sheet {
            let mut object = solid_box([0.0, sheet_y, 0.0], [1.0; 3]);
            object.shape = ObjectShape::Cooked(StringId::new(mesh));
            object.material = Some(StringId::new(material));
            scene.objects.push(object);
        }
        rooms.ceiling_luma(scene)
    };
    // A carpet under the lamp: the ceiling only gets the light that the carpet throws back.
    let white = ("engine://test/white_sheet", "engine://test/plain");
    let black = ("engine://test/black_sheet", "engine://test/plain");
    let over_white = ceiling_luma(Some(white), 0.02, 2.8);
    let over_black = ceiling_luma(Some(black), 0.02, 2.8);
    // A sheet above the lamp and the camera.
    let clear = ("engine://test/clear_sheet", "engine://test/mask");
    let without_sheet = ceiling_luma(None, 2.0, 1.8);
    let behind_clear = ceiling_luma(Some(clear), 2.0, 1.8);
    println!("carpets {over_white} {over_black}, sheets {without_sheet} {behind_clear}");
    assert!(over_white > 0.05 && over_black < over_white * 0.5);
    assert!(without_sheet > 0.05 && (behind_clear - without_sheet).abs() < 0.01);
    assert_no_complaints();
}

#[test]
fn fog_takes_its_surrounding_light_from_the_probes_of_its_room() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let mut luma_in_fog = |camera_x, gi_enabled| {
        let mut scene = two_rooms(camera_x);
        scene.post_process.gi.enabled = gi_enabled;
        scene.volumetrics.enabled = true;
        scene.volumetrics.density_per_m = 0.5;
        scene.volumetrics.local_light_scatter_scale = 0.0;
        scene.volumetrics.ambient_radiance_nits = Vec3::splat(0.5);
        rooms.ceiling_luma(scene)
    };
    let without_probes = luma_in_fog(DARK_ROOM_X, false);
    let dark_room = luma_in_fog(DARK_ROOM_X, true);
    let lit_room = luma_in_fog(LIT_ROOM_X, true);
    println!("without probes {without_probes}, dark room {dark_room}, lit room {lit_room}");
    assert!(without_probes > 0.1 && dark_room < 0.01 && lit_room > 0.02);
    assert_no_complaints();
}

#[test]
fn the_edges_of_a_dark_closed_room_do_not_reflect_the_sky_outside() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let mut scene = two_rooms(DARK_ROOM_X);
    scene.local_lights.clear();
    scene.environment.sky_intensity = 50.0;
    scene.camera.forward = Vec3::new(1.0, 0.6, 0.3).normalize();
    scene.camera.up = Vec3::Y;
    scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
    scene.post_process.screen_reflections.quality = ScreenReflectionQuality::High;
    scene.post_process.screen_reflections.max_roughness = 1.0;
    let picture = rooms.draw(&scene, FRAMES_TO_SETTLE);
    let brightest = picture.rgba8.chunks(4).flat_map(|pixel| &pixel[..3]).max();
    assert!(brightest.is_some_and(|&value| value < 8), "{brightest:?}");
    assert_no_complaints();
}

/// Where each place in the memory of a grid stands in the world.
fn places_in_world(grid: &ProbeGrid) -> Vec<[i64; 3]> {
    let [x, y, z] = grid.probe_counts;
    let wrap = grid.wrap();
    (0..x * y * z)
        .map(|slot| {
            let slot = [slot % x, slot / x % y, slot / (x * y)];
            let first = grid.first_probe();
            let first = [first.x, first.y, first.z];
            std::array::from_fn(|axis| {
                let count = grid.probe_counts[axis];
                let cell = (slot[axis] + count - wrap[axis]) % count;
                let spacing_m = f64::from(grid.spacing_m);
                ((first[axis] + f64::from(cell) * spacing_m) * 2.0).round() as i64
            })
        })
        .collect()
}

#[test]
fn a_probe_around_the_camera_keeps_its_place_until_the_camera_has_left_it_behind() {
    let start = WorldPosition::new(-3.2, 1.7, 40_000.4);
    for (x, y, z) in [
        (0.1, 0.0, 0.0),
        (1.0, 0.0, -2.0),
        (-7.0, 3.0, 5.0),
        (900.0, 0.0, 0.0),
    ] {
        let moved = WorldPosition::new(start.x + x, start.y + y, start.z + z);
        for grid in &GiGrid::OF_GAMES {
            let [before, after] = [start, moved].map(|camera| ProbeGrid::around(camera, grid));
            let entered: Vec<u32> = after.entered_since(&before).collect();
            let (old, new) = (places_in_world(&before), places_in_world(&after));
            let differs = (0..before.probe_count()).filter(|&i| old[i as usize] != new[i as usize]);
            assert!(differs.eq(entered));
        }
    }
}

#[test]
fn the_camera_stands_in_the_middle_of_its_grids() {
    let camera = WorldPosition::new(12.3, -4.9, 7.0);
    for grid in GiGrid::OF_GAMES.map(|grid| ProbeGrid::around(camera, &grid)) {
        for axis in 0..3 {
            let to_first = camera.offset_from(grid.first_probe())[axis] as f32;
            let half = 0.5 * (grid.probe_counts[axis] - 1) as f32 * grid.spacing_m;
            assert!((to_first - half).abs() <= 0.5001 * grid.spacing_m);
        }
    }
}

#[test]
fn every_probe_gets_its_turn_those_in_view_sooner_and_new_ones_at_once() {
    const PROBES: u32 = 460;
    const BUDGET: u32 = 100;
    let in_view = [(20..60).collect::<Vec<u32>>(), (200..300).collect()];
    let mut schedule = ProbeSchedule::new(PROBES);
    schedule.next_frame(&(0..PROBES).collect::<Vec<_>>(), &in_view, BUDGET);
    assert_eq!(schedule.due().len() as u32, PROBES);
    assert!(schedule.due().iter().all(|due| due.is_new));

    let mut updates = vec![1; PROBES as usize];
    for _ in 0..24 {
        schedule.next_frame(&[], &in_view, BUDGET);
        assert_eq!(schedule.due().len() as u32, BUDGET);
        for due in schedule.due() {
            assert!(!due.is_new);
            assert_eq!(due.updates_before, updates[due.probe as usize]);
            updates[due.probe as usize] += 1;
        }
    }
    assert!(updates[20..60].iter().all(|&count| count == 25));
    assert!(updates[200..300].iter().all(|&count| count >= 9));
    assert!(updates.iter().all(|&count| count > 1));

    let entered: Vec<u32> = (115..130).collect();
    schedule.next_frame(&entered, &in_view, BUDGET);
    let mut probes: Vec<u32> = schedule.due().iter().map(|due| due.probe).collect();
    assert_eq!(probes[..15], entered[..]);
    let new = |due: &&DueProbe| due.is_new && due.updates_before == 0;
    assert_eq!(schedule.due().iter().filter(new).count(), 15);
    probes.sort_unstable();
    assert!(probes.windows(2).all(|pair| pair[0] < pair[1]));
}

#[test]
fn a_still_picture_lights_only_the_probes_that_are_read() {
    const PROBES: u32 = 300;
    let read = [7, 8, 150, 299];
    let mut schedule = ProbeSchedule::new(PROBES);
    schedule.next_settling_frame(&read, &read, 3);
    let due = |schedule: &ProbeSchedule| -> Vec<u32> {
        schedule.due().iter().map(|due| due.probe).collect()
    };
    assert_eq!(due(&schedule), read);
    for expected in [[299, 7, 8], [150, 299, 7], [8, 150, 299]] {
        schedule.next_settling_frame(&[], &read, 3);
        assert_eq!(due(&schedule), expected);
    }
    schedule.next_settling_frame(&[], &[], 3);
    assert_eq!(schedule.due(), []);
    assert!(!schedule.is_unlit(8));
    assert_eq!(schedule.list_unlit().len(), 296);
}

#[test]
fn a_surface_reads_the_probes_at_the_corners_of_its_cells() {
    let grid = GiGrid {
        probe_counts: [6, 4, 6],
        spacing_m: 2.0,
    };
    // The memory of the grid does not begin at its first probe.
    let camera = WorldPosition::new(7.0, 0.0, -30.0);
    let probes = ProbeGrid::around(camera, &grid);
    let first = probes.first_probe().offset_from(camera).as_vec3();
    let marked = |center: Vec3, half_side_m: f32| {
        let of = AxisBox {
            center,
            half_sides: Vec3::splat(half_side_m),
        };
        let mut is_read = vec![false; probes.probe_count() as usize];
        probes.mark_read(camera, &of, 0.0, &mut is_read);
        is_read
    };
    let in_cell = first + Vec3::new(3.0, 1.0, 5.0);
    let is_read = marked(in_cell, 0.1);
    assert_eq!(is_read.iter().filter(|is_read| **is_read).count(), 8);
    let [wrap_x, wrap_y, wrap_z] = probes.wrap();
    for (x, y, z) in [(1, 0, 2), (2, 1, 3)] {
        let slot = (x + wrap_x) % 6 + 6 * ((y + wrap_y) % 4 + 4 * ((z + wrap_z) % 6));
        assert!(is_read[slot as usize]);
    }
    assert!(marked(in_cell, 50.0).iter().all(|is_read| *is_read));
    assert!(!marked(Vec3::Y * 100.0, 1.0).contains(&true));
}

fn with_grids_of_games(mut scene: RenderScene) -> RenderScene {
    scene.gi_grids = GiGrid::OF_GAMES.to_vec();
    scene
}

#[test]
fn the_grids_of_games_light_a_room_as_one_around_it_does() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let [lit, dark] = [LIT_ROOM_X, DARK_ROOM_X].map(|camera_x| {
        let one_grid = rooms.ceiling_luma(two_rooms(camera_x));
        let of_games = with_grids_of_games(two_rooms(camera_x));
        (one_grid, rooms.ceiling_luma_after(of_games, FRAMES_AROUND))
    });
    println!("one grid and those of games: lit room {lit:?}, dark room {dark:?}");
    assert!(lit.1 > 0.05 && (lit.1 - lit.0).abs() < lit.0 * 0.15 && dark.1 < 0.01);
    assert_no_complaints();
}

#[test]
fn light_stays_while_the_camera_walks() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    let at = |x: f64| {
        let mut scene = with_grids_of_games(two_rooms(LIT_ROOM_X));
        scene.camera.world_origin.x = x;
        scene
    };
    rooms.renderer.forget_light_probes();
    rooms.draw(&at(-2.4), FRAMES_AROUND);
    for step in 0..24 {
        rooms.draw(&at(-2.4 + 0.2 * f64::from(step)), 1);
    }
    let walked = rooms.draw(&at(2.4), 1);
    rooms.renderer.forget_light_probes();
    let settled = rooms.draw(&at(2.4), FRAMES_AROUND);
    let (walked, settled) = (mean_luma(&walked), mean_luma(&settled));
    println!("after a walk {walked}, settled {settled}");
    assert!(settled > 0.05 && (walked - settled).abs() < settled * 0.1);
    assert_no_complaints();
}

#[test]
fn a_probe_that_comes_in_right_on_a_wall_darkens_nothing() {
    let Some(mut rooms) = Rooms::open() else {
        return;
    };
    // Probes stand at half meters, and so does the face of the wall.
    let mut scene = with_grids_of_games(RenderScene::default());
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.camera.forward = Vec3::new(1.0, 0.0, -1.0).normalize();
    scene.objects = vec![
        solid_box([0.0, -0.5, 0.0], [80.0, 1.0, 80.0]),
        solid_box([3.0, 2.0, 0.0], [1.0, 4.0, 80.0]),
    ];
    rooms.renderer.forget_light_probes();
    for step in 0..16 {
        scene.camera.world_origin = WorldPosition::new(0.0, 1.6, 16.0 - 2.0 * f64::from(step));
        let picture = rooms.draw(&scene, 1);
        let is_black = |pixel: &[u8]| pixel[..3] == [0, 0, 0];
        assert!(!picture.rgba8.chunks(4).any(is_black), "in frame {step}");
    }
    assert_no_complaints();
}
