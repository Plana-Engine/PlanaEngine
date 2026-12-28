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
            "Physics":
                physics.map_or(Json::Null, |physics| physics.inspect_entity(&self.world, entity)),
            "Anim": animation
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
            "Mode": if self.config.has_window() { "Window" } else { "Headless" },
            "GraphicsActive": self.has_graphics(),
            "FixedTickHz": 1.0 / self.config.tick_sec(),
            "FixedTimestepSec": self.config.tick_sec(),
            "SimulationPaused": self.is_paused(),
            "PlayStarted": self.has_play_started(),
            "GamePaused": self.is_paused_by_game(),
            "PlaySpeed": self.simulation.play_speed,
            "Rewind": json_object! {
                "LengthSec": rewind.length_sec,
                "TimeSec": rewind.current_sec,
                "Seeking": rewind.seeking,
            },
            "SceneLoading": json_object! {
                "Stage": loading.stage.name(),
                "Assets": loading.assets,
                "LoadedAssets": loading.loaded_assets,
            },
            "ViewerCamera": json_object! {
                "Enabled": viewer.enabled,
                "Position": viewer.pose.as_ref().map(|pose| pose.position.to_json(FieldFilter::All)),
            },
            "RandomSeed": self.world.entities().seed(),
            "Stats": json_object! {
                "FramesExecuted": self.stats.frames,
                "SimTicksExecuted": self.simulation.tick,
                "HotReloadEventsApplied": self.stats.files_reloaded,
            },
        }
    }

    fn inspect_game(&self) -> Json {
        let required = self.world.required_game_module.as_deref();
        let mut game = json_object! {
            "Active": self.game_name(),
            "SceneRequired": required,
            "SceneMismatch": required.is_some() && required != self.game_name(),
            "GameState": Json::Null,
        };
        if let Some(states) = self.world.resource::<GameState>() {
            game.set("GameState", states.current.map(StringId::text));
            game.set("GamePause", states.pause.map(StringId::text));
            game.set("InitialGameState", states.initial.text());
        }
        game
    }
}
