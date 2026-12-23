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
#include "plana/core/Json.h"
#include "plana/core/Log.h"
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
#include "plana/platform/FileUtility.h"
#include "plana/platform/JsonFileLibrary.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/AssetCooking.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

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
    std::string_view Path,
    const core::Json& Root
) {
    if (!IsPrefabFile(Path)) {
        return {};
    }
    if (const auto Read = world::ReadPrefabJson(Source, core::PrefabPath(Path), Root); !Read) {
        return core::Fail(Read.error().WithContext(std::format("prefab '{}'", Path)));
    }
    return {};
}

[[nodiscard]] core::Result<void> RefreshCachedPrefab(
    world::World& Target,
    std::string_view Path,
    const core::Json& Root
) {
    if (!IsPrefabFile(Path) || !Target.GetPrefabs().Contains(Path)) {
        return {};
    }
    return Target.GetPrefabs().Reload(Target, core::PrefabPath(Path), Root);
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

[[nodiscard]] HotReloadLibrary MakeHotReloadLibrary(world::World& TargetWorld) {
    return {
        .Kind = "Prefab",
        .TakeNewlyReadPaths =
            [&TargetWorld] {
                return TargetWorld.GetPrefabs().TakeNewlyReadPaths();
            },
        .Contains =
            [&TargetWorld](std::string_view Path) {
                return TargetWorld.GetPrefabs().Contains(Path);
            },
        .Reload =
            [&TargetWorld](std::string_view Path, const core::Json& Root) {
                return TargetWorld.GetPrefabs().Reload(TargetWorld, core::PrefabPath(Path), Root);
            },
    };
}

struct SceneFile {
    core::Json Root;
    std::string Text;
    std::optional<core::Json> Effect{};  // a particle effect file, opened in a scene without entities
};

[[nodiscard]] core::Result<SceneFile> ReadSceneFile(
    const platform::VirtualFileSystem& Files,
    std::string_view LogicalOrPhysicalPath
) {
    core::Result<std::string> Text = Files.ReadText(LogicalOrPhysicalPath);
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

template <typename RequestType, typename DescribeFunction>
[[nodiscard]] std::optional<RequestType> TakeLastRequest(world::World& Source, DescribeFunction&& Describe) {
    std::vector<RequestType> Requests = Source.TakeRequests<RequestType>();
    if (Requests.empty()) {
        return std::nullopt;
    }
    if (Requests.size() > 1) {
        PLANA_LOG_WARN(
            "{} {}s in one tick; the last one ({}) wins",
            Requests.size(),
            RequestType::DescribeType().Name,
            Describe(Requests.back())
        );
    }
    return std::move(Requests.back());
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
    if (!FastRestart) {
        return;
    }
    if (auto* const Name = TargetWorld.TryGet<world::NameComponent>(Entity)) {
        Name->Name = Entry.Name;
    }
    LogFailure(TargetWorld.RestoreEngineStateJson(RuntimeWrite, Entity, Entry.EngineState));
}

void RestoreSaveGame(world::World& TargetWorld, const gameplay::SaveGameContents& Save) {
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
    for (const gameplay::SaveGameContents::Player& Player : Save.Players) {
        RestorePlayer(TargetWorld, Player.Slot, world::EntityRef{.Id = Player.Controlled});
    }
    if (auto* const State = TargetWorld.TryGetResource<gameplay::GameStateResource>();
        State != nullptr && Save.Scope == gameplay::SaveScope::FastRestart && !Save.GameState.IsEmpty()) {
        State->Current = Save.GameState;
    }
    TargetWorld.SyncTransforms();
}

}  // namespace

void WatchForHotReload(platform::FileWatcher& Watcher, std::string_view LogicalPath, std::string_view PhysicalPath) {
    if (const core::Result<void> Watched = Watcher.WatchFile(LogicalPath, PhysicalPath); !Watched) {
        PLANA_LOG_WARN("Hot reload does not watch '{}': {}", LogicalPath, Watched.error().Message);
    }
}

core::Result<std::string> Runtime::CookNavigation() {
    const auto& Scene = GetLoadedScenePath();
    if (Scene.empty() || Scene.contains("://local/") ||
        !(Scene.starts_with("engine://") || Scene.starts_with("game://"))) {
        return core::Fail(core::ErrorCode::Refused, "navigation_bake needs a non-local engine or game scene");
    }
    const auto* Mesh = Self->Navigation.TryGetMesh();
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
    if (core::Result<void> Loaded = Self->ReplaceWorldFromSceneFile(LogicalOrPhysicalPath, nullptr); !Loaded) {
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
    core::Result<SceneFile> File = ReadSceneFile(Vfs, LogicalOrPhysicalPath);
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
    return ReplaceWorldFromSceneJson(LogicalOrPhysicalPath, File->Root, std::move(File->Text), Save);
}

core::Result<void> Runtime::Impl::ReplaceWorldFromSceneJson(
    std::string_view LogicalPath,
    const core::Json& Root,
    std::string Text,
    const gameplay::SaveGameContents* Save,
    const core::Json& InstanceEdits
) {
    if (core::Result<void> Valid = CheckPrefabFile(ActiveWorld, LogicalPath, Root); !Valid) {
        return Valid;
    }
    if (core::Result<void> Loaded = world::SceneSerializer::FromJson(ActiveWorld, Root); !Loaded) {
        return Loaded;
    }
    core::Result<void> Edited = world::ApplyInstanceEdits(ActiveWorld, InstanceEdits);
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
        RestoreSaveGame(ActiveWorld, *Save);
    }

    ResetAfterWorldReplacement();
    if (ViewerCamera.ScenePath != LogicalPath) {
        ViewerCamera.Placed = false;
        ViewerCamera.ScenePath = std::string(LogicalPath);
    }
    if (WatchedSceneLogicalPath != LogicalPath) {
        StopWatchingScene();
    }
    WatchedSceneLogicalPath = std::string(LogicalPath);
    LastLoadedSceneText = std::move(Text);
    const auto Cooked = NavigationPath(LogicalPath, Owner.TryGetGameModule());
    if (Vfs.Exists(Cooked)) {
        if (auto Bytes = Vfs.ReadBytes(Cooked)) {
            Navigation.SetCookedTiles(std::move(*Bytes));
        }
    }
    if (Config.EnableHotReload && !LogicalPath.empty()) {
        const std::string Physical = Vfs.LooseFilePath(LogicalPath);
        if (!Physical.empty()) {
            WatchForHotReload(Watcher, WatchedSceneLogicalPath, Physical);
        }
    }
    for (u32 Slot = 0; Slot < LocalPlayers; ++Slot) {
        JoinPlayer(ActiveWorld, Slot);
    }
    CheckSceneGameModuleRequirement();
    return Edited;
}

core::Result<std::vector<core::Uuid>> Runtime::Impl::LoadSceneWithUnsavedEdits(
    std::string_view LogicalPath,
    const gameplay::SaveGameContents* Save
) {
    const std::string LeftScene = WatchedSceneLogicalPath;
    const bool EntersPlayStartScene =
        LogicalPath != LeftScene && PlayStart.Started && LogicalPath == PlayStart.ScenePath;
    world::SceneEditSet Edits;
    if (LogicalPath == LeftScene) {
        Edits = SceneEdits;
    } else if (EntersPlayStartScene) {
        Edits = PlayStart.SceneEdits;
    }

    core::Result<SceneFileForEdits> File = ReadSceneFileForEdits(LogicalPath);
    if (!File) {
        return core::Fail(std::move(File).error());
    }
    world::SceneEditSet LeftEdits = SceneEdits;
    if (core::Result<void> Loaded =
            ReplaceWorldFromSceneJson(LogicalPath, File->Root, File->Text, Edits.IsEmpty() ? Save : nullptr);
        !Loaded) {
        return core::Fail(std::move(Loaded).error());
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
    return PutEditsOnLoadedScene(LogicalPath, *std::move(File), std::move(Edits), Save);
}

core::Result<Runtime::Impl::SceneFileForEdits> Runtime::Impl::ReadSceneFileForEdits(
    std::string_view LogicalPath
) const {
    std::string Text;
    if (!LogicalPath.empty()) {
        core::Result<std::string> Read = Vfs.ReadText(LogicalPath);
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

core::Result<std::vector<core::Uuid>> Runtime::Impl::PutEditsOnLoadedScene(
    std::string_view LogicalPath,
    SceneFileForEdits File,
    world::SceneEditSet Edits,
    const gameplay::SaveGameContents* Save
) {
    if (Edits.IsEmpty()) {
        return std::vector<core::Uuid>{};
    }
    // Which edits belong to a prefab instance is known only once the scene is in the world.
    world::SceneEditSet SceneFileEdits = Edits;
    const core::Json InstanceEdits = world::TakeInstanceEdits(ActiveWorld, SceneFileEdits);
    std::vector<core::Uuid> Skipped = SceneFileEdits.ApplyTo(File.Root);
    core::Result<void> Loaded =
        ReplaceWorldFromSceneJson(LogicalPath, File.Root, std::move(File.Text), Save, InstanceEdits);
    SceneEdits = std::move(Edits);
    if (!Loaded) {
        return core::Fail(std::move(Loaded).error().WithContext("scene with its unsaved edits"));
    }
    return Skipped;
}

core::Result<std::vector<core::Uuid>> Runtime::LoadSceneWithEdits(
    std::string_view LogicalPath,
    world::SceneEditSet Edits
) {
    if (LogicalPath.empty()) {
        ClearWorldScene();
    }
    core::Result<Impl::SceneFileForEdits> File = Self->ReadSceneFileForEdits(LogicalPath);
    if (!File) {
        return core::Fail(std::move(File).error());
    }
    if (core::Result<void> Loaded = Self->ReplaceWorldFromSceneJson(LogicalPath, File->Root, File->Text); !Loaded) {
        return core::Fail(std::move(Loaded).error());
    }
    core::Result<std::vector<core::Uuid>> Skipped =
        Self->PutEditsOnLoadedScene(LogicalPath, *std::move(File), std::move(Edits), nullptr);
    Self->ResetRuntimeSession();
    Self->PlayStart = {};
    return Skipped;
}

UnsavedScene Runtime::GetUnsavedScene() const {
    const Impl::PlayStartState& Start = Self->PlayStart;
    if (Start.Started && Start.ScenePath != Self->WatchedSceneLogicalPath && !Start.SceneEdits.IsEmpty()) {
        return {.Path = Start.ScenePath, .Edits = Start.SceneEdits};
    }
    return {.Path = Self->WatchedSceneLogicalPath, .Edits = Self->SceneEdits};
}

void Runtime::Impl::TakeTickEndRequests() {
    world::World& Source = ActiveWorld;
    const auto SlotText = [](const auto& Request) {
        return std::format("slot '{}'", Request.Slot.GetText());
    };
    if (std::optional<gameplay::SaveGameRequest> Save = TakeLastRequest<gameplay::SaveGameRequest>(Source, SlotText)) {
        SaveGame.SaveSlot = Save->Slot;
    }
    if (std::optional<gameplay::LoadGameRequest> Load = TakeLastRequest<gameplay::LoadGameRequest>(Source, SlotText)) {
        SaveGame.LoadSlot = Load->Slot;
    }
    if (std::optional<gameplay::SceneLoadRequest> Load =
            TakeLastRequest<gameplay::SceneLoadRequest>(Source, [](const gameplay::SceneLoadRequest& Request) {
                return std::format("'{}'", Request.Path.IsSet() ? Request.Path.GetPath() : "current scene");
            })) {
        SceneLoad.Request = std::move(Load);
    }
    if (!Source.TakeRequests<gameplay::GameQuitRequest>().empty()) {
        if (Replay.IsRunning()) {
            PLANA_LOG_INFO("GameQuitRequest ignored: a replay is watched past the point where the player quit");
        } else {
            GameQuitPending = true;
        }
    }
    if (const std::optional<gameplay::LocalPlayersRequest> Players =
            TakeLastRequest<gameplay::LocalPlayersRequest>(Source, [](const gameplay::LocalPlayersRequest& Request) {
                return std::format("{} players", Request.Count);
            })) {
        SetLocalPlayers(Players->Count);
    }
    for (gameplay::CloseScreenRequest& Request : Source.TakeRequests<gameplay::CloseScreenRequest>()) {
        UiScreenChanges.Closes.push_back(std::move(Request));
    }
    for (gameplay::OpenScreenRequest& Request : Source.TakeRequests<gameplay::OpenScreenRequest>()) {
        UiScreenChanges.Opens.push_back(std::move(Request));
    }
}

void Runtime::Impl::ApplyPendingSaveGame() {
    if (const std::optional<core::StringId> Slot = std::exchange(SaveGame.SaveSlot, std::nullopt)) {
        if (const core::Result<void> Saved = WriteSaveSlot(*Slot); !Saved) {
            PLANA_LOG_ERROR("SaveGameRequest for slot '{}' failed: {}", Slot->GetText(), Saved.error().Message);
        }
    }
    if (const std::optional<core::StringId> Slot = std::exchange(SaveGame.LoadSlot, std::nullopt)) {
        if (SceneLoad.Request.has_value()) {
            PLANA_LOG_WARN("LoadGameRequest for slot '{}' drops this tick's SceneLoadRequest", Slot->GetText());
            SceneLoad.Request.reset();
        }
        if (const core::Result<void> Loaded = LoadSaveSlot(*Slot); !Loaded) {
            PLANA_LOG_ERROR("LoadGameRequest for slot '{}' failed: {}", Slot->GetText(), Loaded.error().Message);
        }
    }
}

namespace {

constexpr std::string_view PlayerSettingsPath = "save://settings.json";

}  // namespace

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
    if (const core::Result<std::vector<core::Uuid>> Loaded =
            LoadSceneWithUnsavedEdits(Contents->Scene.GetPath(), &*Contents);
        !Loaded) {
        return core::Fail(Loaded.error().WithContext(*Path));
    }
    LoadedSave = *std::move(Root);
    if (!Contents->GameState.IsEmpty()) {
        ActiveWorld.SendRequest(gameplay::GameStateChangeRequest{.Next = Contents->GameState});
    }
    return {};
}

core::Result<core::Json> Runtime::Impl::SaveFastRestart() const {
    if (Owner.GetLoadedScenePath().empty()) {
        return core::Fail(core::ErrorCode::Refused, "no scene is loaded; a Fast Restart names the scene to load again");
    }
    core::Json UnsavedTuning = core::Json::MakeObject();
    for (const world::TuningSlot& Slot : ActiveWorld.GetTunings()) {
        core::Json Fields = world::FindUnsavedTuningFields(ActiveWorld, Slot, Vfs);
        if (!Fields.IsEmpty()) {
            UnsavedTuning[Slot.Name] = std::move(Fields);
        }
    }
    const gameplay::FastRestartRun Run{
        .Tick = Stats.SimTicksExecuted,
        .Paused = SimulationPaused,
        .Played = PlayStart.Started,
        .SceneEdits = SceneEdits.ToJson(),
        .PlayStartScene = PlayStart.ScenePath,
        .PlayStartTick = PlayStart.Tick,
        .PlayStartSceneEdits = PlayStart.SceneEdits.ToJson(),
        .UnsavedTuning = std::move(UnsavedTuning),
        .UnsavedParticleEffects = ParticleEdits.DescribeUnsaved(),
    };
    return gameplay::SaveGameToJson(ActiveWorld, Owner.GetLoadedScenePath(), Run);
}

core::Result<void> Runtime::WriteFastRestart(std::string_view LogicalOrPhysicalPath) const {
    core::Result<core::Json> Save = Self->SaveFastRestart();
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
        }
        return std::move(Edits).value_or(world::SceneEditSet{});
    };
    world::SceneEditSet Edits = ReadEdits(Contents->Run.SceneEdits);
    world::SceneEditSet PlayStartEdits = ReadEdits(Contents->Run.PlayStartSceneEdits);
    if (core::Result<void> Loaded = ReplaceWorldFromSceneFile(Contents->Scene.GetPath(), &*Contents); !Loaded) {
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
    SceneEdits = std::move(Edits);
    for (std::string& Problem : ParticleEdits.RestoreUnsaved(Contents->Run.UnsavedParticleEffects)) {
        Dropped.push_back(std::move(Problem));
    }
    Stats.SimTicksExecuted = Contents->Run.Tick;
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
    return SwapGameModule(Self->Config.GameModule);
}

core::Result<void> Runtime::Impl::TryFastRestartInTrialWorld(gameplay::IGameModule* Module, core::Json Saved) {
    world::World Trial(Config.RandomSeed);
    world::SystemScheduler TrialSystems;
    Owner.RegisterEngineComponents(Trial);
    Trial.GetPrefabs().SetFileSystem(&Vfs);
    if (core::Result<void> Registered = RegisterGameAndSystems(Trial, TrialSystems, Module); !Registered) {
        return Registered;
    }
    core::Result<gameplay::SaveGameContents> Contents =
        gameplay::SaveGameFromJson(std::move(Saved), Trial, gameplay::SaveScope::FastRestart);
    if (!Contents) {
        return core::Fail(std::move(Contents).error());
    }
    const core::Result<SceneFile> File = ReadSceneFile(Vfs, Contents->Scene.GetPath());
    if (!File) {
        return core::Fail(File.error());
    }
    return world::SceneSerializer::FromJson(Trial, File->Root);
}

core::Result<std::vector<std::string>> Runtime::SwapGameModule(gameplay::IGameModule* Module) {
    core::Result<core::Json> Saved = Self->SaveFastRestart();
    if (!Saved) {
        return core::Fail(std::move(Saved).error().WithContext("rebuild world"));
    }
    if (core::Result<void> Tried = Self->TryFastRestartInTrialWorld(Module, *Saved); !Tried) {
        return core::Fail(std::move(Tried).error().WithContext("rebuild world"));
    }
    Self->Systems.RemoveSystemsWithPrefix("");
    // Keyframes hold copies of the game's component pools, whose code the old module takes with it.
    Self->Recording.Keyframes.clear();
    Self->Rewind.Keyframes.clear();
    std::destroy_at(&Self->ActiveWorld);
    std::construct_at(&Self->ActiveWorld);
    Self->Config.GameModule = Module;
    RegisterEngineComponents(Self->ActiveWorld);
    if (core::Result<void> Prepared = Self->PrepareWorld(); !Prepared) {
        return core::Fail(std::move(Prepared).error().WithContext("rebuild world"));
    }
    if (Self->Ui != nullptr) {
        if (const auto* Actions = std::as_const(Self->ActiveWorld).TryGetResource<gameplay::UiActionNames>();
            Actions != nullptr) {
            Self->Ui->SetActionNames(Actions->Names);
        }
    }
    return Self->RestoreFastRestart(*std::move(Saved), "rebuilt world");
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
    if (const core::Result<std::vector<core::Uuid>> Loaded = LoadSceneWithUnsavedEdits(Path, nullptr); !Loaded) {
        PLANA_LOG_ERROR("SceneLoadRequest for '{}' failed: {}", Path, Loaded.error().Message);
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

void Runtime::Impl::SetLocalPlayers(u32 Count) {
    static_assert(gameplay::MaxPlayerSlots == platform::MaxLocalPlayers);
    PLANA_VERIFY(
        Count >= 1u && Count <= gameplay::MaxPlayerSlots,
        "{} local players: 1 to {}",
        Count,
        gameplay::MaxPlayerSlots
    );
    const u32 Players = std::clamp(Count, 1u, gameplay::MaxPlayerSlots);
    const u32 Before = std::exchange(LocalPlayers, Players);
    PlatformLayer.SetLocalPlayers(Players);
    // Player 0 joined when the scene loaded.
    for (u32 Slot = 1; Slot < Players; ++Slot) {
        JoinPlayer(ActiveWorld, Slot);
    }
    for (u32 Slot = Players; Slot < Before; ++Slot) {
        RemovePlayer(ActiveWorld, Slot);
    }
}

void Runtime::Impl::CheckSceneGameModuleRequirement() {
    const std::string& Required = ActiveWorld.GetRequiredGameModule();
    const std::string_view Active = (Config.GameModule != nullptr) ? Config.GameModule->GetName() : std::string_view{};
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
                std::format("scene file '{}' is no longer valid JSON; fix or reload it first", ScenePath)
            )
        );
    }
    if (!Root->IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("scene file '{}' is no longer a JSON object; fix or reload it first", ScenePath)
        );
    }
    if (core::Result<void> Resolved = world::SceneSerializer::ResolveFileNames(ActiveWorld, *Root); !Resolved) {
        return core::Fail(std::move(Resolved).error().WithContext(ScenePath));
    }
    return *std::move(Root);
}

