use std::collections::{BTreeMap, BTreeSet};

use plana_asset::animation::AnimationClip;
use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{
    AlphaMode, PartRole, ShadingModel, TargetProperty, TextureSlot, channel_flag, toon_flag,
    vertex_flag,
};
use plana_asset::humanoid::{Avatar, BoneId, ExpressionPreset};
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_asset::skeleton::{Joint, Skeleton};
use plana_cooker::glb_writer::GlbWriter;
use plana_cooker::sidecar::BoneOverride;
use plana_cooker::vrm::{
    AvatarInput, CookedGltfMesh, VrmMetadata, build_avatar, extract_vrm_metadata,
};
use plana_core::NamedEnum;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat4, Vec3};

use crate::{ContentFolder, assert_fails, assert_near, content};

const VROID: &str = "engine://models/vroid_sample_a/vroid_sample_a.vrm";
const HUMAN: &str = "engine://models/mpfb2_human/mpfb2_human.glb";
const MANNEQUIN: &str = "engine://models/ual_mannequin/ual_mannequin.glb";

/// Cooks a model of the engine's content.
fn cook_engine_model(key: &str) -> (ContentFolder, AssetManager) {
    let folder = ContentFolder::new();
    let file = content().join(key.strip_prefix("engine://").unwrap());
    folder.cook_model(&file, key);
    let assets = folder.assets();
    (folder, assets)
}

#[test]
#[expect(clippy::too_many_lines)]
fn a_vrm_model_has_a_full_avatar_with_sockets_and_expressions() {
    let (folder, assets) = cook_engine_model(VROID);
    let model = assets.cooked_model(VROID).unwrap();
    assert_eq!(model.skeleton_path, Some(format!("{VROID}/skeleton")));
    assert_eq!(model.avatar_path, Some(format!("{VROID}/avatar")));
    assert_ne!(model.nodes.len(), 0);

    let avatar = assets
        .find_or_load_avatar(model.avatar_path.as_deref().unwrap())
        .unwrap();
    assert_eq!(avatar.mapped_bone_count(), 54);
    for thumb in [
        BoneId::LeftThumbMetacarpal,
        BoneId::LeftThumbProximal,
        BoneId::RightThumbMetacarpal,
        BoneId::RightThumbProximal,
    ] {
        assert!(avatar.joint_index(thumb).is_some());
    }
    assert_eq!(avatar.missing_required_bones(), Vec::<&str>::new());
    // A VRM 0.x model already faces the engine's forward (-Z), so the cook leaves it as it is.
    assert!(!avatar.turned_to_engine_forward);
    assert!(avatar.reference_hips_height_m > 0.65);
    assert!(avatar.total_height_m > 1.40);

    let meshes = model
        .nodes
        .iter()
        .filter_map(|node| node.mesh_path.as_ref());
    let paths: BTreeSet<String> = meshes
        .flat_map(|path| folder.load::<Mesh>(path).material_paths.clone())
        .collect();
    let materials: Vec<_> = paths
        .iter()
        .map(|path| folder.load::<Material>(path))
        .collect();
    let is_toon = |material: &Material| material.record.shading_model == ShadingModel::Toon;
    assert!(materials.iter().all(|material| is_toon(material)));
    let count_role = |role| {
        let with_role = materials.iter();
        with_role
            .filter(|material| material.record.part_role == role)
            .count()
    };
    let roles = [
        PartRole::Face,
        PartRole::Hair,
        PartRole::Eye,
        PartRole::Brow,
    ];
    assert_eq!(roles.map(count_role), [1, 4, 4, 3]);
    let has_shade =
        |material: &Material| material.record.toon_flags & toon_flag::HAS_SHADE_COLOR != 0;
    assert!(materials.iter().any(|material| has_shade(material)));
    let shaded: Vec<_> = materials
        .iter()
        .filter(|material| material.textures[TextureSlot::FaceSdf].is_some())
        .collect();
    let [face] = &shaded[..] else {
        panic!("one material has the shade of a face");
    };
    assert_eq!(face.source_name, "F00_000_00_Face_00_SKIN");
    assert_eq!(face.record.part_role, PartRole::Face);

    let skeleton = folder.load::<Skeleton>(model.skeleton_path.as_deref().unwrap());
    let bind_model = skeleton.bind_model_matrices();
    let socket_joint = |name: &str| avatar.socket(name).unwrap().joint_index.unwrap() as usize;
    for name in [
        "RightHandSocket",
        "LeftHandSocket",
        "BackSocket",
        "HeadSocket",
        "PelvisSocket",
    ] {
        assert!(socket_joint(name) < bind_model.len());
    }
    let back = avatar.socket("BackSocket").unwrap();
    let back_m = bind_model[socket_joint("BackSocket")].transform_point3(back.local_offset);
    assert!(back_m.z > 0.10);

    let happy = avatar.expression(ExpressionPreset::Happy).unwrap();
    assert!(happy.morph_binds[0].morph_index.is_some());

    // Its trousers are a wide mesh that the alpha cutout leaves only at the top of the thigh.
    let mut shapes = avatar.body_shapes.iter();
    let thigh = shapes.find(|shape| shape.bone == BoneId::LeftUpperLeg);
    assert!(thigh.unwrap().end_radius_m < 0.05);

    let mut has_moving_morph = false;
    let mut materials = Vec::new();
    for mesh_path in model
        .nodes
        .iter()
        .filter_map(|node| node.mesh_path.as_deref())
    {
        let mesh = folder.load::<Mesh>(mesh_path);
        assert_eq!(mesh.skin_vertices.len(), mesh.vertices.len());
        let moves = |delta: [f32; 3]| Vec3::from(delta).length() > 1e-3;
        has_moving_morph |= mesh.morph_deltas.iter().any(|delta| moves(delta.position));
        for key in &mesh.material_paths {
            materials.push(folder.load::<Material>(key));
        }
    }
    assert!(has_moving_morph);
    let has = |is: fn(&Material) -> bool| materials.iter().any(|material| is(material));
    assert!(has(
        |material| material.record.shading_model == ShadingModel::Toon
    ));
    assert!(has(
        |material| material.record.alpha_mode == AlphaMode::Blend
    ));
}

