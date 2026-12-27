use std::f32::consts::{FRAC_PI_2, SQRT_2};

use plana_core::angle::Degrees;
use plana_core::math::{Quat, Vec2, Vec3, WorldPosition};
use plana_core::ui_draw::{NO_TEXTURE, UiDrawList};
use plana_editor::gizmo::{
    GizmoDrag, GizmoHandle, GizmoMode, GizmoPose, GizmoSettings, GizmoSnap, draw_gizmo, find_handle,
};
use plana_editor::viewport_view::ViewportView;
use plana_render::camera::Camera;

/// Looks at the origin from 10 m along +Z, so +X is right and +Y is up on screen, over 1000 pixels from (100, 50).
fn view() -> ViewportView {
    ViewportView {
        camera: Camera {
            world_origin: WorldPosition::new(0.0, 0.0, 10.0),
            forward: Vec3::FORWARD,
            aspect_ratio: 1.0,
            ..Camera::default()
        },
        min_pixels: Vec2::new(100.0, 50.0),
        size_pixels: Vec2::splat(1000.0),
    }
}
const CENTER: Vec2 = Vec2::new(600.0, 550.0);

const MOVE: GizmoSettings = settings(GizmoMode::Move);
const ROTATE: GizmoSettings = settings(GizmoMode::Rotate);
const SCALE: GizmoSettings = settings(GizmoMode::Scale);

const fn settings(mode: GizmoMode) -> GizmoSettings {
    GizmoSettings {
        mode,
        local_axes: false,
    }
}

#[track_caller]
fn assert_near(value: impl Into<f64>, wanted: impl Into<f64>) {
    let (value, wanted) = (value.into(), wanted.into());
    let allowed = wanted.abs().max(0.01) * 1.0e-2;
    assert!(
        (value - wanted).abs() <= allowed,
        "{value} instead of {wanted}"
    );
}

/// The pointer goes from one offset from the middle to another.
#[track_caller]
fn drag(
    settings: GizmoSettings,
    pose: GizmoPose,
    expected: GizmoHandle,
    [from, to]: [Vec2; 2],
    snap: GizmoSnap,
) -> GizmoPose {
    let view = view();
    let from = CENTER + from;
    assert_eq!(find_handle(&view, &pose, settings, from), Some(expected));
    let mut drag = GizmoDrag::new(&view, pose, settings, expected, from);
    assert_eq!(drag.handle(), expected);
    assert_eq!(drag.drag_to(&view, from, snap), None);
    drag.drag_to(&view, CENTER + to, snap).unwrap()
}

#[test]
fn a_ray_through_the_pixel_of_a_point_passes_the_point() {
    let view = view();
    let point = WorldPosition::new(1.5, -2.0, 3.0);
    let drawn = view.to_pixels(point).unwrap();
    assert!(drawn.x > CENTER.x && drawn.y > CENTER.y);
    let ray = view.ray_through(drawn);
    let toward = point.offset_from(ray.origin).as_vec3().normalize();
    assert!(toward.dot(ray.direction) > 0.999_99);
    assert_eq!(view.to_pixels(WorldPosition::new(0.0, 0.0, 11.0)), None);
}

#[test]
fn move_handles_keep_to_their_axis_or_plane_and_snap() {
    let meters_per_pixel = view().meters_per_pixel_at(WorldPosition::default());
    let free = GizmoSnap::default();
    let still = GizmoPose::default();

    let x_axis = [Vec2::new(60.0, 0.0), Vec2::new(160.0, -40.0)];
    let along_x = drag(MOVE, still, GizmoHandle::Axis(0), x_axis, free);
    assert_near(along_x.position.x, 100.0 * meters_per_pixel);
    assert_eq!((along_x.position.y, along_x.position.z), (0.0, 0.0));

    let y_axis = [
        Vec2::new(0.0, -60.0),
        Vec2::new(0.0, -60.0 - 1.1 / meters_per_pixel),
    ];
    let half_meters = GizmoSnap {
        move_m: 0.5,
        ..free
    };
    let snapped = drag(MOVE, still, GizmoHandle::Axis(1), y_axis, half_meters);
    assert_near(snapped.position.y, 1.0);

    let across = [Vec2::new(35.0, -35.0), Vec2::new(85.0, 65.0)];
    let on_plane = drag(MOVE, still, GizmoHandle::Plane(2), across, free);
    assert_near(on_plane.position.x, 50.0 * meters_per_pixel);
    assert_near(on_plane.position.y, -100.0 * meters_per_pixel);
    assert_eq!(on_plane.position.z, 0.0);

    let turned = GizmoPose {
        rotation: Quat::from_axis_angle(-Vec3::FORWARD, FRAC_PI_2),
        ..still
    };
    let own_axes = GizmoSettings {
        local_axes: true,
        ..MOVE
    };
    let up = [Vec2::new(0.0, -60.0), Vec2::new(0.0, -160.0)];
    let local = drag(own_axes, turned, GizmoHandle::Axis(0), up, free);
    assert_near(local.position.y, 100.0 * meters_per_pixel);
}

