use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::names::describe_unknown_name;
use plana_core::reader::{JsonObjectReader, read_object};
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
    read_object(root, "", |object| {
        if object.required::<u32>("schema_version")? != SCHEMA_VERSION {
            return Err(object.error("schema_version", format!("expected {SCHEMA_VERSION}")));
        }
        require(object, "emitters")?;
        let effect = Effect {
            path: path.to_owned(),
            emitters: object.array("emitters", read_emitter)?,
            max_instances: object.get_or("max_instances", 16)?,
            cull_distance_m: object.get_or("cull_distance_m", 150.0)?,
        };
        if effect.max_instances == 0 {
            return Err(object.error("max_instances", "expected >= 1"));
        }
        if effect.cull_distance_m <= 0.0 {
            return Err(object.error("cull_distance_m", "expected > 0"));
        }
        if effect.emitters.is_empty() {
            return Err(object.error("emitters", "expected a list of at least one emitter"));
        }
        for (index, emitter) in effect.emitters.iter().enumerate() {
            let mut earlier = effect.emitters[..index].iter();
            if earlier.any(|other| other.name == emitter.name) {
                let key = format!("emitters[{index}].name");
                return Err(object.error(&key, "two emitters share this name"));
            }
        }
        Ok(effect)
    })
}

fn require(object: &Reader, key: &str) -> Result<()> {
    if object.has(key) {
        Ok(())
    } else {
        Err(object.error(key, "is required"))
    }
}

fn read_emitter(object: &Reader) -> Result<Emitter> {
    let mut emitter = Emitter {
        name: object.required("name")?,
        ..Emitter::default()
    };
    if emitter.name.is_empty() {
        return Err(object.error("name", "expected a non-empty name"));
    }
    require(object, "render")?;
    object.object("render", |render| read_render(render, &mut emitter))?;
    read_only_section(object, SectionKind::Emitter, &mut emitter)?;
    if matches!(emitter.render, Render::Mesh(_))
        && emitter.max_particles > MESH_EMITTER_MAX_PARTICLES
    {
        return Err(object.error(
            "max_particles",
            format!("a Mesh emitter draws at most {MESH_EMITTER_MAX_PARTICLES} particles"),
        ));
    }
    object.object("spawn", |spawn| {
        read_only_section(spawn, SectionKind::Spawn, &mut emitter)
    })?;
    read_modules(object, "init", SectionKind::Init, &mut emitter)?;
    read_modules(object, "update", SectionKind::Update, &mut emitter)?;
    Ok(emitter)
}

fn read_only_section(object: &Reader, kind: SectionKind, emitter: &mut Emitter) -> Result<()> {
    sections::of_kind(kind).try_for_each(|section| read_fields(object, section, emitter))
}

fn read_fields(object: &Reader, section: &Section, emitter: &mut Emitter) -> Result<()> {
    let values = (section.values)(emitter);
    for (index, field) in section.info.fields.iter().enumerate() {
        let Some(value) = object.find(field.key) else {
            if field.flags.required {
                return Err(object.error(field.key, "is required"));
            }
            continue;
        };
        if value.as_str() == Some("") {
            return Err(object.error(field.key, "expected a value, not an empty text"));
        }
        if value.is_number() && check_limits(field.minimum, field.maximum, value).is_err() {
            return Err(object.error(field.key, describe_limits(field)));
        }
        let written = values.write_field(index, value);
        written.map_err(|error| object.error(field.key, error.message))?;
    }
    Ok(())
}

fn describe_limits(field: &FieldInfo) -> String {
    match (field.minimum, field.maximum) {
        (Some(minimum), Some(maximum)) => format!("expected {minimum} to {maximum}"),
        (Some(minimum), None) => format!("expected >= {minimum}"),
        (None, maximum) => format!("expected <= {}", maximum.unwrap_or_default()),
    }
}

fn read_modules(
    object: &Reader,
    key: &str,
    kind: SectionKind,
    emitter: &mut Emitter,
) -> Result<()> {
    let mut listed = Vec::new();
    object.array(key, |module| {
        let name: String = module.required("type")?;
        let Some(section) = sections::find(kind, &name) else {
            let known: Vec<_> = sections::of_kind(kind)
                .map(|section| section.name)
                .collect();
            return Err(module.error("type", describe_unknown_name("value", &name, &known)));
        };
        if listed.contains(&name) {
            return Err(module.error("type", format!("module '{name}' is listed twice")));
        }
        let renderer = emitter.render.kind();
        if !section.applies_to(renderer) {
            let reason = match section.renderers {
                [only] => format!("{name} applies to a {} only", only.name()),
                _ => format!("{name} does not apply to a {}", renderer.name()),
            };
            return Err(module.error("type", reason));
        }
        listed.push(name);
        read_fields(module, section, emitter)
    })?;
    Ok(())
}

