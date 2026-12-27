//! Debug lines, light units, poses between ticks and the drawn sun.

use std::f32::consts::PI;

use plana_core::angle::Degrees;
use plana_core::math::{Mat4, Quat, Vec3, Vec4, WorldPosition};
use plana_core::uuid::Uuid;
use plana_world::components::{
    Camera, DirectionalLight, GlobalTransform, PreviousGlobalTransformRuntime, RUNTIME_WRITE,
    Transform, Visibility, VisibilityMode,
};
use plana_world::debug_draw::{DebugDraw, LineStyle};
use plana_world::draw_pose::{DrawPoses, DrawnCamera};
use plana_world::entity::EntityId;
use plana_world::light_units::{
    SUNNY_DAY_EV100, candela_from_lumens, exposure_from_ev100, spot_lumens_from_fixture_lumens,
    weighted_exposure,
};
use plana_world::query::Query;
use plana_world::skinning::SkinningPalette;
use plana_world::time::FrameTime;
use plana_world::world::World;

use crate::{attach, parse};

const RED: Vec4 = Vec4::new(1.0, 0.0, 0.0, 1.0);

#[track_caller]
fn near(value: f64, expected: f64) {
    assert!(
        (value - expected).abs() <= 1e-5 * expected.abs().max(1.0),
        "{value} is not {expected}"
    );
}

#[test]
fn the_lines_of_a_wire_capsule_lie_on_it_and_reach_both_round_ends() {
    let center = WorldPosition::new(5.0, 2.0, -3.0);
    let (radius, half_height) = (0.35_f64, 0.55_f64);
    let on_its_side = Quat::from_axis_angle(Vec3::new(0.0, 0.0, 1.0), PI / 2.0);
    let mut debug = DebugDraw::default();
    let style = LineStyle::color(RED);
    debug.wire_capsule(center, 0.35, 0.55, on_its_side, style);
    let offsets: Vec<_> = debug
        .lines()
        .iter()
        .flat_map(|line| [line.start, line.end])
        .map(|point| point.offset_from(center))
        .collect();
    for offset in &offsets {
        let beyond = offset.x - offset.x.clamp(-half_height, half_height);
        near(beyond.hypot(offset.y).hypot(offset.z), radius);
    }
    near(offsets.iter().map(|o| o.x).fold(0.0, f64::min), -0.9);
    near(offsets.iter().map(|o| o.x).fold(0.0, f64::max), 0.9);
}

#[test]
fn the_head_of_an_arrow_is_behind_its_tip_and_as_wide_sideways_as_upward() {
    let start = WorldPosition::new(1.0, 1.0, 1.0);
    let style = LineStyle::color(RED);
    for direction in [Vec3::FORWARD, Vec3::RIGHT, Vec3::UP] {
        let mut debug = DebugDraw::default();
        let end = start.translated(direction * 2.0);
        debug.arrow(start, end, 0.5, style);
        assert_eq!(debug.lines().len(), 5);
        for line in &debug.lines()[1..] {
            let from_tip = line.end.offset_from(end).as_vec3();
            let along = from_tip.dot(direction);
            near(along.into(), -0.5);
            near((from_tip - direction * along).length().into(), 0.2);
        }
    }
    let mut point = DebugDraw::default();
    point.arrow(start, start, 0.5, style);
    assert_eq!(point.lines().len(), 1);
}

#[test]
fn a_debug_line_stays_as_many_frames_as_it_says() {
    let mut world = World::new(1);
    let debug = world.service_mut::<DebugDraw>().unwrap();
    let place = WorldPosition::default();
    let style = LineStyle::color(RED);
    debug.line(place, place, style);
    debug.line(place, place, style.for_frames(3));
    debug.line(place, place, style.until_cleared());
    let counts = [(); 4].map(|()| {
        debug.end_frame();
        debug.lines().len()
    });
    assert_eq!(counts, [2, 2, 1, 1]);
    world.clear();
    assert!(world.service::<DebugDraw>().unwrap().lines().is_empty());
}

