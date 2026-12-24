#include "plana/agent/EditorCommandRegistry.h"

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "WorldEditor.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

[[nodiscard]] core::Json WithPropertySchema(
    const core::TypeDescriptor& Params,
    std::string_view Key,
    const core::Json& PropertySchema
) {
    core::Json Schema = Params.BuildJsonSchema();
    core::Json& Property = Schema["properties"][Key];
    core::Json Described = PropertySchema;
    if (Property.Contains("description")) {
        Described["description"] = Property["description"];
    }
    Property = std::move(Described);
    return Schema;
}

[[nodiscard]] core::Json NamesSchema(const std::vector<const core::TypeDescriptor*>& Types) {
    core::Json Names = core::Json::MakeArray();
    for (const core::TypeDescriptor* Type : Types) {
        Names.PushBack(Type->Name);
    }
    return core::Json{{"type", "string"}, {"enum", std::move(Names)}};
}

template <typename ParamsType, typename RunType>
[[nodiscard]] core::Result<core::Json> RunTyped(const core::Json& Params, const RunType& Run) {
    core::Result<ParamsType> Typed = core::FieldCodec<ParamsType>::FromJson(Params);
    if (!Typed) {
        return core::Fail(std::move(Typed).error());
    }
    return Run(*Typed);
}

}  // namespace

template <EditorCommandKind Kind, typename ParamsType, EditorCommandRegistry::EditHandler<ParamsType> Handler>
EditorCommand EditorCommandRegistry::MakeCommand(
    std::string_view Name,
    std::string_view Description,
    const core::Json& InputSchema
) {
    return EditorCommand{
        .Kind = Kind,
        .Name = Name,
        .Run =
            [](EditorCommandRegistry& Commands, const core::Json& Params) {
                return RunTyped<ParamsType>(Params, [&Commands](const ParamsType& Typed) {
                    WorldEditor Editor(Commands.TargetRuntime, Commands.Undo, *Commands.RunningSource);
                    return Handler(Editor, Typed);
                });
            },
        .Description = std::string(Description),
        .InputSchema = InputSchema,
    };
}

template <EditorCommandKind Kind, typename ParamsType, EditorCommandRegistry::RuntimeHandler<ParamsType> Handler>
    requires(Kind != EditorCommandKind::Edit)
EditorCommand EditorCommandRegistry::MakeCommand(
    std::string_view Name,
    std::string_view Description,
    const core::Json& InputSchema
) {
    return EditorCommand{
        .Kind = Kind,
        .Name = Name,
        .Run =
            [](EditorCommandRegistry& Commands, const core::Json& Params) {
                return RunTyped<ParamsType>(Params, [&Commands](const ParamsType& Typed) {
                    return (Commands.*Handler)(Typed);
                });
            },
        .Description = std::string(Description),
        .InputSchema = InputSchema,
    };
}

