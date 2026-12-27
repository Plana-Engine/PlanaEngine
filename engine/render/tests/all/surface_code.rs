//! Surface code of games and of the engine's material library.

use std::sync::MutexGuard;

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{
    AlphaMode, ExtraVertex, MaterialRecord, MeshHeader, StaticVertex, SubmeshRecord, TextureSlot,
    vertex_flag,
};
use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_asset::texture::Texture;
use plana_core::math::{Vec2, Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_render::camera::Projection;
use plana_render::scene::{BuiltinMesh, ObjectShape, RenderScene};
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality, VisualizationMode};
use plana_render::{Picture, Renderer};
use tempfile::TempDir;

use crate::pictures::{
    assert_no_complaints, engine_and_game_assets, made_texture, mean_difference, mean_luma,
    open_renderer, pixel, sunlit_shapes,
};

const SIZE: (u32, u32) = (320, 180);

struct Stage {
    renderer: MutexGuard<'static, Renderer>,
    assets: AssetManager,
    game: TempDir,
    materials: Vec<Lease<Material>>,
    textures: Vec<Lease<Texture>>,
}

impl Stage {
    fn open() -> Option<Self> {
        let renderer = open_renderer()?;
        let game = TempDir::new().unwrap();
        std::fs::create_dir(game.path().join("shaders")).unwrap();
        Some(Self {
            renderer,
            assets: engine_and_game_assets(game.path()),
            game,
            materials: Vec::new(),
            textures: Vec::new(),
        })
    }

    /// Writes surface code that changes `Out`, the surface that an ordinary material has. The renderer that all tests
    /// share keeps the code that it has seen, so each piece needs a name of its own.
    fn write_shader(&self, name: &str, changes: &str) -> String {
        let code = format!(
            "import SurfaceMaterial;
public struct CustomSurface : ISurfaceMaterial {{
    public __init() {{}}
    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {{
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        {changes}
        return Out;
    }}
}};"
        );
        let file = format!("shaders/{name}.slang");
        std::fs::write(self.game.path().join(&file), code).unwrap();
        format!("game://{file}")
    }

    fn add_material(&mut self, material: Material) -> StringId {
        let key = format!("game://materials/{}", self.materials.len());
        self.materials.push(self.assets.add_made(&key, material));
        StringId::new(&key)
    }

    fn add_texture(&mut self, texture: Texture) -> String {
        let key = format!("game://textures/{}", self.textures.len());
        self.textures.push(self.assets.add_made(&key, texture));
        key
    }

    fn draw(&mut self, scene: &RenderScene, frames: u32) -> Picture {
        for _ in 0..frames {
            self.renderer.draw(scene, &self.assets, SIZE).unwrap();
        }
        assert_no_complaints();
        self.renderer.read_picture().unwrap()
    }
}

fn of_shader(custom_shader: String, record: MaterialRecord) -> Material {
    Material {
        record,
        custom_shader: Some(custom_shader),
        ..Material::default()
    }
}

/// A box of 2 m on the ground, seen from the front, of that material.
fn box_scene(material: StringId) -> RenderScene {
    let mut scene = sunlit_shapes();
    scene.camera.world_origin = WorldPosition::new(0.0, 1.0, 4.0);
    scene.camera.forward = Vec3::FORWARD;
    scene.camera.aspect_ratio = 16.0 / 9.0;
    scene.objects.truncate(2);
    let shown = &mut scene.objects[1];
    shown.shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Box,
        checker: false,
    };
    shown.material = Some(material);
    shown.wait_for_assets = true;
    shown.tint_color = Vec4::splat(1.0);
    shown.placement.position = WorldPosition::new(0.0, 1.0, 0.0);
    shown.placement.scale = Vec3::splat(2.0);
    scene
}

fn center_luma(picture: &Picture) -> f64 {
    mean_luma(picture, 120..200, 68..112)
}

fn gray(roughness: f32) -> MaterialRecord {
    MaterialRecord {
        base_color: [0.6, 0.6, 0.6, 1.0],
        roughness,
        ..MaterialRecord::default()
    }
}

