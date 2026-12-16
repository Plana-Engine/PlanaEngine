// The agent tool catalog: every RPC tool's name, kind, description and JSON Schema for its params.

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "AgentToolParams.h"
#include "JsonSchemaCheck.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
std::vector<AgentToolSpecification> AgentDispatcher::BuildToolCatalogForWorld(const world::World& SourceWorld) {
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
    const core::Json Vector2Schema{
        {"type", "array"},
        {"items", {{"type", "number"}}},
        {"minItems", 2},
        {"maxItems", 2},
    };
    const core::Json WorldPositionSchema{
        {"type", "array"},
        {"items", {{"type", "number"}}},
        {"minItems", 3},
        {"maxItems", 3},
    };

    std::vector<AgentToolSpecification> Tools;
    core::Json EngineStateTargets = core::Json::MakeArray({"all", "agent"});
    for (const std::string_view Name : runtime::Runtime::GetEngineStateNames()) {
        EngineStateTargets.PushBack(Name);
    }
    core::Json LogCategoryNames = core::Json::MakeArray();
    for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
        LogCategoryNames.PushBack(std::string(core::Logger::CategoryToString(Category)));
    }
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "world_query",
            .Run = &CallHandler<&AgentDispatcher::HandleWorldQuery>,
            .Description = "The one way to read the World: alive entities and their component values (filters, "
                           "limit/offset; limit 0 lists none), include_resources for every World resource (tunings "
                           "by tuning_patch domain, game resources by type name), include_schemas for the component, "
                           "request and message schemas. Engine internals outside the World are engine_state, one "
                           "entity's engine internals entity_inspect, timings perf_inspect. world \"ui\" reads the UI "
                           "world instead: the open screens' entities, NodeRuntime their boxes in display pixels, "
                           "InteractionRuntime their button states (screens and focus: engine_state ui)",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"world", {{"type", "string"}, {"enum", {"game", "ui"}}}},
                     {"with_components", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                     {"without_components", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                     {"name", {{"type", "string"}}},
                     {"name_contains", {{"type", "string"}}},
                     {"tag", {{"type", "string"}, {"description", "Only entities whose Tag component is this"}}},
                     {"uuid", {{"type", "string"}}},
                     {"include_components", {{"type", "boolean"}}},
                     {"include_schemas", {{"type", "boolean"}}},
                     {"include_resources", {{"type", "boolean"}}},
                     {"limit", {{"type", "integer"}, {"minimum", 0}}},
                     {"offset", {{"type", "integer"}, {"minimum", 0}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "engine_state",
            .Run = &CallHandler<&AgentDispatcher::HandleEngineState>,
            .Description =
                "Engine internals that are not World data, by part ('all' = every part): GPU, assets, jobs, "
                "physics and animation caches, the schedule ('systems'), the input resolved last frame, the "
                "audio device and clock, the World's storage counts ('world'). 'game' is the running game module, "
                "its scene match and the game state it is in; 'ui' the open UI screens (bottom first, input mode, "
                "cancel action) and the focused button. Entities, components and resources (tunings, game "
                "values, SequencePlayer and SequencePlayerRuntime) are world_query; one entity's engine internals "
                "entity_inspect; timings perf_inspect",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"subsystem", {{"type", "string"}, {"enum", EngineStateTargets}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "entity_inspect",
            .Run = &CallHandler<&AgentDispatcher::HandleEntityInspect>,
            .Description = "One entity's engine internals by uuid (world_query finds it by name): physics (Jolt "
                           "body/character/ragdoll) and anim (graph, blend space, IK, retarget, morphs). Its component "
                           "values are world_query {uuid}",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"uuid", {{"type", "string"}}}}},
                {"required", {"uuid"}},
            },
        }
    );

    const core::Json RotationSchema{
        {"type", "array"},
        {"items", {{"type", "number"}}},
        {"minItems", 3},
        {"maxItems", 3},
    };
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "entity_local_to_world",
            .Run = &CallHandler<&AgentDispatcher::HandleEntityLocalToWorld>,
            .Description =
                "Turn points given in an anchor entity's own space into world values to put into entity_spawn, "
                "prefab_spawn or entity_patch as they are: 'in front of X by 2 m' is position [0, 0, -2] (the "
                "anchor faces local -Z, right is +X, up is +Y). Uses the anchor's whole world rotation (a tilted "
                "camera's front is where it looks) and never its scale: offsets are meters. rotation [pitch, yaw, "
                "roll] "
                "in degrees turns a point relative to the anchor (left out: the anchor's own)",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"uuid", {{"type", "string"}}},
                     {"points",
                      {{"type", "array"},
                       {"minItems", 1},
                       {"items",
                        {{"type", "object"},
                         {"properties", {{"position", WorldPositionSchema}, {"rotation", RotationSchema}}},
                         {"required", {"position"}}}}}},
                 }},
                {"required", {"uuid", "points"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "entity_spawn",
            .Run = &CallHandler<&AgentDispatcher::HandleEntitySpawn>,
            .Description = "Spawn an ECS entity in WorldPosition64 coordinates with declarative components. Axes: "
                           "right-handed, +Y up, meters; every entity (cameras too) faces local -Z, right is local "
                           "+X. look_at turns local -Z toward the point. To place it relative to another entity, get "
                           "the world position and rotation from entity_local_to_world",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"name", {{"type", "string"}}},
                     {"uuid", {{"type", "string"}}},
                     {"components", ComponentsMapSchema},
                     {"look_at", WorldPositionSchema},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "prefab_spawn",
            .Run = &CallHandler<&AgentDispatcher::HandlePrefabSpawn>,
            .Description =
                "Spawn a whole prefab instance (engine:// or game://prefabs/<name>.prefab.json) in "
                "WorldPosition64 coordinates. The file and every instance uuid are checked first; on any "
                "error nothing is spawned. Returns the root entity and entity_uuids of the instance. "
                "look_at turns the root's local -Z toward the point. parent (an entity uuid) attaches the root "
                "to that entity; position is then relative to it and look_at is refused. To place it relative to "
                "an entity without attaching it, get the world position from entity_local_to_world",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"prefab", {{"type", "string"}}},
                     {"name", {{"type", "string"}}},
                     {"uuid", {{"type", "string"}}},
                     {"parent", {{"type", "string"}}},
                     {"position", WorldPositionSchema},
                     {"look_at", WorldPositionSchema},
                 }},
                {"required", {"prefab"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "prefab_create",
            .Run = &CallHandler<&AgentDispatcher::HandlePrefabCreate>,
            .Description = "Save an entity and its children as a new prefab file (engine:// or "
                           "game://prefabs/<name>.prefab.json; an existing file is refused) and turn them into an "
                           "instance of it: the root keeps its uuid, name, placement and parent, the children get "
                           "prefab instance uuids. Entities already in a prefab instance, or links to entities outside "
                           "the selection, are refused. Writes the file right away; the scene records the instance "
                           "root for scene_save",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"uuid", {{"type", "string"}}}, {"path", {{"type", "string"}}}}},
                {"required", {"uuid", "path"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "prefab_thumbnail",
            .Run = &CallHandler<&AgentDispatcher::HandlePrefabThumbnail>,
            .Description = "Render a thumbnail PNG of a prefab: spawns it at its own position, frames it with the "
                           "active camera from the front, captures, then removes the instance and puts the camera "
                           "back. Meant for engine://scenes/prefab_thumbnail.scene.json (a camera and a light only). "
                           "output_path is a logical VFS path such as 'capture/thumbnails/<name>.png'",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"prefab", {{"type", "string"}}}, {"output_path", {{"type", "string"}}}}},
                {"required", {"prefab", "output_path"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "entity_patch",
            .Run = &CallHandler<&AgentDispatcher::HandleEntityPatch>,
            .Description = "Modify an existing entity by uuid (partial field patch; world_query finds the uuid by "
                           "name). Removing an entity is entity_despawn. Axes: right-handed, +Y up, meters; "
                           "every entity (cameras too) faces local -Z, "
                           "right is local +X. look_at turns local -Z toward the point",
            .InputSchema = {
                {"type", "object"},
                {"required", {"uuid"}},
                {"properties",
                 {
                     {"uuid", {{"type", "string"}}},
                     {"set_name", {{"type", "string"}}},
                     {"components", ComponentsMapSchema},
                     {"remove_components", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                     {"look_at", WorldPositionSchema},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "entity_despawn",
            .Run = &CallHandler<&AgentDispatcher::HandleEntityDespawn>,
            .Description = "Despawn an entity by uuid, with its children (entities whose ChildOf chain leads to it); "
                           "returns every removed uuid in despawned_uuids",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"uuid", {{"type", "string"}}}}},
                {"required", {"uuid"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "sim_step",
            .Run = &CallHandler<&AgentDispatcher::HandleSimStep>,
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
                "paused (DevTools), each frame advances one "
                "tick "
                "and the simulation stays paused.",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"frames", {{"type", "integer"}, {"minimum", 0}, {"maximum", 100000}}},
                     {"inputs",
                      {{"type", "array"},
                       {"items",
                        {{"type", "object"},
                         {"properties",
                          {
                              {"move_axis", Vector2Schema},
                              {"look_delta", Vector2Schema},
                              {"pointer", Vector2Schema},
                              {"left_trigger", {{"type", "number"}}},
                              {"right_trigger", {{"type", "number"}}},
                              {"raw_left_trigger", {{"type", "number"}}},
                              {"raw_right_trigger", {{"type", "number"}}},
                              {"has_gamepad_analog", {{"type", "boolean"}}},
                              {"raw_left_stick", Vector2Schema},
                              {"raw_right_stick", Vector2Schema},
                              {"actions", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                              {"axes", {{"type", "object"}, {"additionalProperties", {{"type", "number"}}}}},
                              {"keys", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                              {"repeat", {{"type", "integer"}, {"minimum", 1}, {"maximum", 10000}}},
                          }}}}}},
                     {"observe",
                      {{"type", "object"},
                       {"properties",
                        {
                            {"entities", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                            {"engine_state", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                            {"query", {{"type", "object"}}},
                            {"input", {{"type", "boolean"}}},
                            {"capture", {{"type", {"boolean", "object"}}}},
                        }}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "world_send_request",
            .Run = &CallHandler<&AgentDispatcher::HandleWorldSendRequest>,
            .Description =
                "Send a one-shot command to an engine system, the same request game code sends with "
                "World::SendRequest (start a roll: type AnimationActionRequest, fields {target: <uuid>, "
                "state_name: \"Rolling\"}). The next tick's consumer takes it; nothing is saved to the scene. "
                "world_query include_schemas lists every request type and its fields under request_schemas",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"type", {{"type", "string"}}},
                     {"fields", {{"type", "object"}}},
                 }},
                {"required", {"type"}},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "world_read_messages",
            .Run = &CallHandler<&AgentDispatcher::HandleWorldReadMessages>,
            .Description =
                "Read what happened in the last tick: the messages of one type that engine and game systems wrote "
                "(type CollisionMessage: contacts and trigger overlaps; AnimationNotifyMessage: footsteps). Step "
                "with sim_step, then read; each tick starts empty. world_query include_schemas lists every message "
                "type and its fields under message_schemas",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"type", {{"type", "string"}}}}},
                {"required", {"type"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "sim_set_speed",
            .Run = &CallHandler<&AgentDispatcher::HandleSimSetSpeed>,
            .Description =
                "Set how fast the game plays for watching: 1 normal, below 1 slow motion (each tick advances "
                "less time), above 1 fast forward (more ticks per frame). Range 0.05 to 4; sound plays only "
                "at 1. The person changes it with F7/F8 in DevTools; set it back to 1 when you are done. "
                "Headless runs (deterministic clock) keep one tick per sim_step frame and ignore fast forward",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"speed", {{"type", "number"}, {"minimum", 0.05}, {"maximum", 4.0}}}}},
                {"required", {"speed"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "render_capture",
            .Run = &CallHandler<&AgentDispatcher::HandleRenderCapture>,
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
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"output_path", {{"type", "string"}}},
                     {"golden_path", {{"type", "string"}}},
                     {"diff_output_path", {{"type", "string"}}},
                     {"max_rmse", {{"type", "number"}}},
                     {"min_ssim", {{"type", "number"}}},
                     {"include_base64", {{"type", "boolean"}}},
                     {"visualization_mode", {{"type", "string"}}},
                 }},
            },
        }
    );

    const core::Json CapturePathSchema{
        {"type", "object"},
        {"properties", {{"path", {{"type", "string"}}}}},
        {"required", {"path"}},
    };
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "capture_read",
            .Run = &CallHandler<&AgentDispatcher::HandleCaptureRead>,
            .Description = "Read the reproduction info inside an engine capture PNG (render_capture or the PrtScr key "
                           "in a window): build commit/config, scene, frame/sim_tick, camera Transform/Camera, "
                           "timeline times, engine and render Tuning (tone_mapper, visualization_mode, ...). path is a "
                           "logical VFS path such as 'capture/<name>.png'",
            .InputSchema = CapturePathSchema,
        }
    );
    core::Json RestoreSchema = CapturePathSchema;
    RestoreSchema["properties"]["load_scene"] = {{"type", "boolean"}};
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "capture_restore",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    core::Result<core::Json> Restored = Dispatcher.HandleCaptureRestore(Params);
                    if (Restored && Dispatcher.UndoJournal != nullptr &&
                        (*Restored)["scene_loaded"].AsBool().value_or(false)) {
                        Dispatcher.UndoJournal->NoteSceneReplaced();
                    }
                    return Restored;
                },
            .Description =
                "Put the view of an engine capture PNG back: loads its scene (load_scene=false keeps the "
                "loaded one), applies its engine and render Tuning, seeks its sequences to the captured time "
                "(paused) and moves the camera there; then render_capture shows the same view. Live only "
                "(never saved by scene_save). Physics and SpringBone state are not restored, and live "
                "material_patch / unsaved entity edits are only reported in warnings. Check same_commit "
                "and same_config in the reply before comparing pixels",
            .InputSchema = RestoreSchema,
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "log_read",
            .Run = &CallHandler<&AgentDispatcher::HandleLogRead>,
            .Description =
                "Read the engine's recent log lines (newest kept: 2000). Default: warnings and errors only. Pass "
                "after_sequence = the last_sequence of your previous read to get only new lines; check this "
                "after changing the game or rebuilding, since problems often show only in the log. A line logged "
                "inside a scheduled system also has system (its name) and tick (the simulation tick). contains "
                "filters by text (message, category or system); category keeps one category (the module that "
                "logged: Render, Physics, Game ...). min_levels in the reply is each category's lowest kept level "
                "(log_set_level changes it)",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"after_sequence", {{"type", "integer"}, {"minimum", 0}}},
                     {"min_level", {{"type", "string"}, {"enum", {"debug", "info", "warn", "error", "fatal"}}}},
                     {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 500}}},
                     {"contains", {{"type", "string"}}},
                     {"category", {{"type", "string"}, {"enum", LogCategoryNames}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "log_set_level",
            .Run = &CallHandler<&AgentDispatcher::HandleLogSetLevel>,
            .Description =
                "Set the lowest log level the engine keeps, for one category (\"Physics\") or, without category, "
                "for all. Lines below it are never made, so log_read cannot show them. Every category starts at "
                "info; use debug on one category while chasing a problem, then set it back to info. "
                "Live only (the person sets start values with --log-level). log_read's min_levels shows the "
                "current levels",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"level", {{"type", "string"}, {"enum", {"debug", "info", "warn", "error", "fatal"}}}},
                     {"category", {{"type", "string"}, {"enum", LogCategoryNames}}},
                 }},
                {"required", {"level"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "perf_inspect",
            .Run = &CallHandler<&AgentDispatcher::HandlePerformanceSnapshot>,
            .Description = "Where frame time goes; use it for 'slow', 'stutter' or 'fps'. Gives frame time average, "
                           "max and p50/p95/p99 of the recent frames, the slowest recent frame broken down into "
                           "stages and its slowest systems, the systems with the most total time (top_systems, "
                           "default 5, 0 = all), per-stage CPU time, GPU time per render pass (the last measured "
                           "frame, read without waiting for the GPU), draw counts, long frames and audio underruns. "
                           "Start from the largest number. reset_peaks starts a new measuring window: maxima and the "
                           "recent frames are cleared after this answer",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"reset_peaks", {{"type", "boolean"}}},
                     {"top_systems", {{"type", "integer"}, {"minimum", 0}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "scene_load",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.NoteSceneReplacedOnSuccess(
                        CallTyped<SceneLoadParams, &AgentDispatcher::HandleSceneLoad>(Dispatcher, Params)
                    );
                },
            .Description = "Load a declarative .scene.json file via VFS and watch for hot-reload. 'path' is a "
                           "logical VFS path such as 'engine://scenes/<name>.scene.json' or "
                           "'game://scenes/<name>.scene.json'",
            .InputSchema = SceneLoadParams::DescribeType().BuildJsonSchema(),
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "scene_save",
            .Run = &CallTyped<SceneSaveParams, &AgentDispatcher::HandleSceneSave>,
            .Description = "Save the loaded scene file with the changes made by entity_spawn / entity_patch since it "
                           "was loaded (values as they were set; positions the simulation moved are never saved). "
                           "'path' is a logical VFS path inside a writable mount such as "
                           "'game://scenes/<name>.scene.json'; another path saves a copy. Edits inside a prefab "
                           "instance (entity_patch shows 'prefab_instance') are saved into that prefab file instead, "
                           "and every live instance takes them; 'prefabs' lists the files with their instance counts. "
                           "Save only when the user asks or at the end of a headless batch job",
            .InputSchema = SceneSaveParams::DescribeType().BuildJsonSchema(),
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "scene_reload",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.NoteSceneReplacedOnSuccess(
                        CallTyped<SceneReloadParams, &AgentDispatcher::HandleSceneReload>(Dispatcher, Params)
                    );
                },
            .Description = "Restart the loaded scene: read its .scene.json file from disk again and reset the "
                           "simulation to the file's starting state. Unsaved entity_spawn / entity_patch changes "
                           "are discarded (scene_save first to keep them); live tuning_patch values stay. Fails "
                           "when no scene file is loaded",
            .InputSchema = SceneReloadParams::DescribeType().BuildJsonSchema(),
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "scene_clear",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.NoteSceneReplacedOnSuccess(
                        CallTyped<SceneClearParams, &AgentDispatcher::HandleSceneClear>(Dispatcher, Params)
                    );
                },
            .Description = "Clear all entities and switch to an empty scene",
            .InputSchema = SceneClearParams::DescribeType().BuildJsonSchema(),
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "tuning_patch",
            .Run = &CallHandler<&AgentDispatcher::HandleTuningPatch>,
            .Description = "Patch fields of a registered engine or game tuning domain without restart: patch holds "
                           "fields only (world_query include_resources shows them). Live only: "
                           "nothing writes it back, so edit the tuning JSON file (hot reloaded) to keep a change",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"domain",
                      {{"type", "string"},
                       {"description", "Tuning domain, e.g. render (tone mapper, anti-aliasing, visualization mode)"}}},
                     {"patch",
                      {{"type", "object"}, {"description", R"(Fields to change, e.g. {"tone_mapper": "Aces"})"}}},
                 }},
                {"required", {"domain", "patch"}},
                {"additionalProperties", false},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "debug_draw",
            .Run = &CallHandler<&AgentDispatcher::HandleDebugDraw>,
            .Description = "Emit WorldPosition64 debug lines, wire boxes, wire spheres, or axes",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"kind", {{"type", "string"}, {"enum", {"line", "box", "sphere", "axes", "clear"}}}},
                     {"start", WorldPositionSchema},
                     {"end", WorldPositionSchema},
                     {"center", WorldPositionSchema},
                     {"origin", WorldPositionSchema},
                     {"half_extents", WorldPositionSchema},
                     {"radius", {{"type", "number"}}},
                     {"length", {{"type", "number"}}},
                     {"color", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 4}, {"maxItems", 4}}},
                     {"depth_test", {{"type", "boolean"}}},
                     {"duration_frames", {{"type", "integer"}, {"minimum", 0}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "engine_quit",
            .Run = &CallHandler<&AgentDispatcher::HandleEngineQuit>,
            .Description = "Quit the running engine: its window closes and the process exits after this reply, so "
                           "every later tool call fails until the user starts the engine again. Unsaved "
                           "entity_spawn / entity_patch changes are lost (scene_save first to keep them). Quit "
                           "only when the user asks or at the end of a headless batch job; to restart the scene "
                           "use scene_reload instead",
            .InputSchema = {{"type", "object"}, {"properties", core::Json::MakeObject()}},
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "engine_rebuild_restart",
            .Run = &CallHandler<&AgentDispatcher::HandleEngineRebuildRestart>,
            .Description = "After changing C++ code: when your reply ends, the engine quits, rebuilds its "
                           "executables and starts again where the game was (every entity, field and running "
                           "state, the pause and the unsaved scene changes); the conversation continues with a "
                           "message carrying the build result, what the new build could not take back (a removed "
                           "or retyped field) and the times taken. On a failed build the previous executable "
                           "starts the same way and the message has the compiler errors. fresh: true starts the "
                           "scene from its file instead. Works only from the DevTools AI chat",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"fresh",
                      {{"type", "boolean"},
                       {"description", "Start the scene from its file instead of where the game was"}}},
                 }},
            },
        }
    );

    const core::Json NumberArray{{"type", "array"}, {"items", {{"type", "number"}}}};
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "material_inspect",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.HandleMaterial("inspect", Params);
                },
            .Description =
                "Material look values in the <model>.cook.json rule vocabulary. target = a cooked model name "
                "(lists every material its meshes use) or a material path <model>/mat_<n>. Each entry "
                "has path, source_name (the glTF material name a cook.json rule matches with \"name\"), "
                "values, and for overridden materials the cooked values plus cook_json_rule",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"target", {{"type", "string"}}}}},
                {"required", {"target"}},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "material_patch",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.HandleMaterial("patch", Params);
                },
            .Description = "Change a material's look live (seen next frame). fields uses the <model>.cook.json keys: "
                           "shading_model (LitPbr/Unlit/Toon), role (None/Face/Skin/Hair/Eye/Brow/Cloth/Metal), "
                           "outline, see_through, eye_parallax (bool), custom_params [ShadingShift, ShadingToony, "
                           "ShadeLuminance], toon_params [OutlineWidthScale, RimScale, SpecularScale, ShadowScale], "
                           "shade_color [r,g,b], outline_color [r,g,b,blend]; Lit PBR: ior (0 or >= 1), "
                           "specular_factor, specular_color [r,g,b], clearcoat [factor, roughness], "
                           "detail_uv_scale, detail_normal_scale; shorter arrays keep the rest. Live "
                           "only: lasts until material_reset or quit. To keep it, add the returned cook_json_rule "
                           "to the materials list of the model's .cook.json (after rules it must win over) and "
                           "recook",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"path", {{"type", "string"}}},
                     {"fields",
                      {
                          {"type", "object"},
                          {"properties",
                           {
                               {"shading_model", {{"type", "string"}, {"enum", {"LitPbr", "Unlit", "Toon"}}}},
                               {"role",
                                {{"type", "string"},
                                 {"enum", {"None", "Face", "Skin", "Hair", "Eye", "Brow", "Cloth", "Metal"}}}},
                               {"outline", {{"type", "boolean"}}},
                               {"see_through", {{"type", "boolean"}}},
                               {"eye_parallax", {{"type", "boolean"}}},
                               {"custom_params", NumberArray},
                               {"toon_params", NumberArray},
                               {"shade_color", NumberArray},
                               {"outline_color", NumberArray},
                               {"ior", {{"type", "number"}}},
                               {"specular_factor", {{"type", "number"}}},
                               {"specular_color", NumberArray},
                               {"clearcoat", NumberArray},
                               {"detail_uv_scale", {{"type", "number"}}},
                               {"detail_normal_scale", {{"type", "number"}}},
                           }},
                          {"additionalProperties", false},
                      }},
                 }},
                {"required", {"path", "fields"}},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "material_reset",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.HandleMaterial("reset", Params);
                },
            .Description = "Drop live material_patch overrides: one material (path) or all (no path); the cooked "
                           "values show again",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"path", {{"type", "string"}}}}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "replay_save",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.HandleReplay("save", Params);
                },
            .Description = "Save the input the engine recorded since the scene last started (load, reload or replay; "
                           "up to an hour) as a .replay.json file, with the start state (scene with its unsaved "
                           "changes, tuning) and the current simulation state hash as the expected end. Use it when "
                           "the person says something just looked wrong, then replay_play it to see it again. "
                           "'path' is a logical path ending in .replay.json (default "
                           "capture/replays/replay_<time>.replay.json)",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"path", {{"type", "string"}}}}},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "replay_play",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.NoteSceneReplacedOnSuccess(Dispatcher.HandleReplay("play", Params));
                },
            .Description = "Replay a .replay.json file: restore its start state (like scene_reload, unsaved scene "
                           "changes are dropped) and feed its recorded input tick by tick instead of live input. "
                           "watch_last_sec: run everything before the last N seconds fast and play those at the play "
                           "speed (default: play all). run_to_end: run the whole replay inside this call (no "
                           "watching) and return the result. At the end the simulation pauses on the last recorded "
                           "tick; replay_inspect says whether the state matches the recording (same build and "
                           "platform only)",
            .InputSchema = {
                {"type", "object"},
                {"required", {"path"}},
                {"properties",
                 {
                     {"path", {{"type", "string"}}},
                     {"watch_last_sec", {{"type", "number"}, {"minimum", 0.0}}},
                     {"run_to_end", {{"type", "boolean"}}},
                 }},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "replay_inspect",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.HandleReplay("inspect", Params);
                },
            .Description = "Replay progress and result (phase idle / playing / finished / stopped, tick, matches "
                           "with expected and actual state hash) and what is being recorded now (start tick, ticks, "
                           "changes a replay would not repeat)",
            .InputSchema = {{"type", "object"}, {"properties", core::Json::MakeObject()}},
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "replay_stop",
            .Run =
                [](AgentDispatcher& Dispatcher, const core::Json& Params) {
                    return Dispatcher.HandleReplay("stop", Params);
                },
            .Description = "Stop a running replay; live input drives the game again from the current state",
            .InputSchema = {{"type", "object"}, {"properties", core::Json::MakeObject()}},
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "playtest_run",
            .Run = &CallHandler<&AgentDispatcher::HandlePlaytestRun>,
            .Description =
                "Play a .playtest.json scenario inside this call and return its report: the steps "
                "(Step, MoveTo, LookAt, WaitUntil, Check, Call) play through sim_step input and the "
                "other agent tools as an agent would, fail_if checks end the run early, and 'passed' says "
                "whether every goal check held at the end. The report also has each step's result, the "
                "simulated and wall seconds (sim_sec, wall_sec) and perf_inspect. 'path' is a logical path such as "
                "'game://playtests/<name>.playtest.json'",
            .InputSchema = {
                {"type", "object"},
                {"required", {"path"}},
                {"properties", {{"path", {{"type", "string"}}}}},
            },
        }
    );

    for (AgentToolSpecification& Tool : Tools) {
        switch (Tool.Kind) {
            case AgentToolKind::Query:
                Tool.Description += ". [query: reads only]";
                break;
            case AgentToolKind::Edit:
                Tool.Description += ". [edit: recorded for scene_save]";
                break;
            case AgentToolKind::Control:
                Tool.Description += ". [control: drives the running engine; scene_save never keeps it]";
                break;
        }
    }
    for (AgentToolSpecification& Tool : Tools) {
        CloseObjectSchemas(Tool.InputSchema);
    }
    return Tools;
}

