// The engine commands (name, kind, description and JSON Schema of the params, handler) and how one runs.

#include "plana/agent/EditorCommandRegistry.h"

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

// A tool's reflected schema with one property whose allowed values are only known at run time (component names).
[[nodiscard]] core::Json WithPropertySchema(
    const core::TypeDescriptor& Params,
    std::string_view Key,
    const core::Json& PropertySchema
) {
    core::Json Schema = Params.BuildJsonSchema();
    Schema["properties"][Key] = PropertySchema;
    return Schema;
}

}  // namespace

// Reads of the World and of one entity.
void EditorCommandRegistry::AddWorldQueryCommands(std::vector<EditorCommand>& Table) {
    core::Json EngineStateTargets = core::Json::MakeArray({"all", "agent"});
    for (const std::string_view Name : runtime::Runtime::GetEngineStateNames()) {
        EngineStateTargets.PushBack(Name);
    }
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "world_query",
            .Run = &CallTyped<WorldQueryParams, &EditorCommandRegistry::HandleWorldQuery>,
            .Description = "The one way to read the World: alive entities and their component values (filters, "
                           "limit/offset; limit 0 lists none), include_resources for every World resource (tunings "
                           "by tuning_patch domain, game resources by type name), include_schemas for the component, "
                           "request and message schemas. Engine internals outside the World are engine_state, one "
                           "entity's engine internals entity_inspect, timings perf_inspect. world \"ui\" reads the UI "
                           "world instead: the open screens' entities, NodeRuntime their boxes in display pixels, "
                           "InteractionRuntime their button states (screens and focus: engine_state ui)",
            .InputSchema = WorldQueryParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "engine_state",
            .Run = &CallTyped<EngineStateParams, &EditorCommandRegistry::HandleEngineState>,
            .Description =
                "Engine internals that are not World data, by part ('all' = every part): GPU, assets, jobs, "
                "physics and animation caches, the schedule ('systems'), the input resolved last frame, the "
                "audio device and clock, the World's storage counts ('world'). 'game' is the running game module, "
                "its scene match and the game state it is in; 'ui' the open UI screens (bottom first, input mode, "
                "cancel action) and the focused button. Entities, components and resources (tunings, game "
                "values, SequencePlayer and SequencePlayerRuntime) are world_query; one entity's engine internals "
                "entity_inspect; timings perf_inspect",
            .InputSchema = WithPropertySchema(
                EngineStateParams::DescribeType(),
                "subsystem",
                {{"type", "string"}, {"enum", EngineStateTargets}}
            ),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "entity_inspect",
            .Run = &CallTyped<EntityTargetParams, &EditorCommandRegistry::HandleEntityInspect>,
            .Description = "One entity's engine internals by uuid (world_query finds it by name): physics (Jolt "
                           "body/character/ragdoll) and anim (graph, blend space, IK, retarget, morphs). Its component "
                           "values are world_query {uuid}",
            .InputSchema = EntityTargetParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "entity_local_to_world",
            .Run = &CallTyped<EntityLocalToWorldParams, &EditorCommandRegistry::HandleEntityLocalToWorld>,
            .Description =
                "Turn points given in an anchor entity's own space into world values to put into entity_spawn, "
                "prefab_spawn or entity_patch as they are: 'in front of X by 2 m' is position [0, 0, -2] (the "
                "anchor faces local -Z, right is +X, up is +Y). Uses the anchor's whole world rotation (a tilted "
                "camera's front is where it looks) and never its scale: offsets are meters. rotation [pitch, yaw, "
                "roll] "
                "in degrees turns a point relative to the anchor (left out: the anchor's own)",
            .InputSchema = EntityLocalToWorldParams::DescribeType().BuildJsonSchema(),
        }
    );
}

