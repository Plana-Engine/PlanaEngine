use std::f32::consts::FRAC_1_SQRT_2;

use plana_asset::animation::AnimationClip;
use plana_asset::format::TargetProperty;
use plana_asset::mesh::Mesh;
use plana_asset::skeleton::Skeleton;

use crate::{ContentFolder, assert_fails, assert_near};

/// A small character as a DCC tool writes it: Z up, centimeters, facing -Y; Hips at 1 m with Spine 0.5 m above; a quad
/// from 1 m to 2 m whose upper edge follows Spine; a morph; a texture named by a path of another computer; and a clip
/// that bends Spine by 90 degrees and opens the morph. The file was saved with Spine bent, unlike its bind pose.
pub const CHARACTER: &str = include_str!("character.fbx");

#[test]
fn an_fbx_character_cooks_into_meters_and_y_up_with_its_clip_and_morph() {
    let folder = ContentFolder::new();
    // The path in the file is another computer's; the image is found by its name.
    folder.copy("particles/textures/leaf.png", "textures/cloth.png");
    let summary = folder.cook_model(&folder.write("walk.fbx", CHARACTER), "engine://models/walk");
    assert_eq!(summary.meshes, 1);
    assert_eq!(summary.skeletons, 1);
    assert_eq!(summary.textures, 1);
    assert_eq!(summary.animations, 1);

    let skeleton = folder.load::<Skeleton>("engine://models/walk/skeleton");
    assert_eq!(skeleton.joints.len(), 2);
    let bind = skeleton.bind_model_matrices();
    let place = |joint| bind[skeleton.find_joint(joint).unwrap() as usize].w_axis;
    assert_near(place("Hips").y, 1.0, 1e-5);
    assert_near(place("Spine").y, 1.5, 1e-5);
    assert_near(place("Spine").z, 0.0, 1e-5);

    let mesh = folder.load::<Mesh>("engine://models/walk/mesh_Body");
    assert_near(mesh.header.bounds_min[1], 1.0, 1e-5);
    assert_near(mesh.header.bounds_max[1], 2.0, 1e-5);
    assert_near(mesh.header.bounds_max[0], 0.1, 1e-5);

    // Mixamo calls every clip mixamo.com, so the file names it.
    let clip = folder.load::<AnimationClip>("engine://models/walk/anim_walk");
    assert_near(clip.duration_sec, 1.0, 1e-5);
    let (mut bends_spine, mut opens_morph) = (false, false);
    for channel in &clip.channels {
        let first = channel.first_value_index as usize;
        let last = first + (channel.sample_count as usize - 1) * usize::from(channel.value_arity);
        let values = &clip.keyframe_values;
        if channel.target_property == TargetProperty::Rotation {
            bends_spine = true;
            assert_near(values[first + 3], 1.0, 1e-5);
            assert_near(values[last + 3].abs(), FRAC_1_SQRT_2, 1e-5);
        } else if channel.target_property == TargetProperty::MorphWeights {
            opens_morph = true;
            assert_near(values[first], 0.0, 1e-5);
            assert_near(values[last], 1.0, 1e-5);
        }
    }
    assert!(bends_spine && opens_morph);
}

#[test]
fn a_file_that_is_not_fbx_is_refused_with_its_name() {
    let folder = ContentFolder::new();
    let broken = folder.write("broken.fbx", "not an fbx");
    let cooked = folder.try_cook_model(&broken, "engine://broken");
    assert_fails(cooked, "broken.fbx' is not a readable FBX file");
}

#[test]
fn a_skin_that_follows_no_bone_is_refused() {
    let folder = ContentFolder::new();
    let of_the_scene = CHARACTER.replace("C: \"OO\", 2, 9", "C: \"OO\", 0, 9");
    assert_ne!(of_the_scene, CHARACTER);
    let broken = folder.write("broken.fbx", of_the_scene);
    let cooked = folder.try_cook_model(&broken, "engine://broken");
    assert_fails(cooked, "broken.fbx' has a skin that follows no bone");
}
