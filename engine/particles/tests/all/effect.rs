use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_core::math::{Vec2, Vec3, Vec4};
use plana_particles::Effect;
use plana_particles::effect::{BlendMode, Emitter, Facing, Lighting, Mesh, Render, Sprite};
use plana_particles::values::OverLife;

use crate::{json, one_emitter};

fn parse(root: &Json) -> Effect {
    Effect::parse(root, "effect").unwrap_or_else(|error| panic!("{}", error.message))
}
fn parse_emitter(members: &str) -> Emitter {
    parse(&one_emitter(members)).emitters.remove(0)
}
fn parse_error(root: &Json) -> String {
    Effect::parse(root, "effect")
        .expect_err("the effect is wrong")
        .message
}
#[track_caller]
fn check_refused(members: &str, start: &str) {
    let error = parse_error(&one_emitter(members));
    assert!(error.starts_with(start), "{error}");
}
fn sprite(emitter: &Emitter) -> &Sprite {
    match &emitter.render {
        Render::Sprite(sprite) => sprite,
        other => panic!("{other:?}"),
    }
}

#[test]
fn an_effect_file_folds_its_modules_into_emitters() {
    let effect = parse(&json(
        r#"{"schema_version": 1, "emitters": [
            {"name": "flash", "max_particles": 32,
             "spawn": {"burst_count": 6, "rate_per_sec": 10.0, "duration_sec": 0.5},
             "init": [
                {"type": "Lifetime", "sec": {"random": [0.1, 0.3]}},
                {"type": "SpawnSphere", "radius_m": 0.2},
                {"type": "ConeVelocity", "half_angle_deg": 20.0, "speed_mps": 3.0},
                {"type": "Size", "m": 0.12},
                {"type": "Color", "color": [1.0, 0.5, 0.25, 1.0]}],
             "update": [
                {"type": "Acceleration", "mps2": [0.0, -9.81, 0.0]},
                {"type": "Drag", "per_sec": 2.0},
                {"type": "SizeOverLife", "scale": {"over_life": [[0.0, 1.0], [1.0, 0.0]]}},
                {"type": "ColorOverLife", "color":
                    {"gradient": [[0.0, [1.0, 1.0, 1.0, 1.0]], [1.0, [1.0, 1.0, 1.0, 0.0]]]}}],
             "render": {"type": "Sprite", "blend_mode": "Additive", "lighting": "Lit", "emissive_nits": 5000.0,
                "sort_priority": 2}},
            {"name": "smoke", "render": {"type": "Sprite"}}]}"#,
    ));
    let [flash, smoke] = effect.emitters.as_slice() else {
        panic!("two emitters");
    };
    assert_eq!(flash.name, "flash");
    assert_eq!(flash.max_particles, 32);
    assert_eq!(flash.spawn.burst_count, 6);
    assert_eq!(flash.spawn.rate_per_sec, 10.0);
    assert_eq!(flash.spawn.duration_sec, 0.5);
    assert_eq!((flash.lifetime.sec.min, flash.lifetime.sec.max), (0.1, 0.3));
    assert_eq!(flash.spawn_sphere.radius_m, 0.2);
    assert_eq!(flash.cone_velocity.half_angle_deg.0, 20.0);
    assert_eq!(flash.cone_velocity.speed_mps.min, 3.0);
    assert_eq!(flash.color.color.min.y, 0.5);
    assert_eq!(flash.acceleration.mps2.y, -9.81);
    assert_eq!(flash.drag.per_sec, 2.0);
    let look = sprite(flash);
    assert_eq!(look.blend_mode, BlendMode::Additive);
    assert_eq!(look.lighting, Lighting::Lit);
    assert_eq!(look.emissive_nits, 5000.0);
    assert_eq!(look.sort_priority, 2);
    assert_eq!(flash.size_over_life.scale.evaluate(0.25), 0.75);
    assert_eq!(flash.color_over_life.color.evaluate(0.5).w, 0.5);
    assert_eq!(flash.color_over_life.color.evaluate(2.0).w, 0.0);
    assert_eq!(smoke.spawn.burst_count, 0);
    assert_eq!(smoke.size_over_life.scale.evaluate(0.5), 1.0);
    assert!(effect.gives_light());
}