#[test]
fn light_units_convert() {
    near(exposure_from_ev100(0.0).into(), 1.0 / 1.2);
    near(exposure_from_ev100(15.0).into(), 1.0 / (1.2 * 32768.0));
    let night = exposure_from_ev100(6.5);
    let day = exposure_from_ev100(SUNNY_DAY_EV100);
    near((weighted_exposure(night, 1.0) / night).into(), 1.0);
    near((weighted_exposure(night, 0.0) / day).into(), 1.0);
    near((weighted_exposure(night, 0.5) / day).into(), 16.0);
    near((weighted_exposure(day, 0.3) / day).into(), 1.0);
    near(candela_from_lumens(4.0 * PI).into(), 1.0);

    let lumens = spot_lumens_from_fixture_lumens(1000.0, Degrees(30.0));
    let fixture_candela = 1000.0 / (2.0 * PI * (1.0 - (PI / 6.0).cos()));
    near(candela_from_lumens(lumens).into(), fixture_candela.into());
    assert!(spot_lumens_from_fixture_lumens(1000.0, Degrees(10.0)) > lumens);
}

#[test]
fn a_scene_with_an_old_light_without_a_unit_does_not_load() {
    let old = parse(
        r#"{"SchemaVersion": 5, "Entities": [{"Uuid": "00000000-0000-4000-8000-00000000d004", "Name": "Lamp",
            "Components": {"PointLight": {"Intensity": 10.0}}}]}"#,
    );
    let mut world = World::new(1);
    assert!(plana_world::scene::load_scene(&mut world, &old).is_err());
}