// Spawning, changing and removing entities and prefabs, and importing content.
void EditorCommandRegistry::AddWorldEditCommands(std::vector<EditorCommand>& Table, const world::World& SourceWorld) {
    core::Json ComponentProperties = core::Json::MakeObject();
    for (const core::TypeDescriptor* Description : SourceWorld.GetRegisteredComponents()) {
        if (Description->Name != "Name") {
            ComponentProperties[Description->Name] = Description->BuildJsonSchema();
        }
    }
    const core::Json ComponentsMapSchema{
        {"type", "object"},
        {"properties", ComponentProperties},
        {"additionalProperties", false},
    };

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Edit,
            .Name = "entity_spawn",
            .Run = &CallTyped<EntitySpawnParams, &EditorCommandRegistry::HandleEntitySpawn>,
            .Description = "Spawn an ECS entity in WorldPosition64 coordinates with declarative components. Axes: "
                           "right-handed, +Y up, meters; every entity (cameras too) faces local -Z, right is local "
                           "+X. look_at turns local -Z toward the point. To place it relative to another entity, get "
                           "the world position and rotation from entity_local_to_world",
            .InputSchema = WithPropertySchema(EntitySpawnParams::DescribeType(), "components", ComponentsMapSchema),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Edit,
            .Name = "prefab_spawn",
            .Run = &CallTyped<PrefabSpawnParams, &EditorCommandRegistry::HandlePrefabSpawn>,
            .Description =
                "Spawn a whole prefab instance (engine:// or game://prefabs/<name>.prefab.json) in "
                "WorldPosition64 coordinates. The file and every instance uuid are checked first; on any "
                "error nothing is spawned. Returns the root entity and entity_uuids of the instance. "
                "look_at turns the root's local -Z toward the point. parent (an entity uuid) attaches the root "
                "to that entity; position is then relative to it and look_at is refused. To place it relative to "
                "an entity without attaching it, get the world position from entity_local_to_world",
            .InputSchema = PrefabSpawnParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Edit,
            .Name = "prefab_create",
            .Run = &CallTyped<PrefabCreateParams, &EditorCommandRegistry::HandlePrefabCreate>,
            .Description = "Save an entity and its children as a new prefab file (engine:// or "
                           "game://prefabs/<name>.prefab.json; an existing file is refused) and turn them into an "
                           "instance of it: the root keeps its uuid, name, placement and parent, the children get "
                           "prefab instance uuids. Entities already in a prefab instance, or links to entities outside "
                           "the selection, are refused. Writes the file right away; the scene records the instance "
                           "root for scene_save",
            .InputSchema = PrefabCreateParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "asset_import",
            .Run = &CallTyped<AssetImportParams, &EditorCommandRegistry::HandleAssetImport>,
            .Description =
                "Import a file from this computer into the open game's content: copies it to target (game://<folder>/"
                "<name>), cooks models (.gltf/.glb/.vrm) and images (.png/.jpg/.jpeg/.tga) with plana_cooker to the "
                "asset key the game's build gives them, and copies sounds (.wav/.mp3/.flac) as they are. A model also "
                "gets game://prefabs/<name>.prefab.json (one entity showing it) to place with prefab_spawn. Existing "
                "files are refused, nothing is left behind on failure, and the new assets load at once. Returns the "
                "asset key, the files written, the cook report and the prefab",
            .InputSchema = AssetImportParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "prefab_thumbnail",
            .Run = &CallTyped<PrefabThumbnailParams, &EditorCommandRegistry::HandlePrefabThumbnail>,
            .Description = "Render a thumbnail PNG of a prefab: spawns it at its own position, frames it with the "
                           "active camera from the front, captures, then removes the instance and puts the camera "
                           "back. Meant for engine://scenes/prefab_thumbnail.scene.json (a camera and a light only). "
                           "output_path is a logical VFS path such as 'capture/thumbnails/<name>.png'",
            .InputSchema = PrefabThumbnailParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Edit,
            .Name = "entity_patch",
            .Run = &CallTyped<EntityPatchParams, &EditorCommandRegistry::HandleEntityPatch>,
            .Description = "Modify an existing entity by uuid (partial field patch; world_query finds the uuid by "
                           "name). Removing an entity is entity_despawn. Axes: right-handed, +Y up, meters; "
                           "every entity (cameras too) faces local -Z, "
                           "right is local +X. look_at turns local -Z toward the point",
            .InputSchema = WithPropertySchema(EntityPatchParams::DescribeType(), "components", ComponentsMapSchema),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Edit,
            .Name = "entity_duplicate",
            .Run = &CallTyped<EntityTargetParams, &EditorCommandRegistry::HandleEntityDuplicate>,
            .Description =
                "Copy an entity with its children by uuid, in the same place and under the same parent; links "
                "between them point to the copies, and a copied prefab instance stays an instance. Returns the "
                "copy's root, with every new uuid in entity_uuids",
            .InputSchema = EntityTargetParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Edit,
            .Name = "entity_despawn",
            .Run = &CallTyped<EntityTargetParams, &EditorCommandRegistry::HandleEntityDespawn>,
            .Description = "Despawn an entity by uuid, with its children (entities whose ChildOf chain leads to it); "
                           "returns every removed uuid in despawned_uuids",
            .InputSchema = EntityTargetParams::DescribeType().BuildJsonSchema(),
        }
    );
}

