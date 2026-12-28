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
        r#"{"SchemaVersion": 1, "Emitters": [
            {"Name": "flash", "MaxParticles": 32,
             "Spawn": {"BurstCount": 6, "RatePerSec": 10.0, "DurationSec": 0.5},
             "Init": [
                {"Type": "Lifetime", "Sec": {"Random": [0.1, 0.3]}},
                {"Type": "SpawnSphere", "RadiusM": 0.2},
                {"Type": "ConeVelocity", "HalfAngleDeg": 20.0, "SpeedMps": 3.0},
                {"Type": "Size", "M": 0.12},
                {"Type": "Color", "Color": [1.0, 0.5, 0.25, 1.0]}],
             "Update": [
                {"Type": "Acceleration", "Mps2": [0.0, -9.81, 0.0]},
                {"Type": "Drag", "PerSec": 2.0},
                {"Type": "SizeOverLife", "Scale": {"OverLife": [[0.0, 1.0], [1.0, 0.0]]}},
                {"Type": "ColorOverLife", "Color":
                    {"Gradient": [[0.0, [1.0, 1.0, 1.0, 1.0]], [1.0, [1.0, 1.0, 1.0, 0.0]]]}}],
             "Render": {"Type": "Sprite", "BlendMode": "Additive", "Lighting": "Lit", "EmissiveNits": 5000.0,
                "SortPriority": 2}},
            {"Name": "smoke", "Render": {"Type": "Sprite"}}]}"#,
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
        r#"{"Update": [{"Type": "SizeOverLife", "Scale": {"OverLife": [[0.2, 1.0], [0.4, 3.0], [0.8, 2.0]]}}]}"#,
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
    effect.set("MaxInstances", 3);
    effect.set("CullDistanceM", 40.0);
    let parsed = parse(&effect);
    assert_eq!((parsed.max_instances, parsed.cull_distance_m), (3, 40.0));
    effect.set("MaxInstances", 0);
    assert_eq!(parse_error(&effect), "MaxInstances: expected >= 1");
    effect.set("MaxInstances", 3);
    effect.set("CullDistanceM", 0.0);
    assert_eq!(parse_error(&effect), "CullDistanceM: expected > 0");
}