/// Every bone but the eyes and the jaw, with feet that stand flat.
fn assert_standard_humanoid(avatar: &Avatar) {
    assert_eq!(avatar.missing_required_bones(), Vec::<&str>::new());
    for bone in BoneId::ALL.iter().map(|&(_, bone)| bone) {
        let is_left_out = matches!(bone, BoneId::LeftEye | BoneId::RightEye | BoneId::Jaw);
        assert_eq!(avatar.bone(bone).is_mapped(), !is_left_out, "{bone:?}");
    }
    use BoneId::{LeftFoot, LeftToes, RightFoot, RightToes};
    for foot in [LeftFoot, RightFoot, LeftToes, RightToes] {
        assert!(bind_dot_t_pose(avatar, foot) > 0.99999, "{foot:?}");
    }
}

fn bind_dot_t_pose(avatar: &Avatar, bone: BoneId) -> f32 {
    let mapping = avatar.bone(bone);
    assert!(mapping.is_mapped());
    let dot = mapping
        .bind_model_rotation
        .dot(mapping.t_pose_model_rotation);
    dot.abs()
}

#[test]
fn the_mpfb2_human_has_a_standard_humanoid_whose_rest_pose_is_not_a_t_pose() {
    let (folder, assets) = cook_engine_model(HUMAN);
    let model = assets.cooked_model(HUMAN).unwrap();
    assert_eq!(model.skeleton_path, Some(format!("{HUMAN}/skeleton")));
    assert_eq!(model.avatar_path, Some(format!("{HUMAN}/avatar")));
    assert_eq!(model.nodes.len(), 0);

    let avatar = assets
        .find_or_load_avatar(model.avatar_path.as_deref().unwrap())
        .unwrap();
    assert_standard_humanoid(&avatar);
    assert_eq!(avatar.mapped_bone_count(), 52);
    assert!(avatar.total_height_m > 1.52);
    assert!(bind_dot_t_pose(&avatar, BoneId::LeftUpperArm) < 0.995);
    assert!(bind_dot_t_pose(&avatar, BoneId::LeftIndexProximal) < 0.995);

    let clip = |name: &str| folder.load::<AnimationClip>(&format!("{HUMAN}/anim_{name}"));
    for name in ["WalkFwd", "RunFwd", "Jump"] {
        clip(name);
    }
    let idle = clip("Idle");
    assert_ne!(idle.channel_target_names.len(), 0);
    assert!(idle.source_hips_height_m > 0.80);
    let has_bone = |flags: u8| flags & channel_flag::HAS_HUMANOID_BONE != 0;
    let mut channels = idle.channels.iter();
    assert!(channels.any(|channel| has_bone(channel.channel_flags)
        && usize::from(channel.humanoid_bone) < BoneId::ALL.len()));
}