// Stepping, pausing and rewinding the simulation, and its requests and messages.
void EditorCommandRegistry::AddSimulationCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "sim_step",
            .Run = &CallTyped<SimStepParams, &EditorCommandRegistry::HandleSimStep>,
            .Description =
                "Advance deterministic fixed-timestep simulation by N frames with optional per-frame inputs, "
                "then optionally observe the result in the same call. Each inputs[] entry is one frame "
                "(repeat=N for N frames): raw fields (move_axis, look_delta, triggers, keys: KeyCode names such as "
                "\"KeyW\", \"Space\", \"GamepadSouth\", \"MouseLeft\"; pointer: [x, y] display pixels, so a UI "
                "button is clicked with keys [\"MouseLeft\"] and pointer inside its NodeRuntime box, then a frame "
                "with the same pointer and no key) and/or "
                "input action names (actions: [\"jump\"], axes: {\"move_forward\": 1.0}), resolved against the "
                "active input context, then Default, then other contexts. observe: {entities (uuids), "
                "query (world_query params), engine_state (part names), input, capture}. While the simulation is "
                "paused (Editor), each frame advances one tick and the simulation stays paused. queue: true "
                "(paused only) hands the ticks to the running engine's next frames and returns at once.",
            .InputSchema = SimStepParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "world_send_request",
            .Run = &CallTyped<WorldSendRequestParams, &EditorCommandRegistry::HandleWorldSendRequest>,
            .Description =
                "Send a one-shot command to an engine system, the same request game code sends with "
                "World::SendRequest (start a roll: type AnimationActionRequest, fields {target: <uuid>, "
                "state_name: \"Rolling\"}). The next tick's consumer takes it; nothing is saved to the scene. "
                "world_query include_schemas lists every request type and its fields under request_schemas",
            .InputSchema = WorldSendRequestParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "world_read_messages",
            .Run = &CallTyped<WorldReadMessagesParams, &EditorCommandRegistry::HandleWorldReadMessages>,
            .Description =
                "Read what happened in the last tick: the messages of one type that engine and game systems wrote "
                "(type CollisionMessage: contacts and trigger overlaps; AnimationNotifyMessage: footsteps). Step "
                "with sim_step, then read; each tick starts empty. world_query include_schemas lists every message "
                "type and its fields under message_schemas",
            .InputSchema = WorldReadMessagesParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "sim_set_paused",
            .Run = &CallTyped<SimSetPausedParams, &EditorCommandRegistry::HandleSimSetPaused>,
            .Description =
                "Pause the simulation or let it run, like Editor's Play / Pause (F8). sim_step advances a paused "
                "simulation and leaves it paused. The game's own pause menu is separate",
            .InputSchema = SimSetPausedParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "sim_set_speed",
            .Run = &CallTyped<SimSetSpeedParams, &EditorCommandRegistry::HandleSimSetSpeed>,
            .Description =
                "Set how fast the game plays for watching: 1 normal, below 1 slow motion (each tick advances "
                "less time), above 1 fast forward (more ticks per frame). Range 0.05 to 4; sound plays only "
                "at 1. The person changes it with Ctrl+- / Ctrl+= in Editor; set it back to 1 when you are done. "
                "Headless runs (deterministic clock) keep one tick per sim_step frame and ignore fast forward",
            .InputSchema = SimSetSpeedParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "sim_rewind",
            .Run = &CallTyped<SimRewindParams, &EditorCommandRegistry::HandleSimRewind>,
            .Description =
                "Rewind the simulation to an earlier moment of this scene's play, like the timeline slider of "
                "Editor's paused toolbar: time_sec is game seconds since the scene started running (engine_state "
                "all: rewind.length_sec is the latest). The scene's start loads again and the recorded input "
                "replays up to that moment, then the simulation pauses; unsaved scene edits stay unsaved. Later "
                "moments stay reachable until a tick moves game time again (play or sim_step), which starts a new "
                "play from there. queue: true hands the replay to the running engine's next frames",
            .InputSchema = SimRewindParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "sim_stop",
            .Run = &CallTyped<SimStopParams, &EditorCommandRegistry::HandleSimStop>,
            .Description =
                "End play like Editor's Stop: the world goes back to how it was when play started (the scene "
                "file play started in, with every unsaved scene edit, those made while playing included) and the "
                "simulation pauses, ready for editing. What the game itself changed (movement, spawns, health, "
                "game state) is gone; unsaved edits stay unsaved (scene_save keeps them). stopped is false when "
                "play had not started",
            .InputSchema = SimStopParams::DescribeType().BuildJsonSchema(),
        }
    );
}

