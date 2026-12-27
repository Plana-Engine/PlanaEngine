#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "PlayerJoin.h"
#include "PreviewStage.h"
#include "RuntimeImpl.h"
#include "RuntimeWriteKey.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Assert.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/core/PathText.h"
#include "plana/core/Profiler.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/navigation/Navigation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/CrashHandler.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/JsonFileLibrary.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/AssetCooking.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/DrawPose.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"
#include "plana/world/WorldDifference.h"

namespace plana::runtime {

namespace {

constexpr std::string_view ShaderPathPrefix = "shader/";

[[nodiscard]] bool IsPrefabFile(std::string_view Path) {
    return Path.ends_with(core::PrefabFileSuffix);
}

[[nodiscard]] bool IsParticleEffectFile(std::string_view Path) {
    return Path.ends_with(core::ParticleEffectFileSuffix);
}

[[nodiscard]] core::Json MakeEmptyScene(std::string_view Name, std::string_view RequiredGameModule) {
    core::Json Empty{
        {"schema_version", world::SceneSerializer::CurrentSchemaVersion},
        {"scene_name", Name},
        {"entities", core::Json::MakeArray()},
    };
    if (!RequiredGameModule.empty()) {
        Empty["required_game_module"] = RequiredGameModule;
    }
    return Empty;
}

[[nodiscard]] std::string ParticleEffectName(std::string_view Path) {
    Path.remove_suffix(core::ParticleEffectFileSuffix.size());
    return std::string(Path.substr(Path.find_last_of('/') + 1u));
}

[[nodiscard]] core::Result<void> CheckPrefabFile(
    const world::World& Source,
    const platform::VirtualFileSystem& Files,
    std::string_view Path,
    const core::Json& Root
) {
    if (!IsPrefabFile(Path)) {
        return {};
    }
    if (const auto Read = world::ReadPrefabJson(Source, Files, core::PrefabPath(core::PathText{Path}), Root); !Read) {
        return core::Fail(Read.error().WithContext(std::format("prefab '{}'", Path)));
    }
    return {};
}

// The text of a scene file. An open variant is edited as a whole, with the parts of its base prefab in the text.
[[nodiscard]] core::Result<std::string> FillInSceneText(
    const world::World& Source,
    const platform::VirtualFileSystem& Files,
    std::string_view Path,
    std::string Text
) {
    const core::Result<core::Json> Root =
        IsPrefabFile(Path) ? core::Json::Parse(Text) : core::Result<core::Json>(core::Json{});
    if (!Root || !world::IsPrefabVariantFile(*Root)) {
        return Text;
    }
    core::Result<core::Json> Whole =
        world::ReadWholePrefabJson(Source, Files, core::PrefabPath(core::PathText{Path}), *Root);
    if (!Whole) {
        return core::Fail(std::move(Whole).error().WithContext(std::format("prefab '{}'", Path)));
    }
    return core::ToCanonicalJsonText(*Whole);
}

[[nodiscard]] core::Result<std::string> ReadSceneText(
    const world::World& Source,
    const platform::VirtualFileSystem& Files,
    std::string_view Path
) {
    core::Result<std::string> Text = Files.ReadText(Path);
    return Text ? FillInSceneText(Source, Files, Path, *std::move(Text)) : std::move(Text);
}

void RecordPlaceInScene(const world::World& Source, world::EntityId Entity, world::SceneEditSet& OutEdits) {
    static const std::vector<std::string> Parent{"parent"};
    static const std::vector<std::string> Placement{"position", "rotation", "scale"};
    OutEdits.RecordFields(Source, Entity, "ChildOf", Parent);
    OutEdits.RecordFields(Source, Entity, "Transform", Placement);
}

[[nodiscard]] world::EntityId FindAuthoredRoot(const world::World& Source) {
    for (const world::EntityId Entity : Source.GetAliveEntitiesSorted()) {
        const auto* const Parent = Source.TryGet<world::ChildOfComponent>(Entity);
        if ((Parent == nullptr || !Parent->Parent.IsSet()) && !Source.IsSpawnedAtRuntime(Entity)) {
            return Entity;
        }
    }
    return {};
}

std::string NavigationPath(std::string_view Scene, const gameplay::IGameModule* Game) {
    const std::string_view Project = Game != nullptr ? Game->GetName() : std::string_view{};
    return std::format(
        "cooked://navigation/{:016x}/{:016x}.navmesh",
        core::HashString64(Project),
        core::HashString64(Scene)
    );
}

template <typename FormatTraits>
[[nodiscard]] HotReloadLibrary MakeHotReloadLibrary(platform::JsonFileLibrary<FormatTraits>& Library) {
    return {
        .Kind = FormatTraits::Name,
        .TakeNewlyReadPaths =
            [&Library] {
                Library.ReadAppearedFiles();
                return Library.TakeNewlyReadPaths();
            },
        .Contains =
            [&Library](std::string_view Path) {
                return Library.Contains(Path);
            },
        .Reload =
            [&Library](std::string_view Path, const core::Json& Root) {
                return Library.FromJson(Path, Root);
            },
    };
}

struct SceneFile {
    core::Json Root;
    std::string Text;
    std::optional<core::Json> Effect{};  // a particle effect file, opened in a scene without entities
};

[[nodiscard]] core::Result<SceneFile> ReadSceneFile(
    const world::World& Source,
    const platform::VirtualFileSystem& Files,
    std::string_view LogicalOrPhysicalPath
) {
    core::Result<std::string> Text = ReadSceneText(Source, Files, LogicalOrPhysicalPath);
    if (!Text) {
        return core::Fail(std::move(Text).error().WithContext("scene"));
    }
    core::Result<core::Json> Root = core::Json::Parse(*Text);
    if (!Root) {
        return core::Fail(
            std::move(Root).error().WithContext(std::format("scene: '{}' is not valid JSON", LogicalOrPhysicalPath))
        );
    }
    if (IsParticleEffectFile(LogicalOrPhysicalPath)) {
        return SceneFile{
            .Root = MakeEmptyScene(ParticleEffectName(LogicalOrPhysicalPath), {}),
            .Text = *std::move(Text),
            .Effect = *std::move(Root),
        };
    }
    return SceneFile{.Root = *std::move(Root), .Text = *std::move(Text)};
}

[[nodiscard]] std::vector<world::EntityId> CollectCoveredEntities(
    const world::World& TargetWorld,
    gameplay::SaveScope Scope
) {
    std::vector<world::EntityId> Covered;
    switch (Scope) {
        case gameplay::SaveScope::Game:
            TargetWorld.Each<gameplay::SavedComponent>([&](world::EntityId Marked, const gameplay::SavedComponent&) {
                const std::vector<world::EntityId> Family = TargetWorld.CollectWithDescendants(Marked);
                Covered.insert(Covered.end(), Family.begin(), Family.end());
            });
            break;
        case gameplay::SaveScope::FastRestart:
            Covered = TargetWorld.GetAliveEntitiesSorted();
            break;
    }
    return Covered;
}

void RestoreSavedEntity(
    world::World& TargetWorld,
    const gameplay::SaveGameContents::Entity& Entry,
    gameplay::SaveScope Scope
) {
    const auto LogFailure = [&Entry](const core::Result<void>& Done) {
        if (!Done) {
            PLANA_LOG_ERROR("Save game entity {}: {}", Entry.Id.ToString(), Done.error().Message);
        }
    };
    const bool FastRestart = Scope == gameplay::SaveScope::FastRestart;
    world::EntityId Entity = TargetWorld.FindEntityByUuid(Entry.Id);
    if (Entity.IsValid()) {
        std::vector<std::string> NotSaved;
        const core::Json Current = TargetWorld.SerializeEntity(Entity, core::FieldFilter::Saved);
        for (const auto& [Component, Fields] : Current["components"].Members()) {
            if (!Entry.Components.Contains(Component) && TargetWorld.CheckComponentsRemovable(std::array{Component})) {
                NotSaved.push_back(Component);
            }
        }
        LogFailure(TargetWorld.RemoveEntityComponentsByName(Entity, NotSaved));
    } else {
        Entity = Entry.SpawnedAtRuntime ? TargetWorld.SpawnAtRuntime(RuntimeWrite, Entry.Name, Entry.Id)
                                        : TargetWorld.SpawnWithUuid(Entry.Name, Entry.Id);
    }
    LogFailure(TargetWorld.ApplyEntityComponentsJson(
        Entity,
        Entry.Components,
        FastRestart ? core::FieldFilter::All : core::FieldFilter::Saved
    ));
    if (auto* const Name = TargetWorld.TryGet<world::NameComponent>(Entity); FastRestart && Name != nullptr) {
        Name->Name = Entry.Name;
    }
    LogFailure(TargetWorld.RestoreEngineStateJson(RuntimeWrite, Entity, Entry.EngineState));
}

void RestoreSaveGame(
    world::World& TargetWorld,
    const gameplay::SaveGameContents& Save,
    const LocalPersonList& LocalPersons
) {
    for (const world::GameResourceSetter& Set : Save.GameResources) {
        Set(TargetWorld);
    }

    std::unordered_set<core::Uuid, core::UuidHasher> Saved;
    for (const gameplay::SaveGameContents::Entity& Entry : Save.Entities) {
        Saved.insert(Entry.Id);
    }
    for (const world::EntityId Entity : CollectCoveredEntities(TargetWorld, Save.Scope)) {
        if (TargetWorld.IsAlive(Entity) && !Saved.contains(TargetWorld.GetUuid(Entity))) {
            TargetWorld.Despawn(Entity);
        }
    }

    for (const gameplay::SaveGameContents::Entity& Entry : Save.Entities) {
        RestoreSavedEntity(TargetWorld, Entry, Save.Scope);
    }
    if (!Save.Entities.empty()) {
        TargetWorld.SetUuidCounter(RuntimeWrite, Save.UuidCounter);
    }
    RestorePlayers(TargetWorld, Save.Players, LocalPersons);
    if (auto* const State = TargetWorld.TryGetResource<gameplay::GameStateResource>();
        State != nullptr && Save.Scope == gameplay::SaveScope::FastRestart && !Save.GameState.IsEmpty()) {
        State->Current = Save.GameState;
        State->Pause = Save.GamePause;
    }
    TargetWorld.SyncTransforms();
}

[[nodiscard]] core::Json ReadEntityComponents(const core::Json& SceneFile, const core::Uuid& Id) {
    const core::Json* const Entries = SceneFile.Find("entities");
    if (Entries != nullptr) {
        for (const core::Json& Entry : Entries->Elements()) {
            const core::Json* const Components = Entry.Find("components");
            if (Components != nullptr && core::Uuid::Parse(Entry.StringOr("uuid")) == Id) {
                return *Components;
            }
        }
    }
    return core::Json::MakeObject();
}

// Someone changed in the file what the person has changed here too; the next save writes over it.
void WarnAboutHiddenChanges(const core::Json& OldFile, const core::Json& NewFile, const world::SceneEditSet& Edits) {
    for (const auto& [Id, Entity] : Edits.GetEntityEdits()) {
        const core::Json Old = ReadEntityComponents(OldFile, Id);
        const core::Json New = ReadEntityComponents(NewFile, Id);
        for (const auto& [Component, Fields] : Entity.ChangedFields) {
            for (const auto& [Field, Value] : Fields.Members()) {
                if (Old[Component][Field] != New[Component][Field]) {
                    PLANA_LOG_WARN(
                        "The scene file has another {}.{} of entity {} now, but your unsaved one stays; saving writes "
                        "over the file's",
                        Component,
                        Field,
                        Id.ToString()
                    );
                }
            }
        }
    }
}

void WatchPhysicalFile(platform::FileWatcher& Watcher, std::string_view LogicalPath, std::string_view PhysicalPath) {
    if (const core::Result<void> Watched = Watcher.WatchFile(LogicalPath, PhysicalPath); !Watched) {
        PLANA_LOG_WARN("Hot reload does not watch '{}': {}", LogicalPath, Watched.error().Message);
    }
}

}  // namespace

void WatchForHotReload(
    platform::FileWatcher& Watcher,
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalPath
) {
    if (const std::optional<std::string> Physical = Vfs.FindLooseFile(LogicalPath); Physical.has_value()) {
        WatchPhysicalFile(Watcher, LogicalPath, *Physical);
    }
}

core::Result<std::string> Runtime::BakeNavigation() {
    const auto& Scene = GetLoadedScenePath();
    if (Scene.empty() || Scene.contains("://local/") ||
        !(Scene.starts_with("engine://") || Scene.starts_with("game://"))) {
        return core::Fail(core::ErrorCode::Refused, "navigation_bake needs a non-local engine or game scene");
    }
    const auto* Mesh = std::as_const(Self->ActiveWorld).TryGetResource<navigation::NavigationState>()->TryGetMesh();
    if (Mesh == nullptr) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "navigation_bake needs a walkable NavigationSurface after sim_step"
        );
    }
    auto Path = NavigationPath(Scene, TryGetGameModule());
    if (auto Written = Self->Vfs.WriteBytesAtomic(Path, Mesh->Cook()); !Written) {
        return core::Fail(Written.error());
    }
    return Path;
}

