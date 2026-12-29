use plana_asset::format::{AlphaMode, PartRole, ShadingModel, TextureSlot, toon_flag, vertex_flag};
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_cooker::gltf_materials::infer_part_role;
use plana_cooker::mesh::{RawMesh, RawVertex, compute_smoothed_outline_normals};
use plana_core::math::Vec3;

use crate::{ContentFolder, assert_near, content};

#[test]
fn the_name_of_a_material_tells_which_part_of_a_character_it_is() {
    for (name, role) in [
        ("F00_000_00_Face_00_SKIN", PartRole::Face),
        ("F00_000_00_Body_00_SKIN", PartRole::Skin),
        ("F00_000_00_FaceMouth_00_FACE", PartRole::Skin),
        ("F00_000_00_FaceBrow_00_FACE", PartRole::Brow),
        ("F00_000_00_FaceEyelash_00_FACE", PartRole::Brow),
        ("F00_000_00_EyeIris_00_EYE", PartRole::Eye),
        ("F00_000_00_EyeHighlight_00_EYE", PartRole::Eye),
        ("F00_000_Hair_00_HAIR_03", PartRole::Hair),
        ("F00_006_01_Tops_01_CLOTH", PartRole::Cloth),
        ("belt_buckle_metal", PartRole::Metal),
        ("eyebrow012", PartRole::Brow),
        ("Concrete", PartRole::None),
        ("Surface", PartRole::None),
        ("Chair", PartRole::None),
        ("Headlight", PartRole::None),
        ("Bodywork_Red", PartRole::None),
        ("Countertops", PartRole::None),
        ("brown_planks_09", PartRole::None),
        ("signal_flashlight", PartRole::None),
    ] {
        assert_eq!(infer_part_role(name), role, "{name}");
    }
}

#[test]
fn outlines_of_two_faces_that_meet_at_an_edge_go_the_same_way_there() {
    let top = [[0., 0., 0.], [1., 0., 0.], [1., 0., 1.], [0., 0., 1.]];
    let front = [[0., 0., 1.], [1., 0., 1.], [1., -1., 1.], [0., -1., 1.]];
    let faces = [(top, Vec3::Y), (front, Vec3::Z)];
    let vertices = faces.into_iter().flat_map(|(corners, normal)| {
        corners.map(|position| RawVertex {
            position,
            normal: normal.to_array(),
            ..RawVertex::default()
        })
    });
    let mut mesh = RawMesh {
        vertices: vertices.collect(),
        indices: vec![0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6],
        ..RawMesh::default()
    };
    compute_smoothed_outline_normals(&mut mesh);

    let expected = vertex_flag::HAS_EXTRA_STREAM | vertex_flag::HAS_OUTLINE_NORMAL;
    assert_eq!(mesh.vertex_flags & expected, expected);
    let extra = &mesh.extra_vertices;
    let outline = |index: usize| extra[index].outline_normal.direction();
    let between = Vec3::new(0.0, 1.0, 1.0).normalize();
    for index in 2..6 {
        assert!(outline(index).dot(between) > 0.999, "{index}");
    }
    assert!(outline(0).y > 0.999);
    assert_eq!(mesh.vertices[2].normal, Vec3::Y.to_array());
}

#[test]
fn a_cooked_toon_model_has_the_parts_and_pictures_that_its_look_needs() {
    const KIT: &str = "engine://models/toon_test_kit/toon_test_kit.gltf";
    let folder = ContentFolder::new();
    folder.cook_model(
        &content().join("models/toon_test_kit/toon_test_kit.gltf"),
        KIT,
    );
    let roles = [
        PartRole::Face,
        PartRole::Skin,
        PartRole::Hair,
        PartRole::Eye,
        PartRole::Brow,
        PartRole::Cloth,
        PartRole::Metal,
    ];
    let materials = [0, 1, 2, 3, 4, 5, 6].map(|index| {
        let material = folder.load::<Material>(&format!("{KIT}/mat_{index}"));
        assert_eq!(material.record.shading_model, ShadingModel::Toon);
        material
    });
    assert_eq!(
        materials
            .each_ref()
            .map(|material| material.record.part_role),
        roles
    );
    let [face, _, _, eye, brow, cloth, metal] = &materials;
    let has_flag = |material: &Material, flag| material.record.toon_flags & flag != 0;
    let has_texture = |material: &Material, slot| material.textures[slot].is_some();
    assert!(has_flag(face, toon_flag::FACE_FEATURE_MAP));
    assert!(has_texture(face, TextureSlot::FaceSdf));
    assert!(has_flag(eye, toon_flag::EYE_PARALLAX));
    assert_eq!(brow.record.alpha_mode, AlphaMode::Blend);
    assert!(has_flag(cloth, toon_flag::FABRIC_SHEEN));
    assert!(has_texture(cloth, TextureSlot::Ramp));
    assert!(has_texture(cloth, TextureSlot::ToonControl));
    assert_near(cloth.record.outline_color[3], 1.0, 1e-6);
    assert!(has_texture(metal, TextureSlot::MatCap));
    assert_near(metal.record.toon_params[0], 0.6, 1e-6);

    let hair = folder.load::<Mesh>(&format!("{KIT}/mesh_Hair"));
    let expected = vertex_flag::HAS_OUTLINE_NORMAL | vertex_flag::HAS_COLOR0;
    assert_eq!(hair.header.vertex_flags & expected, expected);
    assert_eq!(hair.extra_vertices.len(), hair.vertices.len());
}

#[test]
fn a_white_shade_over_the_picture_of_the_lit_side_leaves_the_shade_to_the_ramp() {
    let folder = ContentFolder::new();
    folder.copy("particles/textures/leaf.png", "lit.png");
    folder.copy("models/toon_test_kit/ramp_cloth.png", "shade.png");
    let material = |color: &str, picture: u32| {
        format!(
            r#"{{"pbrMetallicRoughness": {{"baseColorTexture": {{"index": 0}}}},
                "extensions": {{"VRMC_materials_mtoon": {{
                    "shadeColorFactor": {color}, "shadeMultiplyTexture": {{"index": {picture}}}}}}}}}"#
        )
    };
    let materials = [
        material("[1, 1, 1]", 0),
        material("[1, 0.8, 0.8]", 0),
        material("[1, 1, 1]", 1),
    ]
    .join(",");
    let model = folder.write(
        "shades.gltf",
        format!(
            r#"{{"asset": {{"version": "2.0"}}, "materials": [{materials}],
                "images": [{{"uri": "lit.png"}}, {{"uri": "shade.png"}}],
                "textures": [{{"source": 0}}, {{"source": 1}}]}}"#
        ),
    );
    folder.cook_model(&model, "game://shades");
    let has_shade_color = [0, 1, 2].map(|index| {
        let material = folder.load::<Material>(&format!("game://shades/mat_{index}"));
        material.record.toon_flags & toon_flag::HAS_SHADE_COLOR != 0
    });
    assert_eq!(has_shade_color, [false, true, true]);
}