#[test]
fn the_mannequin_matches_the_standard_humanoid() {
    let (folder, assets) = cook_engine_model(MANNEQUIN);
    let avatar = assets.find_or_load_avatar(&format!("{MANNEQUIN}/avatar"));
    assert_standard_humanoid(&avatar.unwrap());
    let mesh = folder.load::<Mesh>(&format!("{MANNEQUIN}/mesh_Mannequin"));
    assert_eq!(mesh.skin_vertices.len(), mesh.vertices.len());
    assert_eq!(mesh.material_paths.len(), 2);
    let (bottom_m, top_m) = (mesh.header.bounds_min[1], mesh.header.bounds_max[1]);
    assert_near(bottom_m, 0.0, 0.02);
    assert_near(top_m - bottom_m, 1.75, 0.02);
}

/// Name in VRM 0.x, name of the node, parent and place from it. VRM 0.x faces -Z, so the left arm extends along -X.
const VRM0_BONES: [(&str, &str, Option<usize>, [f32; 3]); 17] = [
    ("hips", "J_Bip_C_Hips", None, [0.0, 0.92, 0.0]),
    ("spine", "J_Bip_C_Spine", Some(0), [0.0, 0.12, 0.0]),
    ("chest", "J_Bip_C_Chest", Some(1), [0.0, 0.16, 0.0]),
    ("neck", "J_Bip_C_Neck", Some(2), [0.0, 0.22, 0.0]),
    ("head", "J_Bip_C_Head", Some(3), [0.0, 0.10, -0.02]),
    (
        "leftUpperArm",
        "J_Bip_L_UpperArm",
        Some(2),
        [-0.18, 0.18, 0.0],
    ),
    (
        "leftLowerArm",
        "J_Bip_L_LowerArm",
        Some(5),
        [-0.26, 0.0, 0.0],
    ),
    ("leftHand", "J_Bip_L_Hand", Some(6), [-0.24, 0.0, 0.0]),
    (
        "rightUpperArm",
        "J_Bip_R_UpperArm",
        Some(2),
        [0.18, 0.18, 0.0],
    ),
    (
        "rightLowerArm",
        "J_Bip_R_LowerArm",
        Some(8),
        [0.26, 0.0, 0.0],
    ),
    ("rightHand", "J_Bip_R_Hand", Some(9), [0.24, 0.0, 0.0]),
    (
        "leftUpperLeg",
        "J_Bip_L_UpperLeg",
        Some(0),
        [-0.10, -0.04, 0.0],
    ),
    (
        "leftLowerLeg",
        "J_Bip_L_LowerLeg",
        Some(11),
        [0.0, -0.42, 0.0],
    ),
    ("leftFoot", "J_Bip_L_Foot", Some(12), [0.0, -0.42, -0.04]),
    (
        "rightUpperLeg",
        "J_Bip_R_UpperLeg",
        Some(0),
        [0.10, -0.04, 0.0],
    ),
    (
        "rightLowerLeg",
        "J_Bip_R_LowerLeg",
        Some(14),
        [0.0, -0.42, 0.0],
    ),
    ("rightFoot", "J_Bip_R_Foot", Some(15), [0.0, -0.42, -0.04]),
];