// Captures, the log and timings.
void EditorCommandRegistry::AddCaptureAndLogCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "render_capture",
            .Run = &CallTyped<RenderCaptureParams, &EditorCommandRegistry::HandleRenderCapture>,
            .Description =
                "Render the current scene offscreen, save PNG, and optionally run Golden Image "
                "SSIM/RMSE verification. Paths are logical VFS paths only: write PNGs under "
                "'capture/<name>.png' (absolute and '..' paths are rejected). visualization_mode renders "
                "this one capture in a Visualization mode and then restores the current one: Lit, Unlit, "
                "BaseColor, LightingOnly, DetailLighting, WorldNormal, OrmMaterial, Roughness, Metallic, "
                "ShadingModel, Wireframe, MeshLod, SceneDepth, MotionVectors, LightComplexity, "
                "CsmCascades, ScreenOcclusion, ScreenReflections, ToonRamp, ToonShadow, ToonFaceSdf, PartRole (colors: "
                "world_query include_resources: render visualization_mode description). To keep a mode on, "
                "tuning_patch render {\"visualization_mode\": ...}. The PNG metadata records the mode",
            .InputSchema = RenderCaptureParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "capture_read",
            .Run = &CallTyped<CaptureReadParams, &EditorCommandRegistry::HandleCaptureRead>,
            .Description = "Read the reproduction info inside an engine capture PNG (render_capture or the PrtScr key "
                           "in a window): build commit/config, scene, frame/sim_tick, camera Transform/Camera, "
                           "timeline times, engine and render Tuning (tone_mapper, visualization_mode, ...). path is a "
                           "logical VFS path such as 'capture/<name>.png'",
            .InputSchema = CaptureReadParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "capture_restore",
            .Run = &CallTyped<CaptureRestoreParams, &EditorCommandRegistry::HandleCaptureRestore>,
            .Description =
                "Put the view of an engine capture PNG back: loads its scene (load_scene=false keeps the "
                "loaded one), applies its engine and render Tuning, seeks its sequences to the captured time "
                "(paused) and moves the camera there; then render_capture shows the same view. Live only "
                "(never saved by scene_save). Physics and SpringBone state are not restored, and live "
                "material_patch / unsaved entity edits are only reported in warnings. Check same_commit "
                "and same_config in the reply before comparing pixels",
            .InputSchema = CaptureRestoreParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "log_read",
            .Run = &CallTyped<LogReadParams, &EditorCommandRegistry::HandleLogRead>,
            .Description =
                "Read the engine's recent log lines (newest kept: 2000). Default: warnings and errors only. Pass "
                "after_sequence = the last_sequence of your previous read to get only new lines; check this "
                "after changing the game or rebuilding, since problems often show only in the log. A line logged "
                "inside a scheduled system also has system (its name) and tick (the simulation tick). contains "
                "filters by text (message, category or system); category keeps one category (the module that "
                "logged: Render, Physics, Game ...). min_levels in the reply is each category's lowest kept level "
                "(log_set_level changes it)",
            .InputSchema = LogReadParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "log_set_level",
            .Run = &CallTyped<LogSetLevelParams, &EditorCommandRegistry::HandleLogSetLevel>,
            .Description =
                "Set the lowest log level the engine keeps, for one category (\"Physics\") or, without category, "
                "for all. Lines below it are never made, so log_read cannot show them. Every category starts at "
                "info; use debug on one category while chasing a problem, then set it back to info. "
                "Live only (the person sets start values with --log-level). log_read's min_levels shows the "
                "current levels",
            .InputSchema = LogSetLevelParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "perf_inspect",
            .Run = &CallTyped<PerformanceInspectParams, &EditorCommandRegistry::HandlePerformanceSnapshot>,
            .Description = "Where frame time goes; use it for 'slow', 'stutter' or 'fps'. Gives frame time average, "
                           "max and p50/p95/p99 of the recent frames, the slowest recent frame broken down into "
                           "stages and its slowest systems, the systems with the most total time (top_systems, "
                           "default 5, 0 = all), per-stage CPU time, GPU time per render pass (the last measured "
                           "frame, read without waiting for the GPU), draw counts, long frames and audio underruns. "
                           "Start from the largest number. reset_peaks starts a new measuring window: maxima and the "
                           "recent frames are cleared after this answer",
            .InputSchema = PerformanceInspectParams::DescribeType().BuildJsonSchema(),
        }
    );
}

