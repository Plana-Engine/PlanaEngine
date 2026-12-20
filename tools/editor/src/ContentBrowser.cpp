#include "ContentBrowser.h"

#include <algorithm>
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

namespace {

constexpr f64 MissDistanceM = 10.0;
constexpr f64 DropRayLengthM = 500.0;
constexpr std::string_view ThumbnailStageScene = "engine://scenes/prefab_thumbnail.scene.json";
constexpr std::string_view ThumbnailFolder = "capture/thumbnails";
constexpr u32 ThumbnailPixels = 128;

[[nodiscard]] std::string TileLabel(const core::PrefabPath& Prefab) {
    std::string_view Name = Prefab.GetPath();
    if (const usize Slash = Name.rfind('/'); Slash != std::string_view::npos) {
        Name.remove_prefix(Slash + 1u);
    }
    if (Name.ends_with(core::PrefabFileSuffix)) {
        Name.remove_suffix(core::PrefabFileSuffix.size());
    }
    return std::string(Name);
}

[[nodiscard]] std::string ThumbnailPrefix(const core::PrefabPath& Prefab) {
    return std::format("{}-{:08x}-", TileLabel(Prefab), core::HashString64(Prefab.GetPath()) & 0xFFFFFFFFULL);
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
    const core::Vec3 Direction = Camera.ComputeViewRayDirection(NdcX, NdcY);
    const physics::RaycastHit Hit = TargetRuntime.GetPhysicsWorld().RaycastClosest(
        physics::RaycastQuery{.Origin = Camera.WorldOrigin, .Direction = Direction, .MaxDistance = DropRayLengthM}
    );
    const f64 Distance = Hit.Hit ? Hit.Distance : MissDistanceM;
    return core::WorldPosition64{
        Camera.WorldOrigin.X + (static_cast<f64>(Direction.x) * Distance),
        Camera.WorldOrigin.Y + (static_cast<f64>(Direction.y) * Distance),
        Camera.WorldOrigin.Z + (static_cast<f64>(Direction.z) * Distance),
    };
}

ContentBrowserPanel::ContentBrowserPanel(
    agent::EditorCommandRegistry& InCommands,
    rhi::SamplerHandle InThumbnailSampler,
    std::string RendererPath
)
    : Commands(InCommands)
    , RuntimePtr(&InCommands.GetRuntime())
    , ThumbnailSampler(InThumbnailSampler)
    , ThumbnailRendererPath(RendererPath.empty() ? platform::GetCurrentExecutablePath() : std::move(RendererPath)) {}

ContentBrowserPanel::~ContentBrowserPanel() {
    RenderProcess.reset();
    for (auto& [Path, Entry] : Thumbnails) {
        ReleaseThumbnail(Entry);
    }
}

void ContentBrowserPanel::Refresh() {
    Prefabs = world::ListPrefabPaths(RuntimePtr->GetVfs());
    if (!ShowEngineContent) {
        std::erase_if(Prefabs, [](const core::PrefabPath& Prefab) {
            return Prefab.GetPath().starts_with("engine://");
        });
    }
    Listed = true;

    std::map<std::string, Thumbnail, std::less<>> Previous = std::move(Thumbnails);
    Thumbnails.clear();
    world::World& WorldRef = RuntimePtr->GetWorld();
    for (const core::PrefabPath& Prefab : Prefabs) {
        Thumbnail Entry;
        if (const auto Template = WorldRef.GetPrefabs().Get(WorldRef, Prefab)) {
            const std::string Logical =
                std::format("{}/{}{:016x}.png", ThumbnailFolder, ThumbnailPrefix(Prefab), (*Template)->ContentHash);
            Entry.ImagePath = RuntimePtr->GetVfs().ResolveMountedWritePath(Logical);
        }
        if (Entry.ImagePath.empty()) {
            Entry.State = ThumbnailState::Failed;
        } else if (
            const auto Found = Previous.find(Prefab.GetPath());
            Found != Previous.end() && Found->second.ImagePath == Entry.ImagePath
        ) {
            Entry = std::move(Found->second);
            Previous.erase(Found);
        }
        Thumbnails.emplace(Prefab.GetPath(), std::move(Entry));
    }
    for (auto& [Path, Entry] : Previous) {
        ReleaseThumbnail(Entry);
    }
}

void ContentBrowserPanel::UpdateThumbnails() {
    if (RenderProcess != nullptr) {
        const std::optional<i32> ExitCode = RenderProcess->GetExitCode();
        if (!ExitCode.has_value()) {
            return;
        }
        const std::vector<std::string> ErrorLines = RenderProcess->TakeErrorLines();
        RenderProcess.reset();
        if (const auto Found = Thumbnails.find(RenderingPrefab); Found != Thumbnails.end()) {
            Thumbnail& Entry = Found->second;
            std::error_code Error;
            if (*ExitCode == 0 && std::filesystem::exists(Entry.ImagePath, Error)) {
                RemoveOlderThumbnails(Entry.ImagePath, ThumbnailPrefix(core::PrefabPath(RenderingPrefab)));
                Entry.State = ThumbnailState::Waiting;
            } else {
                Entry.State = ThumbnailState::Failed;
                PLANA_LOG_WARN(
                    "Thumbnail of '{}' was not rendered (exit code {}): {}",
                    RenderingPrefab,
                    *ExitCode,
                    ErrorLines.empty() ? std::string("no error output") : ErrorLines.back()
                );
            }
        }
        RenderingPrefab.clear();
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
        StartThumbnailRender(core::PrefabPath(Path), Entry);
        return;
    }
}

void ContentBrowserPanel::StartThumbnailRender(const core::PrefabPath& Prefab, Thumbnail& Entry) {
    const std::filesystem::path ImagePath(Entry.ImagePath);
    std::error_code DirectoryError;
    std::filesystem::create_directories(ImagePath.parent_path(), DirectoryError);

    const core::Json Request{
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "prefab_thumbnail"},
        {"params", {{"prefab", Prefab.GetPath()}, {"output_path", "capture/" + ImagePath.filename().string()}}},
    };
    platform::ProcessLaunchRequest Launch{
        .ExecutablePath = ThumbnailRendererPath,
        .Arguments = {
            "--render",
            "--no-validation",
            "--no-hot-reload",
            "--scene",
            std::string(ThumbnailStageScene),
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
        PLANA_LOG_WARN("Cannot start the thumbnail render for '{}': {}", Prefab.GetPath(), Started.error().Message);
        RenderProcess.reset();
        Entry.State = ThumbnailState::Failed;
        return;
    }
    RenderProcess->CloseInput();
    Entry.State = ThumbnailState::Rendering;
    RenderingPrefab = Prefab.GetPath();
}

bool ContentBrowserPanel::UploadThumbnail(Thumbnail& Entry) {
    render::Renderer* const TargetRenderer = RuntimePtr->TryGetRenderer();
    if (TargetRenderer == nullptr || !ThumbnailSampler.IsValid()) {
        return false;
    }
    const core::Result<render::ImageRgba8> Loaded = render::LoadPng(Entry.ImagePath);
    if (!Loaded) {
        PLANA_LOG_WARN("Prefab thumbnail: {}", Loaded.error().Message);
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
            .DebugName = "PrefabThumbnail",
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

void ContentBrowserPanel::Update(bool Shown, EditorShell& Shell) {
    if (!Listed) {
        Refresh();
    }
    // Keep prefetching thumbnails in the background. Only the active browser needs tile bindings.
    UpdateThumbnails();
    ShowingContents = Shown;
    if (!Shown) {
        return;
    }
    EditorShellResource& State = Shell.GetResource();
    State.ContentTiles.clear();
    State.ContentShowEngine = ShowEngineContent;
    State.ContentStatus = StatusLine;
    if (!Prefabs.empty()) {
        State.ContentNote = "editor.field.empty";
    } else {
        State.ContentNote = ShowEngineContent ? "editor.content.no_prefabs" : "editor.content.no_game_prefabs";
    }
    State.ContentTiles.reserve(Prefabs.size());
    for (const core::PrefabPath& Prefab : Prefabs) {
        EditorContentItem Tile{.Path = Prefab.GetPath(), .Label = TileLabel(Prefab), .Mark = "?"};
        if (const auto Found = Thumbnails.find(Prefab.GetPath()); Found != Thumbnails.end()) {
            const Thumbnail& Entry = Found->second;
            if (Entry.State == ThumbnailState::Ready) {
                Tile.Texture = std::format("thumbnail:{}", Prefab.GetPath());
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
        State.ContentTiles.push_back(std::move(Tile));
    }
}

void ContentBrowserPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.content_refresh"_id) {
        Refresh();
    } else if (Action.Action == "editor.content_engine"_id) {
        ShowEngineContent = Action.Input != 0.0f;
        Refresh();
    }
}

bool ContentBrowserPanel::IsShowingContents() const noexcept {
    return ShowingContents;
}

usize ContentBrowserPanel::CountShownThumbnails() const noexcept {
    return static_cast<usize>(std::ranges::count_if(Thumbnails, [](const auto& Item) {
        return Item.second.State == ThumbnailState::Ready;
    }));
}

void ContentBrowserPanel::SpawnAtViewportPoint(const core::PrefabPath& Prefab, f32 NdcX, f32 NdcY) {
    const std::optional<core::WorldPosition64> Found = FindViewportPoint(*RuntimePtr, NdcX, NdcY);
    if (!Found.has_value()) {
        return;
    }
    const core::WorldPosition64& Point = *Found;
    const core::Json Params{{"prefab", Prefab.GetPath()}, {"position", {Point.X, Point.Y, Point.Z}}};
    if (const core::Result<core::Json> Spawned = Commands.Invoke("prefab_spawn", Params, agent::EditSource::Human());
        !Spawned) {
        StatusLine = std::format("Spawn failed: {}", Spawned.error().Message);
        return;
    }
    StatusLine = std::format("Spawned {} at ({:.2f}, {:.2f}, {:.2f})", TileLabel(Prefab), Point.X, Point.Y, Point.Z);
}

}  // namespace plana::editor
