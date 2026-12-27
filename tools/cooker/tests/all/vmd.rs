use std::f32::consts::{FRAC_1_SQRT_2, PI};

use plana_asset::animation::AnimationClip;
use plana_asset::format::{
    AnimationChannelRecord, CAMERA_ORBIT_ARITY, Interpolation, TargetProperty,
};
use plana_cooker::vmd::{VmdCookOptions, VmdCookStats, bake_vmd_motion, cook_vmd_file};
use plana_core::error::{ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3};

use crate::{ContentFolder, assert_fails, assert_near, run_cooker};

// Names in Shift JIS.
const MODEL: &str = "engine://models/test";
const CENTER: &[u8] = b"\x83\x5a\x83\x93\x83\x5e\x81\x5b"; // センター
const LEFT_LEG_IK: &[u8] = b"\x8d\xb6\x91\xab\x82\x68\x82\x6a"; // 左足ＩＫ
const AA: &[u8] = b"\x82\xa0"; // あ
const BLINK: &[u8] = b"\x82\xdc\x82\xce\x82\xbd\x82\xab"; // まばたき
const SMILE: &[u8] = b"\x8f\xce\x82\xa2"; // 笑い
/// Longer than the 15 bytes a motion has for a bone.
const LONG_BONE: &[u8] =
    b"\x89\x45\x90\x6c\x8e\x77\x82\x50\x90\xe6\x95\xe2\x8f\x95\x82\x60\x82\x61";

const NO_TURN: [f32; 4] = [0.0, 0.0, 0.0, 1.0];
const QUARTER_TURN: [f32; 4] = [0.0, FRAC_1_SQRT_2, 0.0, FRAC_1_SQRT_2];
const LINEAR: [u8; 4] = [20, 20, 107, 107];
const PHYSICS_ON: [u8; 2] = [0x00, 0x00];
const PHYSICS_OFF: [u8; 2] = [0x63, 0x0F];

fn hex(bytes: &[u8]) -> String {
    let digits: Vec<String> = bytes.iter().map(|byte| format!("{byte:02x}")).collect();
    digits.concat()
}

fn model() -> Json {
    let text = format!(
        r#"{{
        "asset": {{"version": "2.0"}},
        "nodes": [
            {{"name": "MmdRoot", "children": [1, 3]}},
            {{"name": "Center", "translation": [0.0, 0.64, 0.0], "children": [2]}},
            {{"name": "mmd_2", "translation": [0.08, -0.56, 0.0]}},
            {{"name": "mmd_3", "translation": [0.0, 1.2, 0.0]}}
        ],
        "skins": [{{"joints": [0, 1, 2, 3]}}],
        "meshes": [{{"weights": [0.0, 0.0, 0.0]}}],
        "extras": {{"mmd": {{
            "bones": [
                {{"node": 1, "name_sjis": "{}"}},
                {{"node": 2, "name_sjis": "{}"}},
                {{"node": 3, "name_sjis": "{}"}}
            ],
            "morphs": [
                {{"name_sjis": "{}", "target": 0}},
                {{"name_sjis": "{}", "target": 1}},
                {{"name_sjis": "{}", "target_weights": {{"0": 0.25, "2": 0.5}}}}
            ]
        }}}}
    }}"#,
        hex(CENTER),
        hex(LEFT_LEG_IK),
        hex(LONG_BONE),
        hex(AA),
        hex(BLINK),
        hex(SMILE)
    );
    Json::parse(text.as_bytes()).unwrap()
}

struct VmdWriter(Vec<u8>);

impl VmdWriter {
    fn new() -> Self {
        let mut vmd = Self(Vec::new());
        vmd.name(b"Vocaloid Motion Data 0002", 30);
        vmd.name(b"test model", 20);
        vmd
    }

    fn name(&mut self, text: &[u8], field_bytes: usize) {
        let mut field = text.to_vec();
        field.resize(field_bytes, 0);
        self.0.extend(field);
    }

    fn number(&mut self, value: u32) {
        self.0.extend(value.to_le_bytes());
    }

    fn empty_sections(&mut self, count: u32) {
        (0..count).for_each(|_| self.number(0));
    }

    fn floats(&mut self, values: &[f32]) {
        self.0
            .extend(values.iter().flat_map(|value| value.to_le_bytes()));
    }

