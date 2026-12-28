//! What each object of an effect file may hold: the file reader, the Editor's rows and the schema an agent reads all
//! come from here.

use std::sync::LazyLock;

use plana_core::angle::Degrees;
use plana_core::asset_path::{MeshPath, TexturePath};
use plana_core::engine_assets::{DEFAULT_NOISE_TEXTURE, DEFAULT_PARTICLE_TEXTURE};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3, Vec4};
use plana_core::reflect::{FieldFilter, NamedEnum, Reflect, TypeInfo};

use crate::effect::{
    Acceleration, Color, ColorOverLife, ConeVelocity, DepthCollision, Dissolve, Drag, Emitter,
    Flipbook, Lifetime, Light, Mesh, Render, RenderKind, Ribbon, Rotation, SixWayLight, Size,
    SizeOverLife, Spawn, SpawnRing, SpawnSphere, Sprite, Standing, Turbulence, UvDistortion,
    Vortex,
};
use crate::values::{OverLife, Range};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SectionKind {
    /// The emitter itself.
    Emitter,
    Spawn,
    /// A module in the emitter's list of that name.
    Init,
    Update,
    /// "render" of that type.
    Render,
    /// An object inside "render".
    RenderOption,
}

/// `Reflect` for a struct that is known only while the program runs.
pub trait SectionValues {
    fn read_field(&self, index: usize) -> Json;
    /// Does not check the field's limits.
    fn write_field(&mut self, index: usize, value: &Json) -> Result<()>;
}

impl<T: Reflect> SectionValues for T {
    fn read_field(&self, index: usize) -> Json {
        Reflect::read_field(self, index, FieldFilter::All)
    }
    fn write_field(&mut self, index: usize, value: &Json) -> Result<()> {
        Reflect::write_field(self, index, value, FieldFilter::All)
    }
}

pub struct Section {
    pub kind: SectionKind,
    /// A module's or renderer's type, or a render option's key.
    pub name: &'static str,
    pub info: &'static TypeInfo,
    pub renderers: &'static [RenderKind],
    /// The values of an emitter that this section holds; what the emitter lacks is added.
    pub values: fn(&mut Emitter) -> &mut dyn SectionValues,
    pub defaults: Json,
    /// What the section holds when it is added to an emitter: its required values, and those that have to differ from
    /// the defaults to do anything.
    pub starts_with: Json,
}

impl Section {
    fn new<T: Reflect>(
        kind: SectionKind,
        renderers: &'static [RenderKind],
        example: &T,
        values: fn(&mut Emitter) -> &mut dyn SectionValues,
    ) -> Self {
        let info = T::info();
        let defaults = T::default().to_json(FieldFilter::All);
        let mut starts_with = example.to_json(FieldFilter::All);
        for field in &info.fields {
            if !field.flags.required && starts_with[field.key] == defaults[field.key] {
                starts_with.remove(field.key);
            }
        }
        Self {
            kind,
            name: info.name,
            info,
            renderers,
            values,
            defaults,
            starts_with,
        }
    }

    /// Of a Sprite; `key` is its field in `Sprite`.
    fn new_render_option<T: Reflect>(
        key: &'static str,
        example: &T,
        values: fn(&mut Emitter) -> &mut dyn SectionValues,
    ) -> Self {
        let section = Self::new(SectionKind::RenderOption, SPRITE, example, values);
        Self {
            name: key,
            ..section
        }
    }

    pub fn applies_to(&self, renderer: RenderKind) -> bool {
        self.renderers.contains(&renderer)
    }

    pub fn json_schema(&self) -> Json {
        let mut schema = self.info.json_schema();
        let properties = &mut schema["properties"];
        for (key, default) in self.defaults.members() {
            properties[key].set("default", default.clone());
        }
        let renderers: Vec<_> = self.renderers.iter().map(|kind| kind.name()).collect();
        schema.set("renderers", renderers);
        schema.set("starts_with", self.starts_with.clone());
        schema
    }
}

const ANY: &[RenderKind] = &[
    RenderKind::Sprite,
    RenderKind::Ribbon,
    RenderKind::Mesh,
    RenderKind::Light,
];
/// A Light stays at the effect, so nothing moves or sizes it.
const MOVING: &[RenderKind] = &[RenderKind::Sprite, RenderKind::Ribbon, RenderKind::Mesh];
const SPRITE: &[RenderKind] = &[RenderKind::Sprite];

fn sprite(emitter: &mut Emitter) -> &mut Sprite {
    if !matches!(emitter.render, Render::Sprite(_)) {
        emitter.render = Render::default();
    }
    match &mut emitter.render {
        Render::Sprite(sprite) => sprite,
        _ => unreachable!("it was just made one"),
    }
}

macro_rules! render_values {
    ($kind:ident) => {
        |emitter| {
            if emitter.render.kind() != RenderKind::$kind {
                emitter.render = Render::new(RenderKind::$kind);
            }
            match &mut emitter.render {
                Render::$kind(values) => values,
                _ => unreachable!("it was just made one"),
            }
        }
    };
}

