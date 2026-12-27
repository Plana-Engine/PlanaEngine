use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::names::describe_unknown_name;
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::{FieldInfo, NamedEnum, check_limits};

use crate::effect::{
    BlendMode, Effect, Emitter, Facing, Lighting, MAX_REFRACTION_STRENGTH,
    MESH_EMITTER_MAX_PARTICLES, Render, RenderKind, SCHEMA_VERSION, Sprite,
};
use crate::sections::{self, Section, SectionKind};

type Reader<'a> = JsonObjectReader<'a>;

pub fn parse_effect(root: &Json, path: &str) -> Result<Effect> {
    if !root.is_object() {
        return Err(Error::invalid("an effect file must be a JSON object"));
    }
    let mut effect = Effect {
        path: path.to_owned(),
        emitters: Vec::new(),
        max_instances: 16,
        cull_distance_m: 150.0,
    };
    let mut object = Reader::new(root, "");
    let mut version = SCHEMA_VERSION;
    object.read_required("SchemaVersion", &mut version);
    if version != SCHEMA_VERSION {
        object.fail("SchemaVersion", format!("expected {SCHEMA_VERSION}"));
    }
    if require(&mut object, "Emitters") {
        let emitters = &mut effect.emitters;
        object.read_array("Emitters", |object| emitters.push(read_emitter(object)));
    }
    object.read("MaxInstances", &mut effect.max_instances);
    if effect.max_instances == 0 {
        object.fail("MaxInstances", "expected >= 1");
    }
    object.read("CullDistanceM", &mut effect.cull_distance_m);
    if effect.cull_distance_m <= 0.0 {
        object.fail("CullDistanceM", "expected > 0");
    }
    if effect.emitters.is_empty() {
        object.fail("Emitters", "expected a list of at least one emitter");
    }
    for (index, emitter) in effect.emitters.iter().enumerate() {
        if effect.emitters[..index]
            .iter()
            .any(|other| other.name == emitter.name)
        {
            object.fail(
                &format!("Emitters[{index}].Name"),
                "two emitters share this name",
            );
        }
    }
    object.finish()?;
    Ok(effect)
}

fn require(object: &mut Reader, key: &str) -> bool {
    if !object.has(key) {
        object.fail(key, "is required");
    }
    object.has(key)
}

fn read_emitter(object: &mut Reader) -> Emitter {
    let mut emitter = Emitter::default();
    object.read_required("Name", &mut emitter.name);
    if emitter.name.is_empty() {
        object.fail("Name", "expected a non-empty name");
    }
    if require(object, "Render") {
        object.read_object("Render", |render| read_render(render, &mut emitter));
    }
    read_only_section(object, SectionKind::Emitter, &mut emitter);
    if matches!(emitter.render, Render::Mesh(_))
        && emitter.max_particles > MESH_EMITTER_MAX_PARTICLES
    {
        object.fail(
            "MaxParticles",
            format!("a Mesh emitter draws at most {MESH_EMITTER_MAX_PARTICLES} particles"),
        );
    }
    object.read_object("Spawn", |spawn| {
        read_only_section(spawn, SectionKind::Spawn, &mut emitter);
    });
    read_modules(object, "Init", SectionKind::Init, &mut emitter);
    read_modules(object, "Update", SectionKind::Update, &mut emitter);
    emitter
}

fn read_only_section(object: &mut Reader, kind: SectionKind, emitter: &mut Emitter) {
    for section in sections::of_kind(kind) {
        read_fields(object, section, emitter);
    }
}

fn read_fields(object: &mut Reader, section: &Section, emitter: &mut Emitter) {
    let values = (section.values)(emitter);
    for (index, field) in section.info.fields.iter().enumerate() {
        let Some(value) = object.find(field.key) else {
            if field.flags.required {
                object.fail(field.key, "is required");
            }
            continue;
        };
        if value.as_str() == Some("") {
            object.fail(field.key, "expected a value, not an empty text");
        } else if value.is_number() && check_limits(field.minimum, field.maximum, value).is_err() {
            object.fail(field.key, describe_limits(field));
        } else if let Err(error) = values.write_field(index, value) {
            object.fail(field.key, error.message);
        }
    }
}

fn describe_limits(field: &FieldInfo) -> String {
    match (field.minimum, field.maximum) {
        (Some(minimum), Some(maximum)) => format!("expected {minimum} to {maximum}"),
        (Some(minimum), None) => format!("expected >= {minimum}"),
        (None, maximum) => format!("expected <= {}", maximum.unwrap_or_default()),
    }
}

