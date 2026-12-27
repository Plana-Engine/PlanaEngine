//! Finds the humanoid bone that a joint name of a common rig (Mixamo, Biped, VRoid, Unreal, Rigify) stands for.

use crate::humanoid::{Avatar, BoneId, BoneMapping, lower_letters_and_digits};
use crate::skeleton::Skeleton;
use plana_core::math::Mat4;
use plana_core::reflect::NamedEnum;

const FINGER_NAMES: [&str; 5] = ["thumb", "index", "middle", "ring", "pinky"];
const BONES_PER_FINGER: usize = 3;

/// Biped (3ds Max) names a finger bone `Finger<finger>` at the palm and `Finger<finger><1|2>` further out: "Finger12"
/// is the last index finger bone. Other rigs number fingers differently, so only Biped names are read this way.
fn biped_name_on_side(name: &str) -> String {
    if name == "toe0" {
        return "toe".to_owned();
    }
    let digits = name.strip_prefix("finger").map(str::as_bytes);
    let (finger, bone) = match digits {
        Some(&[finger @ b'0'..=b'4']) => (finger, '1'),
        Some(&[finger @ b'0'..=b'4', b'1']) => (finger, '2'),
        Some(&[finger @ b'0'..=b'4', b'2']) => (finger, '3'),
        _ => return name.to_owned(),
    };
    format!("{}{bone}", FINGER_NAMES[usize::from(finger - b'0')])
}

/// "bip001 l upperarm", "`bip01_l_upperarm`" and "bip001-l-upperarm" become "leftupperarm".
fn clean_biped_name(lower: &str) -> Option<String> {
    let after_prefix = lower.strip_prefix("bip")?;
    let rest = after_prefix.trim_start_matches(|c: char| c.is_ascii_digit());
    if rest.len() == after_prefix.len() {
        return None;
    }
    let name = lower_letters_and_digits(rest);
    let bytes = rest.as_bytes();
    let is_separator = |index: usize| b" _-".contains(&bytes[index]);
    if bytes.len() > 3 && is_separator(0) && is_separator(2) {
        match bytes[1] {
            b'l' => return Some(format!("left{}", biped_name_on_side(&name[1..]))),
            b'r' => return Some(format!("right{}", biped_name_on_side(&name[1..]))),
            _ => {}
        }
    }
    Some(name)
}

fn normalize_joint_name(raw_name: &str) -> String {
    let name = raw_name.rsplit(':').next().unwrap_or(raw_name);
    let name = name.rsplit('|').next().unwrap_or(name);
    let lower = name.to_ascii_lowercase();
    if let Some(biped) = clean_biped_name(&lower) {
        return biped;
    }
    let mut lower = lower.as_str();
    for prefix in ["def-", "org-", "mch-"] {
        if let Some(rest) = lower.strip_prefix(prefix) {
            lower = rest;
            break;
        }
    }
    lower = lower.strip_prefix("f_").unwrap_or(lower);
    if let Some(rest) = lower.strip_prefix("mixamorig") {
        lower = rest.trim_start_matches(|c: char| c.is_ascii_digit() || c == '_');
    }
    let mut lower = if let Some(rest) = lower.strip_prefix("j_bip_c_") {
        rest.to_owned()
    } else if let Some(rest) = lower.strip_prefix("j_bip_l_") {
        format!("left{rest}")
    } else if let Some(rest) = lower.strip_prefix("j_bip_r_") {
        format!("right{rest}")
    } else {
        lower.to_owned()
    };
    for (endings, side) in [([".l", "_l"], "left"), ([".r", "_r"], "right")] {
        let before = endings
            .iter()
            .find_map(|ending| lower.strip_suffix(ending))
            .filter(|before| !before.is_empty());
        if let Some(before) = before {
            lower = format!("{side}{before}");
            break;
        }
    }
    lower_letters_and_digits(&lower)
}

const CENTER_ALIASES: [(&str, BoneId); 10] = [
    ("pelvis", BoneId::Hips),
    ("torso", BoneId::Hips),
    ("spine01", BoneId::Spine),
    ("spine1", BoneId::Chest),
    ("spine02", BoneId::Chest),
    ("spine2", BoneId::UpperChest),
    ("spine03", BoneId::UpperChest),
    ("spine04", BoneId::UpperChest),
    ("spine05", BoneId::UpperChest),
    ("neck01", BoneId::Neck),
];