#[test]
fn the_parameters_of_an_object_reach_its_surface_code() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let shader = stage.write_shader("glow", "Out.EmissiveNits += Input.ShaderParams.xyz;");
    let dark = MaterialRecord {
        base_color: [0.05, 0.05, 0.05, 1.0],
        roughness: 0.8,
        ..MaterialRecord::default()
    };
    let material = stage.add_material(of_shader(shader, dark));
    let mut draw = |glow_nits, mode, camera_exposure| {
        let mut scene = box_scene(material);
        scene.objects[1].shader_params = Vec4::new(glow_nits, glow_nits, glow_nits, 0.0);
        scene.post_process.visualization_mode = mode;
        scene.camera_exposure = camera_exposure;
        center_luma(&stage.draw(&scene, 2))
    };
    let lit = VisualizationMode::Lit;
    let (dark, bright) = (draw(0.0, lit, 1.0), draw(6.0, lit, 1.0));
    assert!(bright > dark + 0.25, "{bright} {dark}");
    let base_color = draw(6.0, VisualizationMode::BaseColor, 1.0);
    assert!(base_color < bright - 0.25, "{base_color} {bright}");
    // The glow is in nits: a camera set for bright daylight does not see it.
    let in_daylight = draw(6.0, lit, 1.0 / 4096.0);
    assert!(in_daylight < dark + 0.05, "{in_daylight} {dark}");
}

#[test]
fn the_material_library_gets_wet_dirty_and_worn() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    for shader in ["LayeredSurface", "CeramicTile"] {
        // Without textures the noise of the pattern is an even 1, so the layers cover the whole surface.
        let shader = format!("engine://shaders/{shader}.slang");
        let material = stage.add_material(of_shader(shader.clone(), gray(0.8)));
        let mut draw = |params| {
            let mut scene = box_scene(material);
            scene.objects[1].shader_params = params;
            scene.post_process.visualization_mode = VisualizationMode::BaseColor;
            stage.draw(&scene, 2)
        };
        let clean = draw(Vec4::ZERO);
        let wet = draw(Vec4::new(1.0, 0.0, 0.0, 0.0));
        let dirty = draw(Vec4::new(0.0, 1.0, 0.0, 0.0));
        let worn = draw(Vec4::new(0.0, 0.0, 1.0, 0.0));
        assert!(mean_difference(&clean, &draw(Vec4::ZERO)) < 0.00001);
        // Chips and cracks cover little of a tile.
        for (aged, name) in [(wet, "wet"), (dirty, "dirty"), (worn, "worn")] {
            let difference = mean_difference(&clean, &aged);
            assert!(difference > 0.0002, "{shader} {name}: {difference}");
        }
    }
}

#[test]
fn a_baked_mask_decides_where_the_layered_surface_wears() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let mineral = [0.0; 4];
    let plaster = [0.0, 0.0, 0.0, 5.0];
    let mut add = |mask: u8, custom_params, alpha_mode| {
        let record = MaterialRecord {
            custom_params,
            alpha_mode,
            ..gray(0.8)
        };
        let shader = "engine://shaders/LayeredSurface.slang".to_owned();
        let mut material = of_shader(shader, record);
        let mask = stage.add_texture(made_texture(16, 16, vec![vec![mask; 16 * 16 * 4]]));
        material.textures[TextureSlot::CustomMask] = Some(mask);
        stage.add_material(material)
    };
    let wears_first = add(255, mineral, AlphaMode::Opaque);
    let wears_last = add(0, mineral, AlphaMode::Opaque);
    let falls_first = add(255, plaster, AlphaMode::Mask);
    let falls_last = add(0, plaster, AlphaMode::Mask);

    let worn_scene = |material, wear| {
        let mut scene = box_scene(material);
        scene.objects[1].shader_params = Vec4::new(0.0, 0.0, wear, 0.0);
        scene.post_process.visualization_mode = VisualizationMode::BaseColor;
        scene
    };
    let mut difference = |wear| {
        let first = stage.draw(&worn_scene(wears_first, wear), 2);
        mean_difference(&first, &stage.draw(&worn_scene(wears_last, wear), 2))
    };
    let (clean, worn) = (difference(0.0), difference(0.5));
    assert!(clean < 0.00001, "{clean}");
    assert!(worn > 0.0002, "{worn}");

    // Worn plaster is gone where the mask says so, and stays elsewhere.
    let fallen = stage.draw(&worn_scene(falls_first, 0.5), 2);
    let holding = stage.draw(&worn_scene(falls_last, 0.5), 2);
    let mut without_box = worn_scene(falls_last, 0.5);
    without_box.objects.truncate(1);
    let without_box = stage.draw(&without_box, 2);
    assert!(mean_difference(&fallen, &without_box) < 0.0005);
    assert!(mean_difference(&holding, &without_box) > 0.005);
}

