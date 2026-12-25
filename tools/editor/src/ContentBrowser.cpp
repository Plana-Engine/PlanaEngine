#include "ContentBrowser.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "EditorShell.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/PathText.h"
#include "plana/core/Uuid.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Process.h"
#include "plana/render/GoldenImage.h"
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
constexpr std::string_view ThumbnailFolder = "capture/thumbnails";
constexpr u32 ThumbnailPixels = 128;
constexpr f64 LongestThumbnailWaitSec = 2.0;
constexpr f64 DoubleClickSec = 0.5;

[[nodiscard]] bool IsParticleEffect(std::string_view Path) {
    return Path.ends_with(core::ParticleEffectFileSuffix);
}

[[nodiscard]] std::string TileLabel(std::string_view Path) {
    std::string_view Name = Path;
    if (const usize Slash = Name.rfind('/'); Slash != std::string_view::npos) {
        Name.remove_prefix(Slash + 1u);
    }
    for (const std::string_view Suffix : {core::PrefabFileSuffix, core::ParticleEffectFileSuffix}) {
        if (Name.ends_with(Suffix)) {
            Name.remove_suffix(Suffix.size());
        }
    }
    return std::string(Name);
}

[[nodiscard]] std::string ThumbnailPrefix(std::string_view Path) {
    return std::format("{}-{:08x}-", TileLabel(Path), core::HashString64(Path) & 0xFFFFFFFFULL);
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

void RemoveOlderThumbnails(const std::filesystem::path& KeepPath, std::string_view Prefix) {
    std::error_code Error;
    for (const std::filesystem::directory_entry& Entry :
         std::filesystem::directory_iterator(KeepPath.parent_path(), Error)) {
        const std::string Name = Entry.path().filename().string();
        if (Name.starts_with(Prefix) && Entry.path() != KeepPath) {
            std::filesystem::remove(Entry.path(), Error);
        }
    }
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
    rhi::SamplerHandle InThumbnailSampler,
    std::string ExecutablePath
)
    : Commands(InCommands)
    , RuntimePtr(&InCommands.GetRuntime())
    , ThumbnailSampler(InThumbnailSampler)
    , EditorExecutablePath(ExecutablePath.empty() ? platform::GetCurrentExecutablePath() : std::move(ExecutablePath)) {}

ContentBrowserPanel::~ContentBrowserPanel() {
    RenderProcess.reset();
    for (auto& [Path, Entry] : Thumbnails) {
        ReleaseThumbnail(Entry);
    }
}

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

    std::map<std::string, Thumbnail, std::less<>> Previous = std::move(Thumbnails);
    Thumbnails.clear();
    for (const std::string& Path : Files) {
        Thumbnail Entry;
        if (const std::optional<u64> Hash = HashFile(*RuntimePtr, Path)) {
            Entry.ContentHash = *Hash;
            const std::string Logical =
                std::format("{}/{}{:016x}.png", ThumbnailFolder, ThumbnailPrefix(Path), Entry.ContentHash);
            Entry.ImagePath = RuntimePtr->GetVfs().ResolveMountedWritePath(Logical);
        }
        if (Entry.ImagePath.empty()) {
            Entry.State = ThumbnailState::Failed;
        } else if (
            const auto Found = Previous.find(Path);
            Found != Previous.end() && Found->second.ImagePath == Entry.ImagePath
        ) {
            Entry = std::move(Found->second);
            Previous.erase(Found);
        }
        Thumbnails.emplace(Path, std::move(Entry));
    }
    for (auto& [Path, Entry] : Previous) {
        ReleaseThumbnail(Entry);
    }
}

// Hot reload took a new version of a listed prefab, such as one saved in its own window.
bool ContentBrowserPanel::HasChangedPrefab() const {
    const world::PrefabLibrary& Library = RuntimePtr->GetWorld().GetPrefabs();
    return std::ranges::any_of(Files, [&](const std::string& Path) {
        const std::shared_ptr<const world::PrefabTemplate> Template =
            IsParticleEffect(Path) ? nullptr : Library.Find(core::PrefabPath(core::PathText{Path}));
        const auto Found = Thumbnails.find(Path);
        return Template != nullptr && Found != Thumbnails.end() && Found->second.ContentHash != Template->ContentHash;
    });
}