core::Result<void> Runtime::LoadScene(std::string_view LogicalOrPhysicalPath) {
    const LocalPersonList KeptPersons = std::exchange(Self->LocalPersons, Self->OwnPersons);
    if (core::Result<void> Loaded = Self->ReplaceWorldFromSceneFile(LogicalOrPhysicalPath, nullptr); !Loaded) {
        Self->LocalPersons = KeptPersons;
        return Loaded;
    }
    StopReplay();
    Self->ResetRuntimeSession();
    Self->PlayStart = {};
    return {};
}

core::Result<void> Runtime::Impl::ReplaceWorldFromSceneFile(
    std::string_view LogicalOrPhysicalPath,
    const gameplay::SaveGameContents* Save
) {
    core::Result<SceneFile> File = ReadSceneFile(ActiveWorld, Vfs, LogicalOrPhysicalPath);
    if (!File) {
        return core::Fail(std::move(File).error());
    }
    if (File->Effect.has_value()) {
        if (core::Result<void> Read = Particles.GetEffects().FromJson(LogicalOrPhysicalPath, *File->Effect); !Read) {
            return core::Fail(
                std::move(Read).error().WithContext(std::format("particle effect '{}'", LogicalOrPhysicalPath))
            );
        }
        ParticleEdits.Forget(LogicalOrPhysicalPath);
    }
    return ReplaceWorldFromSceneJson(LogicalOrPhysicalPath, File->Root, std::move(File->Text), Save, {});
}

core::Result<void> Runtime::Impl::ReplaceWorldFromSceneJson(
    std::string_view LogicalPath,
    const core::Json& Root,
    std::string Text,
    const gameplay::SaveGameContents* Save,
    const world::SceneEditSet& InstanceEdits
) {
    if (core::Result<void> Valid = CheckPrefabFile(ActiveWorld, Vfs, LogicalPath, Root); !Valid) {
        return Valid;
    }
    if (core::Result<void> Loaded = world::SceneSerializer::FromJson(ActiveWorld, Root, InstanceEdits); !Loaded) {
        return Loaded;
    }
    if (IsPrefabFile(LogicalPath)) {
        const std::vector<world::EntityId> Parts = ActiveWorld.CollectWithDescendants(FindAuthoredRoot(ActiveWorld));
        SpawnPreviewStage(ActiveWorld, MeasureEntityBounds(ActiveWorld, Assets, Parts).value_or(EntityBounds{}));
    }
    if (IsParticleEffectFile(LogicalPath)) {
        if (const auto Effect = Particles.GetEffects().GetOrLoad(LogicalPath); Effect != nullptr) {
            SpawnParticlePreview(ActiveWorld, *Effect);
        }
    }
    if (Save != nullptr) {
        RestoreSaveGame(ActiveWorld, *Save, LocalPersons);
    }

    ResetAfterWorldReplacement();
    MoveViewerCameraTo(LogicalPath);
    if (OpenScenePath != LogicalPath) {
        CloseScene();
    }
    OpenScenePath = std::string(LogicalPath);
    OpenSceneText = std::move(Text);
    FileProblems.erase(OpenScenePath);
    const auto Cooked = NavigationPath(LogicalPath, Owner.TryGetGameModule());
    if (Vfs.Exists(Cooked)) {
        if (auto Bytes = Vfs.ReadBytes(Cooked)) {
            ActiveWorld.TryGetResource<navigation::NavigationState>()->SetCookedTiles(std::move(*Bytes));
        }
    }
    if (Config.EnableHotReload && !LogicalPath.empty()) {
        WatchForHotReload(Watcher, Vfs, OpenScenePath);
        for (const core::PrefabPath& Base : ListBasesOfOpenPrefab()) {
            WatchForHotReload(Watcher, Vfs, Base.GetPath());
        }
    }
    for (u32 Slot = 0; Slot < LocalPlayerCount; ++Slot) {
        JoinLocalPlayer(Slot);
    }
    EnterMultiplayerScene(LogicalPath);
    CheckSceneGameModuleRequirement();
    return {};
}

core::Result<std::vector<core::Uuid>> Runtime::Impl::GoToScene(
    std::string_view LogicalPath,
    const gameplay::SaveGameContents* Save
) {
    const std::string LeftScene = OpenScenePath;
    const bool EntersPlayStartScene =
        LogicalPath != LeftScene && PlayStart.Started && LogicalPath == PlayStart.ScenePath;
    world::SceneEditSet Edits;
    if (LogicalPath == LeftScene) {
        Edits = SceneEdits;
    } else if (EntersPlayStartScene) {
        Edits = PlayStart.SceneEdits;
    }

    core::Result<SceneFileForEdits> File = ReadSceneFileForEdits(LogicalPath);
    if (!File && LogicalPath == LeftScene) {
        PLANA_LOG_WARN("The scene goes on as its file was last read: {}", File.error().Message);
        File = ReadSceneAsLastRead();
    }
    if (!File) {
        return core::Fail(std::move(File).error());
    }
    world::SceneEditSet LeftEdits = SceneEdits;
    core::Result<std::vector<core::Uuid>> Skipped =
        ReplaceWorldFromEditedScene(LogicalPath, *std::move(File), std::move(Edits), Save);
    if (!Skipped) {
        return Skipped;
    }
    if (LogicalPath != LeftScene) {
        if (PlayStart.Started && LeftScene == PlayStart.ScenePath) {
            PlayStart.SceneEdits = std::move(LeftEdits);
        } else if (!LeftEdits.IsEmpty()) {
            PLANA_LOG_WARN("Unsaved edits of {} entities in '{}' are gone", LeftEdits.GetEntityCount(), LeftScene);
        }
    }
    if (EntersPlayStartScene) {
        PlayStart.SceneEdits.Clear();
    }
    return Skipped;
}

core::Result<Runtime::Impl::SceneFileForEdits> Runtime::Impl::ReadSceneFileForEdits(
    std::string_view LogicalPath
) const {
    std::string Text;
    if (!LogicalPath.empty()) {
        core::Result<std::string> Read = ReadSceneText(ActiveWorld, Vfs, LogicalPath);
        if (!Read) {
            return core::Fail(std::move(Read).error().WithContext("scene"));
        }
        Text = *std::move(Read);
    }
    core::Result<core::Json> Root = SceneRootForEdits(LogicalPath, Text);
    if (!Root) {
        return core::Fail(std::move(Root).error());
    }
    return SceneFileForEdits{.Root = *std::move(Root), .Text = std::move(Text)};
}

core::Result<Runtime::Impl::SceneFileForEdits> Runtime::Impl::ReadSceneAsLastRead() const {
    core::Result<core::Json> Root = SceneRootForEdits(OpenScenePath, OpenSceneText);
    if (!Root) {
        return core::Fail(std::move(Root).error());
    }
    return SceneFileForEdits{.Root = *std::move(Root), .Text = OpenSceneText};
}

core::Result<std::vector<core::Uuid>> Runtime::Impl::ReplaceWorldFromEditedScene(
    std::string_view LogicalPath,
    SceneFileForEdits File,
    world::SceneEditSet Edits,
    const gameplay::SaveGameContents* Save
) {
    world::EditedScene Edited = world::PutEditsIntoScene(ActiveWorld, Vfs, std::move(File.Root), Edits);
    if (core::Result<void> Loaded =
            ReplaceWorldFromSceneJson(LogicalPath, Edited.Scene, std::move(File.Text), Save, Edited.InstanceEdits);
        !Loaded) {
        return core::Fail(
            Edits.IsEmpty() ? std::move(Loaded).error()
                            : std::move(Loaded).error().WithContext("scene with its unsaved edits")
        );
    }
    SetSceneEdits(std::move(Edits));
    return std::move(Edited.Skipped);
}

core::Result<std::vector<core::Uuid>> Runtime::OpenSceneForEditing(
    std::string_view LogicalPath,
    world::SceneEditSet Edits
) {
    core::Result<Impl::SceneFileForEdits> File = Impl::SceneFileForEdits{.Root = MakeEmptyScene({}, {}), .Text = {}};
    if (!LogicalPath.empty()) {
        File = Self->ReadSceneFileForEdits(LogicalPath);
    }
    if (!File) {
        return core::Fail(std::move(File).error());
    }
    core::Result<std::vector<core::Uuid>> Skipped =
        Self->ReplaceWorldFromEditedScene(LogicalPath, *std::move(File), std::move(Edits), nullptr);
    if (!Skipped) {
        return Skipped;
    }
    StopReplay();
    Self->ResetRuntimeSession();
    Self->PlayStart = {};
    return Skipped;
}

std::vector<UnsavedScene> Runtime::ListUnsavedScenes() const {
    std::vector<UnsavedScene> Scenes;
    if (HasPlayLeftItsScene() && !Self->PlayStart.SceneEdits.IsEmpty()) {
        Scenes.push_back({.Path = Self->PlayStart.ScenePath, .Edits = Self->PlayStart.SceneEdits});
    }
    if (!Self->SceneEdits.IsEmpty()) {
        Scenes.push_back({.Path = Self->OpenScenePath, .Edits = Self->SceneEdits});
    }
    return Scenes;
}