#[test]
fn a_curve_holds_its_ends_and_mixes_between_its_keys() {
    let emitter = parse_emitter(
        r#"{"update": [{"type": "SizeOverLife", "scale": {"over_life": [[0.2, 1.0], [0.4, 3.0], [0.8, 2.0]]}}]}"#,
    );
    let scale = &emitter.size_over_life.scale;
    for (life_fraction, expected) in [(0.0, 1.0), (0.2, 1.0), (0.3, 2.0), (0.4, 3.0), (0.6, 2.5)] {
        let found: f32 = scale.evaluate(life_fraction);
        assert!((found - expected).abs() < 1e-6, "{life_fraction}: {found}");
    }
    assert_eq!(scale.evaluate(1.0), 2.0);
    let none = OverLife::<Vec4>::default();
    assert_eq!(none.evaluate(0.5), Vec4::splat(1.0));
}

#[test]
fn an_effect_limits_its_instances_and_distance() {
    let mut effect = one_emitter("{}");
    let parsed = parse(&effect);
    assert_eq!((parsed.max_instances, parsed.cull_distance_m), (16, 150.0));
    effect.set("max_instances", 3);
    effect.set("cull_distance_m", 40.0);
    let parsed = parse(&effect);
    assert_eq!((parsed.max_instances, parsed.cull_distance_m), (3, 40.0));
    effect.set("max_instances", 0);
    assert_eq!(parse_error(&effect), "max_instances: expected >= 1");
    effect.set("max_instances", 3);
    effect.set("cull_distance_m", 0.0);
    assert_eq!(parse_error(&effect), "cull_distance_m: expected > 0");
}

