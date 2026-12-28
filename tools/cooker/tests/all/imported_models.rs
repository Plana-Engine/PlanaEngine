//! Models as Blender, three.js, Character Creator and MMD tools export them.

use plana_asset::animation::AnimationClip;
use plana_asset::humanoid::ExpressionPreset;
use plana_asset::mesh::Mesh;
use plana_asset::skeleton::Skeleton;
use plana_cooker::glb_writer::GlbWriter;
use plana_cooker::vmd::{VmdCookOptions, bake_vmd_motion};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;

use crate::fbx::CHARACTER;
use crate::{ContentFolder, assert_near};

const KEY: &str = "engine://models/imported";
const TRIANGLE: [f32; 9] = [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0];

/// A triangle whose vertices follow joint 0 of their skin.
fn skinned_primitive(glb: &mut GlbWriter, corners: &[f32; 9]) -> Json {
    let attributes = json_object! {
        "POSITION": glb.add_floats("VEC3", 3, corners),
        "JOINTS_0": glb.add_joints(&[[0; 4]; 3]),
        "WEIGHTS_0": glb.add_floats("VEC4", 3, &[1.0, 0.0, 0.0, 0.0].repeat(3)),
    };
    json_object! {"attributes": attributes}
}

fn finish(mut glb: GlbWriter, nodes: Vec<Json>, roots: Vec<u32>) -> Vec<u8> {
    for node in nodes {
        glb.append("nodes", node);
    }
    glb.append("scenes", json_object! {"nodes": roots});
    glb.root.set("scene", 0);
    glb.finish()
}

/// Blender: a hat with its parent set to the bone Head instead of a skin.
#[test]
fn a_mesh_on_a_bone_follows_it() {
    let mut glb = GlbWriter::default();
    let body = skinned_primitive(&mut glb, &TRIANGLE);
    glb.append(
        "meshes",
        json_object! {"name": "Body", "primitives": vec![body]},
    );
    let hat = json_object! {"POSITION": glb.add_floats("VEC3", 3, &TRIANGLE)};
    let hat = json_object! {"attributes": hat};
    glb.append(
        "meshes",
        json_object! {"name": "Hat", "primitives": vec![hat]},
    );
    glb.append("skins", json_object! {"joints": vec![0]});
    let nodes = vec![
        json_object! {"name": "Head", "translation": vec![0.0, 1.5, 0.0], "children": vec![1]},
        json_object! {"name": "Hat", "mesh": 1, "translation": vec![0.0, 0.2, 0.0]},
        json_object! {"name": "Body", "mesh": 0, "skin": 0},
    ];
    let folder = ContentFolder::new();
    let model = folder.write("hero.glb", finish(glb, nodes, vec![0, 2]));
    let summary = folder.cook_model(&model, KEY);
    assert_eq!((summary.meshes, summary.skeletons), (2, 1));
    let body = folder.load::<Mesh>(&format!("{KEY}/mesh_Body"));
    assert_eq!(body.skin_vertices.len(), 3);

    let hat = folder.load::<Mesh>(&format!("{KEY}/mesh_Hat"));
    assert_eq!(hat.vertices.len(), 3);
    assert_eq!(hat.skin_vertices.len(), 3, "the hat follows no bone");
    let skeleton = folder.load::<Skeleton>(&format!("{KEY}/skeleton"));
    let head = skeleton.find_joint("Head").unwrap() as usize;
    let to_rest = skeleton.bind_model_matrices()[head] * skeleton.joints[head].inverse_bind_matrix;
    let heights = hat
        .vertices
        .iter()
        .map(|vertex| to_rest.transform_point3(vertex.position.into()).y);
    assert_near(heights.fold(f32::MAX, f32::min), 1.7, 1e-4);
}