void Runtime::Impl::TakeTickEndRequests() {
    TakeMultiplayerRequests();
    DropRequestsOnlyTheHostMayMake();
    world::World& Source = ActiveWorld;
    for (const gameplay::DeleteSaveRequest& Delete : Source.TakeRequests<gameplay::DeleteSaveRequest>()) {
        SaveGame.DeleteSlots.push_back(Delete.Slot);
    }
    if (const auto Save = Source.TakeLastRequest<gameplay::SaveGameRequest>()) {
        SaveGame.SaveSlot = Save->Slot;
    }
    if (const auto Load = Source.TakeLastRequest<gameplay::LoadGameRequest>()) {
        SaveGame.LoadSlot = Load->Slot;
    }
    if (auto Load = Source.TakeLastRequest<gameplay::SceneLoadRequest>()) {
        SceneLoad.Request = std::move(Load);
    }
    if (!Source.TakeRequests<gameplay::GameQuitRequest>().empty()) {
        if (Replay.IsRunning()) {
            PLANA_LOG_INFO("GameQuitRequest ignored: a replay is watched past the point where the player quit");
        } else {
            GameQuitPending = true;
        }
    }
    if (const auto Players = Source.TakeLastRequest<gameplay::LocalPlayersRequest>()) {
        SetLocalPlayerCount(Players->Count);
    }
    for (gameplay::CloseScreenRequest& Request : Source.TakeRequests<gameplay::CloseScreenRequest>()) {
        UiScreenChanges.Closes.push_back(std::move(Request));
    }
    for (gameplay::OpenScreenRequest& Request : Source.TakeRequests<gameplay::OpenScreenRequest>()) {
        UiScreenChanges.Opens.push_back(std::move(Request));
    }
}

void Runtime::Impl::ApplyPendingSaveGame() {
    using enum gameplay::SaveSlotOperation;
    PendingSaveGame Pending = std::exchange(SaveGame, PendingSaveGame{});
    if (!ActiveWorld.IsHost()) {
        // The host saves and loads for everyone; who asks on another machine still gets an answer.
        for (const auto& [Slot, Operation] : {std::pair{&Pending.SaveSlot, Save}, std::pair{&Pending.LoadSlot, Load}}) {
            if (const std::optional<core::StringId> Asked = std::exchange(*Slot, std::nullopt)) {
                SaveGame.Results.push_back(
                    {.Slot = *Asked,
                     .Operation = Operation,
                     .Error = "only the host saves and loads a multiplayer game"}
                );
            }
        }
    }
    // The player's files are not part of the play: a replay gets the recorded answers (RepeatSaveSlotAnswers).
    const bool Replaying = Replay.IsRunning();
    if (!Replaying) {
        for (const core::StringId Slot : Pending.DeleteSlots) {
            NoteSaveSlotResult(Slot, Delete, DeleteSaveSlot(Slot));
        }
        if (Pending.SaveSlot.has_value()) {
            // Saving would replace the very file the game asked to continue from.
            const bool AlsoLoads = Pending.SaveSlot == Pending.LoadSlot;
            NoteSaveSlotResult(
                *Pending.SaveSlot,
                Save,
                AlsoLoads ? core::Fail(core::ErrorCode::Refused, "this tick also loads the slot")
                          : WriteSaveSlot(*Pending.SaveSlot)
            );
        }
    }
    if (const std::optional<core::StringId>& Slot = Pending.LoadSlot) {
        if (SceneLoad.Request.has_value()) {
            PLANA_LOG_WARN("LoadGameRequest for slot '{}' drops this tick's SceneLoadRequest", Slot->GetText());
            SceneLoad.Request.reset();
        }
        if (!Replaying) {
            NoteSaveSlotResult(*Slot, Load, LoadSaveSlot(*Slot));
        }
    }
}

void Runtime::Impl::NoteSaveSlotResult(
    core::StringId Slot,
    gameplay::SaveSlotOperation Operation,
    const core::Result<void>& Outcome
) {
    gameplay::SaveSlotResultMessage Result{.Slot = Slot, .Operation = Operation};
    if (!Outcome) {
        const core::Error& Error = Outcome.error();
        Result.Error = Error.Message;
        if (Error.Code == core::ErrorCode::NotFound) {
            PLANA_LOG_INFO("{} of save slot '{}': {}", core::EnumName(Operation), Slot.GetText(), Error.Message);
        } else {
            PLANA_LOG_ERROR(
                "{} of save slot '{}' failed: {}",
                core::EnumName(Operation),
                Slot.GetText(),
                Error.Message
            );
        }
    }
    SaveGame.Results.push_back(std::move(Result));
}

// After the tick's scene load: loading a scene empties the World's requests.
void Runtime::Impl::AnswerSaveSlotRequests() {
    if (Replay.IsRunning()) {
        RepeatSaveSlotAnswers();
        return;
    }
    for (const gameplay::SaveSlotResultMessage& Result : std::exchange(SaveGame.Results, {})) {
        SendSaveSlotsUpdate(Result);
    }
}

void Runtime::Impl::SendSaveSlotsUpdate(const gameplay::SaveSlotResultMessage& Result) {
    const gameplay::SaveSlotsUpdateRequest Update{
        .Slots = ListSaveSlots(),
        .AnsweredSlot = Result.Slot,
        .Operation = Result.Operation,
        .Error = Result.Error,
    };
    const core::TypeDescriptor& Type = gameplay::SaveSlotsUpdateRequest::DescribeType();
    if (const core::Result<void> Sent =
            Owner.SendRecordedRequest(Type.Name, Type.ToJson(&Update, core::FieldFilter::Saved));
        !Sent) {
        PLANA_LOG_ERROR("The save slots were not updated: {}", Sent.error().Message);
    }
}

std::vector<gameplay::SaveSlotItem> Runtime::Impl::ListSaveSlots() const {
    std::vector<gameplay::SaveSlotItem> Slots;
    for (const std::string& Path : Vfs.ListFiles("save://", gameplay::SaveSlotFileSuffix)) {
        const core::StringId Slot = gameplay::FindSlotOfSaveFile(Path);
        const std::optional<i64> WrittenUnixSec = Vfs.FindWriteTimeUnixSec(Path);
        if (!Slot.IsEmpty() && WrittenUnixSec.has_value()) {
            Slots.push_back({.Slot = Slot, .WrittenUnixSec = *WrittenUnixSec});
        }
    }
    return Slots;
}

core::Result<void> Runtime::Impl::DeleteSaveSlot(core::StringId Slot) {
    const core::Result<std::string> Path = gameplay::GetSaveSlotPath(Slot);
    if (!Path) {
        return core::Fail(Path.error());
    }
    return Vfs.RemoveFile(*Path);
}

namespace {

constexpr std::string_view PlayerSettingsPath = "save://settings.json";

constexpr std::string_view PlayerProfilePath = "save://player_profile.json";

}  // namespace

core::PersonId Runtime::Impl::ReadOrMakePlayerProfile() {
    if (Vfs.Exists(PlayerProfilePath)) {
        const core::Result<core::Json> Root = Vfs.ReadJson(PlayerProfilePath);
        if (Root) {
            if (const std::optional<core::PersonId> Person = core::PersonId::Parse(Root->StringOr("person"))) {
                return *Person;
            }
        }
        PLANA_LOG_WARN(
            "This machine's player gets a new id: {}",
            Root ? std::format("'{}' names no person", PlayerProfilePath) : Root.error().Message
        );
    }
    const core::PersonId Person{core::Uuid::NewRandom()};
    if (const core::Result<void> Written = Vfs.WriteTextAtomic(
            PlayerProfilePath,
            core::ToCanonicalJsonText(core::Json{{"person", Person.ToString()}})
        );
        !Written) {
        PLANA_LOG_ERROR("Writing '{}' failed: {}", PlayerProfilePath, Written.error().Message);
    }
    return Person;
}

void Runtime::Impl::LoadPlayerSettings() {
    if (!Vfs.Exists(PlayerSettingsPath)) {
        return;
    }
    core::Result<core::Json> Root = Vfs.ReadJson(PlayerSettingsPath);
    if (!Root) {
        PLANA_LOG_WARN("player settings: {}; using the defaults", Root.error().Message);
        return;
    }
    core::Result<world::PlayerSettings> Settings = world::PlayerSettingsFromJson(std::move(*Root));
    if (!Settings) {
        PLANA_LOG_WARN("'{}': {}; using the defaults", PlayerSettingsPath, Settings.error().Message);
        return;
    }
    SettingsInFile = *Settings;
    ActiveWorld.SetResource(Settings->Graphics);
    ActiveWorld.SetResource(Settings->Sound);
}

void Runtime::Impl::WritePlayerSettingsIfChanged() {
    const auto* Graphics = std::as_const(ActiveWorld).TryGetResource<world::GraphicsSettingsResource>();
    const auto* Sound = std::as_const(ActiveWorld).TryGetResource<world::SoundSettingsResource>();
    if (Graphics == nullptr || Sound == nullptr) {
        return;
    }
    const world::PlayerSettings Chosen{.Graphics = *Graphics, .Sound = *Sound};
    if (Chosen == SettingsInFile) {
        return;
    }
    // The settings are the player's choice, not part of the play a replay or rewind repeats.
    if (Replay.IsRunning()) {
        ActiveWorld.SetResource(SettingsInFile.Graphics);
        ActiveWorld.SetResource(SettingsInFile.Sound);
        return;
    }
    SettingsInFile = Chosen;
    const core::Json Root = world::PlayerSettingsToJson(Chosen);
    if (const core::Result<void> Written = Vfs.WriteTextAtomic(PlayerSettingsPath, core::ToCanonicalJsonText(Root));
        !Written) {
        PLANA_LOG_ERROR("Writing '{}' failed: {}", PlayerSettingsPath, Written.error().Message);
    }
}

core::Result<void> Runtime::Impl::WriteSaveSlot(core::StringId Slot) {
    core::Result<std::string> Path = gameplay::GetSaveSlotPath(Slot);
    if (!Path) {
        return core::Fail(std::move(Path).error());
    }
    if (Owner.GetLoadedScenePath().empty()) {
        return core::Fail(core::ErrorCode::Refused, "no scene is loaded; a save names the scene to load again");
    }
    core::Result<core::Json> Save = gameplay::SaveGameToJson(ActiveWorld, Owner.GetLoadedScenePath());
    if (!Save) {
        return core::Fail(std::move(Save).error());
    }
    return Vfs.WriteTextAtomic(*Path, core::ToCanonicalJsonText(*Save));
}

core::Result<void> Runtime::Impl::LoadSaveSlot(core::StringId Slot) {
    core::Result<std::string> Path = gameplay::GetSaveSlotPath(Slot);
    if (!Path) {
        return core::Fail(std::move(Path).error());
    }
    const core::Result<core::Json> Root = Vfs.ReadJson(*Path);
    if (!Root) {
        return core::Fail(Root.error().WithContext("save"));
    }
    core::Result<gameplay::SaveGameContents> Contents =
        gameplay::SaveGameFromJson(*Root, ActiveWorld, gameplay::SaveScope::Game);
    if (!Contents) {
        return core::Fail(std::move(Contents).error().WithContext(*Path));
    }
    if (const core::Result<std::vector<core::Uuid>> Loaded = GoToScene(Contents->Scene.GetPath(), &*Contents);
        !Loaded) {
        // Not the scene's own code: a missing scene is a broken save, a missing slot is not.
        return core::Fail(core::ErrorCode::InvalidData, Loaded.error().WithContext(*Path).Message);
    }
    LoadedSave = *std::move(Root);
    if (!Contents->GameState.IsEmpty()) {
        ActiveWorld.SendRequest(gameplay::GameStateChangeRequest{.Next = Contents->GameState});
    }
    return {};
}