#[test]
fn a_wrong_effect_file_names_the_place_of_its_first_problem() {
    let cases = [
        (
            r#"{"Init": [{"Type": "Spin"}]}"#,
            "Emitters[0].Init[0].Type: unknown value 'Spin' (known: Lifetime, SpawnSphere, SpawnRing, ConeVelocity, \
             Size, Color, Rotation)",
        ),
        (
            r#"{"Update": [{"Type": "Size"}]}"#,
            "Emitters[0].Update[0].Type: unknown value 'Size' (known: Acceleration, Drag, Turbulence, Vortex, \
             SizeOverLife, ColorOverLife, DepthCollision, Dissolve)",
        ),
        (
            r#"{"Init": [{"Type": "Size", "M": 0.1, "Color": 1.0}]}"#,
            "Emitters[0].Init[0]: unknown key 'Color'",
        ),
        (
            r#"{"Init": [{"Type": "Size"}]}"#,
            "Emitters[0].Init[0].M: is required",
        ),
        (
            r#"{"Init": [{"Type": "Size", "M": {"Random": [0.3, 0.1]}}]}"#,
            "Emitters[0].Init[0].M: Random: Min is larger than Max",
        ),
        (
            r#"{"Init": [{"Type": "Size", "M": {"Random": [0.3]}}]}"#,
            "Emitters[0].Init[0].M: Random must be [min, max]",
        ),
        (
            r#"{"Init": [{"Type": "Size", "M": {"OverLife": []}}]}"#,
            "Emitters[0].Init[0].M: 'Random' is required",
        ),
        (
            r#"{"Init": [{"Type": "Size", "M": {"Random": [1, 2], "Curve": 1}}]}"#,
            "Emitters[0].Init[0].M: an object here holds only 'Random'",
        ),
        (
            r#"{"Update": [{"Type": "SizeOverLife", "Scale": {"OverLife": [[0.5, 1.0], [0.2, 0.0]]}}]}"#,
            "Emitters[0].Update[0].Scale: OverLife[1]: life fractions must rise from 0 to 1",
        ),
        (
            r#"{"Update": [{"Type": "SizeOverLife", "Scale": {"OverLife": []}}]}"#,
            "Emitters[0].Update[0].Scale: OverLife must be 1 to 8 keys [life_fraction, value]",
        ),
        (
            r#"{"Update": [{"Type": "ColorOverLife", "Color": {"Gradient": [[0.5, 1.0]]}}]}"#,
            "Emitters[0].Update[0].Color: Gradient[0] must be [life_fraction, value]",
        ),
        (r#"{"Render": {"Type": "Beam"}}"#, "Emitters[0].Render.Type"),
        (
            r#"{"Init": [{"Type": "Size", "M": 0.1}, {"Type": "Size", "M": 0.2}]}"#,
            "Emitters[0].Init[1].Type: module 'Size' is listed twice",
        ),
        (r#"{"Name": ""}"#, "Emitters[0].Name: "),
        (
            r#"{"Spawn": {"BurstIntervalSec": -1.0}}"#,
            "Emitters[0].Spawn.BurstIntervalSec: expected >= 0",
        ),
    ];
    for (members, start) in cases {
        check_refused(members, start);
    }

    let mut old_version = one_emitter("{}");
    old_version.set("SchemaVersion", 0);
    assert!(parse_error(&old_version).starts_with("SchemaVersion"));
    let mut same_names = one_emitter("{}");
    let twice = same_names["Emitters"].elements()[0].clone();
    same_names["Emitters"].push(twice);
    assert_eq!(
        parse_error(&same_names),
        "Emitters[1].Name: two emitters share this name"
    );
    assert!(parse_error(&json(r#"{"SchemaVersion": 1, "Emitters": []}"#)).starts_with("Emitters"));
    assert!(parse_error(&json("[]")).contains("must be a JSON object"));
}

#[test]
fn the_depth_collision_module_sets_its_values() {
    let emitter = parse_emitter(
        r#"{"Update": [{"Type": "DepthCollision", "Bounce": 0.4, "Friction": 0.25, "LifetimeLoss": 0.1,
            "SurfaceThicknessM": 0.3}]}"#,
    );
    let collision = emitter.depth_collision.expect("the module is there");
    assert_eq!(collision.bounce, 0.4);
    assert_eq!(collision.friction, 0.25);
    assert_eq!(collision.lifetime_loss, 0.1);
    assert_eq!(collision.surface_thickness_m, 0.3);
    assert_eq!(parse_emitter("{}").depth_collision, None);

    check_refused(
        r#"{"Update": [{"Type": "DepthCollision", "Bounce": 1.5, "Friction": 0.25, "LifetimeLoss": 0.1,
            "SurfaceThicknessM": 0.3}]}"#,
        "Emitters[0].Update[0].Bounce: expected 0 to 1",
    );
    check_refused(
        r#"{"Update": [{"Type": "DepthCollision", "Bounce": 0.4, "Friction": 0.25, "LifetimeLoss": 0.1,
            "SurfaceThicknessM": 0.0}]}"#,
        "Emitters[0].Update[0].SurfaceThicknessM",
    );
    check_refused(
        r#"{"Update": [{"Type": "DepthCollision", "Bounce": 0.4, "LifetimeLoss": 0.1, "SurfaceThicknessM": 0.3}]}"#,
        "Emitters[0].Update[0].Friction: is required",
    );
}

#[test]
fn a_ring_a_vortex_a_delay_and_a_sprite_facing_the_effect_read() {
    let emitter = parse_emitter(
        r#"{"MovesWithEffect": true, "Spawn": {"BurstCount": 4, "DelaySec": 0.75},
            "Init": [{"Type": "SpawnRing", "RadiusM": 1.5, "WidthM": 0.2}],
            "Update": [{"Type": "Vortex", "PullMps2": 9.0, "SwirlMps2": 7.0, "EndRadiusM": 0.05}],
            "Render": {"Type": "Sprite", "Facing": "Effect"}}"#,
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
        r#"{"Render": {"Type": "Sprite", "Facing": "Effect", "VelocityStretchSec": 0.1}}"#,
        "Emitters[0].Render.VelocityStretchSec: does not go with",
    );
}