#[test]
fn a_wrong_effect_file_names_the_place_of_its_first_problem() {
    let cases = [
        (
            r#"{"init": [{"type": "Spin"}]}"#,
            "emitters[0].init[0].type: unknown value 'Spin' (known: Lifetime, SpawnSphere, SpawnRing, ConeVelocity, \
             Size, Color, Rotation)",
        ),
        (
            r#"{"update": [{"type": "Size"}]}"#,
            "emitters[0].update[0].type: unknown value 'Size' (known: Acceleration, Drag, Turbulence, Vortex, \
             SizeOverLife, ColorOverLife, DepthCollision, Dissolve)",
        ),
        (
            r#"{"init": [{"type": "Size", "m": 0.1, "color": 1.0}]}"#,
            "emitters[0].init[0]: unknown key 'color'",
        ),
        (
            r#"{"init": [{"type": "Size"}]}"#,
            "emitters[0].init[0].m: is required",
        ),
        (
            r#"{"init": [{"type": "Size", "m": {"random": [0.3, 0.1]}}]}"#,
            "emitters[0].init[0].m: random: min is larger than max",
        ),
        (
            r#"{"init": [{"type": "Size", "m": {"random": [0.3]}}]}"#,
            "emitters[0].init[0].m: random must be [min, max]",
        ),
        (
            r#"{"init": [{"type": "Size", "m": {"over_life": []}}]}"#,
            "emitters[0].init[0].m: 'random' is required",
        ),
        (
            r#"{"init": [{"type": "Size", "m": {"random": [1, 2], "curve": 1}}]}"#,
            "emitters[0].init[0].m: an object here holds only 'random'",
        ),
        (
            r#"{"update": [{"type": "SizeOverLife", "scale": {"over_life": [[0.5, 1.0], [0.2, 0.0]]}}]}"#,
            "emitters[0].update[0].scale: over_life[1]: life fractions must rise from 0 to 1",
        ),
        (
            r#"{"update": [{"type": "SizeOverLife", "scale": {"over_life": []}}]}"#,
            "emitters[0].update[0].scale: over_life must be 1 to 8 keys [life_fraction, value]",
        ),
        (
            r#"{"update": [{"type": "ColorOverLife", "color": {"gradient": [[0.5, 1.0]]}}]}"#,
            "emitters[0].update[0].color: gradient[0] must be [life_fraction, value]",
        ),
        (r#"{"render": {"type": "Beam"}}"#, "emitters[0].render.type"),
        (
            r#"{"init": [{"type": "Size", "m": 0.1}, {"type": "Size", "m": 0.2}]}"#,
            "emitters[0].init[1].type: module 'Size' is listed twice",
        ),
        (r#"{"name": ""}"#, "emitters[0].name: "),
        (
            r#"{"spawn": {"burst_interval_sec": -1.0}}"#,
            "emitters[0].spawn.burst_interval_sec: expected >= 0",
        ),
    ];
    for (members, start) in cases {
        check_refused(members, start);
    }

    let mut old_version = one_emitter("{}");
    old_version.set("schema_version", 0);
    assert!(parse_error(&old_version).starts_with("schema_version"));
    let mut same_names = one_emitter("{}");
    let twice = same_names["emitters"].elements()[0].clone();
    same_names["emitters"].push(twice);
    assert_eq!(
        parse_error(&same_names),
        "emitters[1].name: two emitters share this name"
    );
    assert!(parse_error(&json(r#"{"schema_version": 1, "emitters": []}"#)).starts_with("emitters"));
    assert!(parse_error(&json("[]")).contains("must be a JSON object"));
}

#[test]
fn the_depth_collision_module_sets_its_values() {
    let emitter = parse_emitter(
        r#"{"update": [{"type": "DepthCollision", "bounce": 0.4, "friction": 0.25, "lifetime_loss": 0.1,
            "surface_thickness_m": 0.3}]}"#,
    );
    let collision = emitter.depth_collision.expect("the module is there");
    assert_eq!(collision.bounce, 0.4);
    assert_eq!(collision.friction, 0.25);
    assert_eq!(collision.lifetime_loss, 0.1);
    assert_eq!(collision.surface_thickness_m, 0.3);
    assert_eq!(parse_emitter("{}").depth_collision, None);

    check_refused(
        r#"{"update": [{"type": "DepthCollision", "bounce": 1.5, "friction": 0.25, "lifetime_loss": 0.1,
            "surface_thickness_m": 0.3}]}"#,
        "emitters[0].update[0].bounce: expected 0 to 1",
    );
    check_refused(
        r#"{"update": [{"type": "DepthCollision", "bounce": 0.4, "friction": 0.25, "lifetime_loss": 0.1,
            "surface_thickness_m": 0.0}]}"#,
        "emitters[0].update[0].surface_thickness_m",
    );
    check_refused(
        r#"{"update": [{"type": "DepthCollision", "bounce": 0.4, "lifetime_loss": 0.1, "surface_thickness_m": 0.3}]}"#,
        "emitters[0].update[0].friction: is required",
    );
}

#[test]
fn a_ring_a_vortex_a_delay_and_a_sprite_facing_the_effect_read() {
    let emitter = parse_emitter(
        r#"{"moves_with_effect": true, "spawn": {"burst_count": 4, "delay_sec": 0.75},
            "init": [{"type": "SpawnRing", "radius_m": 1.5, "width_m": 0.2}],
            "update": [{"type": "Vortex", "pull_mps2": 9.0, "swirl_mps2": 7.0, "end_radius_m": 0.05}],
            "render": {"type": "Sprite", "facing": "Effect"}}"#,
    );
    assert!(emitter.moves_with_effect);
    assert_eq!(emitter.spawn.delay_sec, 0.75);
    assert_eq!(emitter.spawn_ring.radius_m, 1.5);
    assert_eq!(emitter.spawn_ring.width_m, 0.2);
    assert_eq!(emitter.vortex.pull_mps2, 9.0);
    assert_eq!(emitter.vortex.swirl_mps2, 7.0);
    assert_eq!(emitter.vortex.end_radius_m, 0.05);
    assert_eq!(sprite(&emitter).facing, Facing::Effect);
    assert_eq!(sprite(&Emitter::default()).facing, Facing::Camera);
    check_refused(
        r#"{"render": {"type": "Sprite", "facing": "Effect", "velocity_stretch_sec": 0.1}}"#,
        "emitters[0].render.velocity_stretch_sec: does not go with",
    );
}

