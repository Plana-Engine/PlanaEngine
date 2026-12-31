//! Scenes that need more room on the graphics card than any scene before.

use std::sync::Arc;

use bytemuck::bytes_of;
use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{
    AssetKind, Chunk, LodSlice, MANIFEST_SCHEMA_VERSION, MeshHeader, OctahedralNormal,
    StaticVertex, SubmeshRecord, TextureSlot, chunk, serialize_container,
};
use plana_asset::material::{Material, TexturePaths};
use plana_asset::mesh::Mesh;
use plana_core::json_object;
use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_platform::file_system::{Access, FileSystem};
use plana_render::scene::{
    BuiltinMesh, DebugLine, ObjectShape, Placement, RenderScene, SceneObject,
};
use plana_render::settings::AntiAliasingMode;
use plana_render::{Picture, Renderer};

use crate::pictures::{
    assert_no_complaints, engine_assets, logged_with, made_texture, mean_difference, mean_luma,
    object, object_of, open_renderer,
};

const EYE: WorldPosition = WorldPosition::new(0.0, 2.0, 12.0);
const IN_VIEW: WorldPosition = WorldPosition::new(0.0, 2.0, 9.0);
const BEHIND: WorldPosition = WorldPosition::new(0.0, 2.0, 40.0);

fn empty_scene() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.environment.sun_intensity = 3.2;
    scene.camera.world_origin = EYE;
    scene.camera.forward = Vec3::NEG_Z;
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.auto_exposure_enabled = false;
    scene
}

fn draw(renderer: &mut Renderer, assets: &AssetManager, scene: &RenderScene) -> Picture {
    for _ in 0..3 {
        renderer.draw(scene, assets, (320, 240)).unwrap();
    }
    assert_no_complaints();
    renderer.read_picture().unwrap()
}

#[test]
fn the_last_of_thousands_of_objects_and_lines_is_drawn_like_the_only_one() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let line = |z| DebugLine {
        start: Vec3::new(-1.0, 0.8, z),
        end: Vec3::new(1.0, 0.8, z),
        color: Vec4::new(0.0, 1.0, 0.0, 1.0),
        depth_test: true,
    };
    let empty = draw(&mut renderer, &assets, &empty_scene());
    let mut scene = empty_scene();
    scene.objects = vec![object(1, BuiltinMesh::Box, IN_VIEW)];
    scene.debug_lines = vec![line(-5.0)];
    let only_one = draw(&mut renderer, &assets, &scene);
    assert!(mean_difference(&empty, &only_one) > 0.001);

    // More than what the buffers hold at first.
    let hidden = (2..5000).map(|id| object(id, BuiltinMesh::Box, BEHIND));
    scene.objects.splice(0..0, hidden);
    scene
        .debug_lines
        .splice(0..0, std::iter::repeat_n(line(5.0), 10_000));
    let last = draw(&mut renderer, &assets, &scene);
    assert!(mean_difference(&only_one, &last) < 0.0001);
}

/// 1 m wide, facing south, with this many vertices along each side.
pub fn square(side: u32) -> Mesh {
    let step = 1.0 / (side - 1) as f32;
    let corners = (0..side).flat_map(|row| (0..side).map(move |column| [column, row]));
    let vertices: Vec<_> = corners
        .clone()
        .map(|corner| {
            let [u, v] = corner.map(|index| index as f32 * step);
            StaticVertex {
                position: [u - 0.5, v - 0.5, 0.0],
                normal: OctahedralNormal::new(Vec3::Z),
                uv0: [u, v],
                ..StaticVertex::default()
            }
        })
        .collect();
    let indices: Vec<_> = corners
        .filter(|[column, row]| column + 1 < side && row + 1 < side)
        .flat_map(|[column, row]| {
            [0, 1, side, 1, side + 1, side].map(|offset| row * side + column + offset)
        })
        .collect();
    let bounding_sphere = [0.0, 0.0, 0.0, 0.8];
    let mut submesh = SubmeshRecord {
        vertex_count: vertices.len() as u32,
        bounding_sphere,
        ..SubmeshRecord::default()
    };
    submesh.lods[0] = LodSlice {
        index_count: indices.len() as u32,
        ..submesh.lods[0]
    };
    Mesh {
        header: MeshHeader {
            total_vertex_count: vertices.len() as u32,
            total_index_count: indices.len() as u32,
            submesh_count: 1,
            bounding_sphere,
            ..MeshHeader::default()
        },
        submeshes: vec![submesh],
        material_paths: vec![String::new()],
        vertices,
        indices,
        ..Mesh::default()
    }
}