    fn bone(&mut self, name: &[u8], frame: u32, position: [f32; 3], rotation: [f32; 4]) {
        self.bone_with(name, frame, position, rotation, LINEAR, PHYSICS_ON);
    }

    fn bone_with(
        &mut self,
        name: &[u8],
        frame: u32,
        position: [f32; 3],
        rotation: [f32; 4],
        x_curve: [u8; 4],
        physics_switch: [u8; 2],
    ) {
        self.name(name, 15);
        self.number(frame);
        self.floats(&position);
        self.floats(&rotation);
        // MMD writes the 16 curve bytes four times, each time one byte further, and then puts the bone's physics switch
        // over bytes 2 and 3.
        let mut curves = [[20; 4], [20; 4], [107; 4], [107; 4]].concat();
        for (point, value) in x_curve.into_iter().enumerate() {
            curves[point * 4] = value;
        }
        let mut bytes = [0; 64];
        for row in 0..4 {
            bytes[row * 16..row * 17].fill(0);
            bytes[row * 16..row * 16 + 16 - row].copy_from_slice(&curves[row..]);
        }
        bytes[2..4].copy_from_slice(&physics_switch);
        self.0.extend(bytes);
    }

    fn morph(&mut self, name: &[u8], frame: u32, weight: f32) {
        self.name(name, 15);
        self.number(frame);
        self.floats(&[weight]);
    }

    fn camera(&mut self, frame: u32, distance: f32, target: [f32; 3], turn: [f32; 3], fov: u32) {
        self.number(frame);
        self.floats(&[distance]);
        self.floats(&target);
        self.floats(&turn);
        self.0.extend([20, 107, 20, 107].repeat(6)); // x1, x2, y1, y2: linear
        self.number(fov);
        self.0.push(0);
    }
}

fn motion() -> Vec<u8> {
    let mut vmd = VmdWriter::new();
    vmd.number(5);
    vmd.bone(CENTER, 0, [0.0; 3], NO_TURN);
    let curve = [64, 0, 63, 127];
    vmd.bone_with(
        CENTER,
        30,
        [10.0, 0.0, 5.0],
        QUARTER_TURN,
        curve,
        PHYSICS_ON,
    );
    vmd.bone(&LONG_BONE[..15], 0, [0.0; 3], NO_TURN);
    vmd.bone(&LONG_BONE[..15], 60, [0.0; 3], NO_TURN);
    vmd.bone(b"NoSuchBone", 0, [0.0; 3], NO_TURN);
    vmd.number(3);
    vmd.morph(AA, 0, 0.5);
    vmd.morph(SMILE, 0, 0.0);
    vmd.morph(SMILE, 30, 1.0);
    vmd.number(3);
    vmd.camera(0, -45.0, [0.0, 10.0, 0.0], [0.0; 3], 30);
    vmd.camera(30, -30.0, [0.0, 10.0, 0.0], [0.0; 3], 30);
    vmd.camera(31, -30.0, [5.0, 10.0, 2.0], [0.1, 0.2, 0.3], 40);
    vmd.number(1);
    vmd.number(0);
    vmd.floats(&[1.0, 0.0, 0.0, 0.0, -1.0, 0.0]); // the light's color and direction
    vmd.number(0); // self shadow
    vmd.number(2);
    for (frame, is_enabled) in [(0, 1), (60, 0)] {
        vmd.number(frame);
        vmd.0.push(1);
        vmd.number(1);
        vmd.name(LEFT_LEG_IK, 20);
        vmd.0.push(is_enabled);
    }
    vmd.0
}

fn bake(vmd: &[u8], model: &Json) -> Result<(AnimationClip, VmdCookStats)> {
    let model = model.to_compact_text();
    bake_vmd_motion(vmd, model.as_bytes(), MODEL, &VmdCookOptions::default())
}

fn find_channel<'a>(
    clip: &'a AnimationClip,
    property: TargetProperty,
    target: &str,
) -> Option<&'a AnimationChannelRecord> {
    clip.channels.iter().find(|channel| {
        let name = clip
            .channel_target_names
            .get(usize::from(channel.target_name_index));
        channel.target_property == property && name.is_some_and(|name| name == target)
    })
}

