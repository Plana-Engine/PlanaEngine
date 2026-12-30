//! The Model of the character window, the hero: its level, gear, skills and voice lines with the rules by which they
//! change, and how it poses. Nothing here knows of a window or a camera. A new hero is a new entity and needs no code.

use std::ops::Deref;

use plana_anim::components::{AnimationMontageRequest, Expression, MontageSlot};
use plana_core::angle::{Degrees, Radians};
use plana_core::math::{FloatExt, Quat, Vec3, smoothing_blend};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Sender};
use plana_world::{Component, Reflect};

pub(super) const MOST_STARS: u32 = 5;

/// UI showcase: a value of a hero
#[derive(Clone, Debug, Reflect)]
pub struct HeroStat {
    /// Its text is the key stat.<Name>, its picture icons/<Name>
    pub name: StringId,
    pub base: f32,
    pub per_level: f32,
    pub percent: bool,
}

/// UI showcase: a skill in the tree
#[derive(Clone, Debug, Reflect)]
pub struct HeroSkill {
    /// Its texts are the keys skill.<Name> and skill.<Name>.note
    pub name: StringId,
    /// Picture icons/<Icon>
    pub icon: StringId,
    /// The skill that has to be learned first
    pub after: Option<StringId>,
    pub level: u32,
    #[field(default = 1)]
    pub max_level: u32,
}

/// UI showcase: a voice line and the face that goes with it
#[derive(Clone, Debug, Reflect)]
pub struct HeroLine {
    /// Its title is the key line.<Name>, its text line.<hero>.<Name>
    pub name: StringId,
    /// Until the whole text is shown
    #[field(default = 3.0)]
    pub read_sec: f32,
    pub happy: f32,
    pub relaxed: f32,
    pub sad: f32,
    pub surprised: f32,
}

/// UI showcase: what a character is and can do; it goes on the entity that also has the 3D model
#[derive(Clone, Debug, Reflect, Component)]
pub struct Hero {
    /// Lower comes first in the list
    pub order: u32,
    /// Its texts are the keys hero.<Name> and hero.<Name>.title, its picture heroes/<Name>
    pub name: StringId,
    /// Its text is the key path.<Path>, its picture icons/<Path>
    pub path: StringId,
    /// Its text is the key element.<Element>, its picture icons/<Element>
    pub element: StringId,
    #[field(default = MOST_STARS)]
    pub stars: u32,
    #[field(default = 1)]
    pub level: u32,
    #[field(default = 1)]
    pub max_level: u32,
    /// Of what the next level takes, 0 to 1
    pub experience: f32,
    pub stats: Vec<HeroStat>,
    pub skill_points: u32,
    pub skills: Vec<HeroSkill>,
    /// The Kind of the HeroGear it holds
    pub gear: StringId,
    pub lines: Vec<HeroLine>,
}

/// UI showcase: how a hero stands when it is shown: it greets, turns as asked and shows the mood of the line it speaks
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Hero, Expression))]
pub struct HeroPose {
    /// Where the hero looks before it is turned
    pub yaw: Degrees,
    #[field(default = 6.0)]
    pub follow_per_sec: f32,
    /// Relaxed weight while it says nothing
    pub smile: f32,
    /// State of its animation graph, played every time it steps into view
    pub greeting: StringId,
    #[field(transient)]
    pub shown: bool,
    #[field(transient)]
    pub turn: Degrees,
    /// The one of its lines that it speaks
    #[field(transient)]
    pub line: Option<u32>,
    #[field(transient)]
    pub greeted: bool,
}

/// UI showcase: gear that a hero can hold
#[derive(Clone, Debug, Reflect, Component)]
pub struct HeroGear {
    pub order: u32,
    /// Its texts are the keys hero_gear.<Kind> and hero_gear.<Kind>.note, its picture cards/<Kind>
    pub kind: StringId,
    #[field(default = 3)]
    pub stars: u32,
    /// The value it raises
    pub stat: StringId,
    /// Added to that value
    pub amount: f32,
    pub percent: bool,
}

/// UI showcase: what all heroes share to go up in level
#[derive(Clone, Debug, Reflect, Component)]
pub struct HeroTraining {
    /// For levels
    pub materials: u32,
    #[field(default = 1)]
    pub materials_per_press: u32,
    /// Of a level
    #[field(default = 0.1)]
    pub experience_per_material: f32,
}