#[test]
fn turbulence_and_a_standing_sprite_read_their_values() {
    let emitter = parse_emitter(
        r#"{"update": [{"type": "Turbulence", "strength_mps2": 3.0, "scale_m": 0.4}],
            "render": {"type": "Sprite", "standing": {"height_ratio": 2.5}}}"#,
    );
    assert_eq!(emitter.turbulence.strength_mps2, 3.0);
    assert_eq!(emitter.turbulence.scale_m, 0.4);
    let standing = sprite(&emitter).standing.as_ref().expect("it stands");
    assert_eq!(standing.height_ratio, 2.5);
    assert_eq!(sprite(&Emitter::default()).standing, None);
    check_refused(
        r#"{"update": [{"type": "Turbulence", "strength_mps2": 3.0, "scale_m": 0.0}]}"#,
        "emitters[0].update[0].scale_m",
    );
    check_refused(
        r#"{"render": {"type": "Sprite", "standing": {"height_ratio": 2.5}, "velocity_stretch_sec": 0.1}}"#,
        "emitters[0].render.standing: has a fixed",
    );
    check_refused(
        r#"{"render": {"type": "Ribbon", "standing": {"height_ratio": 2.5}}}"#,
        "emitters[0].render.standing: applies to a Sprite",
    );
}

