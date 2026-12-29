//! What the engine knows of itself that is not data of the world, for tools.

use plana_anim::engine::AnimationEngine;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, FieldValue, NamedEnum};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::inspect_camera_rigs;
use plana_gameplay::game_state::GameState;
use plana_gameplay::player::PlayerInputs;
use plana_physics::physics_world::PhysicsWorld;
use plana_rhi::Gpu;
use plana_world::entity::EntityId;

use super::Runtime;
use crate::sounds::inspect_sounds;

type Inspect = fn(&Runtime) -> Json;

const PARTS: &[(&str, Inspect)] = &[
    ("runtime", Runtime::inspect_run),
    ("world", |runtime| runtime.world.inspect()),
    ("render", Runtime::inspect_renderer),
    ("rhi", |runtime| {
        runtime.gpu().map_or(Json::Null, Gpu::inspect)
    }),
    ("platform", |runtime| runtime.platform.inspect()),
    ("vfs", |runtime| runtime.files.inspect()),
    ("watcher", |runtime| runtime.content.inspect_watcher()),
    ("asset", |runtime| runtime.assets.inspect()),
    ("hot_reload", Runtime::inspect_hot_reload),
    ("physics", |runtime| {
        let physics = runtime.world.resource::<PhysicsWorld>();
        physics.map_or(Json::Null, |physics| physics.inspect(&runtime.world))
    }),
    ("anim", |runtime| {
        let animation = runtime.world.service::<AnimationEngine>();
        animation.map_or(Json::Null, |animation| animation.inspect(&runtime.world))
    }),
    ("input", Runtime::inspect_input),
    ("camera_rig", |runtime| inspect_camera_rigs(&runtime.world)),
    ("game", Runtime::inspect_game),
    ("multiplayer", Runtime::inspect_multiplayer),
    ("audio", |runtime| inspect_sounds(&runtime.world)),
    ("ui", |runtime| runtime.ui().inspect()),
    ("systems", |runtime| runtime.systems.inspect()),
];

impl Runtime {
    /// The names that `inspect_part` takes.
    pub fn part_names() -> impl Iterator<Item = &'static str> {
        PARTS.iter().map(|(name, _)| *name)
    }

    /// `None` when the engine has no such part.
    pub fn inspect_part(&self, name: &str) -> Option<Json> {
        let (_, inspect) = PARTS.iter().find(|(part, _)| *part == name)?;
        Some(inspect(self))
    }

    /// What physics and animation keep of the entity besides its components.
    pub fn inspect_entity(&self, entity: EntityId) -> Json {
        let physics = self.world.resource::<PhysicsWorld>();
        let animation = self.world.service::<AnimationEngine>();
        json_object! {
            "physics":
                physics.map_or(Json::Null, |physics| physics.inspect_entity(&self.world, entity)),
            "anim": animation
                .map_or(Json::Null, |animation| animation.inspect_entity(&self.world, entity)),
        }
    }

    /// The clips of the motion matching that a character plays, those of one situation or, when it is empty, all.
    pub fn inspect_motion_clips(&self, entity: EntityId, situation: &str) -> Result<Json> {
        let Some(animation) = self.world.service::<AnimationEngine>() else {
            bail!("this engine runs without animation");
        };
        animation.inspect_motion_clips(&self.world, entity, situation)
    }

    /// What the first player's input came to in the last tick.
    fn inspect_input(&self) -> Json {
        let inputs = self.world.resource::<PlayerInputs>();
        inputs.map_or(Json::Null, |inputs| inputs.slots[0].inspect())
    }

    fn inspect_run(&self) -> Json {
        let rewind = self.rewind_position();
        let loading = self.scene_load_progress();
        let viewer = self.viewer_camera();
        json_object! {
            "mode": if self.config.has_window() { "Window" } else { "Headless" },
            "graphics_active": self.has_graphics(),
            "fixed_tick_hz": 1.0 / self.config.tick_sec(),
            "fixed_timestep_sec": self.config.tick_sec(),
            "simulation_paused": self.is_paused(),
            "play_started": self.has_play_started(),
            "game_paused": self.is_paused_by_game(),
            "play_speed": self.simulation.play_speed,
            "rewind": json_object! {
                "length_sec": rewind.length_sec,
                "time_sec": rewind.current_sec,
                "seeking": rewind.seeking,
            },
            "scene_loading": json_object! {
                "stage": loading.stage.name(),
                "assets": loading.assets,
                "loaded_assets": loading.loaded_assets,
            },
            "viewer_camera": json_object! {
                "enabled": viewer.enabled,
                "position": viewer.pose.as_ref().map(|pose| pose.position.to_json(FieldFilter::All)),
            },
            "random_seed": self.world.entities().seed(),
            "stats": json_object! {
                "frames_executed": self.stats.frames,
                "sim_ticks_executed": self.simulation.tick,
                "hot_reload_events_applied": self.stats.files_reloaded,
            },
        }
    }

    fn inspect_game(&self) -> Json {
        let required = self.world.required_game_module.as_deref();
        let mut game = json_object! {
            "active": self.game_name(),
            "scene_required": required,
            "scene_mismatch": required.is_some() && required != self.game_name(),
            "game_state": Json::Null,
        };
        if let Some(states) = self.world.resource::<GameState>() {
            game.set("game_state", states.current.map(StringId::text));
            game.set("game_pause", states.pause.map(StringId::text));
            game.set("default_game_state", states.default.text());
        }
        game
    }
}