fn read_render(render: &Reader, emitter: &mut Emitter) -> Result<()> {
    let kind = render.required("type")?;
    emitter.render = Render::new(kind);
    check_distortion(render, kind)?;
    check_sprite_shape(render)?;
    check_keys_fit_renderer(render, kind)?;
    if let Some(section) = sections::find(SectionKind::Render, kind.name()) {
        read_fields(render, section, emitter)?;
    }
    for option in sections::of_kind(SectionKind::RenderOption) {
        render.object(option.name, |object| read_fields(object, option, emitter))?;
    }
    match &emitter.render {
        Render::Sprite(sprite) => check_texture_use(render, sprite),
        _ => Ok(()),
    }
}

fn check_keys_fit_renderer(render: &Reader, kind: RenderKind) -> Result<()> {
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
        return Err(render.error(key, reason));
    }
    Ok(())
}

fn is_set_to<T: NamedEnum>(object: &Reader, key: &str, value: T) -> bool {
    object
        .find(key)
        .is_some_and(|text| text.as_str() == Some(value.name()))
}

fn check_distortion(render: &Reader, kind: RenderKind) -> Result<()> {
    const STRENGTH: &str = "refraction_strength";
    if !is_set_to(render, "blend_mode", BlendMode::Distortion) {
        if render.has(STRENGTH) {
            return Err(render.error(STRENGTH, r#"needs "blend_mode": "Distortion""#));
        }
    } else if kind != RenderKind::Sprite {
        return Err(render.error("blend_mode", "Distortion applies to a Sprite only"));
    } else if is_set_to(render, "lighting", Lighting::Lit) {
        return Err(render.error(
            "lighting",
            "a Distortion sprite bends the view behind it and takes no light",
        ));
    } else if let Some(strength) = render.find(STRENGTH) {
        let is_in_range = strength
            .as_f32()
            .is_some_and(|strength| strength > 0.0 && strength <= MAX_REFRACTION_STRENGTH);
        if !is_in_range {
            return Err(render.error(
                STRENGTH,
                format!(
                    "expected more than 0 and at most {MAX_REFRACTION_STRENGTH} (a fraction of the view height)"
                ),
            ));
        }
    } else {
        return Err(render.error(STRENGTH, "is required"));
    }
    Ok(())
}

fn check_sprite_shape(render: &Reader) -> Result<()> {
    const STRETCH: &str = "velocity_stretch_sec";
    if render.has("standing") && render.has(STRETCH) {
        return Err(render.error(
            "standing",
            r#"has a fixed height, so it does not go with "velocity_stretch_sec""#,
        ));
    }
    if is_set_to(render, "facing", Facing::Effect)
        && let Some(key) = ["standing", STRETCH]
            .into_iter()
            .find(|key| render.has(key))
    {
        return Err(render.error(
            key,
            r#"does not go with "facing": "Effect", which lays the sprite across the effect's forward"#,
        ));
    }
    Ok(())
}

fn check_texture_use(render: &Reader, sprite: &Sprite) -> Result<()> {
    let has_texture = sprite.texture.is_some() || sprite.six_way_light.is_some();
    let mut plays_frames = false;
    if let Some(flipbook) = &sprite.flipbook {
        let frames = flipbook.columns * flipbook.rows;
        plays_frames = frames > 1;
        if !has_texture {
            return Err(render.error("flipbook", r#"needs a "texture""#));
        }
        if flipbook.skip_frames >= frames {
            return Err(render.error("flipbook", r#""skip_frames" leaves no frame to play"#));
        }
    }
    if render.has("uv_scroll") && (!has_texture || plays_frames) {
        return Err(render.error("uv_scroll", r#"needs a "texture" without a "flipbook""#));
    }
    if sprite.uv_distortion.is_some() && !has_texture {
        return Err(render.error("uv_distortion", r#"needs a "texture" to distort"#));
    }
    if render.has("emission_texture") && !has_texture {
        return Err(render.error(
            "emission_texture",
            r#"needs a "texture" whose frames it lights up"#,
        ));
    }
    Ok(())
}
