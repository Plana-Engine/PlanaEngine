use std::sync::Arc;

use plana_anim::runtime::MorphWeight;
use plana_core::math::{Mat4, Vec3, WorldPosition};
use plana_render::scene::{BonePaletteList, ObjectShape, Placement, Poses, SceneObject};
use plana_render_extract::MotionHistory;
use plana_world::skinning::SkinningPalette;

/// Draws the object at `x`, and gives where the history knows it from.
fn track_at(history: &mut MotionHistory, x: f64) -> Option<f64> {
    let placement = Placement {
        position: WorldPosition::new(x, 0.0, 0.0),
        ..Placement::default()
    };
    let mut object = SceneObject::new(7, ObjectShape::Sea, placement);
    history.track(&mut object, 0);
    object.previous_placement.map(|before| before.position.x)
}

fn palette(x: f32) -> SkinningPalette {
    let mut palette = SkinningPalette::default();
    *palette.edit() = vec![Mat4::from_translation(Vec3::new(x, 0.0, 0.0)); 2];
    palette
}

fn draw_pose(history: &mut MotionHistory, x: f32) -> Arc<BonePaletteList> {
    let list = history.share_palettes(vec![(42, palette(x))]);
    history.record_poses(&Poses {
        from: list.clone(),
        to: list.clone(),
        alpha: 1.0,
    });
    list
}

fn blink(weight: f32) -> [MorphWeight; 1] {
    [MorphWeight {
        mesh_path: String::new(),
        name: "blink".to_owned(),
        index: None,
        weight,
    }]
}

#[test]
fn only_a_recorded_frame_is_the_last_one() {
    let mut history = MotionHistory::default();
    history.begin(true);
    assert_eq!(track_at(&mut history, 1.0), None);
    assert!(history.previous_poses().is_none());
    draw_pose(&mut history, 2.0);
    history.record_morph_weights(42, &blink(0.25));
    history.commit();

    for (records, commits) in [(true, false), (false, true)] {
        history.begin(records);
        assert_eq!(track_at(&mut history, 5.0), Some(1.0));
        draw_pose(&mut history, 9.0);
        history.record_morph_weights(42, &blink(0.9));
        if commits {
            history.commit();
        }
    }

    history.begin(true);
    assert_eq!(track_at(&mut history, 2.0), Some(1.0));
    let weights = history.previous_morph_weights(42).unwrap();
    assert_eq!(weights[0].weight, 0.25);
    let poses = &history.previous_poses().unwrap().to;
    assert_eq!(poses.find(42).unwrap().count, 2);
    assert_eq!(poses.matrices[0], Mat4::from_translation(Vec3::RIGHT * 2.0));
    assert!(poses.find(43).is_none());
    history.commit();

    history.begin(true);
    assert_eq!(track_at(&mut history, 3.0), Some(2.0));
    history.clear();
    history.begin(true);
    assert_eq!(track_at(&mut history, 4.0), None);
    assert!(history.previous_morph_weights(42).is_none());
    assert!(history.previous_poses().is_none());
}

#[test]
fn an_object_that_was_not_drawn_in_the_last_frame_comes_from_nowhere() {
    let mut history = MotionHistory::default();
    history.begin(true);
    track_at(&mut history, 1.0);
    history.commit();
    assert_eq!(history.previous_object_count(), 1);
    history.begin(true);
    history.commit();
    assert_eq!(history.previous_object_count(), 0);
    history.begin(true);
    assert_eq!(track_at(&mut history, 2.0), None);
}

#[test]
fn objects_are_known_again_in_any_order() {
    const COUNT: u64 = 40;
    let mut history = MotionHistory::default();
    let mut draw = |entities: &[u64]| -> Vec<Option<f64>> {
        history.begin(true);
        let before = entities.iter().map(|&entity| {
            let position = WorldPosition::new(entity as f64, 0.0, 0.0);
            let placement = Placement {
                position,
                ..Placement::default()
            };
            let mut object = SceneObject::new(entity, ObjectShape::Sea, placement);
            history.track(&mut object, 0);
            object.previous_placement.map(|before| before.position.x)
        });
        let before = before.collect();
        history.commit();
        before
    };
    let all: Vec<u64> = (0..COUNT).collect();
    let known = |entities: &[u64]| -> Vec<Option<f64>> {
        entities.iter().map(|&entity| Some(entity as f64)).collect()
    };
    assert_eq!(draw(&all), vec![None; all.len()]);
    let backwards: Vec<u64> = all.iter().rev().copied().collect();
    assert_eq!(draw(&backwards), known(&backwards));
    // Most of them are gone, and one is new.
    let few = [39, 20, 100, 19, 0];
    let mut expected = known(&few);
    expected[2] = None;
    assert_eq!(draw(&few), expected);
    assert_eq!(draw(&few), known(&few));
}

#[test]
fn a_list_of_poses_is_filled_again_only_when_no_scene_holds_it() {
    let mut history = MotionHistory::default();
    let mut draw = |x: f32| {
        history.begin(true);
        let list = draw_pose(&mut history, x);
        history.commit();
        list
    };
    let held = draw(1.0);
    let second = Arc::as_ptr(&draw(2.0));
    assert_ne!(Arc::as_ptr(&draw(3.0)), second);
    assert_eq!(Arc::as_ptr(&draw(4.0)), second);
    assert_eq!(held.matrices[0], Mat4::from_translation(Vec3::RIGHT));
}