#[test]
fn a_mesh_larger_than_all_room_for_meshes_arrives_whole_and_leaves_the_others_alone() {
    const SMALL: &str = "engine://test/small_square";
    const LARGE: &str = "engine://test/large_square";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    // The room for vertices starts at 262,144 of them.
    let _in_use = [
        assets.add_made(SMALL, square(2)),
        assets.add_made(LARGE, square(520)),
    ];
    let mut draw_squares = |squares: &[(&str, WorldPosition)]| {
        let mut scene = empty_scene();
        let objects = squares.iter().zip(1..).map(|((mesh, position), id)| {
            let placement = Placement {
                position: *position,
                ..Placement::default()
            };
            SceneObject {
                ..SceneObject::new(id, ObjectShape::Cooked(StringId::new(mesh)), placement)
            }
        });
        scene.objects = objects.collect();
        draw(&mut renderer, &assets, &scene)
    };
    let empty = draw_squares(&[]);
    let small = draw_squares(&[(SMALL, IN_VIEW)]);
    assert!(mean_difference(&empty, &small) > 0.001);
    let both = draw_squares(&[(SMALL, IN_VIEW), (LARGE, BEHIND)]);
    assert!(mean_difference(&both, &small) < 0.0001);
    let large = draw_squares(&[(LARGE, IN_VIEW)]);
    assert!(mean_difference(&large, &small) < 0.002);
}

#[test]
fn a_drawn_frame_frees_the_meshes_that_its_scene_calls_gone() {
    const NEAR: &str = "engine://test/near_square";
    const PASSED: &str = "engine://test/passed_square";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let _in_use = [NEAR, PASSED].map(|mesh| assets.add_made(mesh, square(2)));
    let mut scene = empty_scene();
    scene.coming_meshes = [NEAR, PASSED].map(StringId::new).into();
    draw(&mut renderer, &assets, &scene);
    let before = renderer.asset_counts().meshes;

    scene.coming_meshes = [StringId::new(NEAR)].into();
    scene.gone_meshes = vec![StringId::new(PASSED)];
    draw(&mut renderer, &assets, &scene);
    assert_eq!(renderer.asset_counts().meshes, before - 1);
}

#[test]
fn rays_are_ready_for_a_mesh_before_it_is_in_the_picture_and_large_ones_take_turns() {
    // Too large to be made ready in one frame.
    const MESHES: [&str; 2] = [
        "engine://test/ahead_square_1",
        "engine://test/ahead_square_2",
    ];
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let _in_use = MESHES.map(|mesh| assets.add_made(mesh, square(130)));
    let mut scene = empty_scene();
    scene.post_process.ray_traced_shadows = true;
    scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
    scene.objects = vec![object(1, BuiltinMesh::Box, IN_VIEW)];
    let mut count_built = |scene: &RenderScene| {
        renderer.draw(scene, &assets, (320, 240)).unwrap();
        renderer.frame_counts().built_ray_meshes
    };
    assert_eq!(count_built(&scene), 1);
    scene.coming_meshes = MESHES.map(StringId::new).into();
    let built: Vec<_> = (0..8).map(|_| count_built(&scene)).collect();
    assert_eq!(built.iter().sum::<u32>(), 2, "{built:?}");
    assert!(built.iter().all(|&count| count <= 1), "{built:?}");

    let shape = ObjectShape::Cooked(StringId::new(MESHES[0]));
    let placement = Placement {
        position: IN_VIEW,
        ..Placement::default()
    };
    scene.objects.push(SceneObject::new(2, shape, placement));
    assert_eq!(count_built(&scene), 0);
    assert_no_complaints();
}

