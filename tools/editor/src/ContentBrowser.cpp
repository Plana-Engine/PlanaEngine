#include "ContentBrowser.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorShell.h"
#include "ViewportPicking.h"
#include "ViewportView.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/PathText.h"
#include "plana/core/Profiler.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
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
            .Field("LabelStyle", &EditorContentItem::LabelStyle)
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
    return {
        .Screen = "engine://editor/ui/panels/content_browser.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorContentResource>,
    };
}

namespace {

// Where nothing is drawn: the ground (Y 0), when the view looks at it from no farther than this, or in front of the
// view.
constexpr f64 FarthestGroundM = 100.0;
constexpr f64 MissDistanceM = 10.0;
constexpr f64 LevelViewSlope = 0.1;
constexpr std::string_view ThumbnailStageScene = "engine://editor/scenes/prefab_thumbnail.scene.json";
constexpr ThumbnailSize PictureSize{.WidthPixels = 128, .HeightPixels = 128};
constexpr f64 LongestThumbnailWaitSec = 2.0;
constexpr f64 ScanIntervalSec = 0.5;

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
    const auto Template = World.GetPrefabs().GetOrLoad(World, core::PrefabPath(core::PathText{Path}));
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

// A look at the content folders on a job, which reads no file's content.
struct ContentBrowserPanel::FileScan {
    struct File {
        std::string Path;
        platform::FileStamp Stamp;

        [[nodiscard]] bool operator==(const File&) const = default;
    };

    const platform::VirtualFileSystem& Vfs;
    bool WithEngineContent = false;
    std::vector<File> Known;
    std::vector<File> Found;

    void Run() {
        PLANA_PROFILE_SCOPE("ContentBrowser::Scan");
        Found.clear();
        for (const core::PrefabPath& Prefab : world::ListPrefabPaths(Vfs)) {
            Add(Prefab.GetPath());
        }
        for (const std::string_view Folder : {"game://particles", "engine://particles"}) {
            for (const std::string& Effect : Vfs.ListFiles(Folder, core::ParticleEffectFileSuffix, true)) {
                Add(Effect);
            }
        }
    }