/// A square of 1 m that faces +Z and has the same UVs in both sets.
fn square_with_two_uv_sets() -> Mesh {
    let corners = [[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]];
    let vertices = corners.map(|[x, y]| StaticVertex {
        position: [x - 0.5, y - 0.5, 0.0],
        normal: [0.0, 0.0, 1.0],
        uv0: [x, y],
        ..StaticVertex::default()
    });
    let extra_vertices = corners.map(|uv1| ExtraVertex {
        uv1,
        ..ExtraVertex::default()
    });
    let bounding_sphere = [0.0, 0.0, 0.0, 0.75];
    let mut submesh = SubmeshRecord {
        vertex_count: 4,
        bounding_sphere,
        ..SubmeshRecord::default()
    };
    submesh.lods[0].index_count = 6;
    Mesh {
        header: MeshHeader {
            total_vertex_count: 4,
            total_index_count: 6,
            submesh_count: 1,
            vertex_flags: vertex_flag::HAS_EXTRA_STREAM | vertex_flag::HAS_TEXTURE_COORDINATE1,
            bounding_sphere,
            ..MeshHeader::default()
        },
        vertices: vertices.to_vec(),
        extra_vertices: extra_vertices.to_vec(),
        indices: vec![0, 1, 2, 0, 2, 3],
        submeshes: vec![submesh],
        ..Mesh::default()
    }
}

#[test]
fn the_uv_scale_sizes_the_tiles_of_a_material_and_leaves_the_second_uv_set_alone() {
    const SQUARE: &str = "engine://test/square_with_two_uv_sets";
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let _square = stage.assets.add_made(SQUARE, square_with_two_uv_sets());
    let shader = stage.write_shader(
        "second_uv_set",
        "Out.BaseColor = float4(saturate(Input.Uv1 * 0.25), 0.0, 1.0);",
    );
    let material = stage.add_material(of_shader(shader, MaterialRecord::default()));
    let mut draw = |mesh: Option<&str>, uv_scale| {
        let mut scene = box_scene(material);
        if let Some(mesh) = mesh {
            scene.objects[1].shape = ObjectShape::Cooked(StringId::new(mesh));
        }
        scene.objects[1].uv_scale = Vec2::splat(uv_scale);
        scene.post_process.visualization_mode = VisualizationMode::BaseColor;
        stage.draw(&scene, 2)
    };
    // The box has one set only, which stands in for the second.
    let scaled = mean_difference(&draw(None, 1.0), &draw(None, 3.0));
    assert!(scaled > 0.01, "{scaled}");
    let square = draw(Some(SQUARE), 1.0);
    // Only the square has no blue at all.
    let [_, green, blue, _] = pixel(&square, SIZE.0 / 2, SIZE.1 / 2);
    assert!(green > 20 && blue == 0, "{green} {blue}");
    let scaled = mean_difference(&square, &draw(Some(SQUARE), 3.0));
    assert!(scaled < 0.0005, "{scaled}");
}

/// A transparent box of 1 m height, seen from above.
fn pane_scene(material: StringId, params: Vec4) -> RenderScene {
    let mut scene = box_scene(material);
    scene.camera.world_origin = WorldPosition::new(0.0, 4.0, 3.0);
    scene.camera.forward = Vec3::new(0.0, -1.0, -1.0).normalize();
    scene.objects[1].placement.scale.y = 1.0;
    scene.objects[1].shader_params = params;
    scene
}

fn blended() -> MaterialRecord {
    MaterialRecord {
        alpha_mode: AlphaMode::Blend,
        ..MaterialRecord::default()
    }
}

/// Puts out every light on the surface, so that only what it glows with shows.
const ONLY_GLOWS: &str = "Out.BaseColor = float4(0.0, 0.0, 0.0, 1.0);
        Out.Roughness = 1.0;
        Out.Ao = 0.0;
        Out.DielectricF0 = float3(0.0);";

