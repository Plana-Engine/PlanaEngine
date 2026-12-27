#include "ContentBrowser.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ContentKind.h"
#include "EditorShell.h"
#include "FieldRows.h"
#include "ViewportPicking.h"
#include "ViewportView.h"
#include "plana/agent/AssetImport.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/core/PathText.h"
#include "plana/core/Profiler.h"
#include "plana/core/Uuid.h"
#include "plana/editor/SceneHandoff.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::editor {

const core::TypeDescriptor& EditorContentItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorContentItem>("One file of the Content Browser")
            .Field("Path", &EditorContentItem::Path)
            .Field("Label", &EditorContentItem::Label)
            .Field("Texture", &EditorContentItem::Texture)
            .Field("Kind", &EditorContentItem::Kind)
            .Field("Icon", &EditorContentItem::Icon)
            .Field("KindStyle", &EditorContentItem::KindStyle)
            .Field("LabelStyle", &EditorContentItem::LabelStyle)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorContentResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorContentResource>("What the Content Browser page shows")
            .Field("Tiles", &EditorContentResource::Tiles)
            .Field("Search", &EditorContentResource::Search)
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

// Adds the files that Value names, and those that the materials among them name.
void AddNamedFiles(const platform::VirtualFileSystem& Vfs, const core::Json& Value, std::set<std::string>& OutFiles) {
    if (const std::string* const Text = Value.AsString()) {
        if (FindContentKind(*Text) == nullptr || !Text->contains("://") || !OutFiles.insert(*Text).second ||
            !Text->ends_with(".material.json")) {
            return;
        }
        if (const core::Result<core::Json> Material = Vfs.ReadJson(*Text)) {
            AddNamedFiles(Vfs, *Material, OutFiles);
        }
        return;
    }
    for (const core::Json& Element : Value.Elements()) {
        AddNamedFiles(Vfs, Element, OutFiles);
    }
    for (const auto& [Key, Member] : Value.Members()) {
        AddNamedFiles(Vfs, Member, OutFiles);
    }
}