impl Hero {
    pub(super) fn find_skill(&self, name: StringId) -> Option<&HeroSkill> {
        self.skills.iter().find(|skill| skill.name == name)
    }
    pub(super) fn is_open(&self, skill: &HeroSkill) -> bool {
        let before = skill.after.and_then(|name| self.find_skill(name));
        before.is_none_or(|before| before.level > 0)
    }
    pub(super) fn learn(&mut self, skill: usize) {
        if self
            .skills
            .get(skill)
            .is_some_and(|skill| self.can_learn(skill))
        {
            self.skill_points -= 1;
            self.skills[skill].level += 1;
        }
    }
    pub(super) fn can_learn(&self, skill: &HeroSkill) -> bool {
        self.skill_points > 0 && skill.level < skill.max_level && self.is_open(skill)
    }
}

impl HeroTraining {
    pub(super) fn can_level_up(&self, hero: &Hero) -> bool {
        hero.level < hero.max_level && self.materials >= self.materials_per_press
    }
    pub(super) fn added_experience(&self) -> f32 {
        self.experience_per_material * self.materials_per_press as f32
    }

    /// How many levels the hero went up.
    pub(super) fn level_up(&mut self, hero: &mut Hero) -> u32 {
        if !self.can_level_up(hero) {
            return 0;
        }
        self.materials -= self.materials_per_press;
        hero.experience += self.added_experience();
        let before = hero.level;
        while hero.experience >= 1.0 && hero.level < hero.max_level {
            hero.experience -= 1.0;
            hero.level += 1;
        }
        if hero.level == hero.max_level {
            hero.experience = 0.0;
        }
        hero.level - before
    }
}

/// `H` is `&Hero` or `&mut Hero`.
pub(super) fn in_order<H: Deref<Target = Hero>>(heroes: impl Iterator<Item = H>) -> Vec<H> {
    let mut heroes: Vec<_> = heroes.collect();
    heroes.sort_by_key(|hero| hero.order);
    heroes
}

pub(super) fn gears_in_order<'a>(gears: impl Iterator<Item = &'a HeroGear>) -> Vec<&'a HeroGear> {
    let mut gears: Vec<_> = gears.collect();
    gears.sort_by_key(|gear| gear.order);
    gears
}

pub(super) fn holder_of<'a>(
    gear: StringId,
    mut heroes: impl Iterator<Item = &'a Hero>,
) -> Option<&'a Hero> {
    heroes.find(|hero| hero.gear == gear)
}

/// Gear that another hero holds changes places with the gear of this one, so nobody is left without any.
pub(super) fn equip(heroes: &mut [&mut Hero], hero: usize, gear: StringId) {
    let before = std::mem::replace(&mut heroes[hero].gear, gear);
    let others = heroes.iter_mut().enumerate();
    let holder = others
        .filter(|&(other, _)| other != hero)
        .find(|(_, other)| other.gear == gear);
    if let Some((_, holder)) = holder {
        holder.gear = before;
    }
}

pub(super) fn pose_heroes(
    entities: &Entities,
    time: Res<FixedTime>,
    mut heroes: Query<(
        EntityId,
        &Hero,
        &mut HeroPose,
        &mut Transform,
        &mut Expression,
    )>,
    mut montages: Sender<AnimationMontageRequest>,
) {
    for (entity, hero, pose, mut place, face) in &mut heroes {
        if pose.shown && !pose.greeted {
            montages.send(AnimationMontageRequest {
                target: entities.make_ref(entity),
                montage: Some(pose.greeting),
                slot: MontageSlot::FullBody,
            });
        }
        pose.greeted = pose.shown;

        let blend = smoothing_blend(pose.follow_per_sec, time.delta_sec);
        let line = pose.line.and_then(|line| hero.lines.get(line as usize));
        let [happy, relaxed, sad, surprised] = line.map_or([0.0, pose.smile, 0.0, 0.0], |line| {
            [line.happy, line.relaxed, line.sad, line.surprised]
        });
        face.happy_weight = face.happy_weight.lerp(happy, blend);
        face.relaxed_weight = face.relaxed_weight.lerp(relaxed, blend);
        face.sad_weight = face.sad_weight.lerp(sad, blend);
        face.surprised_weight = face.surprised_weight.lerp(surprised, blend);

        let facing = Quat::from_axis_angle(Vec3::Y, Radians::from(pose.yaw + pose.turn).0);
        place.edit(|place| place.rotation = place.rotation.slerp(facing, blend));
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Hero>();
    types.component::<HeroPose>();
    types.component::<HeroGear>();
    types.component::<HeroTraining>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, pose_heroes);
}