#[test]
fn transparent_surface_code_sees_the_color_and_the_place_of_what_is_behind() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let color = stage.write_shader(
        "color_behind",
        &format!("{ONLY_GLOWS} Out.EmissiveNits = Input.Behind.ColorNits(Input.FragmentUv);"),
    );
    // White where what is behind lies at the height in `ShaderParams.x`.
    let height = stage.write_shader(
        "height_behind",
        &format!(
            "{ONLY_GLOWS}
        const float3 Camera = Input.WrappedWorldPosition - Input.CameraRelativePosition;
        const float Height = Input.Behind.Position(Input.FragmentUv).y + Camera.y;
        Out.EmissiveNits = abs(Height - Input.ShaderParams.x) < 0.05 ? 100.0 : 0.0;"
        ),
    );
    let color = stage.add_material(of_shader(color, blended()));
    let height = stage.add_material(of_shader(height, blended()));

    let mut luma_at_height = |height_m| {
        let params = Vec4::new(height_m, 0.0, 0.0, 0.0);
        center_luma(&stage.draw(&pane_scene(height, params), 2))
    };
    let (floor, above) = (luma_at_height(0.0), luma_at_height(1.0));
    assert!(floor > above + 0.5, "{floor} {above}");

    // A pane that shows what is behind it looks as if it were not there.
    let mut scene = pane_scene(color, Vec4::ZERO);
    scene.objects[1].cast_shadows = false;
    let through = center_luma(&stage.draw(&scene, 2));
    scene.objects.truncate(1);
    let without = center_luma(&stage.draw(&scene, 2));
    assert!((through - without).abs() < 0.02, "{through} {without}");
}

#[test]
fn surface_code_that_moves_by_itself_keeps_its_contrast_by_saying_so() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let shader = stage.write_shader(
        "stripes",
        &format!(
            "{ONLY_GLOWS}
        Out.Reactive = Input.ShaderParams.x;
        const float Phase = Input.WrappedWorldPosition.x * 20.0 + Input.TimeSec * 7.0;
        Out.EmissiveNits = step(0.5, frac(Phase)) * 0.5;"
        ),
    );
    let material = stage.add_material(of_shader(shader, blended()));
    let mut contrast = |reactive| {
        let mut scene = pane_scene(material, Vec4::new(reactive, 0.0, 0.0, 0.0));
        scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
        stage.renderer.forget_last_frame();
        for frame in 0..12 {
            scene.elapsed_sec = frame as f32 / 60.0;
            stage.draw(&scene, 1);
        }
        let picture = stage.renderer.read_picture().unwrap();
        let greens = (140..180).map(|x| pixel(&picture, x, SIZE.1 / 2)[1]);
        greens.clone().max().unwrap() - greens.min().unwrap()
    };
    let (blended, reactive) = (contrast(0.0), contrast(1.0));
    assert!(
        reactive > blended.saturating_add(20),
        "{reactive} {blended}"
    );
}

#[test]
fn a_hole_that_surface_code_cuts_shows_what_is_behind_it() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let shader = stage.write_shader("hole", "Out.BaseColor.a = Input.ShaderParams.x;");
    let mask = MaterialRecord {
        alpha_mode: AlphaMode::Mask,
        ..MaterialRecord::default()
    };
    let material = stage.add_material(of_shader(shader, mask));
    for culls in [true, false] {
        let mut draw = |alpha: Option<f32>| {
            let mut scene = box_scene(material);
            scene.post_process.occlusion_culling_enabled = culls;
            scene.objects[1].cast_shadows = false;
            match alpha {
                Some(alpha) => scene.objects[1].shader_params.x = alpha,
                None => scene.objects.truncate(1),
            }
            stage.draw(&scene, 4)
        };
        let without_box = draw(None);
        let solid = mean_difference(&draw(Some(1.0)), &without_box);
        let hole = mean_difference(&draw(Some(0.0)), &without_box);
        assert!(solid > 0.005, "{solid}, culls {culls}");
        assert!(hole < 0.0005, "{hole}, culls {culls}");
    }
}

#[test]
fn a_wall_with_surface_code_hides_what_stands_behind_it() {
    const HIDDEN_BOXES: u32 = 20;
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let shader = "engine://shaders/CeramicTile.slang".to_owned();
    let material = stage.add_material(of_shader(shader, MaterialRecord::default()));
    let mut scene = box_scene(material);
    scene.post_process.occlusion_culling_enabled = true;
    scene.objects[1].placement.scale = Vec3::new(20.0, 20.0, 0.2);
    stage.draw(&scene, 4);
    let before = stage.renderer.read_occlusion_counts().unwrap().hidden;
    for index in 0..HIDDEN_BOXES {
        let mut hidden = scene.objects[1].clone();
        hidden.entity_id = u64::from(index) + 10;
        hidden.material = None;
        hidden.placement.scale = Vec3::splat(1.0);
        hidden.placement.position = WorldPosition::new(0.2 * f64::from(index) - 2.0, 1.0, -6.0);
        scene.objects.push(hidden);
    }
    stage.draw(&scene, 4);
    let after = stage.renderer.read_occlusion_counts().unwrap().hidden;
    assert!(after >= before + HIDDEN_BOXES, "{after} {before}");
}