void EditorCommandRegistry::AddWorldQueryCommands(std::vector<EditorCommand>& Table) {
    core::Json EngineStateTargets = core::Json::MakeArray({"all", "agent"});
    for (const std::string_view Name : runtime::Runtime::GetEngineStateNames()) {
        EngineStateTargets.PushBack(Name);
    }
    Table.push_back(
        MakeCommand<EditorCommandKind::Query, WorldQueryParams, &EditorCommandRegistry::HandleWorldQuery>(
            "world_query",
            "The one way to read the World: alive entities and their component values (filters, "
            "limit/offset; limit 0 lists none), include_resources for every World resource (tunings "
            "by tuning_patch domain, game resources by type name), schemas [\"PointLight\"] for the "
            "fields of component, request and message types. Pass components when you need only some: every "
            "component of every entity is a very long answer. A field that links to an entity shows {uuid, name}, "
            "{uuid, missing: true} when that entity is gone, or null; every tool that sets one takes the "
            "entity's name, its uuid when several share the name, or null. Engine internals outside the World are "
            "engine_state, one "
            "entity's engine internals entity_inspect, timings perf_inspect. world \"ui\" reads the UI "
            "world instead: the open screens' entities, NodeRuntime their boxes in display pixels, "
            "InteractionRuntime their button states (screens and focus: engine_state ui)",
            WorldQueryParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Query, EngineStateParams, &EditorCommandRegistry::HandleEngineState>(
            "engine_state",
            "Engine internals that are not World data, by part: 'runtime' (default) is the run itself (paused, "
            "game_paused, play speed, rewind, frame counts), 'all' every part (very long); GPU, assets, jobs, "
            "physics and animation caches, the schedule ('systems'), the input resolved last frame, the "
            "audio device and clock, the World's storage counts ('world'). 'game' is the running game module, "
            "its scene match and the game state it is in; 'ui' the open UI screens (bottom first, input mode, "
            "cancel action) and the focused button; 'hot_reload' the changed files that failed to load or "
            "cook and why, and what cooks now. Entities, components and resources (tunings, game "
            "values, SequencePlayer and SequencePlayerRuntime) are world_query; one entity's engine internals "
            "entity_inspect; timings perf_inspect",
            WithPropertySchema(
                EngineStateParams::DescribeType(),
                "subsystem",
                {{"type", "string"}, {"enum", EngineStateTargets}}
            )
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Query, EntityTargetParams, &EditorCommandRegistry::HandleEntityInspect>(
            "entity_inspect",
            "One entity's engine internals by uuid (world_query finds it by name): physics (Jolt "
            "body/character/ragdoll) and anim (graph, blend space, IK, retarget, morphs). Its component "
            "values are world_query {uuid}",
            EntityTargetParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<
            EditorCommandKind::Query,
            EntityLocalToWorldParams,
            &EditorCommandRegistry::HandleEntityLocalToWorld>(
            "entity_local_to_world",
            "Turn points given in an anchor entity's own space into world values to put into entity_spawn, "
            "prefab_spawn or entity_patch as they are: 'in front of X by 2 m' is position [0, 0, -2] (the "
            "anchor faces local -Z, right is +X, up is +Y). Uses the anchor's whole world rotation (a tilted "
            "camera's front is where it looks) and never its scale: offsets are meters. rotation [pitch, yaw, "
            "roll] "
            "in degrees turns a point relative to the anchor (left out: the anchor's own)",
            EntityLocalToWorldParams::DescribeType().BuildJsonSchema()
        )
    );
}

void EditorCommandRegistry::AddWorldEditCommands(std::vector<EditorCommand>& Table, const world::World& SourceWorld) {
    core::Json ComponentProperties = core::Json::MakeObject();
    for (const core::TypeDescriptor* Description : SourceWorld.GetRegisteredComponents()) {
        const world::IComponentPool* const Pool = SourceWorld.FindPoolByName(Description->Name);
        if (Description->Name != "Name" && !Pool->HasWriteOwner()) {
            ComponentProperties[Description->Name] = core::Json{{"type", "object"}};
        }
    }
    const core::Json ComponentsMapSchema{
        {"type", "object"},
        {"properties", ComponentProperties},
        {"additionalProperties", false},
    };

    Table.push_back(
        MakeCommand<EditorCommandKind::Edit, EntitySpawnParams, &EditorCommandRegistry::HandleEntitySpawn>(
            "entity_spawn",
            "Spawn an ECS entity in WorldPosition64 coordinates with declarative components (their fields: "
            "world_query schemas [\"PointLight\"]). Axes: "
            "right-handed, +Y up, meters; every entity (cameras too) faces local -Z, right is local "
            "+X. look_at turns local -Z toward the point. To place it relative to another entity, get "
            "the world position and rotation from entity_local_to_world",
            WithPropertySchema(EntitySpawnParams::DescribeType(), "components", ComponentsMapSchema)
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Edit, PrefabSpawnParams, &EditorCommandRegistry::HandlePrefabSpawn>(
            "prefab_spawn",
            "Spawn a whole prefab instance (engine:// or game://prefabs/<name>.prefab.json) in "
            "WorldPosition64 coordinates. The file and every instance uuid are checked first; on any "
            "error nothing is spawned. Returns the root entity and entity_uuids of the instance. "
            "look_at turns the root's local -Z toward the point. parent (an entity's name or uuid) attaches the root "
            "to that entity; position is then relative to it and look_at is refused. To place it relative to "
            "an entity without attaching it, get the world position from entity_local_to_world",
            PrefabSpawnParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Edit, PrefabCreateParams, &EditorCommandRegistry::HandlePrefabCreate>(
            "prefab_create",
            "Save an entity and its children as a new prefab file (engine:// or "
            "game://prefabs/<name>.prefab.json; an existing file is refused) and turn them into an "
            "instance of it: the root keeps its uuid, name, placement and parent, the children get "
            "prefab instance uuids. Entities already in a prefab instance, or links to entities outside "
            "the selection, are refused. Writes the file right away; the scene records the instance "
            "root for scene_save",
            PrefabCreateParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, AssetImportParams, &EditorCommandRegistry::HandleAssetImport>(
            "asset_import",
            "Import a file from this computer into the open game's content: copies it to target (game://<folder>/"
            "<name>), cooks models (.gltf/.glb/.vrm/.fbx) and images (.png/.jpg/.jpeg/.tga) with plana_cooker to the "
            "asset key the game's build gives them, and copies sounds (.wav/.mp3/.flac) as they are. A model also "
            "gets game://prefabs/<name>.prefab.json (one entity showing it) to place with prefab_spawn. Existing "
            "files are refused, nothing is left behind on failure, and the new assets load at once. Returns the "
            "asset key, the files written, the cook report and the prefab",
            AssetImportParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, PrefabThumbnailParams, &EditorCommandRegistry::HandlePrefabThumbnail>(
            "prefab_thumbnail",
            "Render a thumbnail PNG of a prefab: spawns it at its own position, frames it with the "
            "active camera from the front, captures, then removes the instance and puts the camera "
            "back. Meant for engine://editor/scenes/prefab_thumbnail.scene.json (a camera and a light only). "
            "path is a logical VFS path such as 'capture/thumbnails/<name>.png'",
            PrefabThumbnailParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Edit, EntityPatchParams, &EditorCommandRegistry::HandleEntityPatch>(
            "entity_patch",
            "Modify an existing entity by uuid (partial field patch; world_query finds the uuid by "
            "name, its schemas [\"PointLight\"] a component's fields). Removing an entity is entity_despawn. Axes: "
            "right-handed, +Y up, meters; "
            "every entity (cameras too) faces local -Z, "
            "right is local +X. look_at turns local -Z toward the point",
            WithPropertySchema(EntityPatchParams::DescribeType(), "components", ComponentsMapSchema)
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Edit, EntityTargetParams, &EditorCommandRegistry::HandleEntityDuplicate>(
            "entity_duplicate",
            "Copy an entity with its children by uuid, in the same place and under the same parent; links "
            "between them point to the copies, and a copied prefab instance stays an instance. Returns the "
            "copy's root, with every new uuid in entity_uuids",
            EntityTargetParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Edit, EntityTargetParams, &EditorCommandRegistry::HandleEntityDespawn>(
            "entity_despawn",
            "Despawn an entity by uuid, with its children (entities whose ChildOf chain leads to it); "
            "returns every removed uuid in despawned_uuids",
            EntityTargetParams::DescribeType().BuildJsonSchema()
        )
    );
}

void EditorCommandRegistry::AddSimulationCommands(std::vector<EditorCommand>& Table, const world::World& SourceWorld) {
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SimStepParams, &EditorCommandRegistry::HandleSimStep>(
            "sim_step",
            "Advance deterministic fixed-timestep simulation by N frames with optional per-frame inputs, "
            "then optionally observe the result in the same call. Each inputs[] entry is one frame "
            "(repeat=N for N frames): move_axis, look_delta (mouse), keys (KeyCode names such as "
            "\"KeyW\", \"Space\", \"GamepadSouth\", \"MouseLeft\"), pointer ([x, y] display pixels, so a UI "
            "button is clicked with keys [\"MouseLeft\"] and pointer inside its NodeRuntime box, then a frame "
            "with the same pointer and no key) and/or "
            "input action names (actions: [\"jump\"], axes: {\"move_forward\": 1.0}), resolved against the "
            "active input context, then Default, then other contexts. observe: {entities (uuids), "
            "query (world_query params), engine_state (part names), input, capture}. While the simulation is "
            "paused (Editor), each frame advances one tick and the simulation stays paused",
            SimStepParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, WorldSendRequestParams, &EditorCommandRegistry::HandleWorldSendRequest>(
            "world_send_request",
            "Send a one-shot command to an engine system, the same request game code sends with "
            "World::SendRequest (start a roll: type AnimationActionRequest, fields {target: \"Hero\", "
            "state_name: \"Rolling\"}). The next tick's consumer takes it; nothing is saved to the scene. "
            "world_query schemas [<type>] describes a request's fields",
            WithPropertySchema(
                WorldSendRequestParams::DescribeType(),
                "type",
                NamesSchema(SourceWorld.GetRequestTypes())
            )
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Query, WorldReadMessagesParams, &EditorCommandRegistry::HandleWorldReadMessages>(
            "world_read_messages",
            "Read what happened in the last tick: the messages of one type that engine and game systems wrote "
            "(type CollisionMessage: contacts and trigger overlaps; AnimationNotifyMessage: footsteps). Step "
            "with sim_step, then read; each tick starts empty. world_query schemas [<type>] describes a "
            "message's fields",
            WithPropertySchema(
                WorldReadMessagesParams::DescribeType(),
                "type",
                NamesSchema(SourceWorld.GetMessageTypes())
            )
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SimSetPausedParams, &EditorCommandRegistry::HandleSimSetPaused>(
            "sim_set_paused",
            "Pause the simulation or let it run, like Editor's Play / Pause (F8). sim_step advances a paused "
            "simulation and leaves it paused. The game's own pause menu is separate",
            SimSetPausedParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SimSetSpeedParams, &EditorCommandRegistry::HandleSimSetSpeed>(
            "sim_set_speed",
            "Set how fast the game plays for watching: 1 normal, below 1 slow motion (each tick advances "
            "less time), above 1 fast forward (more ticks per frame). Range 0.05 to 4; sound plays only "
            "at 1. The person changes it with Ctrl+- / Ctrl+= in Editor; set it back to 1 when you are done. "
            "Headless runs (deterministic clock) keep one tick per sim_step frame and ignore fast forward",
            SimSetSpeedParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SimRewindParams, &EditorCommandRegistry::HandleSimRewind>(
            "sim_rewind",
            "Rewind the simulation to an earlier moment of this scene's play, like the timeline slider of "
            "Editor's paused toolbar: time_sec is game seconds since the scene started running (engine_state "
            "runtime: rewind.length_sec is the latest). The scene's start loads again and the recorded input "
            "replays up to that moment, then the simulation pauses; unsaved scene edits stay unsaved. Later "
            "moments stay reachable until a tick moves game time again (play or sim_step), which starts a new "
            "play from there",
            SimRewindParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SimStopParams, &EditorCommandRegistry::HandleSimStop>(
            "sim_stop",
            "End play like Editor's Stop: the world goes back to how it was when play started (the scene "
            "file play started in, with every unsaved scene edit, those made while playing included) and the "
            "simulation pauses, ready for editing. What the game itself changed (movement, spawns, health, "
            "game state) is gone; unsaved edits stay unsaved (scene_save keeps them). stopped is false when "
            "play had not started",
            SimStopParams::DescribeType().BuildJsonSchema()
        )
    );
}

void EditorCommandRegistry::AddCaptureAndLogCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, RenderCaptureParams, &EditorCommandRegistry::HandleRenderCapture>(
            "render_capture",
            "Render the current scene offscreen and save PNG; capture_compare shows what changed between two of them. "
            "Paths are logical VFS paths only: write PNGs under "
            "'capture/<name>.png' (absolute and '..' paths are rejected). visualization_mode renders "
            "this one capture in a Visualization mode and then restores the current one: Lit, Unlit, "
            "BaseColor, LightingOnly, DetailLighting, WorldNormal, OrmMaterial, Roughness, Metallic, "
            "ShadingModel, Wireframe, MeshLod, SceneDepth, MotionVectors, LightComplexity, "
            "CsmCascades, ScreenOcclusion, ScreenReflections, ToonRamp, ToonShadow, ToonFaceSdf, PartRole (colors: "
            "world_query include_resources: render visualization_mode description). To keep a mode on, "
            "tuning_patch render {\"visualization_mode\": ...}. The PNG metadata records the mode",
            RenderCaptureParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, CaptureCompareParams, &EditorCommandRegistry::HandleCaptureCompare>(
            "capture_compare",
            "See what an edit changed: writes one PNG with the changed part of two render_capture PNGs, before, after "
            "and difference (4x, red = changed). Refuses captures that differ in more than the edit (scene, game "
            "time, camera, image size, visualization mode) and says how to take 'after' again. To judge an edit, look "
            "at the PNG; the numbers only say how much changed, not whether it is better",
            CaptureCompareParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, RenderTurnaroundParams, &EditorCommandRegistry::HandleRenderTurnaround>(
            "render_turnaround",
            "See an entity (with its children) or the open prefab from every side in one PNG: a 3x2 sheet framed "
            "to fit it, quarter / front / right on top, back / left / top below, always from the same places so "
            "two sheets compare before and after an edit. Moves no camera. Uses the scene's own light; other "
            "entities may stand in the way (a prefab open by itself has none). A closer look from one side is "
            "render_capture with view: this result's position and look_at",
            RenderTurnaroundParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, RenderRecordParams, &EditorCommandRegistry::HandleRenderRecord>(
            "render_record",
            "Record a few seconds of the viewport: one PNG sheet of stills spread over the time, which shows how "
            "something moves at a glance, and an .mp4 beside it when path ends in .mp4 (needs ffmpeg; no "
            "sound). The game runs on at its exact speed however slowly the frames draw, and pauses again if it was "
            "paused. An effect open by itself starts from its first frame, so two recordings compare",
            RenderRecordParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Query, CaptureReadParams, &EditorCommandRegistry::HandleCaptureRead>(
            "capture_read",
            "Read the reproduction info inside an engine capture PNG (render_capture, the PrtScr key or the "
            "Editor's capture button): build commit/config, scene, frame/sim_tick, camera Transform/Camera, "
            "timeline times, engine and render Tuning (tone_mapper, visualization_mode, ...). A recording "
            "(render_record or the Editor's record button) also has the input, the log and, every tenth of a "
            "second, the camera, the game time, the frame time and where the moving entities were: start here "
            "when a person shows a bug in a video, then at_sec for the moment it happens and replay_play for "
            "the same play again. path is a logical VFS path such as 'capture/<name>.png'",
            CaptureReadParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, CaptureRestoreParams, &EditorCommandRegistry::HandleCaptureRestore>(
            "capture_restore",
            "Put the view of an engine capture PNG back: loads its scene (load_scene=false keeps the "
            "loaded one), applies its engine and render Tuning, seeks its sequences to the captured time "
            "(paused) and moves the camera there; then render_capture shows the same view. Live only "
            "(never saved by scene_save). Physics and SpringBone state are not restored, and live "
            "material_patch / unsaved entity edits are only reported in warnings. A picture taken through the "
            "Editor's own camera needs render_capture with view = drawn_view of the reply. Check same_commit "
            "and same_config in the reply before comparing pixels",
            CaptureRestoreParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Query, LogReadParams, &EditorCommandRegistry::HandleLogRead>(
            "log_read",
            "Read the engine's recent log lines (newest kept: 2000). Default: warnings and errors only. Pass "
            "after_sequence = the last_sequence of your previous read to get only new lines; check this "
            "after changing the game or rebuilding, since problems often show only in the log. A line logged "
            "inside a scheduled system also has system (its name) and tick (the simulation tick). contains "
            "filters by text (message, category or system); category keeps one category (the module that "
            "logged: Render, Physics, Game ...). min_levels in the reply is each category's lowest kept level "
            "(log_set_level changes it)",
            LogReadParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, LogSetLevelParams, &EditorCommandRegistry::HandleLogSetLevel>(
            "log_set_level",
            "Set the lowest log level the engine keeps, for one category (\"Physics\") or, without category, "
            "for all. Lines below it are never made, so log_read cannot show them. Every category starts at "
            "info; use debug on one category while chasing a problem, then set it back to info. "
            "Live only (the person sets start values with --log-level). log_read's min_levels shows the "
            "current levels",
            LogSetLevelParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<
            EditorCommandKind::Query,
            PerformanceInspectParams,
            &EditorCommandRegistry::HandlePerformanceSnapshot>(
            "perf_inspect",
            "Where frame time goes; use it for 'slow', 'stutter' or 'fps'. Gives frame time average, "
            "max and p50/p95/p99 of the recent frames, the slowest recent frame broken down into "
            "stages and its slowest systems, the systems with the most total time (top_systems, "
            "default 5, 0 = all), per-stage CPU time, GPU time per render pass (the last measured "
            "frame, read without waiting for the GPU), draw counts, long frames and audio underruns. "
            "Start from the largest number. reset_peaks starts a new measuring window: maxima and the "
            "recent frames are cleared after this answer",
            PerformanceInspectParams::DescribeType().BuildJsonSchema()
        )
    );
}

void EditorCommandRegistry::AddSceneCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, EditUndoParams, &EditorCommandRegistry::HandleEditUndo>(
            "edit_undo",
            "Take back your newest edit: entities, tuning, material looks and prefab files go back to "
            "before it (simulation progress stays). The person and agents share one history, newest "
            "first, and you can undo only while your edit is the newest. Inside one AI chat reply all "
            "its edits are one step",
            EditUndoParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, EditRedoParams, &EditorCommandRegistry::HandleEditRedo>(
            "edit_redo",
            "Make the edit edit_undo took back again. A new edit drops what could be redone",
            EditRedoParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Query, EditHistoryParams, &EditorCommandRegistry::HandleEditHistory>(
            "edit_history",
            "List the undo history of the person and agents, newest first: each step's number, who made "
            "it (person or agent and its session) and what it changed (entity, component.field, value "
            "before the step and now). redo_count says how many undone steps edit_redo can bring back",
            EditHistoryParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, EditRevertParams, &EditorCommandRegistry::HandleEditRevert>(
            "edit_revert",
            "Take back one step of edit_history however old, keeping the newer ones: what it changed "
            "goes back to before it (later edits of the same fields too). It is recorded as a new edit, "
            "so edit_undo brings the step back. An agent reverts only its own steps",
            EditRevertParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SceneLoadParams, &EditorCommandRegistry::HandleSceneLoad>(
            "scene_load",
            "Load a declarative .scene.json file via VFS and watch for hot-reload; it replaces the loaded one and "
            "drops its unsaved edits. 'path' is a "
            "logical VFS path such as 'engine://scenes/<name>.scene.json' or "
            "'game://scenes/<name>.scene.json'. A prefab ('game://prefabs/<name>.prefab.json') opens by itself "
            "on a preview stage (light, floor, camera) that is never saved: its parts are edited with the same "
            "entity commands, entity_spawn adds a part under its root, render_turnaround shows it from every "
            "side, and scene_save writes the prefab for every place that uses it. A particle effect "
            "('engine://particles/<name>.particle.json') opens the same way and plays over and over: particle_patch "
            "changes it, render_record shows how it moves",
            SceneLoadParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SceneSaveParams, &EditorCommandRegistry::HandleSceneSave>(
            "scene_save",
            "Save the loaded scene (or open prefab) file with the changes made by entity_spawn / entity_patch since it "
            "was loaded (values as they were set; positions the simulation moved are never saved). "
            "'path' is a logical VFS path inside a writable mount such as "
            "'game://scenes/<name>.scene.json'; without it the loaded file is saved, and another path "
            "saves a copy. Edits inside a prefab "
            "instance (entity_patch shows 'prefab_instance') are saved into that prefab file instead, "
            "and every live instance takes them; 'prefabs' lists the files with their instance counts. "
            "'uuids' saves only the changes of those entities (scene_changes lists them) and of the "
            "entities the file needs with them; the rest stay unsaved. "
            "Save only when the user asks or at the end of a headless batch job",
            SceneSaveParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Query, SceneChangesParams, &EditorCommandRegistry::HandleSceneChanges>(
            "scene_changes",
            "List what scene_save would write: each new, deleted or changed entity, its changed "
            "component.field names and who made each change last (person or agent; left out when that "
            "edit is no longer in edit_history)",
            SceneChangesParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Edit, SceneDiscardParams, &EditorCommandRegistry::HandleSceneDiscard>(
            "scene_discard",
            "Put entities back as the scene file has them and drop their unsaved changes: changed fields "
            "go back, new entities go away, deleted ones return (with what was deleted with them). "
            "scene_changes lists what can be discarded; edit_undo brings the changes back. Discard the "
            "person's changes only when they ask",
            SceneDiscardParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SceneRecoverParams, &EditorCommandRegistry::HandleSceneRecover>(
            "scene_recover",
            "After the Editor crashed: open the scene it had and put back the scene, tuning, material "
            "and particle edits that were not saved. They stay unsaved. Replaces the loaded scene and its unsaved "
            "edits. Fails when no such edits are waiting",
            SceneRecoverParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, NavigationBakeParams, &EditorCommandRegistry::HandleNavigationBake>(
            "navigation_bake",
            "Write the current static navigation mesh to cooked content for reuse on scene load. "
            "Run sim_step first after loading a scene with NavigationSurface.",
            NavigationBakeParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SceneReloadParams, &EditorCommandRegistry::HandleSceneReload>(
            "scene_reload",
            "Restart the loaded scene: read its .scene.json file from disk again and reset the "
            "simulation to the file's starting state. Unsaved entity_spawn / entity_patch changes "
            "are discarded (scene_save first to keep them); live tuning_patch values stay. Fails "
            "when no scene file is loaded",
            SceneReloadParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, SceneClearParams, &EditorCommandRegistry::HandleSceneClear>(
            "scene_clear",
            "Clear all entities and switch to an empty scene",
            SceneClearParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Query, ContentCheckParams, &EditorCommandRegistry::HandleContentCheck>(
            "content_check",
            "Read every JSON file of engine:// and game:// (scenes, prefabs, UI screens and styles, animation graphs, "
            "behaviors, particles, sequences, sound cues, tunings, string tables, playtests) as the game would, and "
            "return the wrong ones: the file, the field and the names it may have. Run it after writing such files; "
            "the running scene does not change",
            ContentCheckParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, ContentReloadParams, &EditorCommandRegistry::HandleContentReload>(
            "content_reload",
            "Re-read every watched file and the asset manifest on the next frame, for a change hot reload "
            "missed. The scene keeps running; scene_reload restarts it",
            ContentReloadParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, TuningPatchParams, &EditorCommandRegistry::HandleTuningPatch>(
            "tuning_patch",
            "Patch fields of a registered engine or game tuning domain without restart: patch holds "
            "fields only (world_query include_resources shows them). Live only: "
            "tuning_save writes the domain to its config file to keep a change",
            TuningPatchParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, TuningSaveParams, &EditorCommandRegistry::HandleTuningSave>(
            "tuning_save",
            "Write a tuning domain's live values to its config file, which keeps what tuning_patch changed. "
            "Save only when the user asks",
            TuningSaveParams::DescribeType().BuildJsonSchema()
        )
    );
}

void EditorCommandRegistry::AddEngineAndMaterialCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, DebugDrawParams, &EditorCommandRegistry::HandleDebugDraw>(
            "debug_draw",
            "Draw debug shapes in WorldPosition64 coordinates: give the shapes to draw (line, box, sphere, axes), "
            "each with its own fields. Returns what is drawn now",
            DebugDrawParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, EngineQuitParams, &EditorCommandRegistry::HandleEngineQuit>(
            "engine_quit",
            "Quit the running engine: its window closes and the process exits after this reply, so "
            "every later tool call fails until the user starts the engine again. Unsaved "
            "entity_spawn / entity_patch changes are lost (scene_save first to keep them). Quit "
            "only when the user asks or at the end of a headless batch job; to restart the scene "
            "use scene_reload instead",
            EngineQuitParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<
            EditorCommandKind::Control,
            EngineRebuildRestartParams,
            &EditorCommandRegistry::HandleEngineRebuildRestart>(
            "engine_rebuild_restart",
            "After changing C++ code: when your reply ends, the engine builds while the game goes "
            "on. When only game code changed, the running engine swaps it in; when engine code "
            "changed, the engine restarts. Either way the game goes on where it was (every entity, "
            "field and running state, the pause and the unsaved scene changes), and a message brings "
            "the build result, what the new build could not take back (a removed or retyped field) "
            "and the times taken. A failed build changes nothing in the running game and the message "
            "has the compiler errors. fresh: true restarts and starts the scene from its file instead. "
            "Works only from the Editor AI chat",
            EngineRebuildRestartParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Query, MaterialInspectParams, &EditorCommandRegistry::HandleMaterialInspect>(
            "material_inspect",
            "Material look values in the <model>.cook.json rule vocabulary. target = a cooked model name "
            "(lists every material its meshes use) or a material path <model>/mat_<n>. Each entry "
            "has path, source_name (the glTF material name a cook.json rule matches with \"name\"), "
            "values, and for overridden materials the cooked values plus cook_json_rule",
            MaterialInspectParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, MaterialPatchParams, &EditorCommandRegistry::HandleMaterialPatch>(
            "material_patch",
            "Change a material's look live (seen next frame). fields uses the <model>.cook.json / "
            ".material.json keys: base_color [r,g,b(,a)], emissive [r,g,b], metallic, roughness, "
            "normal_scale, occlusion_strength, alpha_mode (Opaque/Mask/Blend), alpha_cutoff, "
            "double_sided; shading_model (LitPbr/Unlit/Toon), role (None/Face/Skin/Hair/Eye/Brow/Cloth/"
            "Metal), outline, see_through, eye_parallax (bool), custom_params [ShadingShift, "
            "ShadingToony, ShadeLuminance], toon_params [OutlineWidthScale, RimScale, SpecularScale, "
            "ShadowScale], shade_color [r,g,b], outline_color [r,g,b,blend]; Lit PBR: ior (0 or >= 1), "
            "specular_factor, specular_color [r,g,b], clearcoat [factor, roughness], "
            "detail_uv_scale, detail_normal_scale; shorter arrays keep the rest. Live only: lasts "
            "until material_reset or quit; material_save writes it into the file it is cooked from",
            MaterialPatchParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, MaterialResetParams, &EditorCommandRegistry::HandleMaterialReset>(
            "material_reset",
            "Drop live material_patch overrides: one material (path) or all (no path); the cooked "
            "values show again",
            MaterialResetParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, MaterialSaveParams, &EditorCommandRegistry::HandleMaterialSave>(
            "material_save",
            "Write a material's material_patch changes into the file it is cooked from: a model material "
            "goes into the model's .cook.json as a rule matching its glTF name (placed last so it "
            "wins), a material instance into its .material.json. The live look stays; a game's "
            "file is cooked again right away (engine_state 'hot_reload' shows a failure), an engine file by "
            "the next build. Save only when the user asks",
            MaterialSaveParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Query, HumanoidInspectParams, &EditorCommandRegistry::HandleHumanoidInspect>(
            "humanoid_inspect",
            "Which bone of a cooked character model is which humanoid bone: bones (VRM 1.0 name -> joint), "
            "missing_required_bones (humanoid clips do not play right without them) and set_in_file (the bones its "
            ".cook.json names; the cooker found the rest by their names)",
            HumanoidInspectParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, HumanoidSaveParams, &EditorCommandRegistry::HandleHumanoidSave>(
            "humanoid_save",
            "Correct which bone of a character model is which humanoid bone: writes bones into the "
            "\"humanoid_bones\" of the model's .cook.json and keeps the others there. A game's model is cooked again "
            "right away (engine_state 'hot_reload' shows a failure), an engine model by the next build",
            HumanoidSaveParams::DescribeType().BuildJsonSchema()
        )
    );
}

void EditorCommandRegistry::AddParticleCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        MakeCommand<EditorCommandKind::Query, ParticleInspectParams, &EditorCommandRegistry::HandleParticleInspect>(
            "particle_inspect",
            "Read a particle effect as it plays now, unsaved changes included: emitters by name, their init and "
            "update modules by type. include_schema adds every module, renderer and value there is, with limits, "
            "meaning and the values each starts with",
            ParticleInspectParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, ParticlePatchParams, &EditorCommandRegistry::HandleParticlePatch>(
            "particle_patch",
            "Change a particle effect live, everywhere it plays: the living particles stay while values change, and "
            "the effect starts over when emitters, max_particles or a renderer change. patch has the shape "
            "particle_inspect returns and only what changes; a value replaces the old one whole (a curve or a "
            "random range too), null removes an emitter, module or value, and a new emitter or module name is added "
            "with its starting values. A wrong value is refused and nothing changes. Not written to the file until "
            "particle_save. scene_load of the .particle.json shows the effect alone on a preview stage; "
            "render_record shows how it moves",
            ParticlePatchParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, ParticleResetParams, &EditorCommandRegistry::HandleParticleReset>(
            "particle_reset",
            "Drop an effect's unsaved particle_patch changes: it plays from its file again. edit_undo brings them "
            "back",
            ParticleResetParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, ParticleSaveParams, &EditorCommandRegistry::HandleParticleSave>(
            "particle_save",
            "Write an effect's particle_patch changes into its .particle.json, or a copy to target_path. Refused "
            "when the file changed on disk meanwhile. Save only when the user asks",
            ParticleSaveParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, ParticlePlayParams, &EditorCommandRegistry::HandleParticlePlay>(
            "particle_play",
            "Start every playing effect over from its first frame. only_emitters shows just those emitters of this "
            "effect until the next particle_play without it",
            ParticlePlayParams::DescribeType().BuildJsonSchema()
        )
    );
}

void EditorCommandRegistry::AddReplayCommands(std::vector<EditorCommand>& Table) {
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, ReplaySaveParams, &EditorCommandRegistry::HandleReplaySave>(
            "replay_save",
            "Save the input the engine recorded since the scene last started (load, reload or replay; "
            "up to an hour) as a .replay.json file, with the start state (scene with its unsaved "
            "changes, tuning) and the current simulation state hash as the expected end. Use it when "
            "the person says something just looked wrong, then replay_play it to see it again. "
            "'path' is a logical path ending in .replay.json (default "
            "capture/replays/replay_<time>.replay.json)",
            ReplaySaveParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, ReplayPlayParams, &EditorCommandRegistry::HandleReplayPlay>(
            "replay_play",
            "Replay a .replay.json file or the play inside a recording (.mp4 or .png of render_record or the "
            "Editor's record button; sim_rewind with a time_sec of capture_read then shows any moment of it "
            "with every entity's state): restore its start state (like scene_reload, unsaved scene "
            "changes are dropped) and feed its recorded input tick by tick instead of live input. "
            "watch_last_sec: run everything before the last N seconds fast and play those at the play "
            "speed (default: play all). run_to_end: run the whole replay inside this call (no "
            "watching) and return the result. At the end the simulation pauses on the last recorded "
            "tick; replay_inspect says whether the state matches the recording (same build and "
            "platform only)",
            ReplayPlayParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Query, ReplayInspectParams, &EditorCommandRegistry::HandleReplayInspect>(
            "replay_inspect",
            "Replay progress and result (phase idle / playing / finished / stopped, tick, matches "
            "with expected and actual state hash) and what is being recorded now (start tick, ticks, "
            "changes a replay would not repeat)",
            ReplayInspectParams::DescribeType().BuildJsonSchema()
        )
    );
    Table.push_back(
        MakeCommand<EditorCommandKind::Control, ReplayStopParams, &EditorCommandRegistry::HandleReplayStop>(
            "replay_stop",
            "Stop a running replay; live input drives the game again from the current state",
            ReplayStopParams::DescribeType().BuildJsonSchema()
        )
    );

    Table.push_back(
        MakeCommand<EditorCommandKind::Control, PlaytestRunParams, &EditorCommandRegistry::HandlePlaytestRun>(
            "playtest_run",
            "Play a .playtest.json scenario inside this call and return its report: the steps "
            "(Step, MoveTo, LookAt, WaitUntil, Check, Call) play through sim_step input and the "
            "other agent tools as an agent would, fail_if checks end the run early, and 'passed' says "
            "whether every goal check held at the end. The report also has each step's result, the "
            "simulated and wall seconds (sim_sec, wall_sec), frame_budget and perf_inspect. Pass 'runs' > 1 to "
            "soak-test consecutive runs in one process (reloads the scene on each run and checks alive_entities "
            "stability). 'path' is a logical path such as 'game://playtests/<name>.playtest.json'",
            PlaytestRunParams::DescribeType().BuildJsonSchema()
        )
    );
}

std::vector<EditorCommand> EditorCommandRegistry::BuildCommands(const world::World& SourceWorld) {
    std::vector<EditorCommand> Table;
    AddWorldQueryCommands(Table);
    AddWorldEditCommands(Table, SourceWorld);
    AddSimulationCommands(Table, SourceWorld);
    AddCaptureAndLogCommands(Table);
    AddSceneCommands(Table);
    AddEngineAndMaterialCommands(Table);
    AddParticleCommands(Table);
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
    : TargetRuntime(InRuntime)
    , Recorder(std::make_unique<SceneRecorder>(InRuntime)) {}

EditorCommandRegistry::~EditorCommandRegistry() = default;

namespace {

// The input schemas list these names, and swapped game code can rename a type without changing how many there are.
[[nodiscard]] std::string JoinTypeNames(const world::World& SourceWorld) {
    std::string Names;
    for (const auto& Types :
         {SourceWorld.GetRegisteredComponents(), SourceWorld.GetRequestTypes(), SourceWorld.GetMessageTypes()}) {
        for (const core::TypeDescriptor* const Type : Types) {
            Names.append(Type->Name).push_back(' ');
        }
        Names.push_back('\n');
    }
    return Names;
}

}  // namespace

const std::vector<EditorCommand>& EditorCommandRegistry::ListCommands() {
    const world::World& SourceWorld = TargetRuntime.GetWorld();
    std::string TypeNames = JoinTypeNames(SourceWorld);
    if (CachedCommands.empty() || CachedTypeNames != TypeNames) {
        CachedCommands = BuildCommands(SourceWorld);
        CachedTypeNames = std::move(TypeNames);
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
    const EditSource* const OuterSource = std::exchange(RunningSource, &Source);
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
    Recorder->UpdateEncoding();
    return core::Json{
        {"subsystem", "plana::agent::EditorCommandRegistry"},
        {"commands_run", CommandsRun},
        {"commands_failed", CommandsFailed},
        {"quit_requested", QuitRequested},
        {"recording",
         {{"phase", core::EnumName(Recorder->GetPhase())},
          {"progress", Recorder->GetProgress()},
          {"last",
           Recorder->GetResult() ? *Recorder->GetResult() : core::Json(Recorder->GetResult().error().Message)}}},
    };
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

core::Result<core::Json> EditorCommandRegistry::HandleEditUndo(const EditUndoParams&) {
    if (core::Result<void> Allowed = CheckMayTakeBack(Undo.TryGetNextUndo(), "undo"); !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    return DescribeUndo(Undo.Undo(TargetRuntime));
}

core::Result<core::Json> EditorCommandRegistry::HandleEditRedo(const EditRedoParams&) {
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

core::Result<core::Json> EditorCommandRegistry::HandleEditHistory(const EditHistoryParams&) {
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

core::Result<core::Json> EditorCommandRegistry::HandleEngineQuit(const EngineQuitParams&) {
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