fn read_modules(object: &mut Reader, key: &str, kind: SectionKind, emitter: &mut Emitter) {
    let mut listed = Vec::new();
    object.read_array(key, |module| {
        let mut name = String::new();
        module.read_required("Type", &mut name);
        if module.has_error() {
            return;
        }
        let Some(section) = sections::find(kind, &name) else {
            let known: Vec<_> = sections::of_kind(kind)
                .map(|section| section.info.name)
                .collect();
            module.fail("Type", describe_unknown_name("value", &name, &known));
            return;
        };
        if listed.contains(&name) {
            module.fail("Type", format!("module '{name}' is listed twice"));
            return;
        }
        let renderer = emitter.render.kind();
        if section.applies_to(renderer) {
            read_fields(module, section, emitter);
        } else if let &[only] = section.renderers {
            module.fail("Type", format!("{name} applies to a {} only", only.name()));
        } else {
            let renderer = renderer.name();
            module.fail("Type", format!("{name} does not apply to a {renderer}"));
        }
        listed.push(name);
    });
}

fn read_render(render: &mut Reader, emitter: &mut Emitter) {
    let mut kind = RenderKind::Sprite;
    render.read_required("Type", &mut kind);
    if render.has_error() {
        return;
    }
    emitter.render = Render::new(kind);
    check_distortion(render, kind);
    check_sprite_shape(render);
    check_keys_fit_renderer(render, kind);
    if render.has_error() {
        return;
    }
    if let Some(section) = sections::find(SectionKind::Render, kind.name()) {
        read_fields(render, section, emitter);
    }
    for option in sections::of_kind(SectionKind::RenderOption) {
        render.read_object(option.info.name, |object| {
            read_fields(object, option, emitter);
        });
    }
    if let Render::Sprite(sprite) = &emitter.render {
        check_texture_use(render, sprite);
    }
}

fn check_keys_fit_renderer(render: &mut Reader, kind: RenderKind) {
    for key in render.keys() {
        let owners = sections::renderers_with_key(key);
        if owners.is_empty() || owners.contains(&kind) {
            continue;
        }
        let names: Vec<_> = owners
            .iter()
            .map(|owner| format!("a {}", owner.name()))
            .collect();
        let names = names.join(" or ");
        let reason = if owners.len() == 1 {
            format!("applies to {names} only")
        } else {
            format!("applies to {names}, not a {}", kind.name())
        };
        render.fail(key, reason);
        return;
    }
}

fn is_set_to<T: NamedEnum>(object: &Reader, key: &str, value: T) -> bool {
    object
        .find(key)
        .is_some_and(|text| text.as_str() == Some(value.name()))
}

fn check_distortion(render: &mut Reader, kind: RenderKind) {
    const STRENGTH: &str = "RefractionStrength";
    if !is_set_to(render, "BlendMode", BlendMode::Distortion) {
        if render.has(STRENGTH) {
            render.fail(STRENGTH, r#"needs "BlendMode": "Distortion""#);
        }
    } else if kind != RenderKind::Sprite {
        render.fail("BlendMode", "Distortion applies to a Sprite only");
    } else if is_set_to(render, "Lighting", Lighting::Lit) {
        render.fail(
            "Lighting",
            "a Distortion sprite bends the view behind it and takes no light",
        );
    } else if let Some(strength) = render.find(STRENGTH) {
        let is_in_range = strength
            .as_f32()
            .is_some_and(|strength| strength > 0.0 && strength <= MAX_REFRACTION_STRENGTH);
        if !is_in_range {
            render.fail(
                STRENGTH,
                format!(
                    "expected more than 0 and at most {MAX_REFRACTION_STRENGTH} (a fraction of the view height)"
                ),
            );
        }
    } else {
        render.fail(STRENGTH, "is required");
    }
}

fn check_sprite_shape(render: &mut Reader) {
    const STRETCH: &str = "VelocityStretchSec";
    if render.has("Standing") && render.has(STRETCH) {
        render.fail(
            "Standing",
            r#"has a fixed height, so it does not go with "VelocityStretchSec""#,
        );
    }
    if is_set_to(render, "Facing", Facing::Effect)
        && let Some(key) = ["Standing", STRETCH]
            .into_iter()
            .find(|key| render.has(key))
    {
        render.fail(
            key,
            r#"does not go with "Facing": "Effect", which lays the sprite across the effect's forward"#,
        );
    }
}

fn check_texture_use(render: &mut Reader, sprite: &Sprite) {
    let has_texture = sprite.texture.is_set() || sprite.six_way_light.is_some();
    let mut plays_frames = false;
    if let Some(flipbook) = &sprite.flipbook {
        let frames = flipbook.columns * flipbook.rows;
        plays_frames = frames > 1;
        if !has_texture {
            render.fail("Flipbook", r#"needs a "Texture""#);
        }
        if flipbook.skip_frames >= frames {
            render.fail("Flipbook", r#""SkipFrames" leaves no frame to play"#);
        }
    }
    if render.has("UvScroll") && (!has_texture || plays_frames) {
        render.fail("UvScroll", r#"needs a "Texture" without a "Flipbook""#);
    }
    if sprite.uv_distortion.is_some() && !has_texture {
        render.fail("UvDistortion", r#"needs a "Texture" to distort"#);
    }
    if render.has("EmissionTexture") && !has_texture {
        render.fail(
            "EmissionTexture",
            r#"needs a "Texture" whose frames it lights up"#,
        );
    }
}