// Edit history, scenes, content and tuning files.
void EditorCommandRegistry::AddSceneCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "edit_undo",
            .Run = &CallTyped<EditUndoParams, &EditorCommandRegistry::HandleEditUndo>,
            .Description = "Take back your newest edit: entities, tuning, material looks and prefab files go back to "
                           "before it (simulation progress stays). The person and agents share one history, newest "
                           "first, and you can undo only while your edit is the newest. Inside one AI chat reply all "
                           "its edits are one step",
            .InputSchema = EditUndoParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "edit_redo",
            .Run = &CallTyped<EditRedoParams, &EditorCommandRegistry::HandleEditRedo>,
            .Description = "Make the edit edit_undo took back again. A new edit drops what could be redone",
            .InputSchema = EditRedoParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "edit_history",
            .Run = &CallTyped<EditHistoryParams, &EditorCommandRegistry::HandleEditHistory>,
            .Description = "List the undo history of the person and agents, newest first: each step's number, who made "
                           "it (person or agent and its session) and what it changed (entity, component.field, value "
                           "before the step and now). redo_count says how many undone steps edit_redo can bring back",
            .InputSchema = EditHistoryParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "edit_revert",
            .Run = &CallTyped<EditRevertParams, &EditorCommandRegistry::HandleEditRevert>,
            .Description = "Take back one step of edit_history however old, keeping the newer ones: what it changed "
                           "goes back to before it (later edits of the same fields too). It is recorded as a new edit, "
                           "so edit_undo brings the step back. An agent reverts only its own steps",
            .InputSchema = EditRevertParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "scene_load",
            .Run = &CallTyped<SceneLoadParams, &EditorCommandRegistry::HandleSceneLoad>,
            .Description = "Load a declarative .scene.json file via VFS and watch for hot-reload. 'path' is a "
                           "logical VFS path such as 'engine://scenes/<name>.scene.json' or "
                           "'game://scenes/<name>.scene.json'",
            .InputSchema = SceneLoadParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "scene_save",
            .Run = &CallTyped<SceneSaveParams, &EditorCommandRegistry::HandleSceneSave>,
            .Description = "Save the loaded scene file with the changes made by entity_spawn / entity_patch since it "
                           "was loaded (values as they were set; positions the simulation moved are never saved). "
                           "'path' is a logical VFS path inside a writable mount such as "
                           "'game://scenes/<name>.scene.json'; without it the loaded file is saved, and another path "
                           "saves a copy. Edits inside a prefab "
                           "instance (entity_patch shows 'prefab_instance') are saved into that prefab file instead, "
                           "and every live instance takes them; 'prefabs' lists the files with their instance counts. "
                           "Save only when the user asks or at the end of a headless batch job",
            .InputSchema = SceneSaveParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "navigation_bake",
            .Run = &CallTyped<NavigationBakeParams, &EditorCommandRegistry::HandleNavigationBake>,
            .Description = "Write the current static navigation mesh to cooked content for reuse on scene load. "
                           "Run sim_step first after loading a scene with NavigationSurface.",
            .InputSchema = NavigationBakeParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "scene_reload",
            .Run = &CallTyped<SceneReloadParams, &EditorCommandRegistry::HandleSceneReload>,
            .Description = "Restart the loaded scene: read its .scene.json file from disk again and reset the "
                           "simulation to the file's starting state. Unsaved entity_spawn / entity_patch changes "
                           "are discarded (scene_save first to keep them); live tuning_patch values stay. Fails "
                           "when no scene file is loaded",
            .InputSchema = SceneReloadParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "scene_clear",
            .Run = &CallTyped<SceneClearParams, &EditorCommandRegistry::HandleSceneClear>,
            .Description = "Clear all entities and switch to an empty scene",
            .InputSchema = SceneClearParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "content_reload",
            .Run = &CallTyped<ContentReloadParams, &EditorCommandRegistry::HandleContentReload>,
            .Description =
                "Re-read every watched file and the asset manifest on the next frame, for a change hot reload "
                "missed. The scene keeps running; scene_reload restarts it",
            .InputSchema = ContentReloadParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "tuning_patch",
            .Run = &CallTyped<TuningPatchParams, &EditorCommandRegistry::HandleTuningPatch>,
            .Description = "Patch fields of a registered engine or game tuning domain without restart: patch holds "
                           "fields only (world_query include_resources shows them). Live only: "
                           "tuning_save writes the domain to its config file to keep a change",
            .InputSchema = TuningPatchParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "tuning_save",
            .Run = &CallTyped<TuningSaveParams, &EditorCommandRegistry::HandleTuningSave>,
            .Description =
                "Write a tuning domain's live values to its config file, which keeps what tuning_patch changed. "
                "Save only when the user asks",
            .InputSchema = TuningSaveParams::DescribeType().BuildJsonSchema(),
        }
    );
}

// Debug drawing, quitting or restarting the engine, and materials.
void EditorCommandRegistry::AddEngineAndMaterialCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "debug_draw",
            .Run = &CallTyped<DebugDrawParams, &EditorCommandRegistry::HandleDebugDraw>,
            .Description = "Emit WorldPosition64 debug lines, wire boxes, wire spheres, or axes",
            .InputSchema = DebugDrawParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "engine_quit",
            .Run = &CallTyped<EngineQuitParams, &EditorCommandRegistry::HandleEngineQuit>,
            .Description = "Quit the running engine: its window closes and the process exits after this reply, so "
                           "every later tool call fails until the user starts the engine again. Unsaved "
                           "entity_spawn / entity_patch changes are lost (scene_save first to keep them). Quit "
                           "only when the user asks or at the end of a headless batch job; to restart the scene "
                           "use scene_reload instead",
            .InputSchema = EngineQuitParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "engine_rebuild_restart",
            .Run = &CallTyped<EngineRebuildRestartParams, &EditorCommandRegistry::HandleEngineRebuildRestart>,
            .Description = "After changing C++ code: when your reply ends, the engine builds while the game goes "
                           "on. When only game code changed, the running engine swaps it in; when engine code "
                           "changed, the engine restarts. Either way the game goes on where it was (every entity, "
                           "field and running state, the pause and the unsaved scene changes), and a message brings "
                           "the build result, what the new build could not take back (a removed or retyped field) "
                           "and the times taken. A failed build changes nothing in the running game and the message "
                           "has the compiler errors. fresh: true restarts and starts the scene from its file instead. "
                           "Works only from the Editor AI chat",
            .InputSchema = EngineRebuildRestartParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "material_inspect",
            .Run = &CallTyped<MaterialInspectParams, &EditorCommandRegistry::HandleMaterialInspect>,
            .Description =
                "Material look values in the <model>.cook.json rule vocabulary. target = a cooked model name "
                "(lists every material its meshes use) or a material path <model>/mat_<n>. Each entry "
                "has path, source_name (the glTF material name a cook.json rule matches with \"name\"), "
                "values, and for overridden materials the cooked values plus cook_json_rule",
            .InputSchema = MaterialInspectParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "material_patch",
            .Run = &CallTyped<MaterialPatchParams, &EditorCommandRegistry::HandleMaterialPatch>,
            .Description = "Change a material's look live (seen next frame). fields uses the <model>.cook.json / "
                           ".material.json keys: base_color [r,g,b(,a)], emissive [r,g,b], metallic, roughness, "
                           "normal_scale, occlusion_strength, alpha_mode (Opaque/Mask/Blend), alpha_cutoff, "
                           "double_sided; shading_model (LitPbr/Unlit/Toon), role (None/Face/Skin/Hair/Eye/Brow/Cloth/"
                           "Metal), outline, see_through, eye_parallax (bool), custom_params [ShadingShift, "
                           "ShadingToony, ShadeLuminance], toon_params [OutlineWidthScale, RimScale, SpecularScale, "
                           "ShadowScale], shade_color [r,g,b], outline_color [r,g,b,blend]; Lit PBR: ior (0 or >= 1), "
                           "specular_factor, specular_color [r,g,b], clearcoat [factor, roughness], "
                           "detail_uv_scale, detail_normal_scale; shorter arrays keep the rest. Live only: lasts "
                           "until material_reset or quit; material_save writes it into the file it is cooked from",
            .InputSchema = MaterialPatchParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "material_reset",
            .Run = &CallTyped<MaterialResetParams, &EditorCommandRegistry::HandleMaterialReset>,
            .Description = "Drop live material_patch overrides: one material (path) or all (no path); the cooked "
                           "values show again",
            .InputSchema = MaterialResetParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "material_save",
            .Run = &CallTyped<MaterialSaveParams, &EditorCommandRegistry::HandleMaterialSave>,
            .Description =
                "Write a material's material_patch changes into the file it is cooked from: a model material "
                "goes into the model's .cook.json as a rule matching its glTF name (placed last so it "
                "wins), a material instance into its .material.json. The live look stays; the next build "
                "cooks the file. Save only when the user asks",
            .InputSchema = MaterialSaveParams::DescribeType().BuildJsonSchema(),
        }
    );
}