fn place(world: &mut World, entity: EntityId, x: f64) {
    world.insert(entity, Transform::at(x, 0.0, 0.0));
}
fn show_at(world: &mut World, tick: u64, alpha: f64) {
    let time = FrameTime {
        latest_tick: tick,
        interpolation_alpha: alpha,
        ..FrameTime::default()
    };
    world.set_resource(time);
}
fn drawn_x(world: &mut World, entity: EntityId) -> f64 {
    let current = world.get::<GlobalTransform>(entity).unwrap().clone();
    let poses = world.split::<DrawPoses>();
    poses.resolve(entity, &current).position.x
}
/// Notes where everything is at the end of the tick, as the game loop does.
fn finish_tick(world: &mut World, tick: u64) {
    type Records<'w> = Query<'w, (EntityId, &'static mut PreviousGlobalTransformRuntime)>;
    world.sync_transforms();
    let places: Vec<_> = world
        .query::<(EntityId, &GlobalTransform)>()
        .iter()
        .map(|(entity, global)| (entity, global.clone(), world.is_shown(entity)))
        .collect();
    let mut records = world.split_with::<_, Records>(&RUNTIME_WRITE);
    for (entity, global, shown) in places {
        let (_, record) = records.get_mut(entity).unwrap();
        *record = PreviousGlobalTransformRuntime {
            position: global.position,
            rotation: global.rotation,
            scale: global.scale,
            teleport_serial: global.teleport_serial,
            tick,
            shown,
            ..PreviousGlobalTransformRuntime::default()
        };
    }
}

#[test]
fn between_two_ticks_an_entity_is_drawn_between_its_places() {
    let mut world = World::new(1);
    let [cart, flag] = ["Cart", "Flag"].map(|name| world.spawn(name));
    place(&mut world, cart, 0.0);
    place(&mut world, flag, 1.0);
    attach(&mut world, flag, cart);
    finish_tick(&mut world, 1);
    place(&mut world, cart, 10.0);
    world.sync_transforms();

    show_at(&mut world, 2, 0.25);
    near(drawn_x(&mut world, cart), 2.5);
    near(drawn_x(&mut world, flag), 3.5);
    show_at(&mut world, 2, 1.0);
    near(drawn_x(&mut world, cart), 10.0);
    // The places that are kept are not those of the tick before.
    show_at(&mut world, 5, 0.25);
    near(drawn_x(&mut world, cart), 10.0);

    show_at(&mut world, 2, 0.25);
    let teleported = Transform {
        teleport_serial: 1,
        ..Transform::at(10.0, 0.0, 0.0)
    };
    world.insert(cart, teleported);
    world.sync_transforms();
    near(drawn_x(&mut world, cart), 10.0);
}

#[test]
fn an_entity_that_was_hidden_a_tick_ago_appears_at_its_place() {
    let mut world = World::new(1);
    let ghost = world.spawn("Ghost");
    place(&mut world, ghost, 0.0);
    let show = |value| Visibility { value };
    world.insert(ghost, show(VisibilityMode::Hidden));
    finish_tick(&mut world, 1);
    world.insert(ghost, show(VisibilityMode::Visible));
    place(&mut world, ghost, 10.0);
    world.sync_transforms();
    show_at(&mut world, 2, 0.25);
    near(drawn_x(&mut world, ghost), 10.0);
}

#[test]
fn what_hangs_on_a_camera_ahead_of_the_ticks_is_drawn_with_it() {
    let mut world = World::new(1);
    let [camera, gun] = ["Camera", "Gun"].map(|name| world.spawn(name));
    place(&mut world, camera, 0.0);
    world.insert(camera, Camera::default());
    place(&mut world, gun, 1.0);
    attach(&mut world, gun, camera);
    world.sync_transforms();
    let ahead = DrawnCamera {
        entity: Some(camera),
        pose: GlobalTransform {
            position: WorldPosition::new(4.0, 0.0, 0.0),
            ..GlobalTransform::default()
        },
        ahead_of_ticks: true,
        ..DrawnCamera::default()
    };
    world.set_resource(ahead);
    show_at(&mut world, 1, 1.0);
    near(drawn_x(&mut world, gun), 5.0);
}

#[test]
fn the_drawn_sun_is_the_shown_one_with_the_lowest_uuid() {
    let mut world = World::new(1);
    let mut suns: Vec<_> = (1..=3_u8)
        .rev()
        .map(|number| {
            let uuid = Uuid::from_name(&number.to_string());
            let sun = world.spawn_with_uuid("Sun", uuid).unwrap();
            world.insert(sun, Transform::default());
            world.insert(sun, DirectionalLight::default());
            (uuid, sun)
        })
        .collect();
    suns.sort();
    world.sync_transforms();
    assert_eq!(world.find_drawn_sun(), Some(suns[0].1));
    let value = VisibilityMode::Hidden;
    world.insert(suns[0].1, Visibility { value });
    world.sync_transforms();
    assert_eq!(world.find_drawn_sun(), Some(suns[1].1));
}

#[test]
fn a_copy_of_a_palette_keeps_its_pose_when_the_next_one_is_written() {
    let mut live = SkinningPalette::default();
    live.edit().push(Mat4::IDENTITY);
    let drawn = live.clone();
    assert_eq!(live.revision(), drawn.revision());
    live.edit().clear();
    assert_ne!(live.revision(), drawn.revision());
    assert_eq!((live.matrices().len(), drawn.matrices().len()), (0, 1));
}

#[test]
fn a_palette_takes_turns_between_two_poses_without_new_memory() {
    let mut live = SkinningPalette::default();
    live.edit().push(Mat4::IDENTITY);
    let mut before = live.clone();
    let mut places = Vec::new();
    for _ in 0..4 {
        live.edit()[0] = Mat4::IDENTITY;
        places.push(live.matrices().as_ptr());
        before = live.clone();
    }
    assert_eq!(before.revision(), live.revision());
    assert_eq!((places[0], places[1]), (places[2], places[3]));
    assert_ne!(places[0], places[1]);
}