    void Add(const std::string& Path) {
        if (WithEngineContent || !Path.starts_with("engine://")) {
            const std::filesystem::path Loose = platform::Utf8ToPath(Vfs.MountedLooseFilePath(Path));
            Found.push_back({.Path = Path, .Stamp = platform::ReadFileStamp(Loose).value_or(platform::FileStamp{})});
        }
    }
};

namespace {

[[nodiscard]] core::WorldPosition64 FindGroundPoint(const core::WorldPosition64& Origin, const core::DVec3& Direction) {
    if (Direction.y * Origin.Y < 0.0) {
        if (const f64 DistanceM = -Origin.Y / Direction.y; DistanceM <= FarthestGroundM) {
            return Origin.Translated(Direction * DistanceM);
        }
    }
    core::WorldPosition64 Ahead = Origin.Translated(Direction * MissDistanceM);
    // A view that is nearly level would hold it at eye height, where a flat plane is only a line.
    if (std::abs(Direction.y) < LevelViewSlope && std::abs(Ahead.Y) < MissDistanceM) {
        Ahead.Y = 0.0;
    }
    return Ahead;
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
    const std::optional<SurfaceHit> Hit =
        FindSurfaceAlongRay(TargetRuntime, {.Origin = Origin, .Direction = Ray.Direction});
    const core::DVec3 Direction{Ray.Direction};
    return RoundForSaving(
        Hit.has_value() ? Origin.Translated(Direction * static_cast<f64>(Hit->DistanceM))
                        : FindGroundPoint(Origin, Direction)
    );
}

ContentBrowserPanel::ContentBrowserPanel(
    agent::EditorCommandRegistry& InCommands,
    EditorShell& InShell,
    rhi::SamplerHandle InThumbnailSampler,
    std::string ExecutablePath,
    bool InShowEngineContent
)
    : Commands(InCommands)
    , Shell(InShell)
    , RuntimePtr(&InCommands.GetRuntime())
    , Thumbnails(InCommands.GetRuntime(), InThumbnailSampler, std::move(ExecutablePath), PictureSize)
    , Scan(std::make_shared<FileScan>(InCommands.GetRuntime().GetVfs()))
    , ShowEngineContent(InShowEngineContent) {}

ContentBrowserPanel::~ContentBrowserPanel() {
    RuntimePtr->GetJobSystem().Wait(ScanJob);
}

void ContentBrowserPanel::UpdateFiles(bool Shown) {
    if (!ScanJob.IsComplete()) {
        return;
    }
    if (ScanJob.IsValid()) {
        ScanJob = {};
        ShowFoundFiles();
    }
    const bool First = NextScanSec == 0.0;
    if ((Shown || First) && NowSec >= NextScanSec) {
        NextScanSec = NowSec + ScanIntervalSec;
        Scan->WithEngineContent = ShowEngineContent;
        ScanJob = RuntimePtr->GetJobSystem().Dispatch([Shared = Scan] {
            Shared->Run();
        });
    }
}

void ContentBrowserPanel::ShowFoundFiles() {
    if (Scan->Found == Scan->Known) {
        return;
    }
    Files.clear();
    for (const FileScan::File& File : Scan->Found) {
        Files.push_back(File.Path);
        if (!std::ranges::contains(Scan->Known, File)) {
            Thumbnails.SetSource(DescribeThumbnail(*RuntimePtr, File.Path));
        }
    }
    Thumbnails.KeepOnly(Files);
    Scan->Known = std::exchange(Scan->Found, {});
}

// Hot reload takes a changed prefab, or one whose base changed, some time after the write.
void ContentBrowserPanel::TakeReloadedPrefabs() {
    const world::PrefabLibrary& Library = RuntimePtr->GetWorld().GetPrefabs();
    for (const std::string& Path : Files) {
        const std::shared_ptr<const world::PrefabTemplate> Template =
            IsParticleEffect(Path) ? nullptr : Library.Find(core::PrefabPath(core::PathText{Path}));
        if (Template != nullptr && Thumbnails.FindContentHash(Path) != Template->ContentHash) {
            Thumbnails.SetSource(DescribeThumbnail(*RuntimePtr, Path));
        }
    }
}

core::Result<void> ContentBrowserPanel::Update(bool Shown, f64 FrameDeltaSec) {
    NowSec += FrameDeltaSec;
    core::Result<void> Loaded = Windows.ShowLoadedFile(*RuntimePtr);
    UpdateFiles(Shown);
    TakeReloadedPrefabs();
    // Keep prefetching thumbnails in the background. Only the active browser needs tile bindings.
    Thumbnails.Update(Files);
    ShowingContents = Shown;
    if (!Shown) {
        ForgetPick();
        return Loaded;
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
        if (Path == Picked) {
            Tile.LabelStyle = "editor_selected";
        }
        ShownThumbnail Picture = Thumbnails.Show(Path, Shell);
        Tile.Texture = std::move(Picture.Texture);
        Tile.Mark = std::move(Picture.Mark);
        State.Tiles.push_back(std::move(Tile));
    }
    return Loaded;
}

void ContentBrowserPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.content_engine"_id) {
        ShowEngineContent = Action.Input != 0.0f;
        NextScanSec = NowSec;
    } else if (Action.Action == "editor.content_tile"_id && Action.Item.has_value() && *Action.Item < Files.size()) {
        ClickTile(*Action.Item);
    }
}

void ContentBrowserPanel::ClickTile(usize Index) {
    const std::string& Path = Files[Index];
    Picked = Path;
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

std::optional<core::Uuid> ContentBrowserPanel::SpawnAt(const std::string& Path, const core::WorldPosition64& Point) {
    const core::Json Position{Point.X, Point.Y, Point.Z};
    const bool Effect = IsParticleEffect(Path);
    // An effect's particles start toward its forward, which points up here.
    const core::Json Params = Effect
        ? core::
              Json{{"name", DescribeFileName(Path)}, {"components", {{"Transform", {{"position", Position}, {"rotation", {90.0, 0.0, 0.0}}}}, {"ParticleEffect", {{"effect_path", Path}}}}}}
        : core::Json{{"prefab", Path}, {"position", Position}};
    const core::Result<core::Json> Spawned =
        Commands.Invoke(Effect ? "entity_spawn" : "prefab_spawn", Params, agent::EditSource::Human());
    if (!Spawned) {
        StatusLine = Shell.Translate("editor.content.spawn_failed", {{"reason", Spawned.error().Message}});
        return std::nullopt;
    }
    StatusLine = Shell.Translate(
        "editor.content.spawned",
        {{"name", DescribeFileName(Path)},
         {"position", std::format("({:.2f}, {:.2f}, {:.2f})", Point.X, Point.Y, Point.Z)}}
    );
    return core::Uuid::Parse(Spawned->StringOr("uuid"));
}

}  // namespace plana::editor