/// What the channel gives at a time, as the engine plays it.
#[track_caller]
fn sample(clip: &AnimationClip, property: TargetProperty, target: &str, time_sec: f32) -> Vec<f32> {
    let channel = find_channel(clip, property, target).unwrap();
    let count = channel.sample_count as usize;
    let times = &clip.keyframe_times[channel.first_time_index as usize..][..count];
    let arity = usize::from(channel.value_arity);
    let values = &clip.keyframe_values[channel.first_value_index as usize..][..count * arity];
    let key = |index: usize| &values[index * arity..][..arity];
    let next = times.partition_point(|&time| time <= time_sec);
    if next == 0 || next == count {
        return key(next.max(1) - 1).to_vec();
    }
    let share = (time_sec - times[next - 1]) / (times[next] - times[next - 1]);
    let (from, to) = (key(next - 1), key(next));
    if channel.interpolation == Interpolation::Step {
        return from.to_vec();
    }
    if property == TargetProperty::Rotation {
        let quat = |key: &[f32]| Quat::from_array(key.try_into().unwrap());
        let turned = plana_core::math::slerp_shortest(quat(from), quat(to), share);
        return turned.to_array().to_vec();
    }
    let mixed = from.iter().zip(to);
    mixed.map(|(from, to)| from + (to - from) * share).collect()
}

const NEAR: f32 = 2e-4;

#[test]
fn bone_curves_are_exact_at_every_tick_in_the_engine_frame() {
    use TargetProperty::{Rotation, Translation};
    let (clip, stats) = bake(&motion(), &model()).unwrap();
    assert_eq!(clip.duration_sec, 2.0);
    assert_eq!(stats.bone_channels, 2);
    assert_eq!(stats.unmatched_bones, [hex(b"NoSuchBone")]);
    assert!(stats.kept_samples < stats.baked_samples);

    let center = find_channel(&clip, Translation, "Center").unwrap();
    assert_eq!(center.target_joint_index, 1);
    let place = |time_sec| sample(&clip, Translation, "Center", time_sec);
    assert_near(place(0.5)[0], 0.4, NEAR);
    assert_near(place(0.5)[1], 0.64, NEAR);
    assert_near(place(0.5)[2], -0.2, NEAR);
    assert!(place(0.25)[0] / 0.8 < 0.2);
    assert_near(place(0.25)[2], -0.1, NEAR);
    assert_near(place(1.9)[0], 0.8, NEAR);
    // 45 degrees about MMD +Y is 45 degrees about engine -Y.
    let turn = sample(&clip, Rotation, "Center", 0.5);
    assert_near(turn[1], -(PI / 8.0).sin(), 1e-3);
    assert_near(turn[3], (PI / 8.0).cos(), 1e-3);

    let still = find_channel(&clip, Rotation, "mmd_3").unwrap();
    assert_eq!(still.sample_count, 1);
    assert!(find_channel(&clip, Translation, "mmd_3").is_none());
}

#[test]
fn morphs_drive_every_mesh_target_and_group_morphs_their_parts() {
    let (clip, _) = bake(&motion(), &model()).unwrap();
    let mesh = "engine://models/test/mesh_0";
    let weights = sample(&clip, TargetProperty::MorphWeights, mesh, 0.5);
    assert_eq!(weights.len(), 3);
    assert_near(weights[0], 0.5 + 0.5 * 0.25, 1e-3);
    assert_near(weights[1], 0.0, 1e-3);
    assert_near(weights[2], 0.5 * 0.5, 1e-3);
}

#[test]
fn camera_keys_one_frame_apart_become_a_cut() {
    let (clip, _) = bake(&motion(), &model()).unwrap();
    let cut_sec = 31.0 / 30.0;
    assert_eq!(clip.cut_times.len(), 1);
    assert_near(clip.cut_times[0], cut_sec, 1e-6);
    let orbit = TargetProperty::CameraOrbit;
    let camera = find_channel(&clip, orbit, "camera").unwrap();
    assert_eq!(camera.value_arity, CAMERA_ORBIT_ARITY);
    let at = |time_sec| sample(&clip, orbit, "camera", time_sec);
    assert_near(at(0.0)[1], 0.8, NEAR);
    assert_near(at(0.0)[6], 3.6, NEAR); // -45 MMD units in front of the model are 3.6 m on -Z
    assert_near(at(0.0)[7], 30.0, NEAR);
    assert_near(at(0.5)[6], 3.0, NEAR); // halfway from 3.6 m to 2.4 m
    let before = at(cut_sec - 0.004);
    assert_near(before[0], 0.0, NEAR);
    assert_near(before[6], 2.4, NEAR);
    let after = at(cut_sec);
    for (index, expected) in [
        (0, -0.4),
        (2, 0.16),
        (3, -0.1),
        (4, 0.2),
        (5, 0.3),
        (7, 40.0),
    ] {
        assert_near(after[index], expected, NEAR);
    }
}