#[test]
fn turbulence_and_a_standing_sprite_read_their_values() {
    let emitter = parse_emitter(
        r#"{"Update": [{"Type": "Turbulence", "StrengthMps2": 3.0, "ScaleM": 0.4}],
            "Render": {"Type": "Sprite", "Standing": {"HeightRatio": 2.5}}}"#,
    );
    assert_eq!(emitter.turbulence.strength_mps2, 3.0);
    assert_eq!(emitter.turbulence.scale_m, 0.4);
    let standing = sprite(&emitter).standing.as_ref().expect("it stands");
    assert_eq!(standing.height_ratio, 2.5);
    assert_eq!(sprite(&Emitter::default()).standing, None);
    check_refused(
        r#"{"Update": [{"Type": "Turbulence", "StrengthMps2": 3.0, "ScaleM": 0.0}]}"#,
        "Emitters[0].Update[0].ScaleM",
    );
    check_refused(
        r#"{"Render": {"Type": "Sprite", "Standing": {"HeightRatio": 2.5}, "VelocityStretchSec": 0.1}}"#,
        "Emitters[0].Render.Standing: has a fixed",
    );
    check_refused(
        r#"{"Render": {"Type": "Ribbon", "Standing": {"HeightRatio": 2.5}}}"#,
        "Emitters[0].Render.Standing: applies to a Sprite",
    );
}

#[test]
fn a_sprite_takes_a_texture_a_flipbook_rotation_and_a_velocity_stretch() {
    let emitter = parse_emitter(
        r#"{"Init": [{"Type": "Rotation", "AngleDeg": {"Random": [0.0, 360.0]},
                "SpeedDegPerSec": {"Random": [-90.0, 90.0]}}],
            "Render": {"Type": "Sprite", "Texture": "engine://particles/textures/smoke_puff_4x4.png",
                "Flipbook": {"Columns": 4, "Rows": 4, "FramesPerSec": 12.0, "RandomStartFrame": true,
                    "SkipFrames": 5},
                "VelocityStretchSec": 0.02}}"#,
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
            r#"{"Flipbook": {"Columns": 2, "Rows": 2}}"#,
            r#"Flipbook: needs a "Texture""#,
        ),
        (
            r#"{"Texture": "engine://t", "Flipbook": {"Columns": 0, "Rows": 2}}"#,
            "Flipbook.Columns",
        ),
        (
            r#"{"Texture": "engine://t", "Flipbook": {"Columns": 2, "Rows": 2, "SkipFrames": 4}}"#,
            r#"Flipbook: "SkipFrames" leaves no frame"#,
        ),
        (
            r#"{"Texture": "engine://t", "Flipbook": {"Columns": 2}}"#,
            "Flipbook.Rows: is required",
        ),
        (r#"{"Texture": ""}"#, "Texture"),
        (r#"{"VelocityStretchSec": -1.0}"#, "VelocityStretchSec"),
        (
            r#"{"UvScroll": [1.0, 0.0]}"#,
            r#"UvScroll: needs a "Texture" without a "Flipbook""#,
        ),
        (
            r#"{"UvDistortion": {"Texture": "engine://t", "Strength": 0.1}}"#,
            r#"UvDistortion: needs a "Texture" to distort"#,
        ),
    ];
    for (render, start) in cases {
        check_sprite_refused(render, start);
    }
    check_refused(
        r#"{"Init": [{"Type": "Rotation", "AngleDeg": 10.0}]}"#,
        "Emitters[0].Init[0].SpeedDegPerSec: is required",
    );
}

#[track_caller]
fn check_sprite_refused(render: &str, start: &str) {
    let mut render = json(render);
    render.set("Type", "Sprite");
    let mut effect = one_emitter("{}");
    let Json::Array(emitters) = &mut effect["Emitters"] else {
        panic!("a list");
    };
    emitters[0].set("Render", render);
    let error = parse_error(&effect);
    assert!(
        error.starts_with(&format!("Emitters[0].Render.{start}")),
        "{error}"
    );
}

#[test]
fn a_distortion_sprite_needs_its_strength() {
    let emitter = parse_emitter(
        r#"{"Render": {"Type": "Sprite", "BlendMode": "Distortion", "RefractionStrength": 0.05}}"#,
    );
    assert_eq!(sprite(&emitter).refraction_strength, 0.05);
    let cases = [
        (
            r#"{"RefractionStrength": 0.05}"#,
            r#"RefractionStrength: needs "BlendMode": "Distortion""#,
        ),
        (
            r#"{"BlendMode": "Distortion"}"#,
            "RefractionStrength: is required",
        ),
        (
            r#"{"BlendMode": "Distortion", "RefractionStrength": 0.3}"#,
            "RefractionStrength: expected more than 0 and at most 0.2",
        ),
        (
            r#"{"BlendMode": "Distortion", "RefractionStrength": 0.1, "Lighting": "Lit"}"#,
            "Lighting: a Distortion sprite bends",
        ),
    ];
    for (render, start) in cases {
        check_sprite_refused(render, start);
    }
    check_refused(
        r#"{"Render": {"Type": "Ribbon", "BlendMode": "Distortion"}}"#,
        "Emitters[0].Render.BlendMode: Distortion applies to a Sprite only",
    );
}