const char* AgentToolKindToString(AgentToolKind Kind) noexcept {
    switch (Kind) {
        case AgentToolKind::Query:
            return "query";
        case AgentToolKind::Edit:
            return "edit";
        case AgentToolKind::Control:
            return "control";
    }
    return "control";
}

std::vector<AgentToolSpecification> AgentDispatcher::BuildToolCatalog() const {
    return BuildToolCatalogForWorld(TargetRuntime.GetWorld());
}

const AgentToolSpecification* AgentDispatcher::FindTool(std::string_view Name) {
    const usize ComponentCount = TargetRuntime.GetWorld().GetRegisteredComponents().size();
    if (CachedToolCatalog.empty() || CachedToolCatalogComponentCount != ComponentCount) {
        CachedToolCatalog = BuildToolCatalog();
        CachedToolCatalogComponentCount = ComponentCount;
    }
    const auto It = std::ranges::find(CachedToolCatalog, Name, &AgentToolSpecification::Name);
    return It == CachedToolCatalog.end() ? nullptr : &*It;
}

std::vector<AgentToolSpecification> AgentDispatcher::BuildDefaultToolCatalog() {
    world::World DefaultWorld;
    runtime::Runtime::RegisterEngineComponents(DefaultWorld);
    return BuildToolCatalogForWorld(DefaultWorld);
}

}  // namespace plana::agent