#[test]
fn light_and_ik_keys_are_baked() {
    use TargetProperty::{EntityField, IkEnabled};
    let (clip, _) = bake(&motion(), &model()).unwrap();
    let color = sample(&clip, EntityField, "DirectionalLight.Color", 1.0);
    assert_eq!(color, [1.0, 0.0, 0.0]);
    let rotation = sample(&clip, EntityField, "Transform.Rotation", 1.0);
    let sun = Quat::from_xyzw(rotation[1], rotation[2], rotation[3], rotation[0]);
    assert_near((sun * Vec3::FORWARD).y, -1.0, NEAR);

    let leg = find_channel(&clip, IkEnabled, "mmd_2").unwrap();
    assert_eq!(leg.interpolation, Interpolation::Step);
    assert_eq!(leg.target_joint_index, 2);
    assert_eq!(sample(&clip, IkEnabled, "mmd_2", 1.99), [1.0]);
    assert_eq!(sample(&clip, IkEnabled, "mmd_2", 2.0), [0.0]);
}

/// All curves are linear, so a quarter of the time is a quarter of the way.
#[test]
fn the_physics_switch_of_a_bone_key_changes_no_curve() {
    for switch in [PHYSICS_ON, PHYSICS_OFF] {
        let mut vmd = VmdWriter::new();
        vmd.number(2);
        vmd.bone_with(CENTER, 0, [0.0; 3], NO_TURN, LINEAR, switch);
        vmd.bone_with(CENTER, 30, [0.0, 0.0, 5.0], QUARTER_TURN, LINEAR, switch);
        vmd.empty_sections(5);
        let (clip, _) = bake(&vmd.0, &model()).unwrap();
        let at = |property| sample(&clip, property, "Center", 0.25);
        assert_near(at(TargetProperty::Translation)[2], -0.1, NEAR);
        let turn = at(TargetProperty::Rotation);
        assert_near(turn[3], (PI / 16.0).cos(), 1e-3);
    }
}

#[test]
fn a_bone_held_at_a_turned_pose_keeps_one_rotation_key() {
    let turned = [0.182_574_18, 0.365_148_37, 0.547_722_6, 0.730_296_73];
    let mut vmd = VmdWriter::new();
    vmd.number(2);
    vmd.bone(CENTER, 0, [0.0; 3], turned);
    vmd.bone(CENTER, 60, [0.0; 3], turned);
    vmd.empty_sections(5);
    let (clip, _) = bake(&vmd.0, &model()).unwrap();
    let turn = find_channel(&clip, TargetProperty::Rotation, "Center").unwrap();
    assert_eq!(turn.sample_count, 1);
}

#[test]
fn a_cooked_motion_loads_with_its_cut_list() {
    let folder = ContentFolder::new();
    let vmd = folder.write("dance.vmd", motion());
    let model = folder.write("test.gltf", model().to_compact_text());
    let options = VmdCookOptions::default();
    let summary = cook_vmd_file(&vmd, &model, &folder.cooked(), &options).unwrap();
    assert_eq!(summary.key, "engine://motions/dance.vmd");
    assert_eq!(summary.cut_times.len(), 1);
    let clip = folder.load::<AnimationClip>("engine://motions/dance.vmd");
    assert_eq!(clip.clip_name, "dance");
    assert_eq!(clip.duration_sec, 2.0);
    assert_eq!(clip.cut_times, summary.cut_times);
    assert!(find_channel(&clip, TargetProperty::CameraOrbit, "camera").is_some());
}