static SECTIONS: LazyLock<Vec<Section>> = LazyLock::new(|| {
    use SectionKind::{Init, Update};
    let default_texture = || TexturePath::from_text(DEFAULT_PARTICLE_TEXTURE);
    let noise = || TexturePath::from_text(DEFAULT_NOISE_TEXTURE);
    vec![
        Section::new(SectionKind::Emitter, ANY, &Emitter::default(), |e| e),
        Section::new(SectionKind::Spawn, ANY, &Spawn::default(), |e| &mut e.spawn),
        Section::new(Init, ANY, &Lifetime::default(), |e| &mut e.lifetime),
        Section::new(Init, MOVING, &SpawnSphere { radius_m: 0.2 }, |e| {
            &mut e.spawn_sphere
        }),
        Section::new(
            Init,
            MOVING,
            &SpawnRing {
                radius_m: 0.5,
                ..SpawnRing::default()
            },
            |e| &mut e.spawn_ring,
        ),
        Section::new(
            Init,
            MOVING,
            &ConeVelocity {
                half_angle_deg: Degrees(20.0),
                speed_mps: Range { min: 0.5, max: 1.0 },
                ..ConeVelocity::default()
            },
            |e| &mut e.cone_velocity,
        ),
        Section::new(Init, MOVING, &Size::default(), |e| &mut e.size),
        Section::new(Init, ANY, &Color::default(), |e| &mut e.color),
        Section::new(
            Init,
            &[RenderKind::Sprite, RenderKind::Mesh],
            &Rotation {
                angle_deg: Range {
                    min: 0.0,
                    max: 360.0,
                },
                ..Rotation::default()
            },
            |e| &mut e.rotation,
        ),
        Section::new(
            Update,
            MOVING,
            &Acceleration {
                mps2: Vec3::new(0.0, -9.81, 0.0),
            },
            |e| &mut e.acceleration,
        ),
        Section::new(Update, MOVING, &Drag { per_sec: 1.0 }, |e| &mut e.drag),
        Section::new(
            Update,
            MOVING,
            &Turbulence {
                strength_mps2: 2.0,
                scale_m: 0.5,
            },
            |e| &mut e.turbulence,
        ),
        Section::new(
            Update,
            MOVING,
            &Vortex {
                pull_mps2: 10.0,
                swirl_mps2: 5.0,
                ..Vortex::default()
            },
            |e| &mut e.vortex,
        ),
        Section::new(
            Update,
            MOVING,
            &SizeOverLife {
                scale: OverLife::ramp(1.0, 0.0),
            },
            |e| &mut e.size_over_life,
        ),
        Section::new(
            Update,
            ANY,
            &ColorOverLife {
                color: OverLife::ramp(Vec4::splat(1.0), Vec4::new(1.0, 1.0, 1.0, 0.0)),
            },
            |e| &mut e.color_over_life,
        ),
        Section::new(
            Update,
            &[RenderKind::Sprite, RenderKind::Ribbon],
            &DepthCollision::default(),
            |e| e.depth_collision.get_or_insert_default(),
        ),
        Section::new(
            Update,
            SPRITE,
            &Dissolve {
                texture: noise(),
                amount: OverLife::ramp(0.0, 1.0),
                ..Dissolve::default()
            },
            |e| e.dissolve.get_or_insert_default(),
        ),
        Section::new(SectionKind::Render, SPRITE, &Sprite::default(), |e| {
            sprite(e)
        }),
        Section::new(
            SectionKind::Render,
            &[RenderKind::Ribbon],
            &Ribbon::default(),
            render_values!(Ribbon),
        ),
        Section::new(
            SectionKind::Render,
            &[RenderKind::Mesh],
            &Mesh {
                mesh: MeshPath::from_text("engine://primitives/box"),
                ..Mesh::default()
            },
            render_values!(Mesh),
        ),
        Section::new(
            SectionKind::Render,
            &[RenderKind::Light],
            &Light::default(),
            render_values!(Light),
        ),
        Section::new_render_option(
            "flipbook",
            &Flipbook {
                columns: 4,
                rows: 4,
                ..Flipbook::default()
            },
            |e| sprite(e).flipbook.get_or_insert_default(),
        ),
        Section::new_render_option(
            "six_way_light",
            &SixWayLight {
                positive_texture: default_texture(),
                negative_texture: default_texture(),
                ..SixWayLight::default()
            },
            |e| sprite(e).six_way_light.get_or_insert_default(),
        ),
        Section::new_render_option("standing", &Standing { height_ratio: 2.0 }, |e| {
            sprite(e).standing.get_or_insert_default()
        }),
        Section::new_render_option(
            "uv_distortion",
            &UvDistortion {
                texture: noise(),
                strength: 0.05,
                scroll: Vec2::new(0.0, 0.2),
            },
            |e| sprite(e).uv_distortion.get_or_insert_default(),
        ),
    ]
});

pub fn list() -> &'static [Section] {
    &SECTIONS
}
pub fn of_kind(kind: SectionKind) -> impl Iterator<Item = &'static Section> {
    SECTIONS.iter().filter(move |section| section.kind == kind)
}
pub fn find(kind: SectionKind, name: &str) -> Option<&'static Section> {
    of_kind(kind).find(|section| section.name == name)
}

/// The renderers whose "render" may have that key.
pub fn renderers_with_key(key: &str) -> Vec<RenderKind> {
    let has_key = |section: &&Section| match section.kind {
        SectionKind::Render => section.info.find_field(key).is_some(),
        SectionKind::RenderOption => section.name == key,
        _ => false,
    };
    let owners = list().iter().filter(has_key);
    owners
        .flat_map(|section| section.renderers.iter().copied())
        .collect()
}

/// Every value an effect may hold, in the shape of `patch::to_keyed`: per section its fields with their limits, the
/// renderers it works with, and the values it starts with when it is added.
pub fn json_schema() -> Json {
    let schemas_of = |kind| {
        let mut schemas = Json::object();
        for section in of_kind(kind) {
            schemas.set(section.name, section.json_schema());
        }
        schemas
    };
    json_object! {
        "emitter": schemas_of(SectionKind::Emitter)["Emitter"].clone(),
        "spawn": schemas_of(SectionKind::Spawn)["Spawn"].clone(),
        "init": schemas_of(SectionKind::Init),
        "update": schemas_of(SectionKind::Update),
        "render": schemas_of(SectionKind::Render),
        "render_options": schemas_of(SectionKind::RenderOption),
    }
}