// Replays and playtests.
void EditorCommandRegistry::AddReplayCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "replay_save",
            .Run = &CallTyped<ReplaySaveParams, &EditorCommandRegistry::HandleReplaySave>,
            .Description = "Save the input the engine recorded since the scene last started (load, reload or replay; "
                           "up to an hour) as a .replay.json file, with the start state (scene with its unsaved "
                           "changes, tuning) and the current simulation state hash as the expected end. Use it when "
                           "the person says something just looked wrong, then replay_play it to see it again. "
                           "'path' is a logical path ending in .replay.json (default "
                           "capture/replays/replay_<time>.replay.json)",
            .InputSchema = ReplaySaveParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "replay_play",
            .Run = &CallTyped<ReplayPlayParams, &EditorCommandRegistry::HandleReplayPlay>,
            .Description = "Replay a .replay.json file: restore its start state (like scene_reload, unsaved scene "
                           "changes are dropped) and feed its recorded input tick by tick instead of live input. "
                           "watch_last_sec: run everything before the last N seconds fast and play those at the play "
                           "speed (default: play all). run_to_end: run the whole replay inside this call (no "
                           "watching) and return the result. At the end the simulation pauses on the last recorded "
                           "tick; replay_inspect says whether the state matches the recording (same build and "
                           "platform only)",
            .InputSchema = ReplayPlayParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Query,
            .Name = "replay_inspect",
            .Run = &CallTyped<ReplayInspectParams, &EditorCommandRegistry::HandleReplayInspect>,
            .Description = "Replay progress and result (phase idle / playing / finished / stopped, tick, matches "
                           "with expected and actual state hash) and what is being recorded now (start tick, ticks, "
                           "changes a replay would not repeat)",
            .InputSchema = ReplayInspectParams::DescribeType().BuildJsonSchema(),
        }
    );
    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "replay_stop",
            .Run = &CallTyped<ReplayStopParams, &EditorCommandRegistry::HandleReplayStop>,
            .Description = "Stop a running replay; live input drives the game again from the current state",
            .InputSchema = ReplayStopParams::DescribeType().BuildJsonSchema(),
        }
    );

    Table.push_back(
        EditorCommand{
            .Kind = EditorCommandKind::Control,
            .Name = "playtest_run",
            .Run = &CallTyped<PlaytestRunParams, &EditorCommandRegistry::HandlePlaytestRun>,
            .Description =
                "Play a .playtest.json scenario inside this call and return its report: the steps "
                "(Step, MoveTo, LookAt, WaitUntil, Check, Call) play through sim_step input and the "
                "other agent tools as an agent would, fail_if checks end the run early, and 'passed' says "
                "whether every goal check held at the end. The report also has each step's result, the "
                "simulated and wall seconds (sim_sec, wall_sec), frame_budget and perf_inspect. Pass 'runs' > 1 to "
                "soak-test consecutive runs in one process (reloads the scene on each run and checks alive_entities "
                "stability). 'path' is a logical path such as 'game://playtests/<name>.playtest.json'",
            .InputSchema = PlaytestRunParams::DescribeType().BuildJsonSchema(),
        }
    );
}

