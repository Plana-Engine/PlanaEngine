use std::fs;

use plana_asset::format::{MAX_SKELETON_JOINTS, MaterialRecord, vertex_flag};
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_asset::skeleton::Skeleton;
use plana_asset::texture::Texture;
use plana_cooker::glb_writer::GlbWriter;
use plana_core::error::ErrorCode;
use plana_core::json_object;

use crate::{ContentFolder, assert_fails, assert_near, content};

const TRIANGLE: [f32; 9] = [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0];

/// A triangle whose vertices all name the skin's last joint.
fn joint_skin_model(joint_count: u32, is_chain: bool, lists_last_first: bool) -> Vec<u8> {
    let mut glb = GlbWriter::default();
    let positions = glb.add_floats("VEC3", 3, &TRIANGLE);
    let joints = glb.add_joints(&[[(joint_count - 1) as u16, 0, 0, 0]; 3]);
    let weights = glb.add_floats("VEC4", 3, &[1.0, 0.0, 0.0, 0.0].repeat(3));
    let indices = glb.add_indices(&[0, 1, 2]);
    for joint in 0..joint_count {
        let children: Vec<u32> = if is_chain {
            (joint + 1..joint_count).take(1).collect()
        } else if joint == 0 {
            (1..joint_count).collect()
        } else {
            Vec::new()
        };
        let mut node =
            json_object! {"name": format!("Joint{joint}"), "translation": vec![0.0, 0.01, 0.0]};
        if !children.is_empty() {
            node.set("children", children);
        }
        glb.append("nodes", node);
    }
    let body = glb.append("nodes", json_object! {"name": "Body", "mesh": 0, "skin": 0});
    let mut skin_joints: Vec<u32> = (0..joint_count).collect();
    if lists_last_first {
        skin_joints.reverse();
    }
    glb.append("skins", json_object! {"joints": skin_joints});
    let attributes = json_object! {"POSITION": positions, "JOINTS_0": joints, "WEIGHTS_0": weights};
    let primitive = json_object! {"attributes": attributes, "indices": indices};
    glb.append("meshes", json_object! {"primitives": vec![primitive]});
    glb.append("scenes", json_object! {"nodes": vec![0, body]});
    glb.root.set("scene", 0);
    glb.finish()
}

/// MMD models with many physics bones have over 1024 skin joints; a cap there dropped the extra joints and left their
/// vertices bound to the wrong ones.
#[test]
fn a_skin_keeps_more_than_1024_joints() {
    const JOINT_COUNT: u32 = 1200;
    let folder = ContentFolder::new();
    let model = folder.write("big.glb", joint_skin_model(JOINT_COUNT, true, false));
    let summary = folder.cook_model(&model, "engine://big");
    assert_eq!(summary.skeletons, 1);
    let skeleton = folder.load::<Skeleton>("engine://big/skeleton");
    assert_eq!(skeleton.joints.len(), JOINT_COUNT as usize);
    let mesh = folder.load::<Mesh>("engine://big/mesh_0");
    assert_eq!(mesh.skin_vertices.len(), 3);
    for skin in &mesh.skin_vertices {
        assert_eq!(u32::from(skin.joints[0]), JOINT_COUNT - 1);
    }
}

#[test]
fn parents_come_first_when_a_skin_lists_a_child_before_its_parent() {
    let folder = ContentFolder::new();
    let model = folder.write("child_first.glb", joint_skin_model(3, true, true));
    folder.cook_model(&model, "engine://child_first");
    let skeleton = folder.load::<Skeleton>("engine://child_first/skeleton");
    let joints: Vec<_> = skeleton
        .joints
        .iter()
        .map(|joint| (joint.name.as_str(), joint.parent))
        .collect();
    assert_eq!(
        joints,
        [("Joint0", None), ("Joint1", Some(0)), ("Joint2", Some(1))]
    );
    // The vertices name the skin's last joint, which is the root here.
    let mesh = folder.load::<Mesh>("engine://child_first/mesh_0");
    assert_eq!(mesh.skin_vertices[0].joints[0], 0);
}

/// Silently cutting the skeleton at the limit once left an MMD model's jacket bound to the wrong joints.
#[test]
fn a_skeleton_over_the_joint_limit_is_refused() {
    let folder = ContentFolder::new();
    let joint_count = MAX_SKELETON_JOINTS as u32 + 1;
    let model = folder.write("big.glb", joint_skin_model(joint_count, false, false));
    let cooked = folder.try_cook_model(&model, "engine://big");
    let error = assert_fails(cooked, &format!("{joint_count} joints"));
    assert_eq!(error.code, ErrorCode::Unsupported);
}