core::Result<core::Json> Runtime::Impl::CaptureFastRestart() const {
    core::Json UnsavedTuning = core::Json::MakeObject();
    for (const world::TuningSlot& Slot : ActiveWorld.GetTunings()) {
        core::Json Fields = world::FindUnsavedTuningFields(ActiveWorld, Slot);
        const core::Json Live = ActiveWorld.TuningToJson(Slot.Name, core::FieldFilter::Saved);
        for (const auto& [Key, Value] : Live.Members()) {
            if (Slot.IsViewOption(Key)) {
                Fields[Key] = Value;
            }
        }
        if (!Fields.IsEmpty()) {
            UnsavedTuning[Slot.Name] = std::move(Fields);
        }
    }
    const gameplay::FastRestartRun Run{
        .Tick = SimTick,
        .RandomSeed = ActiveWorld.GetRandomSeed(),
        .Paused = SimulationPaused,
        .Played = PlayStart.Started,
        .NewSceneName = Owner.GetLoadedScenePath().empty() ? ActiveWorld.GetSceneName() : std::string{},
        .SceneEdits = SceneEdits.ToJson(),
        .PlayStartScene = PlayStart.ScenePath,
        .PlayStartTick = PlayStart.Tick,
        .PlayStartSceneEdits = PlayStart.SceneEdits.ToJson(),
        .UnsavedTuning = std::move(UnsavedTuning),
        .UnsavedParticleEffects = ParticleEdits.DescribeUnsaved(),
        .MaterialOverrides = CaptureMaterialOverrides(Owner),
    };
    return gameplay::SaveGameToJson(ActiveWorld, Owner.GetLoadedScenePath(), Run);
}

core::Result<void> Runtime::WriteFastRestart(std::string_view LogicalOrPhysicalPath) const {
    core::Result<core::Json> Save = Self->CaptureFastRestart();
    if (!Save) {
        return core::Fail(std::move(Save).error());
    }
    return Self->Vfs.WriteTextAtomic(LogicalOrPhysicalPath, core::ToCanonicalJsonText(*Save));
}

core::Result<std::vector<std::string>> Runtime::LoadFastRestart(std::string_view LogicalOrPhysicalPath) {
    core::Result<core::Json> Root = Self->Vfs.ReadJson(LogicalOrPhysicalPath);
    if (!Root) {
        return core::Fail(std::move(Root).error().WithContext("Fast Restart"));
    }
    return Self->RestoreFastRestart(*std::move(Root), LogicalOrPhysicalPath);
}

core::Result<std::vector<std::string>> Runtime::Impl::RestoreFastRestart(core::Json Root, std::string_view Source) {
    core::Result<gameplay::SaveGameContents> Contents =
        gameplay::SaveGameFromJson(Root, ActiveWorld, gameplay::SaveScope::FastRestart);
    if (!Contents) {
        return core::Fail(std::move(Contents).error().WithContext(Source));
    }
    std::vector<std::string> Dropped = std::move(Contents->Dropped);
    const auto ReadEdits = [&Dropped](const core::Json& EditsJson) {
        core::Result<world::SceneEditSet> Edits = world::SceneEditSet::FromJson(EditsJson);
        if (!Edits) {
            Dropped.push_back(std::format("unsaved scene edits: {}", Edits.error().Message));
            return world::SceneEditSet{};
        }
        return *std::move(Edits);
    };
    world::SceneEditSet Edits = ReadEdits(Contents->Run.SceneEdits);
    world::SceneEditSet PlayStartEdits = ReadEdits(Contents->Run.PlayStartSceneEdits);
    if (core::Result<void> Loaded = Contents->Scene.IsSet()
            ? ReplaceWorldFromSceneFile(Contents->Scene.GetPath(), &*Contents)
            : ReplaceWorldFromSceneJson({}, MakeEmptyScene(Contents->Run.NewSceneName, {}), {}, &*Contents, {});
        !Loaded) {
        return core::Fail(std::move(Loaded).error().WithContext(Source));
    }
    for (const auto& [Domain, Fields] : Contents->Run.UnsavedTuning.Members()) {
        for (const auto& [Field, Value] : Fields.Members()) {
            if (const core::Result<void> Kept = ActiveWorld.PatchTuning(Domain, {{Field, Value}}); !Kept) {
                Dropped.push_back(std::format("unsaved tuning {}.{}: {}", Domain, Field, Kept.error().Message));
            }
        }
    }
    LoadedSave = std::move(Root);
    SetSceneEdits(std::move(Edits));
    for (std::string& Problem : ParticleEdits.RestoreUnsaved(Contents->Run.UnsavedParticleEffects)) {
        Dropped.push_back(std::move(Problem));
    }
    for (std::string& Problem : RestoreMaterialOverrides(Owner, Contents->Run.MaterialOverrides)) {
        Dropped.push_back(std::move(Problem));
    }
    SimTick = Contents->Run.Tick;
    SetRandomSeed(Contents->Run.RandomSeed);
    Owner.SetSimulationPaused(Contents->Run.Paused);
    PlayStart = PlayStartState{
        .Started = Contents->Run.Played,
        .ScenePath = Contents->Run.PlayStartScene,
        .Tick = Contents->Run.PlayStartTick,
        .SceneEdits = std::move(PlayStartEdits),
    };
    return Dropped;
}

core::Result<std::vector<std::string>> Runtime::RebuildWorld() {
    return SwapGameModule(Self->GameModule);
}

core::Result<void> Runtime::Impl::TryFastRestartInTrialWorld(gameplay::IGameModule* Module, core::Json Saved) {
    world::World Trial(ActiveWorld.GetRandomSeed());
    world::SystemScheduler TrialSystems;
    RegisterEngineComponents(Trial);
    Trial.GetPrefabs().SetFileSystem(&Vfs);
    if (core::Result<void> Registered = RegisterGameAndSystems(Trial, TrialSystems, Module); !Registered) {
        return Registered;
    }
    if (core::Result<void> Tunings = LoadTuningFiles(Trial, Vfs); !Tunings) {
        return Tunings;
    }
    core::Result<gameplay::SaveGameContents> Contents =
        gameplay::SaveGameFromJson(std::move(Saved), Trial, gameplay::SaveScope::FastRestart);
    if (!Contents) {
        return core::Fail(std::move(Contents).error());
    }
    if (!Contents->Scene.IsSet()) {
        return {};
    }
    const core::Result<SceneFile> File = ReadSceneFile(Trial, Vfs, Contents->Scene.GetPath());
    if (!File) {
        return core::Fail(File.error());
    }
    return world::SceneSerializer::FromJson(Trial, File->Root);
}

core::Result<std::vector<std::string>> Runtime::SwapGameModule(gameplay::IGameModule* Module) {
    core::Result<core::Json> Saved = Self->CaptureFastRestart();
    if (!Saved) {
        return core::Fail(std::move(Saved).error().WithContext("rebuild world"));
    }
    world::SceneEditSet Edits = Self->SceneEdits;
    world::SceneEditSet PlayStartEdits = Self->PlayStart.SceneEdits;
    if (core::Result<void> Tried = Self->TryFastRestartInTrialWorld(Module, *Saved); !Tried) {
        return core::Fail(std::move(Tried).error().WithContext("rebuild world"));
    }
    Self->Systems.RemoveSystemsWithPrefix("");
    // Keyframes hold copies of the game's component pools, whose code the old module takes with it.
    Self->Recording.Keyframes.clear();
    Self->Rewind.Keyframes.clear();
    std::destroy_at(&Self->ActiveWorld);
    std::construct_at(&Self->ActiveWorld);
    Self->GameModule = Module;
    RegisterEngineComponents(Self->ActiveWorld);
    if (core::Result<void> Prepared = Self->PrepareWorld(); !Prepared) {
        return core::Fail(std::move(Prepared).error().WithContext("rebuild world"));
    }
    if (const auto* Actions = std::as_const(Self->ActiveWorld).TryGetResource<gameplay::UiActionNames>();
        Actions != nullptr) {
        Self->Ui->SetActionNames(Actions->Names);
    }
    core::Result<std::vector<std::string>> Dropped = Self->RestoreFastRestart(*std::move(Saved), "rebuilt world");
    if (Dropped) {
        // The same scenes go on, so their undo steps still fit.
        Self->SetSceneEdits(std::move(Edits));
        Self->PlayStart.SceneEdits = std::move(PlayStartEdits);
    }
    return Dropped;
}

void Runtime::Impl::ApplyPendingSceneLoad() {
    std::optional<gameplay::SceneLoadRequest> Request = std::exchange(SceneLoad.Request, std::nullopt);
    if (!Request.has_value()) {
        return;
    }
    const std::string Path = Request->Path.IsSet() ? Request->Path.GetPath() : Owner.GetLoadedScenePath();
    if (Path.empty()) {
        PLANA_LOG_ERROR("SceneLoadRequest refused: it names no scene and none is loaded");
        return;
    }
    const std::vector<world::GameResourceSetter> KeptResources = ActiveWorld.CopyResourcesKeptAcrossScenes();
    const core::Result<std::vector<core::Uuid>> Loaded = GoToScene(Path, nullptr);
    for (const world::GameResourceSetter& Set : KeptResources) {
        Set(ActiveWorld);
    }
    if (!Loaded) {
        PLANA_LOG_ERROR("SceneLoadRequest for '{}' failed: {}", Path, Loaded.error().Message);
        if (Multiplayer.SceneOnTheWay) {
            RefuseHostScene();
        }
        return;
    }
    if (!Request->NextState.IsEmpty()) {
        ActiveWorld.SendRequest(gameplay::GameStateChangeRequest{.Next = Request->NextState});
    }
}

void Runtime::Impl::ApplyPendingGameQuit() {
    if (!std::exchange(GameQuitPending, false)) {
        return;
    }
    switch (Config.GameQuit) {
        case GameQuitMode::EndProgram:
            PlatformLayer.RequestQuit();
            break;
        case GameQuitMode::StopPlay:
            if (const core::Result<core::Json> Stopped = Owner.StopPlay(); !Stopped) {
                PLANA_LOG_ERROR("GameQuitRequest failed: {}", Stopped.error().Message);
            }
            break;
    }
}

void Runtime::Impl::JoinLocalPlayer(u32 Slot) {
    if (!ActiveWorld.IsHost()) {
        return;  // the host tells who plays
    }
    JoinPlayer(ActiveWorld, JoiningPlayer{.Person = LocalPersons[Slot], .Slot = Slot});
}