#[test]
fn reflections_see_the_roughness_and_the_f0_that_surface_code_sets() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let wet = stage.write_shader(
        "wet",
        "Out.Roughness = 0.1; Out.DielectricF0 = float3(1.0 / 9.0);",
    );
    for alpha_mode in [AlphaMode::Opaque, AlphaMode::Blend] {
        let slab = |roughness, ior| MaterialRecord {
            base_color: [0.05, 0.05, 0.05, 0.6],
            roughness,
            ior,
            alpha_mode,
            ..MaterialRecord::default()
        };
        let of_record = |record| Material {
            record,
            ..Material::default()
        };
        let materials = [
            of_record(slab(0.9, 1.5)),
            of_record(slab(0.1, 2.0)),
            of_shader(wet.clone(), slab(0.9, 1.5)),
        ];
        let [dry, smooth, wet] = materials.map(|material| {
            let mut scene = box_scene(stage.add_material(material));
            scene.camera.world_origin = WorldPosition::new(0.0, 1.2, 5.0);
            scene.camera.forward = Vec3::new(0.0, -0.21, -1.0).normalize();
            let post = &mut scene.post_process;
            post.anti_aliasing = AntiAliasingMode::Taa;
            post.screen_reflections.quality = ScreenReflectionQuality::High;
            let slab = &mut scene.objects[1].placement;
            slab.position = WorldPosition::new(0.0, 0.1, 1.5);
            slab.scale = Vec3::new(6.0, 0.1, 4.0);
            stage.renderer.forget_last_frame();
            stage.draw(&scene, 60)
        });
        let to_dry = mean_difference(&smooth, &dry);
        let to_wet = mean_difference(&smooth, &wet);
        assert!(to_dry > 0.01, "{alpha_mode:?}: {to_dry}");
        assert!(to_wet < 0.001, "{alpha_mode:?}: {to_wet}");
    }
}

#[test]
fn a_sunken_relief_looks_like_the_same_surface_that_much_lower() {
    const DEPTH_M: f32 = 0.1;
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let mut add = |height: u8, relief_depth_m| {
        let texel = |index: u32| {
            let (x, y) = (index % 256, index / 256);
            let value = if (x / 16 + y / 16) % 2 == 0 { 230 } else { 25 };
            [value, value, value, height]
        };
        let mut squares = made_texture(256, 256, vec![(0..256 * 256).flat_map(texel).collect()]);
        squares.header.is_srgb = 1;
        let mut material = Material {
            record: MaterialRecord {
                relief_depth_m,
                ..MaterialRecord::default()
            },
            ..Material::default()
        };
        material.textures[TextureSlot::Albedo] = Some(stage.add_texture(squares));
        stage.add_material(material)
    };
    let (flat, low, high) = (add(0, 0.0), add(0, DEPTH_M), add(255, DEPTH_M));
    let mut draw = |material, top_m: f32| {
        let mut scene = box_scene(material);
        // Nothing but the top of the box shows.
        scene.camera.world_origin = WorldPosition::new(0.0, 3.0, 2.0);
        scene.camera.forward = Vec3::new(0.0, -1.0, -1.0).normalize();
        scene.camera.projection = Projection::Perspective {
            fov_y_radians: 20.0_f32.to_radians(),
        };
        scene.objects[1].placement.position.y = f64::from(top_m) - 1.0;
        scene.post_process.visualization_mode = VisualizationMode::BaseColor;
        stage.draw(&scene, 2)
    };
    let flat_lower = draw(flat, 1.0 - DEPTH_M);
    let flat = draw(flat, 1.0);
    let lowered = mean_difference(&flat, &flat_lower);
    assert!(lowered > 0.1, "{lowered}");
    let sunken = mean_difference(&draw(low, 1.0), &flat_lower);
    assert!(sunken < 0.01, "{sunken}");
    let not_sunken = mean_difference(&draw(high, 1.0), &flat);
    assert!(not_sunken < 0.0001, "{not_sunken}");
}
