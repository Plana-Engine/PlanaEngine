//! Scenes that need more room on the graphics card than any scene before.

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{
    LodSlice, MeshHeader, OctahedralNormal, StaticVertex, SubmeshRecord, TextureSlot,
};
use plana_asset::material::{Material, TexturePaths};
use plana_asset::mesh::Mesh;
use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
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