#[test]
fn a_model_with_a_skeleton_cannot_break() {
    let folder = ContentFolder::new();
    folder.write(
        "big.glb.cook.json",
        r#"{"fracture": {"material": "Stone"}}"#,
    );
    let model = folder.write("big.glb", joint_skin_model(2, true, false));
    let cooked = folder.try_cook_model(&model, "engine://big");
    assert_fails(cooked, "a model with a skeleton cannot break");
}

#[test]
fn ior_specular_and_clearcoat_extensions_reach_the_material() {
    let folder = ContentFolder::new();
    let mut glb = GlbWriter::default();
    let positions = glb.add_floats("VEC3", 3, &TRIANGLE);
    let indices = glb.add_indices(&[0, 1, 2]);
    let primitive = |material: u32| {
        json_object! {
            "attributes": json_object! {"POSITION": positions}, "indices": indices, "material": material
        }
    };
    let primitives = vec![primitive(0), primitive(1)];
    glb.append("meshes", json_object! {"primitives": primitives});
    glb.append("nodes", json_object! {"name": "Floor", "mesh": 0});
    let coat = json_object! {"clearcoatFactor": 0.8, "clearcoatRoughnessFactor": 0.1};
    let specular =
        json_object! {"specularFactor": 0.5, "specularColorFactor": vec![1.0, 0.5, 0.25]};
    let extensions = json_object! {
        "KHR_materials_ior": json_object! {"ior": 1.33},
        "KHR_materials_specular": specular,
        "KHR_materials_clearcoat": coat,
    };
    glb.append(
        "materials",
        json_object! {"name": "WetTile", "extensions": extensions},
    );
    glb.append("materials", json_object! {"name": "Plain"});
    let model = folder.write("coat.glb", glb.finish());
    folder.cook_model(&model, "engine://coat");

    let coated = folder.load::<Material>("engine://coat/mat_0").record;
    assert_eq!(coated.ior, 1.33);
    assert_eq!(coated.specular_factor, 0.5);
    assert_eq!(coated.specular_color, [1.0, 0.5, 0.25]);
    assert_eq!(coated.clearcoat, [0.8, 0.1]);
    let plain = folder.load::<Material>("engine://coat/mat_1").record;
    let defaults = MaterialRecord::default();
    assert_eq!(plain.ior, defaults.ior);
    assert_eq!(plain.specular_factor, defaults.specular_factor);
    assert_eq!(plain.clearcoat, defaults.clearcoat);
}

#[test]
fn textures_with_the_same_texels_are_one_cooked_file_and_the_same_in_every_cook() {
    let folder = ContentFolder::new();
    let leaf = "particles/textures/leaf.png";
    folder.copy(leaf, "first.png");
    folder.copy(leaf, "second.png");
    let model = folder.write(
        "twins.gltf",
        r#"{"asset": {"version": "2.0"},
            "images": [{"uri": "first.png"}, {"uri": "second.png"}], "textures": [{"source": 0}, {"source": 1}],
            "materials": [{"name": "First", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}},
                          {"name": "Second", "pbrMetallicRoughness": {"baseColorTexture": {"index": 1}}}]}"#,
    );
    let cook = || {
        // What was cooked before would be kept.
        let _ = fs::remove_dir_all(folder.cooked());
        let summary = folder.cook_model(&model, "game://twins.gltf");
        assert_eq!(summary.textures, 2);
        let manifest = folder.manifest();
        let file_of = |texture: &str| {
            let asset = &manifest["assets"][texture];
            asset.str_or("cooked_path", "").to_owned()
        };
        let first = file_of("game://twins.gltf/tex_0_albedo");
        assert_eq!(file_of("game://twins.gltf/tex_1_albedo"), first);
        fs::read(folder.path(&first)).unwrap()
    };
    assert_eq!(cook(), cook());
}