#[test]
fn a_texture_that_finds_no_room_is_reported_once_and_comes_when_others_go() {
    // More than the 4096 places of the table.
    const MANY: u32 = 4200;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut in_use = Vec::new();
    let mut black_box = |number, position| {
        let texture = format!("engine://test/many_textures/{number}.png");
        let key = format!("engine://test/many_materials/{number}");
        let pixels = vec![vec![0, 0, 0, 255]];
        let mut textures = TexturePaths::default();
        textures[TextureSlot::Albedo] = Some(texture.clone());
        let material = Material {
            textures,
            ..Material::default()
        };
        in_use.push((
            assets.add_made(&texture, made_texture(1, 1, pixels)),
            assets.add_made(&key, material),
        ));
        let placement = Placement {
            position,
            ..Placement::default()
        };
        object_of(&key, BuiltinMesh::Box, placement)
    };
    let mut scene = empty_scene();
    scene.objects = (1..MANY).map(|number| black_box(number, BEHIND)).collect();
    scene.objects.push(black_box(MANY, IN_VIEW));
    let luma_of_last = |picture: &Picture| mean_luma(picture, 150..170, 110..130);
    let without_texture = luma_of_last(&draw(&mut renderer, &assets, &scene));
    assert_eq!(logged_with("textures at a time").len(), 1);

    scene.objects.drain(..MANY as usize - 1);
    renderer.mark_assets_unused();
    draw(&mut renderer, &assets, &scene);
    assert!(renderer.free_unused_assets(&[]) > 0);
    let with_texture = luma_of_last(&draw(&mut renderer, &assets, &scene));
    assert!(
        with_texture < without_texture * 0.5,
        "{with_texture} of {without_texture}"
    );
}

#[test]
fn two_names_of_one_texture_file_take_one_place_on_the_gpu() {
    const FILE: &str = "cooked/black.passet";
    const MANIFEST: &str = "cooked/asset_manifest.json";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let black = made_texture(1, 1, vec![vec![0, 0, 0, 255]]);
    let chunks = [
        Chunk::new(chunk::TEXTURE_HEADER, bytes_of(&black.header)),
        Chunk {
            param1: 1 | 1 << 16,
            ..Chunk::new(chunk::TEXTURE_MIP, &black.mips[0].pixels)
        },
    ];
    let cooked = serialize_container(AssetKind::Texture, Uuid::from_name("black"), &chunks);
    let folder = tempfile::tempdir().unwrap();
    std::fs::create_dir(folder.path().join("cooked")).unwrap();
    std::fs::write(folder.path().join(FILE), cooked.unwrap().bytes).unwrap();
    let names = ["game://test/first.png", "game://test/second.png"];
    let manifest = json_object! {
        "schema_version": MANIFEST_SCHEMA_VERSION,
        "assets": json_object! { "game://test/first.png": FILE, "game://test/second.png": FILE },
    };
    std::fs::write(folder.path().join(MANIFEST), manifest.to_compact_text()).unwrap();
    let mut files = FileSystem::default();
    files.mount_folder("game", folder.path(), 0, Access::ReadOnly);
    let assets = AssetManager::new(Arc::new(files));
    assets
        .load_manifest("game://cooked/asset_manifest.json")
        .unwrap();

    let mut in_use = Vec::new();
    let boxes = names.map(|name| {
        let mut textures = TexturePaths::default();
        textures[TextureSlot::Albedo] = Some(name.to_owned());
        let material = Material {
            textures,
            ..Material::default()
        };
        let key = format!("{name}/material");
        in_use.push(assets.add_made(&key, material));
        let placement = Placement {
            position: IN_VIEW,
            ..Placement::default()
        };
        object_of(&key, BuiltinMesh::Box, placement)
    });
    let uploads_before = renderer.asset_counts().uploads;
    let mut scene = empty_scene();
    scene.objects = boxes.into();
    draw(&mut renderer, &assets, &scene);
    assert_eq!(renderer.asset_counts().uploads - uploads_before, 1);

    // The texture stays when only one of its names goes.
    scene.objects.remove(0);
    renderer.mark_assets_unused();
    let before = draw(&mut renderer, &assets, &scene);
    renderer.free_unused_assets(&[]);
    let after = draw(&mut renderer, &assets, &scene);
    assert!(mean_luma(&after, 150..170, 110..130) < 0.2);
    assert!(mean_difference(&before, &after) < 0.001);
}