#[test]
fn a_sprite_takes_a_texture_a_flipbook_rotation_and_a_velocity_stretch() {
    let emitter = parse_emitter(
        r#"{"init": [{"type": "Rotation", "angle_deg": {"random": [0.0, 360.0]},
                "speed_deg_per_sec": {"random": [-90.0, 90.0]}}],
            "render": {"type": "Sprite", "texture": "engine://particles/textures/smoke_puff_4x4.png",
                "flipbook": {"columns": 4, "rows": 4, "frames_per_sec": 12.0, "random_start_frame": true,
                    "skip_frames": 5},
                "velocity_stretch_sec": 0.02}}"#,
    );
    assert_eq!(emitter.rotation.angle_deg.max, 360.0);
    assert_eq!(emitter.rotation.speed_deg_per_sec.min, -90.0);
    let look = sprite(&emitter);
    assert_eq!(
        look.texture.as_deref(),
        Some("engine://particles/textures/smoke_puff_4x4.png")
    );
    let flipbook = look.flipbook.as_ref().expect("it plays frames");
    assert_eq!((flipbook.columns, flipbook.rows), (4, 4));
    assert_eq!(flipbook.frames_per_sec, 12.0);
    assert!(flipbook.random_start_frame);
    assert_eq!(flipbook.skip_frames, 5);
    assert_eq!(look.velocity_stretch_sec, 0.02);
    assert_eq!(*sprite(&Emitter::default()), Sprite::default());
    assert!(Sprite::default().texture.is_none());

    let cases = [
        (
            r#"{"flipbook": {"columns": 2, "rows": 2}}"#,
            r#"flipbook: needs a "texture""#,
        ),
        (
            r#"{"texture": "engine://t", "flipbook": {"columns": 0, "rows": 2}}"#,
            "flipbook.columns",
        ),
        (
            r#"{"texture": "engine://t", "flipbook": {"columns": 2, "rows": 2, "skip_frames": 4}}"#,
            r#"flipbook: "skip_frames" leaves no frame"#,
        ),
        (
            r#"{"texture": "engine://t", "flipbook": {"columns": 2}}"#,
            "flipbook.rows: is required",
        ),
        (r#"{"texture": ""}"#, "texture"),
        (r#"{"velocity_stretch_sec": -1.0}"#, "velocity_stretch_sec"),
        (
            r#"{"uv_scroll": [1.0, 0.0]}"#,
            r#"uv_scroll: needs a "texture" without a "flipbook""#,
        ),
        (
            r#"{"uv_distortion": {"texture": "engine://t", "strength": 0.1}}"#,
            r#"uv_distortion: needs a "texture" to distort"#,
        ),
    ];
    for (render, start) in cases {
        check_sprite_refused(render, start);
    }
    check_refused(
        r#"{"init": [{"type": "Rotation", "angle_deg": 10.0}]}"#,
        "emitters[0].init[0].speed_deg_per_sec: is required",
    );
}

#[track_caller]
fn check_sprite_refused(render: &str, start: &str) {
    let mut render = json(render);
    render.set("type", "Sprite");
    let mut effect = one_emitter("{}");
    let Json::Array(emitters) = &mut effect["emitters"] else {
        panic!("a list");
    };
    emitters[0].set("render", render);
    let error = parse_error(&effect);
    assert!(
        error.starts_with(&format!("emitters[0].render.{start}")),
        "{error}"
    );
}

#[test]
fn a_distortion_sprite_needs_its_strength() {
    let emitter = parse_emitter(
        r#"{"render": {"type": "Sprite", "blend_mode": "Distortion", "refraction_strength": 0.05}}"#,
    );
    assert_eq!(sprite(&emitter).refraction_strength, 0.05);
    let cases = [
        (
            r#"{"refraction_strength": 0.05}"#,
            r#"refraction_strength: needs "blend_mode": "Distortion""#,
        ),
        (
            r#"{"blend_mode": "Distortion"}"#,
            "refraction_strength: is required",
        ),
        (
            r#"{"blend_mode": "Distortion", "refraction_strength": 0.3}"#,
            "refraction_strength: expected more than 0 and at most 0.2",
        ),
        (
            r#"{"blend_mode": "Distortion", "refraction_strength": 0.1, "lighting": "Lit"}"#,
            "lighting: a Distortion sprite bends",
        ),
    ];
    for (render, start) in cases {
        check_sprite_refused(render, start);
    }
    check_refused(
        r#"{"render": {"type": "Ribbon", "blend_mode": "Distortion"}}"#,
        "emitters[0].render.blend_mode: Distortion applies to a Sprite only",
    );
}

#[test]
fn dissolve_scrolling_distortion_and_an_alpha_mask_read_on_a_sprite() {
    let dissolve = r#""update": [{"type": "Dissolve", "texture": "engine://perlin", "edge_width": 0.1,
        "amount": {"over_life": [[0.0, 0.0], [1.0, 1.0]]}, "edge_color": [1.0, 0.5, 0.2], "edge_nits": 800.0}]"#;
    let emitter = parse_emitter(&format!(
        r#"{{{dissolve}, "render": {{"type": "Sprite", "texture": "engine://perlin", "uv_scroll": [0.0, 0.5],
            "uv_distortion": {{"texture": "engine://voronoi", "strength": 0.05, "scroll": [0.1, 0.0]}},
            "alpha_mask": "engine://circle"}}}}"#
    ));
    let read = emitter.dissolve.as_ref().expect("the module is there");
    assert_eq!(read.texture.as_str(), "engine://perlin");
    assert_eq!(read.amount.evaluate(0.5), 0.5);
    assert_eq!((read.edge_width, read.edge_nits), (0.1, 800.0));
    assert_eq!(read.edge_color, Vec3::new(1.0, 0.5, 0.2));
    assert!(!read.aligned);
    let look = sprite(&emitter);
    assert_eq!(look.uv_scroll, Vec2::new(0.0, 0.5));
    assert_eq!(look.alpha_mask.as_deref(), Some("engine://circle"));
    let distortion = look.uv_distortion.as_ref().expect("it is there");
    assert_eq!(distortion.texture.as_str(), "engine://voronoi");
    assert_eq!(distortion.strength, 0.05);
    assert_eq!(distortion.scroll, Vec2::new(0.1, 0.0));
    assert_eq!(Emitter::default().dissolve, None);

    check_refused(
        &format!(r#"{{{dissolve}, "render": {{"type": "Ribbon"}}}}"#),
        "emitters[0].update[0].type: Dissolve applies to a Sprite only",
    );
    check_refused(
        r#"{"update": [{"type": "Dissolve", "amount": 1.0}]}"#,
        "emitters[0].update[0].texture: is required",
    );
    check_refused(
        r#"{"render": {"type": "Ribbon", "alpha_mask": "engine://circle"}}"#,
        "emitters[0].render.alpha_mask: applies to a Sprite only",
    );
    check_sprite_refused(
        r#"{"texture": "engine://t", "flipbook": {"columns": 2, "rows": 2}, "uv_scroll": [0.0, 1.0]}"#,
        r#"uv_scroll: needs a "texture" without a "flipbook""#,
    );
}