/// A quad skinned to the head, with one sparse morph target and that target's weight curve.
fn vrm0_model() -> Vec<u8> {
    let mut glb = GlbWriter::default();
    let corners = [
        [-0.10, 1.50, -0.12],
        [0.10, 1.50, -0.12],
        [0.10, 1.70, -0.12],
        [-0.10, 1.70, -0.12],
    ];
    let attributes = json_object! {
        "POSITION": glb.add_floats("VEC3", 4, &corners.concat()),
        "NORMAL": glb.add_floats("VEC3", 4, &[0.0, 0.0, -1.0].repeat(4)),
        "COLOR_0": glb.add_floats("VEC4", 4, &[0.0; 16]),
        "JOINTS_0": glb.add_joints(&[[4, 0, 0, 0]; 4]),
        "WEIGHTS_0": glb.add_floats("VEC4", 4, &[1.0, 0.0, 0.0, 0.0].repeat(4)),
    };
    let indices = glb.add_indices(&[0, 1, 2, 0, 2, 3]);
    let moved_corners = glb.add_buffer_view(bytemuck::cast_slice(&[0_u16, 1]));
    let moves = [-0.02_f32, 0.03, -0.01, 0.02, 0.03, -0.01];
    let moves = glb.add_buffer_view(bytemuck::cast_slice(&moves));
    let sparse = json_object! {
        "count": 2,
        "indices": json_object! {"bufferView": moved_corners, "componentType": 5123},
        "values": json_object! {"bufferView": moves},
    };
    let smile = glb.append(
        "accessors",
        json_object! {"componentType": 5126, "count": 4, "type": "VEC3", "sparse": sparse},
    );
    let primitive = json_object! {
        "attributes": attributes, "indices": indices, "material": 0,
        "targets": vec![json_object! {"POSITION": smile}],
    };
    glb.append(
        "meshes",
        json_object! {
            "primitives": vec![primitive],
            "extras": json_object! {"targetNames": vec!["FaceSmile"]},
        },
    );
    glb.append("materials", json_object! {"name": "FaceMToonMaterial"});

    let mut places = Vec::new();
    let mut inverse_binds = Vec::new();
    let mut human_bones = Vec::new();
    for (index, (bone, node_name, parent, from_parent)) in VRM0_BONES.into_iter().enumerate() {
        let parent_place = parent.map_or(Vec3::ZERO, |parent| places[parent]);
        places.push(parent_place + Vec3::from(from_parent));
        inverse_binds.extend(Mat4::from_translation(-places[index]).to_cols_array());
        human_bones.push(json_object! {"bone": bone, "node": index});
        let children: Vec<u32> = (0..VRM0_BONES.len() as u32)
            .filter(|&child| VRM0_BONES[child as usize].2 == Some(index))
            .collect();
        let translation = from_parent.to_vec();
        let mut node = json_object! {"name": node_name, "translation": translation};
        if !children.is_empty() {
            node.set("children", children);
        }
        glb.append("nodes", node);
    }
    let body = glb.append(
        "nodes",
        json_object! {"name": "BodyMesh", "mesh": 0, "skin": 0},
    );
    let joints: Vec<u32> = (0..VRM0_BONES.len() as u32).collect();
    let matrices = glb.add_floats("MAT4", joints.len(), &inverse_binds);
    glb.append(
        "skins",
        json_object! {"inverseBindMatrices": matrices, "skeleton": 0, "joints": joints},
    );
    glb.append("scenes", json_object! {"nodes": vec![0, body]});
    glb.root.set("scene", 0);

    let times = glb.add_floats("SCALAR", 3, &[0.0, 0.5, 1.0]);
    let weights = glb.add_floats("SCALAR", 3, &[0.0, 1.0, 0.0]);
    let sampler = json_object! {"input": times, "output": weights, "interpolation": "LINEAR"};
    let target = json_object! {"node": body, "path": "weights"};
    let clip = json_object! {
        "name": "FaceSmilePulse",
        "samplers": vec![sampler],
        "channels": vec![json_object! {"sampler": 0, "target": target}],
    };
    glb.append("animations", clip);

    let joy = json_object! {
        "name": "Joy", "presetName": "joy", "isBinary": false,
        "binds": vec![json_object! {"mesh": 0, "index": 0, "weight": 100.0}],
    };
    let vrm = json_object! {
        "specVersion": "0.0",
        "humanoid": json_object! {"humanBones": human_bones},
        "materialProperties": vec![json_object! {"name": "FaceMToonMaterial", "shader": "VRM/MToon"}],
        "blendShapeMaster": json_object! {"blendShapeGroups": vec![joy]},
    };
    glb.root.set("extensionsUsed", vec!["VRM"]);
    glb.root.set("extensions", json_object! {"VRM": vrm});
    glb.finish()
}

