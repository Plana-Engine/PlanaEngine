#include "ContentBrowser.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorShell.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::editor {

const core::TypeDescriptor& EditorContentItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorContentItem>("One prefab tile of the Content Browser")
            .Field("Path", &EditorContentItem::Path)
            .Field("Label", &EditorContentItem::Label)
            .Field("Texture", &EditorContentItem::Texture)
            .Field("Mark", &EditorContentItem::Mark)
            .Field("Kind", &EditorContentItem::Kind)
            .Field("KindStyle", &EditorContentItem::KindStyle)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorContentResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorContentResource>("What the Content Browser page shows")
            .Field("Tiles", &EditorContentResource::Tiles)
            .Field("Note", &EditorContentResource::Note)
            .Field("Status", &EditorContentResource::Status)
            .Field("ShowEngine", &EditorContentResource::ShowEngine)
            .Build();
    return Descriptor;
}

ShellPanel ContentBrowserPanel::DescribePanel() {
    static constexpr std::array Actions = {
        "editor.content_refresh"_id,
        "editor.content_engine"_id,
        "editor.content_tile"_id,
    };
    return {
        .Screen = "engine://editor/ui/panels/content_browser.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorContentResource>,
        .Actions = Actions,
    };
}

namespace {

constexpr f64 MissDistanceM = 10.0;
constexpr f64 DropRayLengthM = 500.0;
constexpr std::string_view ThumbnailStageScene = "engine://editor/scenes/prefab_thumbnail.scene.json";
constexpr ThumbnailSize PictureSize{.WidthPixels = 128, .HeightPixels = 128};
constexpr f64 LongestThumbnailWaitSec = 2.0;

[[nodiscard]] bool IsParticleEffect(std::string_view Path) {
    return Path.ends_with(core::ParticleEffectFileSuffix);
}

// What a file's thumbnail was made from; nothing when the file cannot be read.
[[nodiscard]] std::optional<u64> HashFile(runtime::Runtime& Engine, const std::string& Path) {
    if (IsParticleEffect(Path)) {
        const core::Result<std::string> Text = Engine.GetVfs().ReadText(Path);
        return Text ? std::optional(core::HashString64(*Text)) : std::nullopt;
    }
    world::World& World = Engine.GetWorld();
    const auto Template = World.GetPrefabs().GetOrLoad(World, core::PrefabPath(Path));
    return Template ? std::optional((*Template)->ContentHash) : std::nullopt;
}

// Half the life of the emitter whose particles end first, so every emitter of the effect shows.
[[nodiscard]] f64 FindThumbnailTimeSec(const platform::VirtualFileSystem& Vfs, const std::string& Effect) {
    f64 TimeSec = LongestThumbnailWaitSec;
    const core::Result<core::Json> Root = Vfs.ReadJson(Effect);
    if (!Root) {
        return TimeSec;
    }
    for (const core::Json& Emitter : (*Root)["emitters"].Elements()) {
        for (const core::Json& Module : Emitter["init"].Elements()) {
            if (Module.StringOr("type") != "Lifetime") {
                continue;
            }
            const core::Json* const Random = Module["sec"].Find("random");
            const core::Json& LongestSec = Random != nullptr ? (*Random)[1u] : Module["sec"];
            TimeSec = std::min(TimeSec, LongestSec.AsF64().value_or(TimeSec) * 0.5);
        }
    }
    return TimeSec;
}

// An effect is opened by itself and shown a moment after it starts; a prefab is placed on a stage.
[[nodiscard]] ThumbnailSource DescribeThumbnail(runtime::Runtime& Engine, const std::string& Path) {
    const bool Effect = IsParticleEffect(Path);
    return {
        .Name = Path,
        .ContentHash = HashFile(Engine, Path),
        .Scene = Effect ? Path : std::string(ThumbnailStageScene),
        .Command = Effect ? "render_record" : "prefab_thumbnail",
        .Params = Effect ? core::Json{{"duration_sec", FindThumbnailTimeSec(Engine.GetVfs(), Path)}, {"stills", 1}}
                         : core::Json{{"prefab", Path}},
    };
}

}  // namespace

std::optional<core::WorldPosition64> FindViewportPoint(runtime::Runtime& TargetRuntime, f32 NdcX, f32 NdcY) {
    const render::Renderer* const TargetRenderer = TargetRuntime.TryGetRenderer();
    if (TargetRenderer == nullptr) {
        return std::nullopt;
    }
    const render::CameraData& Camera = TargetRenderer->GetRenderCamera();
    const render::ViewRay Ray = Camera.ComputeViewRay(NdcX, NdcY);
    const core::WorldPosition64 Origin = Camera.WorldOrigin.Translated(Ray.OriginOffset);
    const physics::RaycastHit Hit = TargetRuntime.GetPhysicsWorld().RaycastClosest(
        physics::RaycastQuery{.Origin = Origin, .Direction = Ray.Direction, .MaxDistance = DropRayLengthM}
    );
    const f64 Distance = Hit.Hit ? Hit.Distance : MissDistanceM;
    return Origin.Translated(core::DVec3{Ray.Direction} * Distance);
}

ContentBrowserPanel::ContentBrowserPanel(
    agent::EditorCommandRegistry& InCommands,
    EditorShell& InShell,
    rhi::SamplerHandle InThumbnailSampler,
    std::string ExecutablePath
)
    : Commands(InCommands)
    , Shell(InShell)
    , RuntimePtr(&InCommands.GetRuntime())
    , Thumbnails(InCommands.GetRuntime(), InThumbnailSampler, std::move(ExecutablePath), PictureSize) {}