/// three.js and others write "matrix"; both are exact transforms that a glTF node may have.
#[test]
fn a_node_matrix_may_mirror_or_make_half_a_turn() {
    #[rustfmt::skip]
    let cases: [([f32; 16], [Vec3; 3]); 2] = [
        // A mirror in X. The turn to the engine's forward leaves it as it is.
        (
            [-1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0],
            [Vec3::NEG_X, Vec3::Y, Vec3::Z],
        ),
        // Half a turn about (1, -1, 0), which the turn to the engine's forward makes one about (1, 1, 0).
        (
            [0.0, -1.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 1.0],
            [Vec3::Y, Vec3::X, Vec3::NEG_Z],
        ),
    ];
    let mut wrong = Vec::new();
    for (matrix, expected) in cases {
        let mut glb = GlbWriter::default();
        let attributes = json_object! {"POSITION": glb.add_floats("VEC3", 3, &TRIANGLE)};
        let primitive = json_object! {"attributes": attributes};
        glb.append("meshes", json_object! {"primitives": vec![primitive]});
        let nodes = vec![json_object! {"name": "Part", "mesh": 0, "matrix": matrix.to_vec()}];
        let folder = ContentFolder::new();
        let model = folder.write("part.glb", finish(glb, nodes, vec![0]));
        folder.cook_model(&model, KEY);
        let model = folder.assets().cooked_model(KEY).unwrap();
        assert_eq!(model.nodes.len(), 1);
        let placed = model.nodes[0].local_to_model;
        let axes = [Vec3::X, Vec3::Y, Vec3::Z].map(|axis| placed.transform_vector3(axis));
        if axes
            .iter()
            .zip(expected)
            .any(|(axis, right)| (*axis - right).length() > 1e-3)
        {
            wrong.push((axes, expected));
        }
    }
    assert!(wrong.is_empty(), "axes and what they should be: {wrong:?}");
}

/// Blender: a part mirrored with Scale X = -1 and parented to a bone.
#[test]
fn a_mirrored_fbx_part_on_a_bone_faces_outward() {
    const OBJECTS: &str = r#"Objects: {
    Model: 30, "Model::Pad", "Mesh" {
        Properties70: {
            P: "Lcl Scaling", "Lcl Scaling", "", "A", -1,1,1
        }
    }
    Geometry: 31, "Geometry::Pad", "Mesh" {
        Vertices: *9 {
            a: 10,0,0,20,0,0,10,0,30
        }
        PolygonVertexIndex: *3 {
            a: 0,1,-3
        }
    }
"#;
    const FIRST_LINK: &str = "    C: \"OO\", 1, 0\n";
    let file = CHARACTER.replace("\r\n", "\n");
    let file = file.replacen("Objects: {\n", OBJECTS, 1);
    let links = format!("{FIRST_LINK}    C: \"OO\", 30, 1\n    C: \"OO\", 31, 30\n");
    let file = file.replacen(FIRST_LINK, &links, 1);
    assert!(file.contains("Geometry::Pad") && file.contains("31, 30"));

    let folder = ContentFolder::new();
    folder.copy("particles/textures/leaf.png", "textures/cloth.png");
    let summary = folder.cook_model(&folder.write("pad.fbx", file), KEY);
    assert_eq!(summary.meshes, 2);
    let outward = |mesh: &str| {
        let mesh = folder.load::<Mesh>(&format!("{KEY}/{mesh}"));
        let submesh = &mesh.submeshes[0];
        let corners = [0, 1, 2].map(|corner| {
            let index = mesh.indices[submesh.lods[0].first_index as usize + corner];
            &mesh.vertices[(submesh.base_vertex + index) as usize]
        });
        let [a, b, c] = corners.map(|corner| Vec3::from(corner.position));
        let front = (b - a).cross(c - a).normalize();
        front.dot(corners[0].normal.direction())
    };
    assert!(outward("mesh_Body") > 0.99);
    assert!(outward("mesh_Pad") > 0.99, "the triangles show their backs");
}

/// A clip imported into Blender from an FBX and exported again is called Armature|Armature|Idle|BaseLayer.
#[test]
fn an_fbx_clip_from_blender_keeps_its_name() {
    let file = CHARACTER.replace(
        "AnimStack::mixamo.com",
        "AnimStack::Armature|Armature|Idle|BaseLayer",
    );
    assert_ne!(file, CHARACTER);
    let folder = ContentFolder::new();
    folder.copy("particles/textures/leaf.png", "textures/cloth.png");
    let summary = folder.cook_model(&folder.write("hero.fbx", file), KEY);
    assert_eq!(summary.animations, 1);
    let key = &summary.model.animations[0];
    assert!(key.contains("Idle"), "the clip Idle is called {key}");
}

