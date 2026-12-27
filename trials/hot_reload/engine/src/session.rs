//! A running game: its world, its systems and the tick, and how it goes on with other game code.

use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_world::scheduler::Scheduler;
use plana_world::system::{Stage, SystemStage};
use plana_world::time::FixedTime;
use plana_world::world::{Entities, World};

use crate::GameModule;
use crate::interaction::register_interaction;

const SEED: u64 = 7;

pub struct Session {
    world: World,
    systems: Scheduler,
    tick: u64,
}

impl Session {
    pub fn start(game: &dyn GameModule) -> Result<Self> {
        let mut session = Self::without_scene(game)?;
        plana_world::scene::load_scene(&mut session.world, &game.scene())?;
        Ok(session)
    }

    fn without_scene(game: &dyn GameModule) -> Result<Self> {
        let mut world = World::new(SEED);
        register_interaction(&mut world);
        game.register(&mut world);
        let mut systems = Scheduler::default();
        systems
            .add(SystemStage::Gameplay, |_: &Entities| {})
            .named("gameplay.interaction");
        game.add_systems(&mut systems);
        systems.build()?;
        Ok(Self {
            world,
            systems,
            tick: 0,
        })
    }

    pub fn run(&mut self, ticks: u64) -> Result<()> {
        for _ in 0..ticks {
            self.world.clear_messages();
            let time = FixedTime {
                tick: self.tick,
                ..FixedTime::default()
            };
            self.world.set_resource(time);
            for stage in SystemStage::all().filter(|stage| stage.rules().on_fixed_tick) {
                self.systems.run_stage(stage, &mut self.world)?;
            }
            self.world.sync_transforms();
            self.world.end_request_tick();
            self.tick += 1;
        }
        Ok(())
    }

    pub fn tick(&self) -> u64 {
        self.tick
    }

    pub fn world(&self) -> &World {
        &self.world
    }

    pub fn save(&self) -> Json {
        let entities = self.world.entities();
        let saved = entities
            .all()
            .into_iter()
            .map(|entity| self.world.entity_to_json(entity, FieldFilter::All));
        json_object! {
            "Tick": self.tick,
            "UuidCounter": self.world.uuid_counter(),
            "SceneName": &self.world.scene_name,
            "Resources": self.world.game_resources_to_json(FieldFilter::All),
            "Entities": Json::Array(saved.collect()),
        }
    }

    /// The game as it was saved, run by the code of `game`. What that code no longer knows is named in the list.
    pub fn restore(game: &dyn GameModule, saved: &Json) -> Result<(Self, Vec<String>)> {
        let mut session = Self::without_scene(game)?;
        let world = &mut session.world;
        let mut dropped = Vec::new();
        world.scene_name = saved.str_or("SceneName", "").to_owned();
        for entry in saved.get("Entities").elements() {
            let uuid = Uuid::parse(entry.str_or("Uuid", ""))
                .ok_or_else(|| Error::invalid("a saved entity has no UUID"))?;
            let entity = world
                .spawn_with_uuid(entry.str_or("Name", ""), uuid)
                .ok_or_else(|| {
                    Error::invalid(format!("two saved entities have the UUID {uuid}"))
                })?;
            let (mut authored, mut engine_state) = (Json::object(), Json::object());
            for (name, fields) in entry.get("Components").members() {
                let Some(pool) = world.pool_by_name(name) else {
                    dropped.push(name.clone());
                    continue;
                };
                let known = known_fields(pool.info(), fields, &mut dropped);
                if pool.is_owned() {
                    &mut engine_state
                } else {
                    &mut authored
                }
                .set(name, known);
            }
            world.patch_components_json(entity, &authored, FieldFilter::All)?;
            world.restore_engine_state_json(entity, &engine_state)?;
        }
        world.set_uuid_counter(saved.get("UuidCounter").as_u64().unwrap_or_default());
        for set in world
            .read_game_resources(saved.get("Resources"), FieldFilter::All)
            .context("saved resources")?
        {
            set(world);
        }
        session.tick = saved.get("Tick").as_u64().unwrap_or_default();
        world.set_resource(FixedTime {
            tick: session.tick,
            ..FixedTime::default()
        });
        dropped.sort();
        dropped.dedup();
        Ok((session, dropped))
    }
}

fn known_fields(
    info: &plana_core::reflect::TypeInfo,
    fields: &Json,
    dropped: &mut Vec<String>,
) -> Json {
    let mut known = Json::object();
    for (key, value) in fields.members() {
        if info.find_field(key).is_some() {
            known.set(key, value.clone());
        } else {
            dropped.push(format!("{}.{key}", info.name));
        }
    }
    known
}