void Runtime::Impl::SetLocalPlayerCount(u32 Count) {
    static_assert(gameplay::MaxPlayerSlots == platform::MaxLocalPlayers);
    PLANA_VERIFY(
        Count >= 1u && Count <= gameplay::MaxPlayerSlots,
        "{} local players: 1 to {}",
        Count,
        gameplay::MaxPlayerSlots
    );
    const u32 Players = std::clamp(Count, 1u, gameplay::MaxPlayerSlots);
    const u32 Before = std::exchange(LocalPlayerCount, Players);
    PlatformLayer.SetLocalPlayerCount(Players);
    // Player 0 joined when the scene loaded.
    for (u32 Slot = 1; Slot < Players; ++Slot) {
        JoinLocalPlayer(Slot);
    }
    for (u32 Slot = Players; Slot < Before; ++Slot) {
        RemovePlayer(ActiveWorld, Slot);
    }
}

void Runtime::Impl::CheckSceneGameModuleRequirement() {
    const std::string& Required = ActiveWorld.GetRequiredGameModule();
    const std::string_view Active = (GameModule != nullptr) ? GameModule->GetName() : std::string_view{};
    const bool Mismatch = !Required.empty() && Required != Active;
    if (Mismatch && !SceneGameModuleMismatch) {
        PLANA_LOG_WARN(
            "Scene '{}' requires game module '{}' but {}; its game-rule interactions are inactive. "
            "Launch the game executable that provides '{}' (see its plana_project.json).",
            ActiveWorld.GetSceneName(),
            Required,
            Active.empty() ? std::string("no game module is attached") : std::format("'{}' is attached", Active),
            Required
        );
    }
    SceneGameModuleMismatch = Mismatch;
}

core::Result<core::Json> Runtime::Impl::SceneRootForEdits(std::string_view ScenePath, std::string_view Text) const {
    if (ScenePath.empty() || IsParticleEffectFile(ScenePath)) {
        return MakeEmptyScene(ActiveWorld.GetSceneName(), ActiveWorld.GetRequiredGameModule());
    }
    core::Result<core::Json> Root = core::Json::Parse(Text);
    if (!Root) {
        return core::Fail(
            std::move(Root).error().WithContext(
                std::format(
                    "scene file '{}' is no longer valid JSON; fix it, or save the scene under another name",
                    ScenePath
                )
            )
        );
    }
    if (!Root->IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "scene file '{}' is no longer a JSON object; fix it, or save the scene under another name",
                ScenePath
            )
        );
    }
    if (core::Result<void> Resolved = world::SceneSerializer::ResolveFileNames(ActiveWorld, *Root); !Resolved) {
        return core::Fail(std::move(Resolved).error().WithContext(ScenePath));
    }
    return *std::move(Root);
}

core::Result<core::Json> Runtime::Impl::ReadLoadedSceneFile() const {
    const std::string& LoadedPath = OpenScenePath;
    std::string LoadedText;
    if (!LoadedPath.empty()) {
        core::Result<std::string> BaseText = ReadSceneText(ActiveWorld, Vfs, LoadedPath);
        if (!BaseText) {
            return core::Fail(
                BaseText.error().Code,
                std::format(
                    "loaded scene file can no longer be read ({}); restore it, or save the scene under another name",
                    BaseText.error().Message
                )
            );
        }
        LoadedText = *std::move(BaseText);
    }
    return SceneRootForEdits(LoadedPath, LoadedText);
}

core::Result<void> Runtime::ReadSavedScene(world::World& Out) const {
    core::Result<core::Json> Root = Self->ReadLoadedSceneFile();
    if (!Root) {
        return core::Fail(std::move(Root).error());
    }
    return Self->LoadScratchWorld(Out, *Root, {});
}

const world::World* Runtime::FindSavedScene() const {
    std::optional<Impl::SavedScene>& Read = Self->SavedSceneRead;
    const world::SceneEditSet& Edits = Self->SceneEdits;
    if (!Read.has_value() || Read->Opening != Edits.GetOpening() || Read->FileRevision != Edits.GetFileRevision()) {
        Read = Impl::SavedScene{
            .Opening = Edits.GetOpening(),
            .FileRevision = Edits.GetFileRevision(),
            .Entities = std::make_unique<world::World>(Self->ActiveWorld.GetRandomSeed()),
        };
        if (!ReadSavedScene(*Read->Entities)) {
            Read->Entities.reset();
        }
    }
    return Read->Entities.get();
}

core::Result<std::vector<core::Uuid>> Runtime::CollectWithSaveDependencies(
    std::span<const core::Uuid> OnlyEntities
) const {
    const core::Result<core::Json> Root = Self->ReadLoadedSceneFile();
    if (!Root) {
        return core::Fail(Root.error());
    }
    return Self->SceneEdits.CollectWithSaveDependencies(*Root, OnlyEntities);
}

std::vector<std::string> Runtime::ListPrefabFilesOfSave(std::span<const core::Uuid> OnlyEntities) const {
    world::SceneEditSet Saved = OnlyEntities.empty() ? Self->SceneEdits : world::SceneEditSet{};
    for (const core::Uuid& Id : OnlyEntities) {
        Saved.SetEntityEdits(Id, *Self->SceneEdits.FindEntityEdits(Id));
    }
    std::vector<std::string> Paths;
    if (const auto Planned = world::TakePrefabFileChanges(Self->ActiveWorld, Self->Vfs, Saved); Planned) {
        for (const world::PrefabFileChange& Patch : *Planned) {
            Paths.push_back(Patch.Prefab.GetPath());
        }
    }
    return Paths;
}

// A prefab file just saved reloaded its instances over the edits of them that are still unsaved.
core::Result<void> Runtime::Impl::ReapplyInstanceEdits(const world::SceneEditSet& InstanceEdits) {
    world::SceneEditSet Kept;
    for (const auto& [Id, Edits] : InstanceEdits.GetEntityEdits()) {
        if (!ActiveWorld.FindEntityByUuid(Id).IsValid()) {
            PLANA_LOG_WARN(
                "The unsaved changes of entity {} are gone: the prefab saved now has no such entity",
                Id.ToString()
            );
            SceneEdits.DiscardEntityEdits(Id);
            continue;
        }
        Kept.SetEntityEdits(Id, Edits);
    }
    if (core::Result<void> Applied = world::ApplyInstanceEdits(ActiveWorld, Kept); !Applied) {
        return Applied;
    }
    ActiveWorld.SyncTransforms();
    return {};
}

core::Result<std::vector<core::Uuid>> Runtime::Impl::ReloadPrefab(
    const core::PrefabPath& Path,
    const core::Json& Root
) {
    SavedSceneRead.reset();
    std::vector<world::EntityId> Lifted;
    if (core::Result<void> Reloaded = ActiveWorld.GetPrefabs().Reload(ActiveWorld, Path, Root, &Lifted); !Reloaded) {
        return core::Fail(std::move(Reloaded).error());
    }
    std::vector<core::Uuid> Moved;
    for (const world::EntityId Entity : Lifted) {
        RecordPlaceInScene(ActiveWorld, Entity, SceneEdits);
        Moved.push_back(ActiveWorld.GetUuid(Entity));
        PLANA_LOG_WARN(
            "Entity {} hung under a part that prefab '{}' no longer has, so it is under the part above now",
            Moved.back().ToString(),
            Path.GetPath()
        );
    }
    return Moved;
}

core::Result<void> Runtime::Impl::RefreshCachedPrefab(std::string_view Path, const core::Json& Root) {
    if (!ActiveWorld.GetPrefabs().Contains(Path)) {
        return {};
    }
    const core::Result<std::vector<core::Uuid>> Reloaded = ReloadPrefab(core::PrefabPath(core::PathText{Path}), Root);
    return Reloaded ? core::Result<void>{} : core::Fail(Reloaded.error());
}

core::Result<void> Runtime::ReloadPrefab(const core::PrefabPath& Path, const core::Json& Root) {
    const core::Result<std::vector<core::Uuid>> Reloaded = Self->ReloadPrefab(Path, Root);
    return Reloaded ? core::Result<void>{} : core::Fail(Reloaded.error());
}

core::Result<std::vector<core::Uuid>> Runtime::Impl::WritePrefabFiles(std::vector<world::PrefabFileChange>& Prefabs) {
    std::vector<core::Uuid> Moved;
    for (world::PrefabFileChange& Patch : Prefabs) {
        if (core::Result<void> Written =
                Vfs.WriteTextAtomic(Patch.Prefab.GetPath(), core::ToCanonicalJsonText(Patch.NewFile));
            !Written) {
            return core::Fail(std::move(Written).error().WithContext("prefab"));
        }
        core::Result<std::vector<core::Uuid>> Reloaded = ReloadPrefab(Patch.Prefab, Patch.NewFile);
        if (!Reloaded) {
            return core::Fail(std::move(Reloaded).error());
        }
        Moved.insert(Moved.end(), Reloaded->begin(), Reloaded->end());
    }
    return Moved;
}

bool Runtime::Impl::IsLoadedSceneFile(std::string_view LogicalOrPhysicalPath) const {
    const std::string& Loaded = OpenScenePath;
    return !Loaded.empty() &&
        (Loaded == LogicalOrPhysicalPath ||
         Vfs.ResolveWritePath(Loaded) == Vfs.ResolveWritePath(LogicalOrPhysicalPath));
}

