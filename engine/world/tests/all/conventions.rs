use plana_core::json_object;
use plana_core::reflect::{FieldFilter, Reflect, TypeInfo};
use plana_world::components::{Projection, SpotLight};

use crate::message;

#[test]
fn fields_with_physical_limits_declare_them() {
    let limits = |info: &TypeInfo, key: &str| {
        let field = info.find_field(key).unwrap();
        (field.minimum, field.maximum)
    };
    assert_eq!(
        limits(SpotLight::info(), "outer_cone_deg"),
        (Some(0.0), Some(90.0))
    );
    assert_eq!(limits(SpotLight::info(), "intensity_lm").0, Some(0.0));
    let (narrowest, widest) = limits(Projection::info(), "fov_y_deg");
    assert!(narrowest > Some(0.0) && widest < Some(180.0) && widest.is_some());
    let error = message(
        SpotLight::default().patch(&json_object! { "outer_cone_deg": 120.0 }, FieldFilter::All),
    );
    assert!(error.contains("allowed range is 0 to 90"), "{error}");
}