/// The clips of a model whose author names them in Korean, in the order of the export.
fn cook_clips(folder: &ContentFolder, names: &[&str]) -> Vec<(String, String)> {
    let mut glb = GlbWriter::default();
    let body = skinned_primitive(&mut glb, &TRIANGLE);
    glb.append(
        "meshes",
        json_object! {"name": "Body", "primitives": vec![body]},
    );
    glb.append("skins", json_object! {"joints": vec![0]});
    for name in names {
        let input = glb.add_floats("SCALAR", 2, &[0.0, 1.0]);
        let output = glb.add_floats("VEC3", 2, &[0.0, 0.0, 0.0, 0.0, 1.0, 0.0]);
        let target = json_object! {"node": 0, "path": "translation"};
        glb.append(
            "animations",
            json_object! {
                "name": *name,
                "channels": vec![json_object! {"sampler": 0, "target": target}],
                "samplers": vec![json_object! {"input": input, "output": output}],
            },
        );
    }
    let nodes = vec![
        json_object! {"name": "Hips"},
        json_object! {"name": "Body", "mesh": 0, "skin": 0},
    ];
    let model = folder.write("hero.glb", finish(glb, nodes, vec![0, 1]));
    let summary = folder.cook_model(&model, KEY);
    assert_eq!(summary.animations as usize, names.len());
    let keys = summary.model.animations.into_iter();
    keys.map(|key| {
        let name = folder.load::<AnimationClip>(&key).clip_name.clone();
        (key, name)
    })
    .collect()
}

#[test]
fn a_korean_clip_name_keeps_its_key_after_an_export() {
    let folder = ContentFolder::new();
    let before = cook_clips(&folder, &["걷기", "달리기"]);
    let (run_key, _) = before.iter().find(|(_, name)| name == "달리기").unwrap();
    // An idle clip was added, and Blender exports in the order of the names.
    cook_clips(&folder, &["걷기", "기본", "달리기"]);
    let now = folder.load::<AnimationClip>(run_key);
    assert_eq!(now.clip_name, "달리기", "what {run_key} stands for");
}

/// Character Creator 3 has a morph for both eyes beside one for each.
#[test]
fn a_blink_closes_the_eyes_once() {
    const MORPHS: [&str; 3] = ["Eye_Blink", "Eye_Blink_L", "Eye_Blink_R"];
    let mut glb = GlbWriter::default();
    let mut face = skinned_primitive(&mut glb, &TRIANGLE);
    let target = |glb: &mut GlbWriter, left: f32, right: f32| {
        let moves = [0.0, left, 0.0, 0.0, right, 0.0, 0.0, 0.0, 0.0];
        json_object! {"POSITION": glb.add_floats("VEC3", 3, &moves)}
    };
    let targets = vec![
        target(&mut glb, -0.01, -0.01),
        target(&mut glb, -0.01, 0.0),
        target(&mut glb, 0.0, -0.01),
    ];
    face.set("targets", targets);
    let extras = json_object! {"targetNames": MORPHS.map(str::to_owned).to_vec()};
    glb.append(
        "meshes",
        json_object! {"name": "Face", "primitives": vec![face], "extras": extras},
    );
    glb.append("skins", json_object! {"joints": vec![0]});
    let nodes = vec![
        json_object! {"name": "Head"},
        json_object! {"name": "Face", "mesh": 0, "skin": 0},
    ];
    let folder = ContentFolder::new();
    folder.cook_model(&folder.write("cc.glb", finish(glb, nodes, vec![0, 1])), KEY);
    let avatar = folder
        .assets()
        .find_or_load_avatar(&format!("{KEY}/avatar"));
    let avatar = avatar.unwrap();
    let blink = avatar.expression(ExpressionPreset::Blink).unwrap();
    let weight_of = |morph: &str| {
        let binds = blink.morph_binds.iter();
        let binds = binds.filter(|bind| bind.morph_name == morph);
        binds.map(|bind| bind.weight_scale).sum::<f32>()
    };
    let [both, left, right] = MORPHS.map(weight_of);
    assert_near(both + left, 1.0, 1e-5);
    assert_near(both + right, 1.0, 1e-5);
}