void ContentBrowserPanel::Refresh() {
    Files.clear();
    for (const core::PrefabPath& Prefab : world::ListPrefabPaths(RuntimePtr->GetVfs())) {
        Files.push_back(Prefab.GetPath());
    }
    for (const std::string_view Folder : {"game://particles", "engine://particles"}) {
        for (std::string& Effect : RuntimePtr->GetVfs().ListFiles(Folder, core::ParticleEffectFileSuffix, true)) {
            Files.push_back(std::move(Effect));
        }
    }
    if (!ShowEngineContent) {
        std::erase_if(Files, [](const std::string& Path) {
            return Path.starts_with("engine://");
        });
    }
    Listed = true;

    std::vector<ThumbnailSource> Sources;
    Sources.reserve(Files.size());
    for (const std::string& Path : Files) {
        Sources.push_back(DescribeThumbnail(*RuntimePtr, Path));
    }
    Thumbnails.SetSources(std::move(Sources));
}

// Hot reload took a new version of a listed prefab, such as one saved in its own window.
bool ContentBrowserPanel::HasChangedPrefab() const {
    const world::PrefabLibrary& Library = RuntimePtr->GetWorld().GetPrefabs();
    return std::ranges::any_of(Files, [&](const std::string& Path) {
        const std::shared_ptr<const world::PrefabTemplate> Template =
            IsParticleEffect(Path) ? nullptr : Library.Find(core::PrefabPath(Path));
        return Template != nullptr && Thumbnails.FindContentHash(Path) != Template->ContentHash;
    });
}

void ContentBrowserPanel::Update(bool Shown, f64 FrameDeltaSec) {
    NowSec += FrameDeltaSec;
    Windows.ShowLoadedFile(*RuntimePtr);
    if (!Listed || HasChangedPrefab()) {
        Refresh();
    }
    // Keep prefetching thumbnails in the background. Only the active browser needs tile bindings.
    Thumbnails.Update(Files);
    ShowingContents = Shown;
    if (!Shown) {
        return;
    }
    auto& State = Shell.GetResource<EditorContentResource>();
    State.Tiles.clear();
    State.ShowEngine = ShowEngineContent;
    State.Status = StatusLine;
    if (!Files.empty()) {
        State.Note = "editor.field.empty";
    } else {
        State.Note = ShowEngineContent ? "editor.content.no_prefabs" : "editor.content.no_game_prefabs";
    }
    State.Tiles.reserve(Files.size());
    for (const std::string& Path : Files) {
        EditorContentItem Tile{.Path = Path, .Label = DescribeFileName(Path)};
        if (IsParticleEffect(Path)) {
            Tile.Kind = "editor.asset.particle";
            Tile.KindStyle = "editor_asset_particle";
        }
        ShownThumbnail Picture = Thumbnails.Show(Path, Shell);
        Tile.Texture = std::move(Picture.Texture);
        Tile.Mark = std::move(Picture.Mark);
        State.Tiles.push_back(std::move(Tile));
    }
}

void ContentBrowserPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.content_refresh"_id) {
        Refresh();
    } else if (Action.Action == "editor.content_engine"_id) {
        ShowEngineContent = Action.Input != 0.0f;
        Refresh();
    } else if (Action.Action == "editor.content_tile"_id && Action.Item.has_value() && *Action.Item < Files.size()) {
        ClickTile(*Action.Item);
    }
}

void ContentBrowserPanel::ClickTile(usize Index) {
    const std::string& Path = Files[Index];
    if (TileClicks.Click(Path, NowSec)) {
        OpenFileWindow(Path);
    }
}

void ContentBrowserPanel::OpenFileWindow(const std::string& Path) {
    const core::Result<void> Opened = Windows.Open(*RuntimePtr, Path, Thumbnails.GetExecutablePath(), NowSec);
    StatusLine =
        Opened ? Shell.Translate("editor.content.opening", {{"name", DescribeFileName(Path)}}) : Opened.error().Message;
}

bool ContentBrowserPanel::IsShowingContents() const noexcept {
    return ShowingContents;
}

void ContentBrowserPanel::SpawnAtViewportPoint(const std::string& Path, f32 NdcX, f32 NdcY) {
    const std::optional<core::WorldPosition64> Found = FindViewportPoint(*RuntimePtr, NdcX, NdcY);
    if (!Found.has_value()) {
        return;
    }
    const core::WorldPosition64& Point = *Found;
    const core::Json Position{Point.X, Point.Y, Point.Z};
    const bool Effect = IsParticleEffect(Path);
    // An effect's particles start toward its forward, which points up here.
    const core::Json Params = Effect
        ? core::
              Json{{"name", DescribeFileName(Path)}, {"components", {{"Transform", {{"position", Position}, {"rotation", {90.0, 0.0, 0.0}}}}, {"ParticleEffect", {{"effect_path", Path}}}}}}
        : core::Json{{"prefab", Path}, {"position", Position}};
    if (const core::Result<core::Json> Spawned =
            Commands.Invoke(Effect ? "entity_spawn" : "prefab_spawn", Params, agent::EditSource::Human());
        !Spawned) {
        StatusLine = Shell.Translate("editor.content.spawn_failed", {{"reason", Spawned.error().Message}});
        return;
    }
    StatusLine = Shell.Translate(
        "editor.content.spawned",
        {{"name", DescribeFileName(Path)},
         {"position", std::format("({:.2f}, {:.2f}, {:.2f})", Point.X, Point.Y, Point.Z)}}
    );
}

}  // namespace plana::editor