core::Result<void> Runtime::SaveScene(
    std::string_view LogicalOrPhysicalPath,
    std::vector<core::Uuid>* OutSkipped,
    std::vector<world::PrefabFileChange>* OutPrefabs,
    std::span<const core::Uuid> OnlyEntities
) {
    if (IsParticleEffectFile(Self->OpenScenePath)) {
        return Self->ParticleEdits.Save(Self->OpenScenePath, LogicalOrPhysicalPath);
    }
    // Before anything is written: the prefab files of changed instances go first.
    if (IsPrefabFile(LogicalOrPhysicalPath) != IsPrefabFile(Self->OpenScenePath)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "a scene is saved as .scene.json and a prefab as .prefab.json, so '{}' has the wrong name",
                LogicalOrPhysicalPath
            )
        );
    }
    if (const auto Problem = Self->FileProblems.find(Self->OpenScenePath); Problem != Self->FileProblems.end() &&
        Self->IsLoadedSceneFile(LogicalOrPhysicalPath) && Self->Vfs.Exists(LogicalOrPhysicalPath)) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "'{}' changed outside and could not be loaded, so what is on the screen is not what it holds; repair "
                "it, or save to another path: {}",
                Self->OpenScenePath,
                Problem->second
            )
        );
    }
    core::Result<core::Json> Read = Self->ReadLoadedSceneFile();
    if (!Read && !Self->IsLoadedSceneFile(LogicalOrPhysicalPath)) {
        Read = Self->SceneRootForEdits(Self->OpenScenePath, Self->OpenSceneText);
    }
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    core::Json Root = *std::move(Read);
    std::vector<core::Uuid> SavedIds;
    if (OnlyEntities.empty()) {
        for (const auto& [Id, Edits] : Self->SceneEdits.GetEntityEdits()) {
            SavedIds.push_back(Id);
        }
    } else {
        SavedIds = Self->SceneEdits.CollectWithSaveDependencies(Root, OnlyEntities);
    }
    world::SceneEditSet SceneOnlyEdits;
    for (const core::Uuid& Id : SavedIds) {
        SceneOnlyEdits.SetEntityEdits(Id, *Self->SceneEdits.FindEntityEdits(Id));
    }
    core::Result<std::vector<world::PrefabFileChange>> Taken =
        world::TakePrefabFileChanges(Self->ActiveWorld, Self->Vfs, SceneOnlyEdits);
    if (!Taken) {
        return core::Fail(std::move(Taken).error());
    }
    std::vector<world::PrefabFileChange> Prefabs = *std::move(Taken);
    world::SceneEditSet Unsaved = Self->SceneEdits;
    for (const core::Uuid& Id : SavedIds) {
        Unsaved.SetEntityEdits(Id, {});
    }
    const world::SceneEditSet UnsavedInInstances = world::TakeInstanceEdits(Self->ActiveWorld, Self->Vfs, Unsaved);
    const core::Result<std::vector<core::Uuid>> Moved = Self->WritePrefabFiles(Prefabs);
    if (!Moved) {
        return core::Fail(Moved.error());
    }
    for (const core::Uuid& Id : *Moved) {
        if (OnlyEntities.empty() || std::ranges::contains(SavedIds, Id)) {
            RecordPlaceInScene(Self->ActiveWorld, Self->ActiveWorld.FindEntityByUuid(Id), SceneOnlyEdits);
            SavedIds.push_back(Id);
        }
    }
    for (const core::Uuid& Id : SavedIds) {
        const world::SceneEditSet::EntityEdits* const Left = SceneOnlyEdits.FindEntityEdits(Id);
        Self->SceneEdits.SetEntityEdits(Id, Left != nullptr ? *Left : world::SceneEditSet::EntityEdits{});
    }
    if (!Prefabs.empty()) {
        Self->SceneEdits.NoteFilesWritten();
        if (core::Result<void> Kept = Self->ReapplyInstanceEdits(UnsavedInInstances); !Kept) {
            return Kept;
        }
    }

    std::vector<core::Uuid> Skipped = SceneOnlyEdits.ApplyTo(Root);
    const std::string& LoadedPath = Self->OpenScenePath;
    const bool SavedToLoadedFile = Self->IsLoadedSceneFile(LogicalOrPhysicalPath);
    if (IsPrefabFile(LogicalOrPhysicalPath) && IsPrefabFile(LoadedPath)) {
        const core::PrefabPath Prefab(
            core::PathText{SavedToLoadedFile ? std::string_view(LoadedPath) : LogicalOrPhysicalPath}
        );
        core::Result<core::Json> File = world::MakePrefabFileJson(
            Self->ActiveWorld,
            Self->Vfs,
            core::PrefabPath(core::PathText{LoadedPath}),
            std::move(Root)
        );
        if (!File) {
            return core::Fail(std::move(File).error().WithContext(std::format("prefab '{}'", LoadedPath)));
        }
        Root = *std::move(File);
        if (core::Result<void> Kept = world::CheckPrefabVariants(Self->ActiveWorld, Self->Vfs, Prefab, Root); !Kept) {
            return Kept;
        }
    } else {
        world::SceneSerializer::ToFileForm(Self->ActiveWorld, Root);
    }
    if (core::Result<void> Valid = CheckPrefabFile(Self->ActiveWorld, Self->Vfs, LogicalOrPhysicalPath, Root); !Valid) {
        return Valid;
    }
    if (core::Result<void> Written = Self->Vfs.WriteTextAtomic(LogicalOrPhysicalPath, core::ToCanonicalJsonText(Root));
        !Written) {
        return core::Fail(std::move(Written).error().WithContext("scene"));
    }
    if (SavedToLoadedFile) {
        for (const core::Uuid& Id : SavedIds) {
            if (!std::ranges::contains(Skipped, Id)) {
                Self->SceneEdits.SetEntityEdits(Id, {});
            }
        }
        Self->SceneEdits.NoteFilesWritten();
    }
    if (OutSkipped != nullptr) {
        *OutSkipped = std::move(Skipped);
    }
    if (OutPrefabs != nullptr) {
        *OutPrefabs = std::move(Prefabs);
    }
    Self->RefreshWatchedSceneAfterWrite(LogicalOrPhysicalPath);
    return Self->RefreshCachedPrefab(LogicalOrPhysicalPath, Root);
}

world::EntityId Runtime::FindOpenPrefabRoot() const {
    return IsPrefabFile(Self->OpenScenePath) ? FindAuthoredRoot(Self->ActiveWorld) : world::EntityId{};
}

std::string Runtime::FindOpenParticleEffect() const {
    const std::string& Open = Self->OpenScenePath;
    return Open.ends_with(core::ParticleEffectFileSuffix) ? Open : std::string{};
}

bool Runtime::HasPlayStarted() const noexcept {
    return Self->PlayStart.Started;
}

bool Runtime::HasPlayLeftItsScene() const noexcept {
    return Self->PlayStart.Started && Self->PlayStart.ScenePath != Self->OpenScenePath;
}

core::Result<core::Json> Runtime::StopPlay() {
    if (Self->Replay.Phase == ReplayPhase::Playing) {
        return core::Fail(core::ErrorCode::Refused, "a replay is playing; stop it (replay_stop) before stopping play");
    }
    if (!Self->PlayStart.Started && !Self->Preview.has_value()) {
        return core::Json{{"stopped", false}, {"reason", "play has not started: the scene is already being edited"}};
    }
    StopReplay();
    LeaveGame();
    const bool Started = Self->PlayStart.Started;
    const std::string ScenePath = Started ? Self->PlayStart.ScenePath : Self->OpenScenePath;
    const u64 StartTick = Started ? Self->PlayStart.Tick : Self->SimTick;
    const usize DiscardedEditedEntities = HasPlayLeftItsScene() ? Self->SceneEdits.GetEntityCount() : 0u;
    const core::Result<std::vector<core::Uuid>> Skipped = Self->GoToScene(ScenePath, nullptr);
    if (!Skipped) {
        return core::Fail(Skipped.error().WithContext("stop"));
    }
    Self->Sounds.Release(Self->Audio);
    Self->ResetRuntimeSession();
    Self->SimTick = StartTick;
    Self->ChooseRandomSeed();
    Self->Rewind = {};
    Self->PlayStart = {};
    Self->SimulationPaused = true;
    Self->PendingSimulationSteps = 0;
    core::Json SkippedJson = core::Json::MakeArray();
    for (const core::Uuid& Id : *Skipped) {
        SkippedJson.PushBack(Id.ToString());
    }
    return core::Json{
        {"stopped", true},
        {"scene_path", ScenePath},
        {"unsaved_scene_edit_entities", Self->SceneEdits.GetEntityCount()},
        {"discarded_edited_entities", DiscardedEditedEntities},
        {"skipped_edit_entities", std::move(SkippedJson)},
    };
}

world::SceneEditSet& Runtime::GetSceneEdits() noexcept {
    return Self->SceneEdits;
}

void Runtime::Impl::SetSceneEdits(world::SceneEditSet Edits) {
    if (Edits.GetOpening() == 0u) {
        Edits.SetOpening(SceneGeneration);
    }
    SceneEdits = std::move(Edits);
}

void Runtime::Impl::KeepOnlyUnsaved(std::span<const core::Uuid> Unsaved) {
    const world::SceneEditSet All = SceneEdits;
    for (const auto& [Id, Edits] : All.GetEntityEdits()) {
        if (!std::ranges::contains(Unsaved, Id)) {
            SceneEdits.SetEntityEdits(Id, {});
        }
    }
    SceneEdits.NoteFilesWritten();
}

core::Result<world::EditedScene> Runtime::Impl::ReadEditedScene(const world::SceneEditSet& Edits) const {
    core::Result<core::Json> Root = SceneRootForEdits(OpenScenePath, OpenSceneText);
    if (!Root) {
        return core::Fail(std::move(Root).error());
    }
    return world::PutEditsIntoScene(ActiveWorld, Vfs, *std::move(Root), Edits);
}

core::Result<void> Runtime::Impl::LoadScratchWorld(
    world::World& Out,
    const core::Json& Scene,
    const world::SceneEditSet& InstanceEdits
) const {
    ActiveWorld.CloneRegisteredComponentsTo(Out);
    Out.SetPrefabs(ActiveWorld.GetPrefabs());
    return world::SceneSerializer::FromJson(Out, Scene, InstanceEdits);
}

core::Result<void> Runtime::Impl::ApplySceneDifference(const world::EditedScene& From, const world::EditedScene& To) {
    world::World FromWorld;
    world::World ToWorld;
    if (core::Result<void> Loaded = LoadScratchWorld(FromWorld, From.Scene, From.InstanceEdits); !Loaded) {
        return Loaded;
    }
    if (core::Result<void> Loaded = LoadScratchWorld(ToWorld, To.Scene, To.InstanceEdits); !Loaded) {
        return Loaded;
    }
    const core::Result<std::vector<world::EntityId>> Moved =
        world::ApplyWorldDifference(ActiveWorld, FromWorld, ToWorld);
    if (!Moved) {
        return core::Fail(Moved.error());
    }
    for (const world::EntityId Entity : *Moved) {
        physics::TeleportToEditedTransform(ActiveWorld, Entity);
    }
    ActiveWorld.SyncTransforms();
    return {};
}

core::Result<void> Runtime::ChangeSceneEditsTo(const world::SceneEditSet& Edits) {
    const core::Result<world::EditedScene> Now = Self->ReadEditedScene(Self->SceneEdits);
    const core::Result<world::EditedScene> Next = Self->ReadEditedScene(Edits);
    if (!Now || !Next) {
        return core::Fail(Now ? Next.error() : Now.error());
    }
    if (core::Result<void> Changed = Self->ApplySceneDifference(*Now, *Next); !Changed) {
        return Changed;
    }
    Self->SceneEdits = Edits;
    return {};
}

void Runtime::Impl::LeaveViewerCameraPlace() {
    if (ViewerCamera.Placed && !ViewerCameraScene.empty()) {
        ViewerCameraPlaces.insert_or_assign(ViewerCameraScene, ViewerCamera.Pose);
    }
}

void Runtime::Impl::MoveViewerCameraTo(std::string_view ScenePath) {
    if (ViewerCameraScene == ScenePath) {
        return;
    }
    LeaveViewerCameraPlace();
    ViewerCameraScene = std::string(ScenePath);
    const auto Known = ViewerCameraPlaces.find(ScenePath);
    ViewerCamera.Placed = Known != ViewerCameraPlaces.end();
    ViewerCamera.Lens = {};
    if (ViewerCamera.Placed) {
        ViewerCamera.Pose = Known->second;
        ++ViewerCamera.CutSerial;
    }
}

const world::SceneEditSet* Runtime::TryGetEditsOfLeftScene() const noexcept {
    return HasPlayLeftItsScene() ? &Self->PlayStart.SceneEdits : nullptr;
}

void Runtime::ContinueSceneIn(std::string_view LogicalPath, std::span<const core::Uuid> Unsaved) {
    if (Self->PlayStart.Started && Self->PlayStart.ScenePath == Self->OpenScenePath) {
        Self->PlayStart.ScenePath = std::string(LogicalPath);
    }
    if (Self->ViewerCameraScene == Self->OpenScenePath) {
        Self->ViewerCameraScene = std::string(LogicalPath);
    }
    Self->CloseScene();
    Self->OpenScenePath = std::string(LogicalPath);
    Self->KeepOnlyUnsaved(Unsaved);
    Self->RefreshWatchedSceneAfterWrite(LogicalPath);
}