#[test]
fn the_command_line_cooks_a_motion_whose_path_has_japanese_characters() {
    let folder = ContentFolder::new();
    let vmd = folder.write("モーション/ダンス.vmd", motion());
    let model = folder.write("モーション/モデル.gltf", model().to_compact_text());
    let output = folder.path("モーション/cooked");
    let args = [
        "--input",
        vmd.to_str().unwrap(),
        "--model",
        model.to_str().unwrap(),
        "--output",
        output.to_str().unwrap(),
        "--prefix",
        "engine://motions/dance.vmd",
    ];
    assert_eq!(run_cooker(&args), 0);
    assert!(output.join("asset_manifest.json").exists());
}

#[test]
fn a_model_without_the_converters_rig_table_and_a_cut_off_motion_are_refused() {
    let plain = json_object! {"asset": json_object! {"version": "2.0"}};
    assert_fails(bake(&motion(), &plain).map(|_| ()), "extras.mmd");
    let error = bake(&motion()[..40], &model()).err().unwrap();
    assert_eq!(error.code, ErrorCode::InvalidData);
}

#[test]
fn sections_are_read_to_their_exact_size_and_a_cut_off_one_is_named() {
    // A motion that parses fails next on the model, so that error means the motion was accepted.
    let bake = |vmd: &VmdWriter| {
        bake_vmd_motion(&vmd.0, b"not json", MODEL, &VmdCookOptions::default()).map(|_| ())
    };
    const PARSED: &str = "model is not valid glTF JSON";

    let mut exact_fit = VmdWriter::new();
    exact_fit.number(1);
    exact_fit.bone(CENTER, 0, [0.0; 3], NO_TURN);
    assert_fails(bake(&exact_fit), PARSED);

    let mut not_a_number = VmdWriter::new();
    not_a_number.number(1);
    not_a_number.bone(CENTER, 0, [f32::NAN, 0.0, 0.0], NO_TURN);
    assert_fails(bake(&not_a_number), "not a number");

    for empty_sections in 1..=5 {
        let mut cut_off = VmdWriter::new();
        cut_off.empty_sections(empty_sections);
        cut_off.0.extend([1, 0]);
        assert_fails(bake(&cut_off), "truncated section count");
    }

    let mut shadow = VmdWriter::new();
    shadow.empty_sections(4);
    shadow.number(1);
    shadow.0.extend([0xFF; 9]);
    shadow.number(0);
    assert_fails(bake(&shadow), PARSED);

    let mut ik_states = VmdWriter::new();
    ik_states.empty_sections(5);
    ik_states.number(1);
    ik_states.number(0);
    ik_states.0.push(1);
    ik_states.number(5);
    assert_fails(bake(&ik_states), "truncated IK states");
}

#[test]
fn the_start_of_a_motion_file_is_checked() {
    let bake = |vmd: &[u8]| {
        let model = br#"{"extras": {"mmd": {"bones": []}}}"#;
        bake_vmd_motion(vmd, model, MODEL, &VmdCookOptions::default()).map(|_| ())
    };
    const SIGNATURE: &[u8] = b"Vocaloid Motion Data 0002";
    let after_header = |more: &[u8]| {
        let mut bytes = SIGNATURE.to_vec();
        bytes.resize(50, 0);
        bytes.extend(more);
        bytes
    };
    assert_fails(bake(b""), "too short");
    assert_fails(bake(b"short"), "too short");
    assert_fails(bake(&[b'x'; 30]), "bad signature");
    assert_fails(bake(&[SIGNATURE, &[0; 5]].concat()), "truncated VMD header");
    assert_fails(bake(&after_header(&[1, 2])), "truncated section count");
    let too_many = bake(&after_header(&[5, 0, 0, 0]));
    assert_fails(too_many, "larger than the file");

    let no_rate = VmdCookOptions {
        sample_rate_hz: 0.0,
        ..VmdCookOptions::default()
    };
    let baked = bake_vmd_motion(
        &motion(),
        model().to_compact_text().as_bytes(),
        MODEL,
        &no_rate,
    );
    assert_fails(baked.map(|_| ()), "sample rate must be 1..1000 Hz");
}