/// Blender's "bake action" writes a camera key at every frame.
#[test]
fn a_vmd_camera_baked_to_every_frame_is_one_shot() {
    const FRAMES: u32 = 61;
    let mut vmd = b"Vocaloid Motion Data 0002".to_vec();
    vmd.resize(50, 0);
    vmd.extend(0_u32.to_le_bytes()); // bones
    vmd.extend(0_u32.to_le_bytes()); // morphs
    vmd.extend(FRAMES.to_le_bytes());
    for frame in 0..FRAMES {
        vmd.extend(frame.to_le_bytes());
        // Distance, target and turn: a slow pan of 1 cm per second.
        let x = frame as f32 / 30.0 * 0.125;
        for value in [-45.0, x, 10.0, 0.0, 0.0, 0.0, 0.0] {
            vmd.extend(f32::to_le_bytes(value));
        }
        vmd.extend([20, 107, 20, 107].repeat(6));
        vmd.extend(30_u32.to_le_bytes());
        vmd.push(0);
    }
    let model = br#"{"nodes": [], "extras": {"mmd": {"bones": [], "morphs": []}}}"#;
    let options = VmdCookOptions::default();
    let (clip, stats) = bake_vmd_motion(&vmd, model, "engine://models/none", &options).unwrap();
    assert_eq!(stats.camera_keys, FRAMES);
    assert_near(clip.duration_sec, 2.0, 1e-6);
    assert_eq!(clip.cut_times.len(), 0, "cuts in one steady shot");
}

/// One eye mesh for both eyes of a head, one of them mirrored, and a loose lamp beside the character.
#[test]
fn a_mesh_that_several_nodes_use_stands_at_each_of_them() {
    let mut glb = GlbWriter::default();
    let body = skinned_primitive(&mut glb, &TRIANGLE);
    let eye = json_object! {"attributes": json_object! {
        "POSITION": glb.add_floats("VEC3", 3, &TRIANGLE),
        "NORMAL": glb.add_floats("VEC3", 3, &[0.0, 0.0, 1.0].repeat(3)),
    }};
    for (name, primitive) in [("Body", body), ("Eye", eye)] {
        glb.append(
            "meshes",
            json_object! {"name": name, "primitives": vec![primitive]},
        );
    }
    glb.append("skins", json_object! {"joints": vec![0]});
    let nodes = vec![
        json_object! {"name": "Head", "children": vec![1, 2]},
        json_object! {"name": "LeftEye", "mesh": 1, "translation": vec![3.0, 0.0, 0.0]},
        json_object! {"name": "RightEye", "mesh": 1, "translation": vec![-3.0, 0.0, 0.0],
        "scale": vec![-1.0, 1.0, 1.0]},
        json_object! {"name": "Body", "mesh": 0, "skin": 0},
        json_object! {"name": "Lamp", "mesh": 1, "translation": vec![0.0, 9.0, 0.0]},
    ];
    let folder = ContentFolder::new();
    let model = folder.write("hero.glb", finish(glb, nodes, vec![0, 3, 4]));
    folder.cook_model(&model, KEY);
    let skeleton = folder.load::<Skeleton>(&format!("{KEY}/skeleton"));
    let globals = skeleton.bind_model_matrices();
    // The turn to the engine's forward negates X.
    for (name, middle_x) in [("LeftEye", -3.0), ("RightEye", 3.0)] {
        let mesh = folder.load::<Mesh>(&format!("{KEY}/mesh_{name}"));
        let joint = usize::from(mesh.skin_vertices[0].joints[0]);
        assert_eq!(skeleton.joints[joint].name, "Head");
        let to_rest = globals[joint] * skeleton.joints[joint].inverse_bind_matrix;
        let corners = [0, 1, 2].map(|at| {
            let vertex = &mesh.vertices[mesh.indices[at] as usize];
            to_rest.transform_point3(vertex.position.into())
        });
        assert!(
            corners
                .iter()
                .any(|corner| (corner.x - middle_x).abs() < 1e-4)
        );
        let front = (corners[1] - corners[0]).cross(corners[2] - corners[0]);
        assert!(front.z < 0.0, "{name} shows its back");
        assert!(mesh.vertices[0].normal.direction().z < -0.99);
    }
    let model = folder.assets().cooked_model(KEY).unwrap();
    let lamp = model.nodes.iter().find(|node| node.name == "Lamp").unwrap();
    assert_near(lamp.local_to_model.w_axis.y, 9.0, 1e-5);
    let lamp = folder.load::<Mesh>(lamp.mesh_path.as_deref().unwrap());
    assert_eq!(lamp.skin_vertices.len(), 0);
}