#[test]
fn dissolve_scrolling_distortion_and_an_alpha_mask_read_on_a_sprite() {
    let dissolve = r#""Update": [{"Type": "Dissolve", "Texture": "engine://perlin", "EdgeWidth": 0.1,
        "Amount": {"OverLife": [[0.0, 0.0], [1.0, 1.0]]}, "EdgeColor": [1.0, 0.5, 0.2], "EdgeNits": 800.0}]"#;
    let emitter = parse_emitter(&format!(
        r#"{{{dissolve}, "Render": {{"Type": "Sprite", "Texture": "engine://perlin", "UvScroll": [0.0, 0.5],
            "UvDistortion": {{"Texture": "engine://voronoi", "Strength": 0.05, "Scroll": [0.1, 0.0]}},
            "AlphaMask": "engine://circle"}}}}"#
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
        &format!(r#"{{{dissolve}, "Render": {{"Type": "Ribbon"}}}}"#),
        "Emitters[0].Update[0].Type: Dissolve applies to a Sprite only",
    );
    check_refused(
        r#"{"Update": [{"Type": "Dissolve", "Amount": 1.0}]}"#,
        "Emitters[0].Update[0].Texture: is required",
    );
    check_refused(
        r#"{"Render": {"Type": "Ribbon", "AlphaMask": "engine://circle"}}"#,
        "Emitters[0].Render.AlphaMask: applies to a Sprite only",
    );
    check_sprite_refused(
        r#"{"Texture": "engine://t", "Flipbook": {"Columns": 2, "Rows": 2}, "UvScroll": [0.0, 1.0]}"#,
        r#"UvScroll: needs a "Texture" without a "Flipbook""#,
    );
}

#[test]
fn six_way_light_brings_its_own_textures() {
    let emitter = parse_emitter(
        r#"{"Render": {"Type": "Sprite",
            "Flipbook": {"Columns": 8, "Rows": 8, "MotionTexture": "engine://motion"},
            "SixWayLight": {"PositiveTexture": "engine://positive", "NegativeTexture": "engine://negative",
                "SelfShadowScale": 0.5}}}"#,
    );
    let look = sprite(&emitter);
    let light = look.six_way_light.as_ref().expect("it is there");
    assert_eq!(light.positive_texture.as_str(), "engine://positive");
    assert_eq!(light.negative_texture.as_str(), "engine://negative");
    assert_eq!(light.self_shadow_scale, 0.5);
    let flipbook = look.flipbook.as_ref().expect("it plays frames");
    assert_eq!(flipbook.motion_texture.as_deref(), Some("engine://motion"));
    check_sprite_refused(
        r#"{"SixWayLight": {"PositiveTexture": "engine://positive"}}"#,
        "SixWayLight.NegativeTexture: is required",
    );
}

#[test]
fn a_ribbon_draws_a_strip_without_sprite_only_keys() {
    let emitter = parse_emitter(
        r#"{"Init": [{"Type": "Size", "M": 0.2}],
            "Render": {"Type": "Ribbon", "BlendMode": "Additive",
                "Texture": "engine://particles/textures/spark_streak.png", "SortPriority": 2}}"#,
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
        r#"{"Render": {"Type": "Ribbon", "Texture": "engine://t", "Flipbook": {"Columns": 2, "Rows": 2}}}"#,
        "Emitters[0].Render.Flipbook: applies to a Sprite",
    );
    check_refused(
        r#"{"Render": {"Type": "Ribbon", "VelocityStretchSec": 0.1}}"#,
        "Emitters[0].Render.VelocityStretchSec: applies to a Sprite",
    );
    check_refused(
        r#"{"Init": [{"Type": "Rotation", "AngleDeg": 10.0, "SpeedDegPerSec": 0.0}], "Render": {"Type": "Ribbon"}}"#,
        "Emitters[0].Init[0].Type: Rotation does not apply to a Ribbon",
    );
}