const world::SceneEditSet& Runtime::GetSceneEdits() const noexcept {
    return Self->SceneEdits;
}

u64 Runtime::GetSceneGeneration() const noexcept {
    return Self->SceneGeneration;
}

// Prefabs and particle effects stay watched: the next scene may use the file that was open by itself.
void Runtime::Impl::CloseScene() {
    if (!OpenScenePath.empty() && !ActiveWorld.GetPrefabs().Contains(OpenScenePath) &&
        !Particles.GetEffects().Contains(OpenScenePath)) {
        Watcher.UnwatchFile(OpenScenePath);
    }
    OpenScenePath.clear();
}

void Runtime::Impl::RefreshWatchedSceneAfterWrite(std::string_view LogicalOrPhysicalPath) {
    if (!IsLoadedSceneFile(LogicalOrPhysicalPath)) {
        return;
    }
    if (core::Result<std::string> Text = ReadSceneText(ActiveWorld, Vfs, OpenScenePath)) {
        OpenSceneText = *std::move(Text);
    } else {
        PLANA_LOG_WARN("'{}' cannot be read back after it was saved: {}", OpenScenePath, Text.error().Message);
    }
    if (Config.EnableHotReload) {
        WatchForHotReload(Watcher, Vfs, OpenScenePath);
    }
}

void Runtime::ClearWorldScene(std::string_view NewSceneName) {
    Self->CloseScene();
    Self->OpenSceneText.clear();
    StopReplay();
    LeaveGame();
    Self->ActiveWorld.Clear();
    Self->ResetAfterWorldReplacement();
    Self->ResetRuntimeSession();
    Self->ActiveWorld.SetSceneName(NewSceneName);
    Self->ActiveWorld.SetRequiredGameModule({});
    Self->SceneGameModuleMismatch = false;
    Self->PlayStart = {};
    Self->LeaveViewerCameraPlace();
    Self->ViewerCameraScene.clear();
}

void Runtime::Impl::ResetRuntimeSession() {
    SetLocalPlayerCount(1);
    UiScreenChanges = {};
    UiTakesAllInput = false;
    SetUiTextInput({});
    if (Config.InitialUiScreenPath.empty()) {
        Ui->ClearScreens();
        UiVideos->EndFrame();
        if (RendererLayer != nullptr) {
            RendererLayer->SetUiDrawList(render::UiDrawLayer::Game, {});
        }
    }
    if (auto* const State = ActiveWorld.TryGetResource<gameplay::GameStateResource>(); State != nullptr) {
        State->Current = {};
        State->Exited = {};
        State->Entered = {};
        State->Pause = {};
        State->PauseExited = {};
        State->PauseEntered = {};
    }
}

void Runtime::Impl::SetRandomSeed(u64 Seed) {
    ActiveWorld.SetRandomSeed(Seed);
    platform::SetCrashReportNote(std::format("random seed: {}", Seed));
    PLANA_LOG_INFO("Random seed {} (--seed {} starts with it again)", Seed, Seed);
}

void Runtime::Impl::ChooseRandomSeed() {
    // 32 bits stay exact in every JSON reader and are short to type.
    SetRandomSeed(Config.RandomSeed.value_or(static_cast<u32>(core::Uuid::NewRandom().Low)));
}

void Runtime::Impl::ResetAfterWorldReplacement() {
    ++SceneGeneration;
    SavedSceneRead.reset();
    Physics.ResetSimulationState();
    Animation.DropSharedCaches();
    ActiveWorld.SetResource(anim::AnimationWorldState{});
    ActiveWorld.TryGetResource<navigation::NavigationState>()->Reset();
    ActiveWorld.SetResource(SoundRandomState{});
    if (auto* const Instances = ActiveWorld.TryGetResource<particles::ParticleInstances>()) {
        particles::ParticleSimulation::Clear(*Instances);
    }
    SceneEdits.Clear();
    SceneEdits.SetOpening(SceneGeneration);
    Preview.reset();
    LoadedSave = {};
    Extractor.MotionHistory.Clear();
    Sounds.ReleaseScene(Audio);
    WeatherPlayer.Release(Audio);
    Sequences.Release(Audio);
    // What was drawn before is no pose to blend from; the count of view cuts goes on.
    ActiveWorld.SetResource(
        world::DrawnCamera{
            .ViewCutSerial = std::as_const(ActiveWorld).TryGetResource<world::DrawnCamera>()->ViewCutSerial,
        }
    );
    Latch.Reset();
    Stepper.Reset();
    Pacer.Reset();
    Recording.StartPending = true;
    SceneStarted = false;
    SceneLoading.StartOver();
}

void Runtime::Impl::WatchShaderSources() {
    ShaderWatcher.Clear();
    const bool Enabled =
        Config.EnableHotReload && Config.EnableShaderHotReload.value_or(Config.Mode != RuntimeMode::Headless);
    if (!Enabled || !RendererLayer) {
        return;
    }
    const std::filesystem::path ShaderDirectory(RendererLayer->GetShaderDirectory());
    std::error_code Ec;
    if (ShaderDirectory.empty() || !std::filesystem::is_directory(ShaderDirectory, Ec)) {
        return;
    }
    std::vector<std::filesystem::path> Sources;
    for (const auto& Entry : std::filesystem::recursive_directory_iterator(ShaderDirectory, Ec)) {
        if (Entry.is_regular_file(Ec) && Entry.path().extension() == ".slang") {
            Sources.push_back(Entry.path());
        }
    }
    std::ranges::sort(Sources);
    for (const std::filesystem::path& Source : Sources) {
        const std::string Logical =
            std::string(ShaderPathPrefix) + std::filesystem::relative(Source, ShaderDirectory, Ec).generic_string();
        WatchPhysicalFile(ShaderWatcher, Logical, Source.string());
    }
    PLANA_LOG_INFO("Watching {} shader sources in '{}'", Sources.size(), ShaderDirectory.generic_string());
}

u32 Runtime::PollShaderHotReload() {
    if (Self->ShaderWatcher.GetWatchedCount() == 0u || !Self->RendererLayer) {
        return 0;
    }
    for (const std::string& Path : Self->RendererLayer->ListCustomSurfaceShaders()) {
        if (Self->ShaderWatcher.IsWatching(Path)) {
            continue;
        }
        WatchForHotReload(Self->ShaderWatcher, Self->Vfs, Path);
    }
    const bool ForceHash = (Self->Config.Mode == RuntimeMode::Headless) || Self->FullReloadRequested;
    const std::vector<platform::WatchedFileEvent> Events = Self->ShaderWatcher.PollChanges(ForceHash);
    if (Events.empty()) {
        return 0;
    }
    const core::Result<void> Reloaded = Self->RendererLayer->ReloadShaders();
    // A reload compiles every shader, so its result replaces the last one.
    std::erase_if(Self->FileProblems, [](const auto& Problem) {
        return Problem.first.ends_with(".slang");
    });
    Self->ReportReload("shader", Events.front().LogicalPath, Reloaded);
    if (!Reloaded) {
        return 0;
    }
    ++Self->Stats.ShaderHotReloadsApplied;
    return 1;
}

core::Result<void> Runtime::LoadAssetManifest(std::string_view LogicalPath) {
    if (!std::ranges::contains(Self->WatchedManifestLogicalPaths, LogicalPath)) {
        Self->WatchedManifestLogicalPaths.emplace_back(LogicalPath);
    }
    if (Self->Config.EnableHotReload) {
        WatchForHotReload(Self->Watcher, Self->Vfs, LogicalPath);
    }
    return Self->Assets.ReloadManifest(LogicalPath);
}

void Runtime::Impl::WatchAssetSources() {
    GameRecooker.reset();
    EngineRecooker.reset();
    std::error_code Error;
    if (!Config.EnableHotReload || !Config.EnableAssetRecook.value_or(Config.Mode != RuntimeMode::Headless) ||
        !std::filesystem::is_regular_file(FindCooker(), Error)) {
        return;
    }
    const auto Watch =
        [this](const std::string& Manifest, std::string_view ContentRoot, AssetRecooker::IsCookedFunction IsCooked) {
            const std::filesystem::path Content = platform::Utf8ToPath(Manifest).parent_path().parent_path();
            PLANA_LOG_INFO(
                "Changed models, textures and sounds in '{}' are cooked and swapped",
                platform::PathToUtf8(Content)
            );
            return std::make_unique<AssetRecooker>(Content, ContentRoot, std::move(IsCooked), BackgroundJobs);
        };
    if (const std::string Manifest = Vfs.ResolveMountedWritePath(GameAssetManifestPath); !Manifest.empty()) {
        GameRecooker = Watch(Manifest, "game://", IsCookedGameFile);
    }
    const std::optional<std::string> EngineManifest = Vfs.FindLooseFile(EngineAssetManifestPath);
    if (!EngineManifest.has_value()) {
        return;
    }
    core::Result<EngineCookedFiles> Files = ReadEngineCookedFiles();
    if (!Files) {
        PLANA_LOG_WARN("Changed engine assets are cooked by the next build only: {}", Files.error().Message);
        return;
    }
    EngineRecooker = Watch(*EngineManifest, "engine://", [Files = std::move(*Files)](std::string_view ContentPath) {
        return Files.contains(ContentPath);
    });
}

void Runtime::Impl::UpdateAssetRecook() {
    if (EngineRecooker != nullptr) {
        if (const std::optional<AssetRecooker::Outcome> Done = EngineRecooker->Update()) {
            ReportReload("asset", "engine://" + Done->Source, Done->Cooked);
        }
    }
    if (GameRecooker == nullptr) {
        return;
    }
    const std::optional<AssetRecooker::Outcome> Done = GameRecooker->Update();
    if (!Done.has_value()) {
        return;
    }
    ReportReload("asset", "game://" + Done->Source, Done->Cooked);
    if (!Done->Cooked || std::ranges::contains(WatchedManifestLogicalPaths, GameAssetManifestPath)) {
        return;
    }
    // The game's first cooked asset: no manifest was there to watch.
    ReportReload(
        "cooked asset manifest",
        std::string(GameAssetManifestPath),
        Owner.LoadAssetManifest(GameAssetManifestPath)
    );
}

void Runtime::Impl::ReportReload(std::string_view Kind, const std::string& Path, const core::Result<void>& Loaded) {
    if (Loaded) {
        FileProblems.erase(Path);
        PLANA_LOG_INFO("Live-reloaded {} '{}'", Kind, Path);
    } else {
        NoteFileProblem(Path, Loaded.error().Message);
        PLANA_LOG_WARN("{} '{}' reload failed, kept the old one: {}", Kind, Path, Loaded.error().Message);
    }
}

void Runtime::Impl::NoteFileProblem(const std::string& Path, const std::string& Message) {
    FileProblems.insert_or_assign(Path, Message);
}