#[test]
fn a_model_file_becomes_assets_that_load_and_a_second_cook_changes_nothing() {
    let folder = ContentFolder::new();
    let source = content().join("models/pbr_test_kit/pbr_test_kit.gltf");
    let first = folder.cook_model(&source, "engine://kit");
    assert_eq!((first.meshes, first.materials), (2, 2));
    assert!(first.textures >= 3);
    let manifest = folder.manifest();

    let assets = folder.assets();
    let model = assets.cooked_model("engine://kit").unwrap();
    assert_eq!(model.nodes.len(), 2);
    let mesh = folder.load::<Mesh>("engine://kit/mesh_GoldOrbMesh");
    let has = |flag: u32| mesh.header.vertex_flags & flag != 0;
    assert!(has(vertex_flag::HAS_COLOR0) && has(vertex_flag::HAS_TEXTURE_COORDINATE1));
    assert_eq!(mesh.extra_vertices.len(), mesh.vertices.len());
    assert!(mesh.submeshes[0].lod_count >= 2);
    folder.load::<Material>("engine://kit/mat_0");
    folder.load::<Texture>("engine://kit/tex_0_albedo");

    let second = folder.cook_model(&source, "engine://kit");
    assert!(second.skipped_up_to_date >= 5);
    assert_eq!(folder.manifest(), manifest);
}

#[test]
fn a_mesh_keeps_its_key_when_its_model_is_exported_in_another_order() {
    let folder = ContentFolder::new();
    let cook = |names: &[(&str, f32)]| {
        let mut glb = GlbWriter::default();
        for (name, height_m) in names {
            let corners = [
                0.0, *height_m, 0.0, 1.0, *height_m, 0.0, 0.0, *height_m, 1.0,
            ];
            let attributes = json_object! {"POSITION": glb.add_floats("VEC3", 3, &corners)};
            let primitives = vec![json_object! {"attributes": attributes}];
            let mesh = json_object! {"name": *name, "primitives": primitives};
            glb.append("meshes", mesh);
        }
        folder.cook_model(&folder.write("parts.glb", glb.finish()), "engine://parts");
    };
    let height_of = |part: &str| {
        let mesh = folder.load::<Mesh>(&format!("engine://parts/mesh_{part}"));
        mesh.vertices[0].position[1]
    };
    let parts = [("Lid", 1.0), ("left leg.001", 2.0), ("Lid", 3.0), ("", 4.0)];
    cook(&parts);
    assert_eq!(
        ["Lid", "left_leg_001", "Lid_1", "3"].map(height_of),
        [1.0, 2.0, 3.0, 4.0]
    );
    cook(&[parts[1], parts[0]]);
    assert_eq!(["Lid", "left_leg_001"].map(height_of), [1.0, 2.0]);
}

#[test]
fn the_cook_measures_where_each_vertex_lies_on_its_iris() {
    const KEY: &str = "engine://models/eyes";
    const MIDDLE_X_M: f32 = 0.04;
    let mut positions = Vec::new();
    for middle_x_m in [-MIDDLE_X_M, MIDDLE_X_M] {
        for [x, y] in [[-1.0, -1.0], [1.0, -1.0], [1.0, 1.0], [-1.0, 1.0]] {
            positions.extend([middle_x_m + x * 0.01, 1.4 + y * 0.02, 0.0]);
        }
    }
    let mut glb = GlbWriter::default();
    let attributes = json_object! {"POSITION": glb.add_floats("VEC3", 8, &positions)};
    let indices = glb.add_indices(&[0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7]);
    let primitive = json_object! {"attributes": attributes, "indices": indices, "material": 0};
    glb.append("meshes", json_object! {"primitives": vec![primitive]});
    glb.append("materials", json_object! {"name": "Iris"});
    glb.append("nodes", json_object! {"name": "Eyes", "mesh": 0});
    glb.append("scenes", json_object! {"nodes": vec![0]});
    glb.root.set("scene", 0);

    let folder = ContentFolder::new();
    folder.write(
        "eyes.glb.cook.json",
        r#"{"materials": [{"match": "Iris", "shading_model": "Toon", "role": "Eye", "eye_parallax": true}]}"#,
    );
    folder.cook_model(&folder.write("eyes.glb", glb.finish()), KEY);
    let mesh = folder.load::<Mesh>(&format!("{KEY}/mesh_0"));
    assert_eq!(mesh.vertices.len(), 8);
    assert_eq!(mesh.extra_vertices.len(), 8);
    for (vertex, extra) in mesh.vertices.iter().zip(&mesh.extra_vertices) {
        let [x, y, _] = vertex.position;
        assert_near(extra.uv1[0], (x - MIDDLE_X_M.copysign(x)) / 0.01, 1e-3);
        assert_near(extra.uv1[1], (y - 1.4) / 0.02, 1e-3);
    }
}