#[test]
fn a_mesh_renderer_names_a_mesh_and_leaves_the_look_to_its_material() {
    let emitter = parse_emitter(
        r#"{"Init": [{"Type": "Rotation", "AngleDeg": 0.0, "SpeedDegPerSec": 360.0}],
            "Render": {"Type": "Mesh", "Mesh": "engine://primitives/box",
                "Material": "engine://materials/checker"}}"#,
    );
    let Render::Mesh(Mesh { mesh, material }) = &emitter.render else {
        panic!("a mesh");
    };
    assert_eq!(mesh.as_str(), "engine://primitives/box");
    assert_eq!(material.as_deref(), Some("engine://materials/checker"));
    assert_eq!(emitter.rotation.speed_deg_per_sec.min, 360.0);

    let cases = [
        (r#"{"Type": "Mesh"}"#, "Mesh: is required"),
        (r#"{"Type": "Mesh", "Mesh": ""}"#, "Mesh: expected"),
        (
            r#"{"Type": "Mesh", "Mesh": "m", "BlendMode": "Additive"}"#,
            "BlendMode: applies to a Sprite or a Ribbon, not a Mesh",
        ),
        (
            r#"{"Type": "Mesh", "Mesh": "m", "Texture": "t"}"#,
            "Texture: applies to a Sprite or a Ribbon, not a Mesh",
        ),
        (
            r#"{"Type": "Sprite", "Mesh": "m"}"#,
            "Mesh: applies to a Mesh only",
        ),
        (
            r#"{"Type": "Ribbon", "Material": "m"}"#,
            "Material: applies to a Mesh only",
        ),
    ];
    for (render, start) in cases {
        check_refused(
            &format!(r#"{{"Render": {render}}}"#),
            &format!("Emitters[0].Render.{start}"),
        );
    }
    check_refused(
        r#"{"MaxParticles": 4097, "Render": {"Type": "Mesh", "Mesh": "engine://m"}}"#,
        "Emitters[0].MaxParticles: a Mesh emitter draws at most 4096",
    );
    check_refused(
        r#"{"Update": [{"Type": "DepthCollision", "Bounce": 0.5, "Friction": 0.2, "LifetimeLoss": 0.0,
            "SurfaceThicknessM": 0.5}], "Render": {"Type": "Mesh", "Mesh": "engine://m"}}"#,
        "Emitters[0].Update[0].Type: DepthCollision does not apply to a Mesh",
    );
}

#[test]
fn a_hollow_cone_an_emission_texture_and_a_light_read_their_values() {
    let cone = r#""Init": [{"Type": "ConeVelocity", "HalfAngleDeg": 90.0, "InnerHalfAngleDeg": 80.0, "SpeedMps": 4.0}]"#;
    let emitter = parse_emitter(&format!(
        r#"{{{cone}, "Render": {{"Type": "Sprite", "Texture": "engine://particles/textures/smoke_puff_4x4.png",
            "EmissionTexture": "engine://particles/textures/explosion_4x4.png"}}}}"#
    ));
    assert_eq!(emitter.cone_velocity.inner_half_angle_deg.0, 80.0);
    assert_eq!(
        sprite(&emitter).emission_texture.as_deref(),
        Some("engine://particles/textures/explosion_4x4.png")
    );
    check_sprite_refused(
        r#"{"EmissionTexture": "engine://particles/textures/explosion_4x4.png"}"#,
        r#"EmissionTexture: needs a "Texture""#,
    );

    let light = r#""Render": {"Type": "Light", "IntensityLm": 5000.0, "RangeM": 12.0}"#;
    let emitter = parse_emitter(&format!(
        r#"{{"Init": [{{"Type": "Lifetime", "Sec": 0.5}}], {light}}}"#
    ));
    let Render::Light(read) = &emitter.render else {
        panic!("a light");
    };
    assert_eq!((read.intensity_lm, read.range_m), (5000.0, 12.0));
    assert!(!read.cast_shadows);
    check_refused(&format!("{{{cone}, {light}}}"), "Emitters[0].Init[0]");
}

#[test]
fn an_effect_gives_light_when_it_glows_or_adds_its_color() {
    for (render, gives_light) in [
        (r#""BlendMode": "Additive""#, true),
        (r#""EmissiveNits": 10.0"#, true),
        (r#""EmissiveNits": 0.0"#, false),
    ] {
        let root = one_emitter(&format!(r#"{{"Render": {{"Type": "Sprite", {render}}}}}"#));
        assert_eq!(parse(&root).gives_light(), gives_light, "{render}");
    }
}