core::Result<core::Json> Runtime::Impl::ReadAndWatchUiScreenFile(std::string_view Path) {
    core::Result<core::Json> Parsed = Vfs.ReadJson(Path);
    if (!Parsed) {
        return core::Fail(std::move(Parsed).error().WithContext("UI screen"));
    }
    if (Config.EnableHotReload && std::ranges::find(WatchedUiScreenPaths, Path) == WatchedUiScreenPaths.end()) {
        WatchedUiScreenPaths.emplace_back(Path);
        WatchForHotReload(Watcher, Vfs, Path);
    }
    return std::move(*Parsed);
}

core::Result<void> Runtime::LoadUiScreen(std::string_view Path) {
    core::Result<core::Json> Screen = Self->ReadAndWatchUiScreenFile(Path);
    if (!Screen) {
        return core::Fail(std::move(Screen).error());
    }
    return Self->Ui->LoadScreen(Path, *Screen);
}

void Runtime::Impl::ApplyPendingUiScreens() {
    PendingUiScreens Changes = std::exchange(UiScreenChanges, PendingUiScreens{});
    for (const gameplay::CloseScreenRequest& Close : Changes.Closes) {
        if (const core::Result<void> Closed = Ui->CloseScreen(Close.Path.GetPath()); !Closed) {
            PLANA_LOG_ERROR("CloseScreenRequest failed: {}", Closed.error().Message);
        }
    }
    for (const gameplay::OpenScreenRequest& Open : Changes.Opens) {
        core::Result<core::Json> Screen = ReadAndWatchUiScreenFile(Open.Path.GetPath());
        const core::Result<void> Opened =
            Screen ? Ui->OpenScreen(Open.Path.GetPath(), *Screen) : core::Fail(std::move(Screen).error());
        if (!Opened) {
            PLANA_LOG_ERROR("OpenScreenRequest failed: {}", Opened.error().Message);
        }
    }
}

core::Result<void> Runtime::Impl::RestoreUiScreens(const std::vector<std::string>& Paths) {
    if (Ui->GetOpenScreens() == Paths) {
        return {};
    }
    Ui->ClearScreens();
    for (const std::string& Path : Paths) {
        core::Result<core::Json> Screen = ReadAndWatchUiScreenFile(Path);
        if (core::Result<void> Opened = Screen ? Ui->OpenScreen(Path, *Screen) : core::Fail(std::move(Screen).error());
            !Opened) {
            return Opened;
        }
    }
    return {};
}

std::vector<core::PrefabPath> Runtime::Impl::ListBasesOfOpenPrefab() const {
    return IsPrefabFile(OpenScenePath) ? world::ListBasePrefabs(Vfs, core::PrefabPath(core::PathText{OpenScenePath}))
                                       : std::vector<core::PrefabPath>{};
}

std::vector<HotReloadLibrary> Runtime::Impl::ListHotReloadLibraries() {
    HotReloadLibrary Effects = MakeHotReloadLibrary(Particles.GetEffects());
    Effects.Reload = [this](std::string_view Path, const core::Json& Root) {
        return ParticleEdits.ReloadFile(Path, Root);
    };
    return {
        std::move(Effects),
        MakeHotReloadLibrary(Sounds.GetCues()),
        MakeHotReloadLibrary(Behaviors.GetBehaviors()),
        MakeHotReloadLibrary(Sequences.GetSequences()),
        MakeHotReloadLibrary(Animation.GetAnimationGraphs()),
        {
            .Kind = "Prefab",
            .TakeNewlyReadPaths =
                [this] {
                    return ActiveWorld.GetPrefabs().TakeNewlyReadPaths();
                },
            .Contains =
                [this](std::string_view Path) {
                    return ActiveWorld.GetPrefabs().Contains(Path);
                },
            .Reload = [this](std::string_view Path, const core::Json& Root) -> core::Result<void> {
                if (core::Result<void> Reloaded = RefreshCachedPrefab(Path, Root); !Reloaded) {
                    return Reloaded;
                }
                SceneEdits.NoteFilesWritten();
                world::SceneEditSet Unsaved = SceneEdits;
                return ReapplyInstanceEdits(world::TakeInstanceEdits(ActiveWorld, Vfs, Unsaved));
            },
        },
    };
}

core::Result<void> Runtime::Impl::ReloadLoadedScene(std::string FileText) {
    const std::string& Path = OpenScenePath;
    core::Result<std::string> Text = FillInSceneText(ActiveWorld, Vfs, Path, std::move(FileText));
    if (!Text) {
        return core::Fail(std::move(Text).error());
    }
    const core::Result<core::Json> Root = core::Json::Parse(*Text);
    if (!Root) {
        return core::Fail(Root.error());
    }
    if (core::Result<void> Valid = CheckPrefabFile(ActiveWorld, Vfs, Path, *Root); !Valid) {
        return Valid;
    }
    // With the unsaved edits on both, the world keeps showing them and a save writes what is on the screen.
    const core::Result<world::EditedScene> Previous = ReadEditedScene(SceneEdits);
    std::string PreviousText = std::exchange(OpenSceneText, *std::move(Text));
    const auto Reload = [&]() -> core::Result<void> {
        const core::Result<world::EditedScene> Next = ReadEditedScene(SceneEdits);
        if (!Next) {
            return core::Fail(Next.error());
        }
        const core::Json* PreviousScene = nullptr;
        if (Previous) {
            PreviousScene = &Previous->Scene;
        } else {
            PLANA_LOG_INFO("'{}' is read as a whole: {}", Path, Previous.error().Message);
        }
        if (core::Result<void> Applied =
                world::SceneSerializer::HotReloadFromJson(ActiveWorld, Next->Scene, PreviousScene);
            !Applied) {
            return Applied;
        }
        if (const core::Result<core::Json> PreviousRoot = core::Json::Parse(PreviousText)) {
            WarnAboutHiddenChanges(*PreviousRoot, *Root, SceneEdits);
        }
        return ReapplyInstanceEdits(Next->InstanceEdits);
    };
    if (core::Result<void> Reloaded = Reload(); !Reloaded) {
        OpenSceneText = std::move(PreviousText);
        return Reloaded;
    }
    if (OpenSceneText != PreviousText) {
        SceneEdits.NoteFilesWritten();
    }
    CheckSceneGameModuleRequirement();
    return {};
}

bool Runtime::Impl::ReloadChangedFile(const std::string& Path, const std::string& Text) {
    const auto Report = [this, &Path](std::string_view Kind, const core::Result<void>& Loaded) {
        ReportReload(Kind, Path, Loaded);
        const bool ReplayRepeatsIt = world::FindTuningByFilePath(ActiveWorld, Path) != nullptr;
        Recording.HotReloaded = Recording.HotReloaded || (Loaded && !ReplayRepeatsIt);
        return Loaded.has_value();
    };
    const core::Result<core::Json> Root = core::Json::Parse(Text);
    if (!Root) {
        if (const world::TuningSlot* const Tuning = world::FindTuningByFilePath(ActiveWorld, Path)) {
            ActiveWorld.NoteTuningFileError(Tuning->Name, Root.error().Message);
        }
        return Report("JSON", core::Fail(Root.error()));
    }
    if (Path == OpenScenePath && !IsParticleEffectFile(Path)) {
        core::Result<void> Loaded = ReloadLoadedScene(Text);
        if (Loaded) {
            Loaded = RefreshCachedPrefab(Path, *Root);
        }
        return Report("scene", Loaded);
    }
    if (std::ranges::contains(ListBasesOfOpenPrefab(), Path, &core::PrefabPath::GetPath)) {
        core::Result<std::string> SceneText = Vfs.ReadText(OpenScenePath);
        if (!SceneText) {
            return Report("base prefab", core::Fail(std::move(SceneText).error()));
        }
        core::Result<void> Loaded = ReloadLoadedScene(*std::move(SceneText));
        if (Loaded) {
            Loaded = RefreshCachedPrefab(Path, *Root);
        }
        return Report("base prefab", Loaded);
    }
    if (std::ranges::contains(ui::UiStyleFiles, Path)) {
        const core::Result<std::string> WrongStyles = Ui->LoadStyles();
        const bool Reloaded = Report("UI styles", WrongStyles ? core::Result<void>{} : core::Fail(WrongStyles.error()));
        if (Reloaded && !WrongStyles->empty()) {
            NoteFileProblem(Path, *WrongStyles);
            PLANA_LOG_WARN("UI styles: {}; these keep their old look", *WrongStyles);
        }
        return Reloaded;
    }
    if (std::ranges::any_of(Config.Project.Languages, [Path](std::string_view Language) {
            return std::ranges::contains(ui::ListStringTables(ui::UiPurpose::Runtime, Language), Path);
        })) {
        return Report("UI texts", Ui->ReloadLanguage());
    }
    if (Ui->IsScreenOpen(Path)) {
        return Report("UI screen", Ui->ReloadScreen(Path, *Root));
    }
    if (std::ranges::contains(WatchedManifestLogicalPaths, Path)) {
        return Report("cooked asset manifest", Assets.ReloadManifest(Path));
    }
    for (const HotReloadLibrary& Library : ListHotReloadLibraries()) {
        if (Library.Contains(Path)) {
            return Report(Library.Kind, Library.Reload(Path, *Root));
        }
    }
    if (const world::TuningSlot* const Tuning = world::FindTuningByFilePath(ActiveWorld, Path)) {
        return Report("tuning", ReloadTuningFile(*Tuning, *Root));
    }
    return false;
}

u32 Runtime::PollHotReload() {
    if (!Self->Config.EnableHotReload) {
        return 0;
    }
    for (const HotReloadLibrary& Library : Self->ListHotReloadLibraries()) {
        for (const std::string& Path : Library.TakeNewlyReadPaths()) {
            // Watching again would miss a change since the last poll, such as of a base that many variants read.
            if (!Self->Watcher.IsWatching(Path)) {
                WatchForHotReload(Self->Watcher, Self->Vfs, Path);
            }
        }
    }
    const bool ForceHash = (Self->Config.Mode == RuntimeMode::Headless) || Self->FullReloadRequested;
    u32 Reloaded = 0;
    for (const platform::WatchedFileEvent& Event : Self->Watcher.PollChanges(ForceHash)) {
        if (Event.Removed) {
            if (const world::TuningSlot* const Slot =
                    world::FindTuningByFilePath(Self->ActiveWorld, Event.LogicalPath)) {
                PLANA_LOG_WARN("'{}' is gone; its values are the defaults now", Event.LogicalPath);
                const core::Json Nothing{
                    {"schema_version", world::GetTuningFileSchemaVersion()},
                    {"values", core::Json::MakeObject()},
                };
                if (const core::Result<void> Reset = Self->ReloadTuningFile(*Slot, Nothing); !Reset) {
                    Self->NoteFileProblem(Event.LogicalPath, Reset.error().Message);
                }
                continue;
            }
            Self->NoteFileProblem(Event.LogicalPath, "the file is gone; what was read of it is still shown");
            PLANA_LOG_WARN("'{}' is gone; what was read of it is still shown", Event.LogicalPath);
            continue;
        }
        Reloaded += Self->ReloadChangedFile(Event.LogicalPath, Event.Content) ? 1u : 0u;
    }
    if (Reloaded > 0u) {
        Self->DropCookedMaterialLooks();
    }
    Self->Stats.HotReloadEventsApplied += Reloaded;
    return Reloaded;
}

}  // namespace plana::runtime