#[test]
fn a_vrm_0_file_cooks_to_an_avatar_toon_materials_and_morph_clips() {
    const KEY: &str = "engine://models/vrm0";
    let folder = ContentFolder::new();
    folder.cook_model(&folder.write("vrm0.vrm", vrm0_model()), KEY);
    let avatar = folder
        .assets()
        .find_or_load_avatar(&format!("{KEY}/avatar"));
    let avatar = avatar.unwrap();
    assert_eq!(avatar.missing_required_bones(), Vec::<&str>::new());
    // It faces -Z like the engine: it is not turned, so the left arm stays on -X.
    assert!(!avatar.turned_to_engine_forward);
    let skeleton = folder.load::<Skeleton>(&format!("{KEY}/skeleton"));
    let left_arm = avatar.joint_index(BoneId::LeftUpperArm).unwrap() as usize;
    assert!(skeleton.bind_model_matrices()[left_arm].w_axis.x < -0.10);

    let happy = avatar.expression(ExpressionPreset::Happy).unwrap();
    assert_eq!(happy.morph_binds[0].morph_index, Some(0));
    let material = folder.load::<Material>(&format!("{KEY}/mat_0"));
    assert_eq!(material.record.shading_model, ShadingModel::Toon);
    // MToon ignores vertex colors.
    let mesh = folder.load::<Mesh>(&format!("{KEY}/mesh_0"));
    assert_eq!(mesh.header.vertex_flags & vertex_flag::HAS_COLOR0, 0);

    let clip = folder.load::<AnimationClip>(&format!("{KEY}/anim_FaceSmilePulse"));
    let mut channels = clip.channels.iter();
    let morphs = channels.find(|channel| channel.target_property == TargetProperty::MorphWeights);
    let morphs = morphs.unwrap();
    assert_eq!((morphs.value_arity, morphs.sample_count), (1, 3));
    let first = morphs.first_value_index as usize;
    assert_eq!(clip.keyframe_values[first..first + 3], [0.0, 1.0, 0.0]);
}