core::Result<core::Json> Runtime::Impl::ReadLoadedSceneFile() const {
    const std::string& LoadedPath = WatchedSceneLogicalPath;
    std::string LoadedText;
    if (!LoadedPath.empty()) {
        core::Result<std::string> BaseText = Vfs.ReadText(LoadedPath);
        if (!BaseText) {
            return core::Fail(
                BaseText.error().Code,
                std::format(
                    "loaded scene file can no longer be read ({}); restore or reload it first",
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
    Self->ActiveWorld.CloneRegisteredComponentsTo(Out);
    Out.SetPrefabs(Self->ActiveWorld.GetPrefabs());
    return world::SceneSerializer::FromJson(Out, *Root);
}

core::Result<std::vector<core::Uuid>> Runtime::ListSavedWith(std::span<const core::Uuid> OnlyEntities) const {
    const core::Result<core::Json> Root = Self->ReadLoadedSceneFile();
    if (!Root) {
        return core::Fail(Root.error());
    }
    return Self->SceneEdits.ListSavedWith(*Root, OnlyEntities);
}

// A prefab file just saved reloaded its instances over the edits of them that are still unsaved.
core::Result<void> Runtime::Impl::ReapplyInstanceEdits(const core::Json& InstanceEdits) {
    core::Json Kept = core::Json::MakeObject();
    for (const auto& [UuidText, Edits] : InstanceEdits.Members()) {
        if (const std::optional<core::Uuid> Id = core::Uuid::Parse(UuidText);
            Id.has_value() && !ActiveWorld.FindEntityByUuid(*Id).IsValid()) {
            PLANA_LOG_WARN(
                "The unsaved changes of entity {} are gone: the prefab saved now has no such entity",
                UuidText
            );
            SceneEdits.RecordDiscarded(*Id);
            continue;
        }
        Kept[UuidText] = Edits;
    }
    if (core::Result<void> Applied = world::ApplyInstanceEdits(ActiveWorld, Kept); !Applied) {
        return Applied;
    }
    ActiveWorld.SyncTransforms();
    return {};
}

core::Result<void> Runtime::Impl::WritePrefabFiles(std::vector<world::PrefabPatchBack>& Prefabs) {
    for (world::PrefabPatchBack& Patch : Prefabs) {
        world::SceneSerializer::ToFileForm(ActiveWorld, Patch.NewFile);
        if (core::Result<void> Written =
                Vfs.WriteTextAtomic(Patch.Prefab.GetPath(), core::ToCanonicalJsonText(Patch.NewFile));
            !Written) {
            return core::Fail(std::move(Written).error().WithContext("prefab"));
        }
        if (core::Result<void> Reloaded = ActiveWorld.GetPrefabs().Reload(ActiveWorld, Patch.Prefab, Patch.NewFile);
            !Reloaded) {
            return Reloaded;
        }
    }
    return {};
}

bool Runtime::Impl::IsLoadedSceneFile(std::string_view LogicalOrPhysicalPath) const {
    const std::string& Loaded = WatchedSceneLogicalPath;
    return !Loaded.empty() &&
        (Loaded == LogicalOrPhysicalPath ||
         Vfs.ResolveWritePath(Loaded) == Vfs.ResolveWritePath(LogicalOrPhysicalPath));
}

core::Result<void> Runtime::SaveScene(
    std::string_view LogicalOrPhysicalPath,
    std::vector<core::Uuid>* OutSkipped,
    std::vector<world::PrefabPatchBack>* OutPrefabs,
    std::span<const core::Uuid> OnlyEntities
) {
    if (IsParticleEffectFile(Self->WatchedSceneLogicalPath)) {
        return Self->ParticleEdits.Save(Self->WatchedSceneLogicalPath, LogicalOrPhysicalPath);
    }
    core::Result<core::Json> Read = Self->ReadLoadedSceneFile();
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
        SavedIds = Self->SceneEdits.ListSavedWith(Root, OnlyEntities);
    }
    world::SceneEditSet SceneOnlyEdits;
    for (const core::Uuid& Id : SavedIds) {
        SceneOnlyEdits.SetEntityEdits(Id, *Self->SceneEdits.FindEntityEdits(Id));
    }
    core::Result<std::vector<world::PrefabPatchBack>> Taken =
        world::TakePrefabPatchBacks(Self->ActiveWorld, Self->Vfs, SceneOnlyEdits);
    if (!Taken) {
        return core::Fail(std::move(Taken).error());
    }
    std::vector<world::PrefabPatchBack> Prefabs = *std::move(Taken);
    world::SceneEditSet Unsaved = Self->SceneEdits;
    for (const core::Uuid& Id : SavedIds) {
        Unsaved.SetEntityEdits(Id, {});
    }
    const core::Json UnsavedInInstances = world::TakeInstanceEdits(Self->ActiveWorld, Unsaved);
    if (core::Result<void> Written = Self->WritePrefabFiles(Prefabs); !Written) {
        return Written;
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
    world::SceneSerializer::ToFileForm(Self->ActiveWorld, Root);
    if (core::Result<void> Valid = CheckPrefabFile(Self->ActiveWorld, LogicalOrPhysicalPath, Root); !Valid) {
        return Valid;
    }
    if (core::Result<void> Written = Self->Vfs.WriteTextAtomic(LogicalOrPhysicalPath, core::ToCanonicalJsonText(Root));
        !Written) {
        return core::Fail(std::move(Written).error().WithContext("scene"));
    }
    if (Self->IsLoadedSceneFile(LogicalOrPhysicalPath)) {
        for (const core::Uuid& Id : SavedIds) {
            Self->SceneEdits.SetEntityEdits(Id, {});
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
    return RefreshCachedPrefab(Self->ActiveWorld, LogicalOrPhysicalPath, Root);
}

world::EntityId Runtime::FindOpenPrefabRoot() const {
    return IsPrefabFile(Self->WatchedSceneLogicalPath) ? FindAuthoredRoot(Self->ActiveWorld) : world::EntityId{};
}

std::string Runtime::FindOpenParticleEffect() const {
    const std::string& Open = Self->WatchedSceneLogicalPath;
    return Open.ends_with(core::ParticleEffectFileSuffix) ? Open : std::string{};
}

bool Runtime::HasPlayStarted() const noexcept {
    return Self->PlayStart.Started;
}

core::Result<core::Json> Runtime::StopPlay() {
    if (Self->Replay.Phase == ReplayPhase::Playing) {
        return core::Fail(core::ErrorCode::Refused, "a replay is playing; stop it (replay_stop) before stopping play");
    }
    if (!Self->PlayStart.Started) {
        return core::Json{{"stopped", false}, {"reason", "play has not started: the scene is already being edited"}};
    }
    StopReplay();
    const std::string ScenePath = Self->PlayStart.ScenePath;
    const bool SameScene = ScenePath == Self->WatchedSceneLogicalPath;
    const usize DiscardedEditedEntities = SameScene ? 0u : Self->SceneEdits.GetEntityCount();
    const core::Result<std::vector<core::Uuid>> Skipped = Self->LoadSceneWithUnsavedEdits(ScenePath, nullptr);
    if (!Skipped) {
        return core::Fail(Skipped.error().WithContext("stop"));
    }
    Self->ResetRuntimeSession();
    Self->Stats.SimTicksExecuted = Self->PlayStart.Tick;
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

void Runtime::SetSceneEdits(world::SceneEditSet Edits) {
    Self->SceneEdits = std::move(Edits);
}

const world::SceneEditSet& Runtime::GetSceneEdits() const noexcept {
    return Self->SceneEdits;
}

u64 Runtime::GetSceneGeneration() const noexcept {
    return Self->SceneGeneration;
}

// Prefabs and particle effects stay watched: the next scene may use the file that was open by itself.
void Runtime::Impl::StopWatchingScene() {
    if (!WatchedSceneLogicalPath.empty() && !ActiveWorld.GetPrefabs().Contains(WatchedSceneLogicalPath) &&
        !Particles.GetEffects().Contains(WatchedSceneLogicalPath)) {
        Watcher.UnwatchFile(WatchedSceneLogicalPath);
    }
    WatchedSceneLogicalPath.clear();
}

void Runtime::Impl::RefreshWatchedSceneAfterWrite(std::string_view LogicalOrPhysicalPath) {
    if (!IsLoadedSceneFile(LogicalOrPhysicalPath)) {
        return;
    }
    LastLoadedSceneText = Vfs.ReadText(LogicalOrPhysicalPath).value_or(std::string{});
    const std::string Physical = Vfs.LooseFilePath(LogicalOrPhysicalPath);
    if (Config.EnableHotReload && !Physical.empty()) {
        WatchForHotReload(Watcher, WatchedSceneLogicalPath, Physical);
    }
}

void Runtime::ClearWorldScene(std::string_view NewSceneName) {
    Self->StopWatchingScene();
    Self->LastLoadedSceneText.clear();
    StopReplay();
    Self->ActiveWorld.Clear();
    Self->ResetAfterWorldReplacement();
    Self->ResetRuntimeSession();
    Self->ActiveWorld.SetSceneName(NewSceneName);
    Self->ActiveWorld.SetRequiredGameModule({});
    Self->SceneGameModuleMismatch = false;
    Self->PlayStart = {};
}

void Runtime::Impl::ResetRuntimeSession() {
    SetLocalPlayers(1);
    UiScreenChanges = {};
    UiTakesAllInput = false;
    SetUiTextInput({});
    if (Ui != nullptr && Config.InitialUiScreenPath.empty()) {
        Ui->ClearScreens();
        if (UiVideos != nullptr) {
            UiVideos->EndFrame();
        }
        if (RendererLayer != nullptr) {
            RendererLayer->SetUiDrawList(render::UiDrawLayer::Game, {});
        }
    }
    if (auto* const State = ActiveWorld.TryGetResource<gameplay::GameStateResource>(); State != nullptr) {
        State->Current = {};
        State->Exited = {};
        State->Entered = {};
    }
}

void Runtime::Impl::ResetAfterWorldReplacement() {
    ++SceneGeneration;
    Physics.ResetSimulationState();
    Animation.ResetState();
    Navigation.Reset();
    if (auto* const Instances = ActiveWorld.TryGetResource<particles::ParticleInstances>()) {
        particles::ParticleSimulation::Clear(*Instances);
    }
    ActiveWorld.SetResource(gameplay::JoinedPlayers{});
    SceneEdits.Clear();
    LoadedSave = {};
    Extractor.MotionHistory.Clear();
    Sounds.ReleaseScene(Audio);
    Latch.Reset();
    Stepper.Reset();
    Pacer.Reset();
    Recording.StartPending = true;
    SceneStarted = false;
    ReleaseAssetsAfterNextFrame = true;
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
        WatchForHotReload(ShaderWatcher, Logical, Source.string());
    }
    PLANA_LOG_INFO("Watching {} shader sources in '{}'", Sources.size(), ShaderDirectory.generic_string());
}

u32 Runtime::PollShaderHotReload() {
    if (Self->ShaderWatcher.GetWatchedCount() == 0u || !Self->RendererLayer) {
        return 0;
    }
    const bool ForceHash = (Self->Config.Mode == RuntimeMode::Headless) || Self->FullReloadRequested;
    const std::vector<platform::WatchedFileEvent> Events = Self->ShaderWatcher.PollChanges(ForceHash);
    if (Events.empty()) {
        return 0;
    }
    const render::ShaderReloadResult Result = Self->RendererLayer->ReloadShaders();
    // A reload compiles every shader, so its result replaces the last one.
    std::erase_if(Self->ReloadFailures, [](const auto& Failure) {
        return Failure.first.starts_with(ShaderPathPrefix);
    });
    if (!Result.Success) {
        Self->ReportReload(
            "shader",
            Events.front().LogicalPath,
            core::Fail(core::ErrorCode::InvalidData, Result.Diagnostics)
        );
        return 0;
    }
    ++Self->Stats.ShaderHotReloadsApplied;
    Self->ReportReload("shader", Events.front().LogicalPath, {});
    return 1;
}

core::Result<void> Runtime::LoadAssetManifest(std::string_view LogicalPath) {
    if (!std::ranges::contains(Self->WatchedManifestLogicalPaths, LogicalPath)) {
        Self->WatchedManifestLogicalPaths.emplace_back(LogicalPath);
    }
    if (Self->Config.EnableHotReload) {
        if (const std::string Physical = Self->Vfs.LooseFilePath(LogicalPath); !Physical.empty()) {
            WatchForHotReload(Self->Watcher, LogicalPath, Physical);
        }
    }
    return Self->Assets.ReloadManifest(LogicalPath);
}

void Runtime::Impl::WatchAssetSources() {
    Recooker.reset();
    const std::string Manifest = Vfs.ResolveMountedWritePath(GameAssetManifestPath);
    std::error_code Error;
    if (!Config.EnableHotReload || !Config.EnableAssetRecook.value_or(Config.Mode != RuntimeMode::Headless) ||
        Manifest.empty() || !std::filesystem::is_regular_file(FindCooker(), Error)) {
        return;
    }
    const std::filesystem::path Content = platform::Utf8ToPath(Manifest).parent_path().parent_path();
    Recooker = std::make_unique<AssetRecooker>(Content, BackgroundJobs);
    PLANA_LOG_INFO("Changed models, textures and sounds in '{}' are cooked and swapped", platform::PathToUtf8(Content));
}

void Runtime::Impl::UpdateAssetRecook() {
    if (Recooker == nullptr) {
        return;
    }
    const std::optional<AssetRecooker::Outcome> Done = Recooker->Update();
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
        ReloadFailures.erase(Path);
        PLANA_LOG_INFO("Live-reloaded {} '{}'", Kind, Path);
    } else {
        ReloadFailures.insert_or_assign(Path, Loaded.error().Message);
        PLANA_LOG_WARN("{} '{}' reload failed, kept the old one: {}", Kind, Path, Loaded.error().Message);
    }
}

core::Result<core::Json> Runtime::Impl::ReadAndWatchUiScreenFile(std::string_view Path) {
    if (Ui == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "this runtime has no UI (no graphics)");
    }
    core::Result<core::Json> Parsed = Vfs.ReadJson(Path);
    if (!Parsed) {
        return core::Fail(std::move(Parsed).error().WithContext("UI screen"));
    }
    if (Config.EnableHotReload && std::ranges::find(WatchedUiScreenPaths, Path) == WatchedUiScreenPaths.end()) {
        WatchedUiScreenPaths.emplace_back(Path);
        if (const std::string Physical = Vfs.LooseFilePath(Path); !Physical.empty()) {
            WatchForHotReload(Watcher, Path, Physical);
        }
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
    if (Ui == nullptr) {
        return;
    }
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
    if (Ui == nullptr || Ui->GetOpenScreens() == Paths) {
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
        MakeHotReloadLibrary(ActiveWorld),
    };
}

core::Result<void> Runtime::Impl::ReloadLoadedScene(const std::string& Text, const core::Json& Root) {
    world::World& TargetWorld = ActiveWorld;
    const std::string& Path = WatchedSceneLogicalPath;
    if (core::Result<void> Valid = CheckPrefabFile(TargetWorld, Path, Root); !Valid) {
        return Valid;
    }
    const core::Result<core::Json> Previous = core::Json::Parse(LastLoadedSceneText);
    if (core::Result<void> Applied =
            world::SceneSerializer::HotReloadFromJson(TargetWorld, Root, Previous ? &*Previous : nullptr);
        !Applied) {
        return Applied;
    }
    if (core::Result<void> Refreshed = RefreshCachedPrefab(TargetWorld, Path, Root); !Refreshed) {
        return Refreshed;
    }
    LastLoadedSceneText = Text;
    CheckSceneGameModuleRequirement();
    return {};
}

bool Runtime::Impl::ReloadChangedFile(const std::string& Path, const std::string& Text) {
    const auto Report = [this, &Path](std::string_view Kind, const core::Result<void>& Loaded) {
        ReportReload(Kind, Path, Loaded);
        return Loaded.has_value();
    };
    const core::Result<core::Json> Root = core::Json::Parse(Text);
    if (!Root) {
        return Report("JSON", core::Fail(Root.error()));
    }
    if (Path == WatchedSceneLogicalPath && !IsParticleEffectFile(Path)) {
        return Report("scene", ReloadLoadedScene(Text, *Root));
    }
    if (Ui != nullptr && std::ranges::contains(ui::UiStyleFiles, Path)) {
        return Report("UI styles", Ui->LoadStyles());
    }
    if (Ui != nullptr && Ui->IsScreenOpen(Path)) {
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
    if (const world::TuningSlot* const Tuning = world::FindTuningByConfigPath(ActiveWorld, Path)) {
        const bool Reloaded = Report("tuning", Owner.ReplaceTuning(Tuning->Name, *Root));
        Recording.HotReloadEvents += Reloaded ? 1u : 0u;
        return Reloaded;
    }
    return false;
}

u32 Runtime::PollHotReload() {
    if (!Self->Config.EnableHotReload) {
        return 0;
    }
    for (const HotReloadLibrary& Library : Self->ListHotReloadLibraries()) {
        for (const std::string& Path : Library.TakeNewlyReadPaths()) {
            if (const std::string Physical = Self->Vfs.LooseFilePath(Path); !Physical.empty()) {
                WatchForHotReload(Self->Watcher, Path, Physical);
            }
        }
    }
    const bool ForceHash = (Self->Config.Mode == RuntimeMode::Headless) || Self->FullReloadRequested;
    u32 Reloaded = 0;
    for (const platform::WatchedFileEvent& Event : Self->Watcher.PollChanges(ForceHash)) {
        Reloaded += Self->ReloadChangedFile(Event.LogicalPath, Event.Content) ? 1u : 0u;
    }
    Self->Stats.HotReloadEventsApplied += Reloaded;
    return Reloaded;
}

}  // namespace plana::runtime