#[test]
fn a_motion_whose_last_key_is_more_than_a_day_in_is_refused() {
    // From this frame on, a frame number does not survive the way to f32 seconds and back.
    const FAR_FRAME: u32 = 7_864_328;
    for last_frame in [FAR_FRAME, u32::MAX] {
        let mut vmd = VmdWriter::new();
        vmd.empty_sections(2);
        vmd.number(3);
        for frame in [0, last_frame - 1, last_frame] {
            vmd.camera(frame, -45.0, [0.0, 10.0, 0.0], [0.0; 3], 30);
        }
        let baked = bake(&vmd.0, &model()).map(|_| ());
        assert_fails(baked, &format!("frame {last_frame}"));
    }
}

/// A node between the root and Center that no skin lists: the glTF cook makes it a joint and switches to
/// parent-before-child order (root, Gap, Center, mmd_2, mmd_3), so Center is joint 2, not its skin's slot 1.
#[test]
fn joint_indices_follow_the_skeleton_order_the_gltf_cook_writes() {
    let mut gltf = model();
    let nodes = gltf.entry("nodes");
    nodes.at_mut(0).set("children", vec![4, 3]);
    nodes.push(json_object! {"name": "Gap", "children": vec![1]});
    let (clip, _) = bake(&motion(), &gltf).unwrap();
    let joint = |property, target| {
        let channel = find_channel(&clip, property, target).unwrap();
        channel.target_joint_index
    };
    assert_eq!(joint(TargetProperty::Translation, "Center"), 2);
    assert_eq!(joint(TargetProperty::Rotation, "mmd_3"), 4);
}

/// Without MmdRoot in the skin, Center has no joint above it: the glTF cook turned its bind pose 180 degrees about +Y
/// (glTF +Z front to engine -Z front), so its baked motion is turned the same way.
#[test]
fn motion_of_a_root_joint_takes_the_gltf_cooks_turn_to_the_engines_forward() {
    let mut gltf = model();
    let skin = gltf.entry("skins").at_mut(0);
    skin.set("joints", vec![1, 2, 3]);
    let (clip, _) = bake(&motion(), &gltf).unwrap();
    // glTF (0.4, 0.64, -0.2), turned.
    let place = sample(&clip, TargetProperty::Translation, "Center", 0.5);
    assert_near(place[0], -0.4, NEAR);
    assert_near(place[1], 0.64, NEAR);
    assert_near(place[2], 0.2, NEAR);
    // 45 degrees about glTF -Y after the half turn about +Y: 135 degrees about +Y.
    let turn = sample(&clip, TargetProperty::Rotation, "Center", 0.5);
    assert_near(turn[1].abs(), (PI * 3.0 / 8.0).sin(), 1e-3);
    assert_near(turn[3].abs(), (PI * 3.0 / 8.0).cos(), 1e-3);
    assert!(turn[1] * turn[3] > 0.0);
}

#[test]
fn a_malformed_rig_entry_is_named() {
    let refuse = |expected: &str, damage: fn(&mut Json)| {
        let mut gltf = model();
        damage(&mut gltf);
        assert_fails(bake(&motion(), &gltf).map(|_| ()), expected);
    };
    fn node(gltf: &mut Json, index: usize) -> &mut Json {
        gltf.entry("nodes").at_mut(index)
    }
    fn morphs(gltf: &mut Json) -> &mut Json {
        gltf.entry("extras").entry("mmd").entry("morphs")
    }
    fn set_weights(gltf: &mut Json, weights: Json) {
        morphs(gltf).at_mut(2).set("target_weights", weights);
    }
    refuse("translation", |gltf| {
        let mixed: Vec<Json> = vec!["x".into(), 0.64.into(), 0.0.into()];
        node(gltf, 1).set("translation", mixed);
    });
    refuse("name", |gltf| node(gltf, 2).set("name", 12));
    refuse("morphs[0]", |gltf| {
        morphs(gltf).at_mut(0).set("target", -1);
    });
    refuse("\"0abc\"", |gltf| {
        set_weights(gltf, json_object! {"0abc": 0.25});
    });
    refuse("\"\"", |gltf| set_weights(gltf, json_object! {"": 0.25}));
    refuse("must be an object", |gltf| set_weights(gltf, 5.into()));
    refuse("finite", |gltf| {
        set_weights(gltf, json_object! {"2": "heavy"});
    });
    refuse("morphs[3]", |gltf| {
        morphs(gltf).push(json_object! {"name_sjis": 7});
    });
}
