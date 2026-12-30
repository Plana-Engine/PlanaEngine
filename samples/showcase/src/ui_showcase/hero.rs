//! The Model of the character window, and what a hero is: level, gear, skills, voice lines, and the rules by which they change. Nothing here knows of a window,
//! so a game puts `Hero` on its player character as it is. A new hero is a new entity and needs no code.

use std::ops::Deref;

use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::entity::EntityId;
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
        if self.can_learn(&self.skills[skill]) {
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

/// All heroes and all gear, in order. `H` is `&Hero` or `&mut Hero`.
pub(super) struct HeroParty<'a, H> {
    pub(super) heroes: Vec<H>,
    pub(super) gears: Vec<&'a HeroGear>,
}

impl<'a, H: Deref<Target = Hero>> HeroParty<'a, H> {
    /// `None` without a hero or gear, or with a hero that has no skill or voice line.
    pub(super) fn collect(
        heroes: impl Iterator<Item = H>,
        gears: impl Iterator<Item = &'a HeroGear>,
    ) -> Option<Self> {
        let mut heroes: Vec<_> = heroes.collect();
        let mut gears: Vec<_> = gears.collect();
        heroes.sort_by_key(|hero| hero.order);
        gears.sort_by_key(|gear| gear.order);
        let is_complete = !heroes.is_empty()
            && !gears.is_empty()
            && heroes
                .iter()
                .all(|hero| !hero.skills.is_empty() && !hero.lines.is_empty());
        is_complete.then_some(Self { heroes, gears })
    }

    pub(super) fn holder_of(&self, kind: StringId) -> Option<usize> {
        self.heroes.iter().position(|hero| hero.gear == kind)
    }
}

/// The hero at this place in the list, counted from 0.
pub(super) fn find_hero_at<'a>(
    place: u32,
    heroes: impl Iterator<Item = (EntityId, &'a Hero)>,
) -> Option<EntityId> {
    let mut heroes: Vec<_> = heroes.collect();
    heroes.sort_by_key(|(_, hero)| hero.order);
    heroes.get(place as usize).map(|(entity, _)| *entity)
}

impl HeroParty<'_, &mut Hero> {
    /// Gear that another hero holds changes places with the gear of this one, so nobody is left without any.
    pub(super) fn equip(&mut self, hero: usize, kind: StringId) {
        let before = std::mem::replace(&mut self.heroes[hero].gear, kind);
        let others = self.heroes.iter_mut().enumerate();
        let holder = others
            .filter(|&(other, _)| other != hero)
            .find(|(_, other)| other.gear == kind);
        if let Some((_, holder)) = holder {
            holder.gear = before;
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Hero>();
    types.component::<HeroGear>();
    types.component::<HeroTraining>();
}