std::vector<EditorCommand> EditorCommandRegistry::BuildCommands(const world::World& SourceWorld) {
    std::vector<EditorCommand> Table;
    AddWorldQueryCommands(Table);
    AddWorldEditCommands(Table, SourceWorld);
    AddSimulationCommands(Table);
    AddCaptureAndLogCommands(Table);
    AddSceneCommands(Table);
    AddEngineAndMaterialCommands(Table);
    AddReplayCommands(Table);
    for (EditorCommand& Command : Table) {
        switch (Command.Kind) {
            case EditorCommandKind::Query:
                Command.Description += ". [query: reads only]";
                break;
            case EditorCommandKind::Edit:
                Command.Description += ". [edit: recorded for scene_save]";
                break;
            case EditorCommandKind::Control:
                Command.Description += ". [control: drives the running engine; scene_save never keeps it]";
                break;
        }
    }
    return Table;
}

const char* EditorCommandKindToString(EditorCommandKind Kind) noexcept {
    switch (Kind) {
        case EditorCommandKind::Query:
            return "query";
        case EditorCommandKind::Edit:
            return "edit";
        case EditorCommandKind::Control:
            return "control";
    }
    return "control";
}

EditorCommandRegistry::EditorCommandRegistry(runtime::Runtime& InRuntime) noexcept
    : TargetRuntime(InRuntime) {}

const std::vector<EditorCommand>& EditorCommandRegistry::ListCommands() {
    const world::World& SourceWorld = TargetRuntime.GetWorld();
    const usize ComponentCount = SourceWorld.GetRegisteredComponents().size();
    if (CachedCommands.empty() || CachedComponentCount != ComponentCount) {
        CachedCommands = BuildCommands(SourceWorld);
        CachedComponentCount = ComponentCount;
    }
    return CachedCommands;
}

const EditorCommand* EditorCommandRegistry::FindCommand(std::string_view Name) {
    const std::vector<EditorCommand>& Commands = ListCommands();
    const auto It = std::ranges::find(Commands, Name, &EditorCommand::Name);
    return It == Commands.end() ? nullptr : &*It;
}

core::Result<core::Json> EditorCommandRegistry::Invoke(
    std::string_view Name,
    const core::Json& Params,
    const EditSource& Source
) {
    if (!Params.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} params must be a JSON object", Name));
    }
    const EditorCommand* Command = FindCommand(Name);
    if (Command == nullptr) {
        std::string Message = std::format("Unknown tool '{}'", Name);
        if (Name.find('.') != std::string_view::npos) {
            Message += "; tool names use '_', never '.' (tools/list has them all)";
        } else if (Name == "subsystem_inspect") {
            Message +=
                "; World values (entities, components, tunings, game resources) are world_query, engine "
                "internals engine_state";
        }
        return core::Fail(core::ErrorCode::NotFound, std::move(Message));
    }
    // A command may run others (playtest_run), so the outer one's source comes back after each.
    const EditSource* const OuterSource = std::exchange(RunningSource, &Source);
    // Edits outside a drag or an AI reply are one undo step per command.
    const bool OwnGroup = !Undo.HasOpenGroup(Source);
    if (OwnGroup) {
        Undo.BeginGroup(Source);
    }
    core::Result<core::Json> Result = Command->Run(*this, Params);
    if (OwnGroup) {
        Undo.EndGroup(Source);
    }
    RunningSource = OuterSource;
    ++CommandsRun;
    CommandsFailed += Result ? 0u : 1u;
    return Result;
}

core::Json EditorCommandRegistry::Inspect() const {
    return core::Json{
        {"subsystem", "plana::agent::EditorCommandRegistry"},
        {"commands_run", CommandsRun},
        {"commands_failed", CommandsFailed},
        {"quit_requested", QuitRequested},
    };
}

core::Result<void> EditorCommandRegistry::CheckNotHeld(world::EntityId Entity) const {
    const world::World& WorldRef = TargetRuntime.GetWorld();
    if (!Undo.IsHeldByOther(WorldRef.GetUuid(Entity), *RunningSource)) {
        return {};
    }
    const auto* const Name = WorldRef.TryGet<world::NameComponent>(Entity);
    return core::Fail(
        core::ErrorCode::Refused,
        std::format(
            "the person is dragging a value of entity '{}' ({}) in the Editor right now, so nothing changed; try again "
            "when they let go",
            Name != nullptr ? Name->Name : std::string(),
            WorldRef.GetUuid(Entity).ToString()
        )
    );
}

core::Result<void> EditorCommandRegistry::CheckMayTakeBack(const UndoStep* Next, std::string_view Action) const {
    if (Next == nullptr) {
        return core::Fail(core::ErrorCode::Refused, std::format("there is nothing to {}", Action));
    }
    if (RunningSource->GetKind() == EditSource::Kind::Agent && Next->GetSource() != *RunningSource) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("the next edit to {} is not yours; only the person can {} it (Ctrl+Z / Ctrl+Y)", Action, Action)
        );
    }
    return {};
}