#[test]
fn six_way_light_brings_its_own_textures() {
    let emitter = parse_emitter(
        r#"{"render": {"type": "Sprite",
            "flipbook": {"columns": 8, "rows": 8, "motion_texture": "engine://motion"},
            "six_way_light": {"positive_texture": "engine://positive", "negative_texture": "engine://negative",
                "self_shadow_scale": 0.5}}}"#,
    );
    let look = sprite(&emitter);
    let light = look.six_way_light.as_ref().expect("it is there");
    assert_eq!(light.positive_texture.as_str(), "engine://positive");
    assert_eq!(light.negative_texture.as_str(), "engine://negative");
    assert_eq!(light.self_shadow_scale, 0.5);
    let flipbook = look.flipbook.as_ref().expect("it plays frames");
    assert_eq!(flipbook.motion_texture.as_deref(), Some("engine://motion"));
    check_sprite_refused(
        r#"{"six_way_light": {"positive_texture": "engine://positive"}}"#,
        "six_way_light.negative_texture: is required",
    );
}

#[test]
fn a_ribbon_draws_a_strip_without_sprite_only_keys() {
    let emitter = parse_emitter(
        r#"{"init": [{"type": "Size", "m": 0.2}],
            "render": {"type": "Ribbon", "blend_mode": "Additive",
                "texture": "engine://particles/textures/spark_streak.png", "sort_priority": 2}}"#,
    );
    let Render::Ribbon(ribbon) = &emitter.render else {
        panic!("a ribbon");
    };
    assert_eq!(ribbon.blend_mode, BlendMode::Additive);
    assert_eq!(
        ribbon.texture.as_deref(),
        Some("engine://particles/textures/spark_streak.png")
    );
    assert_eq!(ribbon.sort_priority, 2);
    check_refused(
        r#"{"render": {"type": "Ribbon", "texture": "engine://t", "flipbook": {"columns": 2, "rows": 2}}}"#,
        "emitters[0].render.flipbook: applies to a Sprite",
    );
    check_refused(
        r#"{"render": {"type": "Ribbon", "velocity_stretch_sec": 0.1}}"#,
        "emitters[0].render.velocity_stretch_sec: applies to a Sprite",
    );
    check_refused(
        r#"{"init": [{"type": "Rotation", "angle_deg": 10.0, "speed_deg_per_sec": 0.0}], "render": {"type": "Ribbon"}}"#,
        "emitters[0].init[0].type: Rotation does not apply to a Ribbon",
    );
}