/// The joints of an MPFB2 human, which has no VRM metadata.
fn mpfb2_skeleton() -> Skeleton {
    let mut skeleton = Skeleton::default();
    let mut add = |name: &str, parent: &str, place: [f32; 3]| {
        let parent = skeleton.find_joint(parent);
        skeleton.joints.push(Joint {
            name: name.to_owned(),
            parent,
            bind_translation: place.into(),
            ..Joint::default()
        });
    };
    for (name, parent, place) in [
        ("root", "", [0.0, 0.0, 0.0]),
        ("pelvis", "root", [0.0, 0.95, 0.0]),
        ("spine_01", "pelvis", [0.0, 0.12, 0.0]),
        ("spine_02", "spine_01", [0.0, 0.14, 0.0]),
        ("spine_03", "spine_02", [0.0, 0.14, 0.0]),
        ("neck_01", "spine_03", [0.0, 0.14, 0.0]),
        ("head", "neck_01", [0.0, 0.10, 0.0]),
    ] {
        add(name, parent, place);
    }
    for (side, left) in [("l", 1.0), ("r", -1.0)] {
        for (name, parent, [x, y, z]) in [
            ("clavicle", "spine_03", [0.06, 0.10, 0.0]),
            ("upperarm", "clavicle", [0.12, 0.0, 0.0]),
            ("lowerarm", "upperarm", [0.26, 0.0, 0.0]),
            ("hand", "lowerarm", [0.24, 0.0, 0.0]),
            ("thigh", "pelvis", [0.10, -0.05, 0.0]),
            ("calf", "thigh", [0.0, -0.44, 0.0]),
            ("foot", "calf", [0.0, -0.42, 0.0]),
            ("ball", "foot", [0.0, -0.04, 0.10]),
        ] {
            let parent = match parent {
                "spine_03" | "pelvis" => parent.to_owned(),
                _ => format!("{parent}_{side}"),
            };
            add(&format!("{name}_{side}"), &parent, [x * left, y, z]);
        }
        for finger in ["thumb", "index", "middle", "ring", "pinky"] {
            let mut parent = format!("hand_{side}");
            for part in 1..=3 {
                let name = format!("{finger}_0{part}_{side}");
                add(&name, &parent, [0.02, 0.0, 0.0]);
                parent = name;
            }
        }
    }
    skeleton
}

#[test]
fn mpfb2_bone_names_give_an_avatar_with_blinks_and_a_sidecar_can_move_bones() {
    let skeleton = mpfb2_skeleton();
    let meta: VrmMetadata = extract_vrm_metadata(&Json::object()).unwrap();
    let node_to_joint: BTreeMap<usize, u32> = (0..skeleton.joints.len())
        .map(|joint| (joint, joint as u32))
        .collect();
    let meshes = [CookedGltfMesh {
        logical_path: Some("engine://mpfb/mesh_0".to_owned()),
        morph_names: ["eyeBlinkLeft", "eyeBlinkRight", "mouthSmileLeft", "jawOpen"]
            .map(str::to_owned)
            .to_vec(),
    }];
    let build = |overrides: &[(BoneId, &str)]| -> Result<Avatar> {
        let to_override = |&(bone, joint_name): &(BoneId, &str)| BoneOverride {
            bone,
            joint_name: joint_name.to_owned(),
        };
        build_avatar(&AvatarInput {
            skeleton: &skeleton,
            meta: &meta,
            node_to_joint: &node_to_joint,
            meshes: &meshes,
            node_to_mesh: &[Some(0)],
            turned_to_engine_forward: false,
            bone_overrides: &overrides.iter().map(to_override).collect::<Vec<_>>(),
        })
    };
    let avatar = build(&[]).unwrap();
    assert_eq!(avatar.missing_required_bones(), Vec::<&str>::new());
    assert_eq!(avatar.mapped_bone_count(), 52);
    assert_eq!(
        avatar.joint_index(BoneId::Hips),
        skeleton.find_joint("pelvis")
    );
    assert_near(avatar.reference_hips_height_m, 0.95, 1e-5);
    let blink = avatar.expression(ExpressionPreset::Blink).unwrap();
    assert_eq!(blink.morph_binds.len(), 2);

    // Naming the bone that was found anyway changes nothing.
    let named = build(&[(BoneId::LeftHand, "hand_l")]).unwrap();
    assert_eq!(named.to_json_text(), avatar.to_json_text());

    // A named joint moves to its new bone, and an empty name leaves a bone out.
    let upper_chest = avatar.bone(BoneId::UpperChest).joint_name.as_str();
    let moved = build(&[(BoneId::Chest, upper_chest), (BoneId::LeftHand, "")]).unwrap();
    assert_eq!(
        moved.joint_index(BoneId::Chest),
        avatar.joint_index(BoneId::UpperChest)
    );
    assert_eq!(moved.joint_index(BoneId::UpperChest), None);
    assert_eq!(moved.missing_required_bones(), ["leftHand"]);

    let refused = build(&[(BoneId::LeftHand, "NoSuchBone")]);
    assert_fails(refused, "humanoid_bones.leftHand names 'NoSuchBone'");
}