// Of what a file's thumbnail shows: the file, and the models, materials and images it names. Nothing when the file
// cannot be read.
[[nodiscard]] std::optional<u64> HashPicture(runtime::Runtime& Engine, const std::string& Path) {
    const platform::VirtualFileSystem& Vfs = Engine.GetVfs();
    const core::Result<std::string> Text = Vfs.ReadText(Path);
    if (!Text) {
        return std::nullopt;
    }
    u64 Hash = core::HashString64(*Text);
    if (!IsParticleEffect(Path)) {
        world::World& World = Engine.GetWorld();
        const auto Template = World.GetPrefabs().GetOrLoad(World, core::PrefabPath(core::PathText{Path}));
        if (!Template) {
            return std::nullopt;
        }
        Hash = (*Template)->ContentHash;
    }
    const core::Result<core::Json> Root = core::Json::Parse(*Text);
    if (!Root) {
        return std::nullopt;
    }
    std::set<std::string> Named;
    AddNamedFiles(Vfs, *Root, Named);
    for (const std::string& File : Named) {
        const std::filesystem::path Loose =
            platform::Utf8ToPath(Vfs.FindMountedLooseFile(File).value_or(std::string()));
        if (const std::optional<platform::FileStamp> Stamp = platform::ReadFileStamp(Loose)) {
            Hash = core::HashString64(
                std::format("{:016x} {} {}", Hash, Stamp->WriteTime.time_since_epoch().count(), Stamp->SizeBytes)
            );
        }
    }
    return Hash;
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
        .ContentHash = HashPicture(Engine, Path),
        .Scene = Effect ? Path : std::string(ThumbnailStageScene),
        .Command = Effect ? "render_record" : "prefab_thumbnail",
        .Params = Effect ? core::Json{{"duration_sec", FindThumbnailTimeSec(Engine.GetVfs(), Path)}, {"still_count", 1}}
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
        for (const std::string_view Root : {"game://", "engine://"}) {
            if (Root == "engine://" && !WithEngineContent) {
                continue;
            }
            for (const std::string& Path : Vfs.ListFiles(Root, "", true)) {
                const std::string_view Below = std::string_view(Path).substr(Root.size());
                if (FindContentKind(Path) != nullptr && !Below.starts_with("cooked/") &&
                    !Below.starts_with("editor/")) {
                    const std::filesystem::path Loose =
                        platform::Utf8ToPath(Vfs.FindMountedLooseFile(Path).value_or(std::string()));
                    Found.push_back(
                        {.Path = Path, .Stamp = platform::ReadFileStamp(Loose).value_or(platform::FileStamp{})}
                    );
                }
            }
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
    bool InShowEngineContent,
    std::function<void(const std::string&)> InOpenScene
)
    : Commands(InCommands)
    , Shell(InShell)
    , RuntimePtr(&InCommands.GetRuntime())
    , Thumbnails(InCommands.GetRuntime(), InThumbnailSampler, std::move(ExecutablePath), PictureSize)
    , OpenScene(std::move(InOpenScene))
    , Scan(std::make_shared<FileScan>(InCommands.GetRuntime().GetVfs()))
    , ShowEngineContent(InShowEngineContent) {}

ContentBrowserPanel::~ContentBrowserPanel() {
    RuntimePtr->GetJobPool().Wait(ScanJob);
}

void ContentBrowserPanel::UpdateFiles(bool Shown) {
    if (!ScanJob.IsComplete()) {
        return;
    }
    if (ScanJob.IsValid()) {
        ScanJob = {};
        ShowFoundFiles();
        ListedEngineContent = Scan->WithEngineContent;
    }
    const bool First = NextScanSec == 0.0;
    if ((Shown || First) && NowSec >= NextScanSec) {
        NextScanSec = NowSec + ScanIntervalSec;
        Scan->WithEngineContent = ShowEngineContent;
        ScanJob = RuntimePtr->GetJobPool().Dispatch([Shared = Scan] {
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
        if (FindContentKind(File.Path)->HasPicture && !std::ranges::contains(Scan->Known, File)) {
            Thumbnails.SetSource(DescribeThumbnail(*RuntimePtr, File.Path));
        }
    }
    Thumbnails.KeepOnly(Files);
    Scan->Known = std::exchange(Scan->Found, {});
}

// Hot reload takes a changed prefab, or one whose base changed, some time after the write; a changed model or image is
// cooked first.
void ContentBrowserPanel::TakeReloadedContent() {
    const u64 ManifestRevision = RuntimePtr->GetAssetManager().GetManifestRevision();
    const bool Recooked = std::exchange(SeenManifestRevision, ManifestRevision) != ManifestRevision;
    const world::PrefabLibrary& Library = RuntimePtr->GetWorld().GetPrefabs();
    for (const std::string& Path : Files) {
        if (!FindContentKind(Path)->HasPicture) {
            continue;
        }
        const std::shared_ptr<const world::PrefabTemplate> Template =
            IsParticleEffect(Path) ? nullptr : Library.Find(core::PrefabPath(core::PathText{Path}));
        const bool Reloaded = Template != nullptr && SeenTemplates[Path].lock() != Template;
        SeenTemplates[Path] = Template;
        if (Reloaded || Recooked) {
            Thumbnails.SetSource(DescribeThumbnail(*RuntimePtr, Path));
        }
    }
}

core::Result<void> ContentBrowserPanel::Update(bool Shown, f64 FrameDeltaSec) {
    NowSec += FrameDeltaSec;
    core::Result<void> Loaded = Windows.Update(*RuntimePtr, NowSec);
    UpdateFiles(Shown);
    TakeReloadedContent();
    ListMatches();
    Thumbnails.Update(Listed, Shown && RuntimePtr->IsSimulationPaused());
    ShowingContents = Shown;
    if (!Shown) {
        ForgetPick();
        return Loaded;
    }
    auto& State = Shell.GetResource<EditorContentResource>();
    State.Tiles.clear();
    State.ShowEngine = ShowEngineContent;
    State.Search = Search;
    State.Status = StatusLine;
    if (!Listed.empty()) {
        State.Note = "editor.field.empty";
    } else if (!Files.empty()) {
        State.Note = "editor.content.no_match";
    } else {
        State.Note = ShowEngineContent ? "editor.content.no_files" : "editor.content.no_game_files";
    }
    std::map<std::string, usize> SameName;
    for (const std::string& Path : Listed) {
        ++SameName[DescribeFileName(Path)];
    }
    State.Tiles.reserve(Listed.size());
    for (const std::string& Path : Listed) {
        const ContentKind& Kind = *FindContentKind(Path);
        std::string Label = DescribeFileName(Path);
        if (SameName[Label] > 1u) {
            const std::string_view Folder = std::string_view(Path).substr(0, Path.rfind('/'));
            Label = std::format("{} ({})", Label, Folder.substr(Folder.rfind('/') + 1u));
        }
        State.Tiles.push_back(
            EditorContentItem{
                .Path = Path,
                .Label = std::move(Label),
                .Texture = Kind.HasPicture ? Thumbnails.Show(Path, Shell).Texture : std::string(),
                .Kind = Kind.Label,
                .Icon = Kind.Icon,
                .KindStyle = Kind.Style,
                .LabelStyle = Path == Picked ? "editor_selected" : "editor_card",
            }
        );
    }
    return Loaded;
}

void ContentBrowserPanel::ListMatches() {
    Listed.clear();
    for (const std::string& Path : Files) {
        const std::string Shown = std::format("{} {}", Path, Shell.Translate(FindContentKind(Path)->Label));
        if (MatchesSearch(Shown, Search)) {
            Listed.push_back(Path);
        }
    }
}

void ContentBrowserPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.content_engine"_id) {
        ShowEngineContent = Action.Value.Checked.value_or(false);
        NextScanSec = NowSec;
    } else if (Action.Action == "editor.content_search"_id) {
        Search = Action.Text;
    } else if (Action.Action == "editor.content_tile"_id && Action.Item.has_value() && *Action.Item < Listed.size()) {
        ClickTile(*Action.Item);
    }
}

void ContentBrowserPanel::ClickTile(usize Index) {
    const std::string Path = Listed[Index];
    Picked = Path;
    if (!TileClicks.Click(Path, NowSec)) {
        return;
    }
    if (FindContentKind(Path)->Opens) {
        OpenFile(Path);
    } else {
        StatusLine = Shell.Translate(
            FindContentKind(Path)->Places ? "editor.content.drag_model" : "editor.content.drag_to_field",
            {{"name", DescribeFileName(Path)}}
        );
    }
}

void ContentBrowserPanel::OpenFile(const std::string& Path) {
    if (Path.ends_with(SceneFileSuffix)) {
        OpenScene(Path);
    } else {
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

core::Json ContentBrowserPanel::DescribeSpawn(const std::string& Path, const core::WorldPosition64& Point) const {
    const core::Json Position{Point.X, Point.Y, Point.Z};
    if (Path.ends_with(core::PrefabFileSuffix)) {
        return core::Json{{"prefab", Path}, {"position", Position}};
    }
    core::Json Components = core::Json::MakeObject();
    if (IsParticleEffect(Path)) {
        // Its particles start toward its forward, which points up here.
        Components["Transform"] = core::Json{{"position", Position}, {"rotation", {90.0, 0.0, 0.0}}};
        Components["ParticleEffect"] = core::Json{{"effect_path", Path}};
    } else {
        const asset::CookedModelEntry* const Model = RuntimePtr->GetAssetManager().FindCookedModel(Path);
        Components = agent::MakeModelComponents(Path, Model != nullptr ? *Model : asset::CookedModelEntry{});
        Components["Transform"] = core::Json{{"position", Position}};
    }
    return core::Json{{"name", DescribeFileName(Path)}, {"components", std::move(Components)}};
}

std::optional<core::Uuid> ContentBrowserPanel::SpawnAt(const std::string& Path, const core::WorldPosition64& Point) {
    const ContentKind* const Kind = FindContentKind(Path);
    if (Kind == nullptr || !Kind->Places) {
        StatusLine = Shell.Translate("editor.content.drag_to_field", {{"name", DescribeFileName(Path)}});
        return std::nullopt;
    }
    const core::Result<core::Json> Spawned = Commands.Invoke(
        Path.ends_with(core::PrefabFileSuffix) ? "prefab_spawn" : "entity_spawn",
        DescribeSpawn(Path, Point),
        agent::EditSource::Person()
    );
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