void ContentBrowserPanel::UpdateThumbnails() {
    if (RenderProcess != nullptr) {
        const std::optional<i32> ExitCode = RenderProcess->GetExitCode();
        if (!ExitCode.has_value()) {
            return;
        }
        const std::vector<std::string> ErrorLines = RenderProcess->TakeErrorLines();
        RenderProcess.reset();
        // A file that changed meanwhile has another image to render.
        if (const auto Found = Thumbnails.find(RenderingFile);
            Found != Thumbnails.end() && Found->second.ImagePath == RenderingImagePath) {
            Thumbnail& Entry = Found->second;
            std::error_code Error;
            if (*ExitCode == 0 && std::filesystem::exists(Entry.ImagePath, Error)) {
                RemoveOlderThumbnails(Entry.ImagePath, ThumbnailPrefix(RenderingFile));
                Entry.State = ThumbnailState::Waiting;
            } else {
                Entry.State = ThumbnailState::Failed;
                PLANA_LOG_WARN(
                    "Thumbnail of '{}' was not rendered (exit code {}): {}",
                    RenderingFile,
                    *ExitCode,
                    ErrorLines.empty() ? std::string("no error output") : ErrorLines.back()
                );
            }
        }
        RenderingFile.clear();
    }

    for (auto& [Path, Entry] : Thumbnails) {
        if (Entry.State != ThumbnailState::Waiting) {
            continue;
        }
        std::error_code Error;
        if (std::filesystem::exists(Entry.ImagePath, Error)) {
            Entry.State = UploadThumbnail(Entry) ? ThumbnailState::Ready : ThumbnailState::Failed;
            continue;
        }
        StartThumbnailRender(Path, Entry);
        return;
    }
}

void ContentBrowserPanel::StartThumbnailRender(const std::string& Path, Thumbnail& Entry) {
    const std::filesystem::path ImagePath(Entry.ImagePath);
    std::error_code DirectoryError;
    std::filesystem::create_directories(ImagePath.parent_path(), DirectoryError);

    const std::string Output = "capture/" + ImagePath.filename().string();
    // An effect is opened by itself and shown a moment after it starts.
    const bool Effect = IsParticleEffect(Path);
    const core::Json Request{
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", Effect ? "render_record" : "prefab_thumbnail"},
        {"params",
         Effect
             ? core::
                   Json{{"path", Output}, {"duration_sec", FindThumbnailTimeSec(RuntimePtr->GetVfs(), Path)}, {"stills", 1}}
             : core::Json{{"prefab", Path}, {"path", Output}}},
    };
    platform::ProcessLaunchRequest Launch{
        .ExecutablePath = EditorExecutablePath,
        .Arguments = {
            "--render",
            "--no-validation",
            "--no-hot-reload",
            "--scene",
            Effect ? Path : std::string(ThumbnailStageScene),
            "--width",
            std::to_string(ThumbnailPixels),
            "--height",
            std::to_string(ThumbnailPixels),
            "--capture-dir",
            ImagePath.parent_path().string(),
            "--rpc",
            core::ToCompactJsonText(Request),
        },
    };
    const runtime::RuntimeConfig& Config = RuntimePtr->GetConfig();
    if (!Config.ContentRootDirectory.empty()) {
        Launch.Arguments.emplace_back("--content-root");
        Launch.Arguments.push_back(Config.ContentRootDirectory);
    }
    if (!Config.GameContentRootDirectory.empty()) {
        Launch.Arguments.emplace_back("--game-content-root");
        Launch.Arguments.push_back(Config.GameContentRootDirectory);
    }
    RenderProcess = std::make_unique<platform::ChildProcess>();
    if (const core::Result<void> Started = RenderProcess->Start(Launch, {}); !Started) {
        PLANA_LOG_WARN("Cannot start the thumbnail render for '{}': {}", Path, Started.error().Message);
        RenderProcess.reset();
        Entry.State = ThumbnailState::Failed;
        return;
    }
    RenderProcess->CloseInput();
    Entry.State = ThumbnailState::Rendering;
    RenderingFile = Path;
    RenderingImagePath = Entry.ImagePath;
}

