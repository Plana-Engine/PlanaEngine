use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, FieldInfo, Reflect};
use plana_render_extract::{PostProcess, PostProcessVolume};
use plana_world::components::GlobalTransform;

use crate::{is_near, read};

/// A look with every effect on, so an override has something to change.
fn full_look() -> PostProcess {
    let mut look = PostProcess::default();
    look.motion_blur.enabled = true;
    look.bloom.enabled = true;
    look.color_grading.enabled = true;
    look.ao.enabled = true;
    look
}

/// A value in the field's limits that differs from its default.
fn other_value(field: &FieldInfo, default: &Json) -> Json {
    if default.is_array() {
        return Json::Array([0.25, 0.5, 0.75].map(Json::from).to_vec());
    }
    let old = default.as_f64().unwrap();
    let low = field.minimum.unwrap_or(old - 1.0);
    let high = field.maximum.unwrap_or(old + 1.0);
    let end = if old - low > high - old { low } else { high };
    Json::from(f64::midpoint(old, end))
}

struct Box {
    volume: PostProcessVolume,
    place: GlobalTransform,
}

impl Box {
    fn new() -> Self {
        Self {
            volume: PostProcessVolume {
                half_extents_m: Vec3::new(2.0, 1.0, 4.0),
                outer_blend_distance_m: 2.0,
                ..PostProcessVolume::default()
            },
            place: GlobalTransform {
                position: WorldPosition::new(100.0, 0.0, 0.0),
                ..GlobalTransform::default()
            },
        }
    }
    fn weight_at(&self, x: f64, y: f64, z: f64) -> f32 {
        let camera = WorldPosition::new(100.0 + x, y, z);
        self.volume.weight_at(&self.place, camera)
    }
}

#[test]
fn the_weight_falls_from_the_box_to_the_blend_distance() {
    let mut place = Box::new();
    assert_eq!(place.weight_at(0.0, 0.0, 0.0), 1.0);
    assert_eq!(place.weight_at(2.0, 1.0, 4.0), 1.0);
    assert!(is_near(place.weight_at(3.0, 0.0, 0.0), 0.5));
    assert!(is_near(
        place.weight_at(3.0, 2.0, 0.0),
        1.0 - 2.0_f32.sqrt() / 2.0
    ));
    assert_eq!(place.weight_at(4.0, 0.0, 0.0), 0.0);

    place.volume.blend_weight = 0.5;
    assert_eq!(place.weight_at(0.0, 0.0, 0.0), 0.5);
    assert!(is_near(place.weight_at(3.0, 0.0, 0.0), 0.25));
}

#[test]
fn the_box_turns_and_grows_with_the_entity() {
    let mut place = Box::new();
    place.place.rotation = Quat::from_axis_angle(Vec3::UP, 90.0_f32.to_radians());
    assert!(is_near(place.weight_at(4.0, 0.0, 0.0), 1.0));
    assert!(is_near(place.weight_at(0.0, 0.0, 4.0), 0.0));
    place.place.scale = Vec3::new(2.0, 1.0, 1.0);
    assert!(is_near(place.weight_at(0.0, 0.0, 4.0), 1.0));
}

#[test]
fn a_volume_may_have_a_hard_border_or_none() {
    let mut place = Box::new();
    place.volume.outer_blend_distance_m = 0.0;
    assert_eq!(place.weight_at(2.0, 0.0, 0.0), 1.0);
    assert_eq!(place.weight_at(2.01, 0.0, 0.0), 0.0);
    place.volume.infinite_extent = true;
    assert_eq!(place.weight_at(1.0e6, 0.0, 0.0), 1.0);
}

#[test]
fn each_override_changes_its_own_value_and_no_other() {
    let before = full_look().to_json(FieldFilter::All);
    let mut overrides = 0;
    for (index, field) in PostProcessVolume::info().fields.iter().enumerate() {
        let Some(when_set) = &field.value_when_set else {
            continue;
        };
        overrides += 1;
        assert_eq!(when_set, before.get(field.key), "{}", field.key);

        let mut volume = PostProcessVolume::default();
        let wanted = other_value(field, when_set);
        volume
            .write_field(index, &wanted, FieldFilter::All)
            .unwrap();
        let mut look = full_look();
        volume.blend_over(&mut look, 1.0);
        for (place, changed) in PostProcess::info().fields.iter().enumerate() {
            let (key, value) = (changed.key, read(&look, place));
            if key == field.key {
                assert_eq!(value, read(&volume, index), "{key}");
                assert_ne!(&value, before.get(key), "{key}");
            } else {
                assert_eq!(&value, before.get(key), "{} changed {key}", field.key);
            }
        }
    }
    assert_eq!(overrides, 22);
}

#[test]
fn an_override_outside_the_limits_of_post_process_is_refused() {
    let mut volume = PostProcessVolume::default();
    let mut set = |value: Json| {
        let patch = json_object! { "ColorGrading.Saturation": value };
        let result = volume.patch(&patch, FieldFilter::Saved);
        (result.is_ok(), volume.color_grading.saturation)
    };
    assert_eq!(set(Json::from(5.0)), (false, None));
    assert_eq!(set(Json::from(0.5)), (true, Some(0.5)));
    assert_eq!(set(Json::Null), (true, None));
}

#[test]
fn an_effect_that_the_camera_has_off_fades_in_from_nothing() {
    let mut look = PostProcess::default();
    look.bloom.intensity_scale = 2.0;
    look.color_grading.saturation = 0.0;

    // Only when the volume sets its strength.
    let mut volume = PostProcessVolume::default();
    volume.bloom.scatter_fraction = Some(0.1);
    volume.ao.radius_m = Some(2.0);
    volume.blend_over(&mut look, 1.0);
    assert!(!look.bloom.enabled && !look.ao.enabled);
    assert!(!look.motion_blur.enabled && !look.color_grading.enabled);

    volume.bloom.intensity_scale = Some(1.0);
    volume.color_grading.saturation = Some(0.5);
    volume.ao.power_exponent = Some(2.0);
    volume.motion_blur.shutter_fraction = Some(0.5);
    volume.blend_over(&mut look, 0.1);
    assert!(look.bloom.enabled && look.ao.enabled);
    assert!(look.motion_blur.enabled && look.color_grading.enabled);
    assert!(is_near(look.bloom.intensity_scale, 0.1));
    assert!(is_near(look.color_grading.saturation, 0.95));
    assert!(is_near(look.ao.power_exponent, 0.2));
    assert!(is_near(look.motion_blur.shutter_fraction, 0.05));
}