#[test]
fn rotation_follows_the_ring_and_scale_its_axis() {
    let free = GizmoSnap::default();
    // Between the other two rings, so only the ring around Z is under the pointer; the drag leaves it straight along
    // its edge.
    let on_ring = Vec2::new(1.0, -1.0) * (90.0 / SQRT_2);
    let along = Vec2::new(-1.0, -1.0) * (90.0 / SQRT_2);
    let quarter_steps = GizmoSnap {
        rotate: Degrees(15.0),
        ..free
    };
    for snap in [free, quarter_steps] {
        let path = [on_ring, on_ring + along];
        let turned = drag(
            ROTATE,
            GizmoPose::default(),
            GizmoHandle::Axis(2),
            path,
            snap,
        );
        assert_near(turned.rotation.w.acos().to_degrees() * 2.0, 45.0);
        assert!(turned.rotation.z > 0.0);
        assert_near(turned.rotation.x.hypot(turned.rotation.y), 0.0);
    }

    let start = GizmoPose {
        scale: Vec3::new(2.0, 3.0, 4.0),
        ..GizmoPose::default()
    };
    let wider = [Vec2::new(60.0, 0.0), Vec2::new(105.0, 0.0)];
    let wide = drag(SCALE, start, GizmoHandle::Axis(0), wider, free);
    assert_near(wide.scale.x, 3.0);
    assert_eq!(wide.scale.y, 3.0);
    let inward = [Vec2::ZERO, Vec2::new(-900.0, 900.0)];
    let tenths = GizmoSnap { scale: 0.1, ..free };
    let smallest = drag(SCALE, start, GizmoHandle::Center, inward, tenths);
    assert_near(smallest.scale.y, 0.3);
}

#[test]
fn it_draws_inside_the_view_and_nothing_for_an_entity_behind_the_camera() {
    let view = view();
    let mut drawn = UiDrawList::default();
    let behind = GizmoPose {
        position: WorldPosition::new(0.0, 0.0, 20.0),
        ..GizmoPose::default()
    };
    draw_gizmo(&mut drawn, &view, &behind, MOVE, None);
    assert!(drawn.is_empty());
    assert_eq!(find_handle(&view, &behind, MOVE, CENTER), None);

    for settings in [MOVE, ROTATE, SCALE] {
        drawn.clear();
        draw_gizmo(&mut drawn, &view, &GizmoPose::default(), settings, None);
        let [command] = drawn.commands[..] else {
            panic!("{} commands", drawn.commands.len());
        };
        assert_eq!(command.index_count as usize, drawn.indices.len());
        assert_eq!(command.texture, NO_TEXTURE);
        assert_eq!((command.scissor.x, command.scissor.width), (100, 1000));
        let mut places = drawn.vertices.iter().map(|vertex| vertex.position);
        assert!(places.all(|place| (place - CENTER).length() < 120.0));
    }
}

#[test]
fn a_ring_turns_with_a_pointer_that_goes_around_it_over_the_top_and_more_than_once() {
    let view = view();
    let on_ring = |degrees: f32| {
        let (sin, cos) = degrees.to_radians().sin_cos();
        CENTER + Vec2::new(cos, -sin) * 90.0
    };
    let pose = GizmoPose::default();
    let mut drag = GizmoDrag::new(&view, pose, ROTATE, GizmoHandle::Axis(2), on_ring(45.0));
    for step in 1_u8..=45 {
        let turned = f32::from(step) * 10.0;
        let pose = drag.drag_to(&view, on_ring(45.0 + turned), GizmoSnap::default());
        let wanted = Quat::from_axis_angle(-Vec3::FORWARD, turned.to_radians());
        let agreement = pose.unwrap().rotation.dot(wanted).abs();
        assert!(agreement > 0.9999, "after {turned} degrees");
    }
}
