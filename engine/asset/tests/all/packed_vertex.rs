use plana_asset::format::{OctahedralNormal, OctahedralTangent};
use plana_core::math::Vec3;

fn directions() -> impl Iterator<Item = Vec3> {
    let steps = || (-4..=4).map(|step| step as f32 / 4.0);
    let all = steps()
        .flat_map(move |x| steps().flat_map(move |y| steps().map(move |z| Vec3::new(x, y, z))));
    all.filter(|direction| *direction != Vec3::ZERO)
        .map(Vec3::normalize)
}

#[test]
fn a_packed_direction_is_off_by_less_than_a_hundredth_of_a_degree() {
    let limit = 0.01_f32.to_radians();
    for direction in directions() {
        let normal = OctahedralNormal::new(direction).direction();
        assert!(normal.distance(direction) < limit, "{direction:?}");
        for side in [1.0, -1.0] {
            let packed = OctahedralTangent::new(direction.extend(side).to_array());
            let [x, y, z, unpacked_side] = packed.direction_and_side();
            let tangent = Vec3::new(x, y, z);
            assert!(tangent.distance(direction) < limit, "{direction:?}");
            assert_eq!(unpacked_side, side);
        }
    }
}

#[test]
fn directions_without_a_length_become_the_usual_ones() {
    assert_eq!(
        OctahedralNormal::new(Vec3::ZERO),
        OctahedralNormal::new(Vec3::Y)
    );
    assert_eq!(
        OctahedralTangent::new([0.0, 0.0, 0.0, -1.0]),
        OctahedralTangent::new([1.0, 0.0, 0.0, -1.0])
    );
}