/// Each name with the bone of the left and of the right side.
const SIDE_ALIASES: [(&str, [BoneId; 2]); 19] = [
    ("upleg", [BoneId::LeftUpperLeg, BoneId::RightUpperLeg]),
    ("thigh", [BoneId::LeftUpperLeg, BoneId::RightUpperLeg]),
    ("upperleg01", [BoneId::LeftUpperLeg, BoneId::RightUpperLeg]),
    ("leg", [BoneId::LeftLowerLeg, BoneId::RightLowerLeg]),
    ("calf", [BoneId::LeftLowerLeg, BoneId::RightLowerLeg]),
    ("shin", [BoneId::LeftLowerLeg, BoneId::RightLowerLeg]),
    ("lowerleg01", [BoneId::LeftLowerLeg, BoneId::RightLowerLeg]),
    ("ankle", [BoneId::LeftFoot, BoneId::RightFoot]),
    ("toebase", [BoneId::LeftToes, BoneId::RightToes]),
    ("ball", [BoneId::LeftToes, BoneId::RightToes]),
    ("toe", [BoneId::LeftToes, BoneId::RightToes]),
    ("toe11", [BoneId::LeftToes, BoneId::RightToes]),
    ("clavicle", [BoneId::LeftShoulder, BoneId::RightShoulder]),
    ("shoulder01", [BoneId::LeftShoulder, BoneId::RightShoulder]),
    ("arm", [BoneId::LeftUpperArm, BoneId::RightUpperArm]),
    ("upperarm01", [BoneId::LeftUpperArm, BoneId::RightUpperArm]),
    ("forearm", [BoneId::LeftLowerArm, BoneId::RightLowerArm]),
    ("lowerarm01", [BoneId::LeftLowerArm, BoneId::RightLowerArm]),
    ("wrist", [BoneId::LeftHand, BoneId::RightHand]),
];

/// "index2", "index02" and "handindex2" are all the second index finger bone from the palm.
fn match_finger_bone(name_on_side: &str, first_finger_bone: BoneId) -> Option<BoneId> {
    let name = name_on_side.strip_prefix("hand").unwrap_or(name_on_side);
    let (finger, number) = FINGER_NAMES
        .iter()
        .enumerate()
        .find_map(|(finger, known)| Some((finger, name.strip_prefix(known)?)))?;
    let bone_in_finger = match number.strip_prefix('0').unwrap_or(number) {
        "1" => 0,
        "2" => 1,
        "3" => 2,
        _ => return None,
    };
    Some(BoneId::ALL[first_finger_bone as usize + finger * BONES_PER_FINGER + bone_in_finger].1)
}

fn match_bone(clean: &str) -> Option<BoneId> {
    if let Some(exact) = BoneId::parse(clean) {
        return Some(exact);
    }
    for (side, prefix, first_finger_bone) in [
        (0, "left", BoneId::LeftThumbMetacarpal),
        (1, "right", BoneId::RightThumbMetacarpal),
    ] {
        if let Some(on_side) = clean.strip_prefix(prefix) {
            let limb = SIDE_ALIASES
                .iter()
                .find(|(name, _)| *name == on_side)
                .map(|(_, bones)| bones[side]);
            return limb.or_else(|| match_finger_bone(on_side, first_finger_bone));
        }
    }
    CENTER_ALIASES
        .iter()
        .find(|(name, _)| *name == clean)
        .map(|&(_, bone)| bone)
}

pub fn map_bones_by_name(skeleton: &Skeleton, bind_model: &[Mat4], avatar: &mut Avatar) {
    let mut root_joint = None;
    for (index, joint) in skeleton.joints.iter().enumerate() {
        let clean = normalize_joint_name(&joint.name);
        if clean == "root" && root_joint.is_none() {
            root_joint = Some(index);
        }
        let Some(matched) = match_bone(&clean) else {
            continue;
        };
        let bone = &mut avatar.bones[matched as usize];
        if !bone.is_mapped() {
            *bone = BoneMapping::to_joint(skeleton, bind_model, index);
        }
    }
    let hips = &mut avatar.bones[BoneId::Hips as usize];
    if let (false, Some(root_joint)) = (hips.is_mapped(), root_joint) {
        *hips = BoneMapping::to_joint(skeleton, bind_model, root_joint);
    }
}