#[test]
fn a_mesh_renderer_names_a_mesh_and_leaves_the_look_to_its_material() {
    let emitter = parse_emitter(
        r#"{"init": [{"type": "Rotation", "angle_deg": 0.0, "speed_deg_per_sec": 360.0}],
            "render": {"type": "Mesh", "mesh": "engine://primitives/box",
                "material": "engine://materials/checker"}}"#,
    );
    let Render::Mesh(Mesh { mesh, material }) = &emitter.render else {
        panic!("a mesh");
    };
    assert_eq!(mesh.as_str(), "engine://primitives/box");
    assert_eq!(material.as_deref(), Some("engine://materials/checker"));
    assert_eq!(emitter.rotation.speed_deg_per_sec.min, 360.0);

    let cases = [
        (r#"{"type": "Mesh"}"#, "mesh: is required"),
        (r#"{"type": "Mesh", "mesh": ""}"#, "mesh: expected"),
        (
            r#"{"type": "Mesh", "mesh": "m", "blend_mode": "Additive"}"#,
            "blend_mode: applies to a Sprite or a Ribbon, not a Mesh",
        ),
        (
            r#"{"type": "Mesh", "mesh": "m", "texture": "t"}"#,
            "texture: applies to a Sprite or a Ribbon, not a Mesh",
        ),
        (
            r#"{"type": "Sprite", "mesh": "m"}"#,
            "mesh: applies to a Mesh only",
        ),
        (
            r#"{"type": "Ribbon", "material": "m"}"#,
            "material: applies to a Mesh only",
        ),
    ];
    for (render, start) in cases {
        check_refused(
            &format!(r#"{{"render": {render}}}"#),
            &format!("emitters[0].render.{start}"),
        );
    }
    check_refused(
        r#"{"max_particles": 4097, "render": {"type": "Mesh", "mesh": "engine://m"}}"#,
        "emitters[0].max_particles: a Mesh emitter draws at most 4096",
    );
    check_refused(
        r#"{"update": [{"type": "DepthCollision", "bounce": 0.5, "friction": 0.2, "lifetime_loss": 0.0,
            "surface_thickness_m": 0.5}], "render": {"type": "Mesh", "mesh": "engine://m"}}"#,
        "emitters[0].update[0].type: DepthCollision does not apply to a Mesh",
    );
}

#[test]
fn a_hollow_cone_an_emission_texture_and_a_light_read_their_values() {
    let cone = r#""init": [{"type": "ConeVelocity", "half_angle_deg": 90.0, "inner_half_angle_deg": 80.0, "speed_mps": 4.0}]"#;
    let emitter = parse_emitter(&format!(
        r#"{{{cone}, "render": {{"type": "Sprite", "texture": "engine://particles/textures/smoke_puff_4x4.png",
            "emission_texture": "engine://particles/textures/explosion_4x4.png"}}}}"#
    ));
    assert_eq!(emitter.cone_velocity.inner_half_angle_deg.0, 80.0);
    assert_eq!(
        sprite(&emitter).emission_texture.as_deref(),
        Some("engine://particles/textures/explosion_4x4.png")
    );
    check_sprite_refused(
        r#"{"emission_texture": "engine://particles/textures/explosion_4x4.png"}"#,
        r#"emission_texture: needs a "texture""#,
    );

    let light = r#""render": {"type": "Light", "intensity_lm": 5000.0, "range_m": 12.0}"#;
    let emitter = parse_emitter(&format!(
        r#"{{"init": [{{"type": "Lifetime", "sec": 0.5}}], {light}}}"#
    ));
    let Render::Light(read) = &emitter.render else {
        panic!("a light");
    };
    assert_eq!((read.intensity_lm, read.range_m), (5000.0, 12.0));
    assert!(!read.cast_shadows);
    check_refused(&format!("{{{cone}, {light}}}"), "emitters[0].init[0]");
}

#[test]
fn an_effect_gives_light_when_it_glows_or_adds_its_color() {
    for (render, gives_light) in [
        (r#""blend_mode": "Additive""#, true),
        (r#""emissive_nits": 10.0"#, true),
        (r#""emissive_nits": 0.0"#, false),
    ] {
        let root = one_emitter(&format!(r#"{{"render": {{"type": "Sprite", {render}}}}}"#));
        assert_eq!(parse(&root).gives_light(), gives_light, "{render}");
    }
}