namespace {

[[nodiscard]] core::Json DescribeUndo(const UndoResult& Result) {
    core::Json Problems = core::Json::MakeArray();
    for (const std::string& Problem : Result.Problems) {
        Problems.PushBack(Problem);
    }
    return core::Json{{"summary", Result.Describe()}, {"problems", std::move(Problems)}};
}

}  // namespace

const core::TypeDescriptor& EditUndoParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditUndoParams>().Build();
    return Descriptor;
}

const core::TypeDescriptor& EditRedoParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditRedoParams>().Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleEditUndo(const EditUndoParams& /*Params*/) {
    if (core::Result<void> Allowed = CheckMayTakeBack(Undo.TryGetNextUndo(), "undo"); !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    return DescribeUndo(Undo.Undo(TargetRuntime));
}

core::Result<core::Json> EditorCommandRegistry::HandleEditRedo(const EditRedoParams& /*Params*/) {
    if (core::Result<void> Allowed = CheckMayTakeBack(Undo.TryGetNextRedo(), "redo"); !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    return DescribeUndo(Undo.Redo(TargetRuntime));
}

const core::TypeDescriptor& EditHistoryParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditHistoryParams>("EditHistoryParams").Build();
    return Descriptor;
}

const core::TypeDescriptor& EditRevertParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditRevertParams>("EditRevertParams")
                                                       .Field("Step", &EditRevertParams::Step)
                                                       .Describe("The step's number from edit_history")
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleEditHistory(const EditHistoryParams& /*Params*/) {
    const std::vector<UndoStep>& Steps = Undo.GetSteps();
    core::Json Listed = core::Json::MakeArray();
    for (usize Index = Steps.size(); Index-- > 0u;) {
        const UndoStep& Step = Steps[Index];
        const bool ByAgent = Step.GetSource().GetKind() == EditSource::Kind::Agent;
        core::Json Changes = core::Json::MakeArray();
        for (const UndoChange& Change : Step.ListChanges(TargetRuntime)) {
            Changes.PushBack(
                core::Json{
                    {"target", Change.Target},
                    {"what", Change.What},
                    {"before", Change.Before},
                    {"now", Change.Now}
                }
            );
        }
        core::Json Entry{{"step", Index}, {"by", ByAgent ? "agent" : "person"}, {"changes", std::move(Changes)}};
        if (ByAgent) {
            Entry["session"] = Step.GetSource().GetSessionId();
        }
        Listed.PushBack(std::move(Entry));
    }
    return core::Json{{"steps", std::move(Listed)}, {"redo_count", Undo.GetUndone().size()}};
}

core::Result<core::Json> EditorCommandRegistry::HandleEditRevert(const EditRevertParams& Params) {
    const std::vector<UndoStep>& Steps = Undo.GetSteps();
    if (Params.Step >= Steps.size()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("there is no step {}; edit_history lists {} steps (0 is the oldest)", Params.Step, Steps.size())
        );
    }
    if (RunningSource->GetKind() == EditSource::Kind::Agent && Steps[Params.Step].GetSource() != *RunningSource) {
        return core::Fail(
            core::ErrorCode::Refused,
            "that step is not yours; only the person can revert it (Undo History in the Editor)"
        );
    }
    return DescribeUndo(Undo.Revert(Params.Step, TargetRuntime, *RunningSource));
}

const core::TypeDescriptor& EngineQuitParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EngineQuitParams>().Build();
    return Descriptor;
}

const core::TypeDescriptor& EngineRebuildRestartParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EngineRebuildRestartParams>()
            .Field("Fresh", &EngineRebuildRestartParams::Fresh)
            .Describe("Start the scene from its file instead of where the game was")
            .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleEngineQuit(const EngineQuitParams& /*Params*/) {
    QuitRequested = true;
    TargetRuntime.GetPlatform().RequestQuit();
    PLANA_LOG_INFO("Received engine_quit request");
    return core::Json{{"quitting", true}};
}

core::Result<core::Json> EditorCommandRegistry::HandleEngineRebuildRestart(const EngineRebuildRestartParams& Params) {
    const RebuildRestartOptions Options{.Fresh = Params.Fresh};
    if (!RebuildRestart.IsAvailable()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "engine_rebuild_restart works only from the Editor AI chat; ask the user to rebuild "
            "and restart the engine"
        );
    }
    RebuildRestart.Request(Options);
    PLANA_LOG_INFO("Received engine_rebuild_restart request (fresh: {})", Options.Fresh);
    return core::Json{
        {"restart_scheduled", true},
        {"next",
         Options.Fresh
             ? "End your reply now. When it ends the engine rebuilds, restarts, starts the scene again from its "
               "file and sends you a message with the build result."
             : "End your reply now. When it ends the engine rebuilds, goes on where the game was "
               "and sends you a message with the build result and what did not carry over."},
    };
}

}  // namespace plana::agent