bool ContentBrowserPanel::UploadThumbnail(Thumbnail& Entry) {
    render::Renderer* const TargetRenderer = RuntimePtr->TryGetRenderer();
    if (TargetRenderer == nullptr || !ThumbnailSampler.IsValid()) {
        return false;
    }
    const core::Result<render::ImageRgba8> Loaded = render::LoadPng(Entry.ImagePath);
    if (!Loaded) {
        PLANA_LOG_WARN("Thumbnail: {}", Loaded.error().Message);
        return false;
    }
    const render::ImageRgba8& Image = *Loaded;
    rhi::Device& Device = TargetRenderer->GetDevice();
    Entry.Texture = Device.CreateTexture(
        rhi::TextureDescription{
            .Width = Image.Width,
            .Height = Image.Height,
            .PixelFormat = rhi::Format::RGBA8Unorm,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = "ContentThumbnail",
        }
    );
    if (!Entry.Texture.IsValid() ||
        !Device.UploadTextureData(
            Entry.Texture,
            Image.Pixels.data(),
            Image.Pixels.size(),
            rhi::ResourceState::ShaderRead
        )) {
        ReleaseThumbnail(Entry);
        return false;
    }
    Entry.BindlessIndex = Device.RegisterBindlessTexture(Entry.Texture, ThumbnailSampler);
    return Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex;
}

void ContentBrowserPanel::ReleaseThumbnail(Thumbnail& Entry) {
    render::Renderer* const TargetRenderer = RuntimePtr->TryGetRenderer();
    if (TargetRenderer == nullptr) {
        return;
    }
    rhi::Device& Device = TargetRenderer->GetDevice();
    if (Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessTexture(Entry.BindlessIndex);
        Entry.BindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Entry.Texture.IsValid()) {
        Device.DestroyTexture(Entry.Texture);
        Entry.Texture = {};
    }
}

void ContentBrowserPanel::Update(bool Shown, EditorShell& Shell, f64 FrameDeltaSec) {
    NowSec += FrameDeltaSec;
    Windows.ShowLoadedFile(*RuntimePtr);
    if (!Listed || HasChangedPrefab()) {
        Refresh();
    }
    // Keep prefetching thumbnails in the background. Only the active browser needs tile bindings.
    UpdateThumbnails();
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
        EditorContentItem Tile{.Path = Path, .Label = TileLabel(Path), .Mark = "?"};
        if (IsParticleEffect(Path)) {
            Tile.Kind = "editor.asset.particle";
            Tile.KindStyle = "editor_asset_particle";
        }
        if (const auto Found = Thumbnails.find(Path); Found != Thumbnails.end()) {
            const Thumbnail& Entry = Found->second;
            if (Entry.State == ThumbnailState::Ready) {
                Tile.Texture = std::format("thumbnail:{}", Path);
                Shell.SetTexture(
                    core::StringId::FromText(Tile.Texture),
                    ui::UiImageInfo{
                        .BindlessTextureIndex = Entry.BindlessIndex,
                        .SizePixels = core::Vec2{static_cast<f32>(ThumbnailPixels)},
                    }
                );
                Tile.Mark.clear();
            } else if (Entry.State == ThumbnailState::Rendering) {
                Tile.Mark = "...";
            }
        }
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
    const bool DoubleClick = ClickedPath == Path && NowSec - ClickedAtSec <= DoubleClickSec;
    ClickedPath = DoubleClick ? std::string{} : Path;
    ClickedAtSec = NowSec;
    if (DoubleClick) {
        OpenFileWindow(Path);
    }
}

void ContentBrowserPanel::OpenFileWindow(const std::string& Path) {
    const core::Result<void> Opened = Windows.Open(*RuntimePtr, Path, EditorExecutablePath, NowSec);
    StatusLine = Opened ? std::format("Opening {} in its own window", TileLabel(Path)) : Opened.error().Message;
}

bool ContentBrowserPanel::IsShowingContents() const noexcept {
    return ShowingContents;
}

usize ContentBrowserPanel::CountShownThumbnails() const noexcept {
    return static_cast<usize>(std::ranges::count_if(Thumbnails, [](const auto& Item) {
        return Item.second.State == ThumbnailState::Ready;
    }));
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
              Json{{"name", TileLabel(Path)}, {"components", {{"Transform", {{"position", Position}, {"rotation", {90.0, 0.0, 0.0}}}}, {"ParticleEffect", {{"effect_path", Path}}}}}}
        : core::Json{{"prefab", Path}, {"position", Position}};
    if (const core::Result<core::Json> Spawned =
            Commands.Invoke(Effect ? "entity_spawn" : "prefab_spawn", Params, agent::EditSource::Human());
        !Spawned) {
        StatusLine = std::format("Spawn failed: {}", Spawned.error().Message);
        return;
    }
    StatusLine = std::format("Spawned {} at ({:.2f}, {:.2f}, {:.2f})", TileLabel(Path), Point.X, Point.Y, Point.Z);
}

}  // namespace plana::editor
