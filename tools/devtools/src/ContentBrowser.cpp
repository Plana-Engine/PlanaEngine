#include "ContentBrowser.h"

#include <imgui.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "ImGuiTextureId.h"
#include "plana/agent/AgentDispatcher.h"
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

namespace plana::devtools {

namespace {

constexpr const char* PrefabPayloadType = "PLANA_PREFAB";
constexpr f32 TileSize = 96.0f;
// Where a drop that hits nothing places the prefab, along the view ray.
constexpr f64 MissDistanceM = 10.0;
constexpr f64 DropRayLengthM = 500.0;
constexpr std::string_view ThumbnailStageScene = "engine://scenes/prefab_thumbnail.scene.json";
constexpr std::string_view ThumbnailFolder = "captures/thumbnails";
constexpr u32 ThumbnailPixels = 128;
constexpr f32 TileLabelHeight = 18.0f;

// "game://prefabs/props/lamp.prefab.json" -> "lamp".
[[nodiscard]] std::string TileLabel(const world::PrefabPath& Prefab) {
    std::string_view Name = Prefab.GetPath();
    if (const usize Slash = Name.rfind('/'); Slash != std::string_view::npos) {
        Name.remove_prefix(Slash + 1u);
    }
    if (Name.ends_with(world::PrefabFileSuffix)) {
        Name.remove_suffix(world::PrefabFileSuffix.size());
    }
    return std::string(Name);
}

// "lamp-<path hash>-": every thumbnail of one prefab file starts with this, whatever its content.
[[nodiscard]] std::string ThumbnailPrefix(const world::PrefabPath& Prefab) {
    return std::format("{}-{:08x}-", TileLabel(Prefab), core::HashString64(Prefab.GetPath()) & 0xFFFFFFFFULL);
}

// Deletes older thumbnails of the same prefab file (other content hashes) next to KeepPath.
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

ContentBrowserPanel::ContentBrowserPanel(
    runtime::Runtime& InRuntime,
    rhi::SamplerHandle InThumbnailSampler,
    std::string RendererPath
)
    : RuntimePtr(&InRuntime)
    , ThumbnailSampler(InThumbnailSampler)
    , ThumbnailRendererPath(RendererPath.empty() ? platform::GetCurrentExecutablePath() : std::move(RendererPath))
    , Dispatcher(std::make_unique<agent::AgentDispatcher>(InRuntime)) {}

ContentBrowserPanel::~ContentBrowserPanel() {
    RenderProcess.reset();
    for (auto& [Path, Entry] : Thumbnails) {
        ReleaseThumbnail(Entry);
    }
}

void ContentBrowserPanel::Refresh() {
    Prefabs = world::ListPrefabPaths(RuntimePtr->GetVfs());
    if (!ShowEngineContent) {
        std::erase_if(Prefabs, [](const world::PrefabPath& Prefab) {
            return Prefab.GetPath().starts_with("engine://");
        });
    }
    Listed = true;

    // Each prefab's thumbnail file is named by its content hash; a changed prefab gets a new file and a new render.
    std::map<std::string, Thumbnail, std::less<>> Previous = std::move(Thumbnails);
    Thumbnails.clear();
    world::World& WorldRef = RuntimePtr->GetWorld();
    for (const world::PrefabPath& Prefab : Prefabs) {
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
                RemoveOlderThumbnails(Entry.ImagePath, ThumbnailPrefix(world::PrefabPath(RenderingPrefab)));
                Entry.State = ThumbnailState::Waiting;
            } else {
                Entry.State = ThumbnailState::Failed;
                PLANA_LOG_WARN(
                    DevTools,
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
        StartThumbnailRender(world::PrefabPath(Path), Entry);
        return;
    }
}

void ContentBrowserPanel::StartThumbnailRender(const world::PrefabPath& Prefab, Thumbnail& Entry) {
    const std::filesystem::path ImagePath(Entry.ImagePath);
    std::error_code DirectoryError;
    std::filesystem::create_directories(ImagePath.parent_path(), DirectoryError);

    // The render process writes into its own 'captures' mount, pointed at the thumbnail folder.
    const core::Json Request{
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "prefab_thumbnail"},
        {"params", {{"prefab", Prefab.GetPath()}, {"output_path", "captures/" + ImagePath.filename().string()}}},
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
    // The render process sees the same content as this one.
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
        PLANA_LOG_WARN(
            DevTools,
            "Cannot start the thumbnail render for '{}': {}",
            Prefab.GetPath(),
            Started.error().Message
        );
        RenderProcess.reset();
        Entry.State = ThumbnailState::Failed;
        return;
    }
    RenderProcess->CloseInput();
    Entry.State = ThumbnailState::Rendering;
    RenderingPrefab = Prefab.GetPath();
}

bool ContentBrowserPanel::UploadThumbnail(Thumbnail& Entry) {
    render::Renderer* const TargetRenderer = RuntimePtr->GetRenderer();
    render::ImageRgba8 Image{};
    if (TargetRenderer == nullptr || !ThumbnailSampler.IsValid() || !render::LoadPng(Entry.ImagePath, Image) ||
        !Image.IsValid()) {
        return false;
    }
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
    render::Renderer* const TargetRenderer = RuntimePtr->GetRenderer();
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

void ContentBrowserPanel::Draw(bool* Open) {
    ShowingContents = false;
    if (FrontRequested) {
        *Open = true;
    }
    if (!*Open) {
        return;
    }
    if (!Listed) {
        Refresh();
    }
    UpdateThumbnails();
    if (FrontRequested) {
        FrontRequested = false;
        ImGui::SetNextWindowFocus();
    }
    ShowingContents = ImGui::Begin("Content Browser", Open);
    if (ShowingContents) {
        if (ImGui::Button("Refresh")) {
            Refresh();
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Show engine content", &ShowEngineContent)) {
            Refresh();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Drag a prefab onto the 3D Viewport to spawn it there.");
        if (Prefabs.empty()) {
            ImGui::TextDisabled(
                ShowEngineContent ? "No prefabs in engine://prefabs or game://prefabs."
                                  : "No prefabs in game://prefabs; tick \"Show engine content\" for the engine's."
            );
        }

        const f32 Spacing = ImGui::GetStyle().ItemSpacing.x;
        const f32 AvailableWidth = ImGui::GetContentRegionAvail().x;
        const i32 Columns = std::max(1, static_cast<i32>((AvailableWidth + Spacing) / (TileSize + Spacing)));
        for (usize Index = 0; Index < Prefabs.size(); ++Index) {
            const world::PrefabPath& Prefab = Prefabs[Index];
            if (Index % static_cast<usize>(Columns) != 0u) {
                ImGui::SameLine();
            }
            ImGui::PushID(Prefab.GetPath().c_str());
            const std::string Label = TileLabel(Prefab);
            const auto Found = Thumbnails.find(Prefab.GetPath());
            const Thumbnail* const Entry = Found != Thumbnails.end() ? &Found->second : nullptr;
            ImGui::BeginGroup();
            if (Entry != nullptr && Entry->State == ThumbnailState::Ready) {
                (void)ImGui::ImageButton(
                    "tile",
                    EncodeBindlessTextureId(Entry->BindlessIndex),
                    ImVec2{TileSize, TileSize - TileLabelHeight}
                );
            } else {
                const bool Rendering = Entry != nullptr && Entry->State == ThumbnailState::Rendering;
                (void)ImGui::Button(Rendering ? "..." : "?", ImVec2{TileSize, TileSize - TileLabelHeight});
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", Prefab.GetPath().c_str());
            }
            if (ImGui::BeginDragDropSource()) {
                (void)ImGui::SetDragDropPayload(PrefabPayloadType, Prefab.GetPath().data(), Prefab.GetPath().size());
                ImGui::TextUnformatted(Label.c_str());
                ImGui::EndDragDropSource();
            }
            ImGui::TextUnformatted(Label.c_str());
            ImGui::EndGroup();
            ImGui::PopID();
        }
        if (!StatusLine.empty()) {
            ImGui::TextWrapped("%s", StatusLine.c_str());
        }
    }
    ImGui::End();
}

void ContentBrowserPanel::BringToFront() noexcept {
    FrontRequested = true;
}

bool ContentBrowserPanel::IsShowingContents() const noexcept {
    return ShowingContents;
}

usize ContentBrowserPanel::CountShownThumbnails() const noexcept {
    return static_cast<usize>(std::ranges::count_if(Thumbnails, [](const auto& Item) {
        return Item.second.State == ThumbnailState::Ready;
    }));
}

void ContentBrowserPanel::AcceptViewportDrop(f32 ImageMinX, f32 ImageMinY, f32 ImageWidth, f32 ImageHeight) {
    if (!ImGui::BeginDragDropTarget()) {
        return;
    }
    if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(PrefabPayloadType);
        Payload != nullptr && ImageWidth > 0.0f && ImageHeight > 0.0f) {
        const std::string Path(static_cast<const char*>(Payload->Data), static_cast<usize>(Payload->DataSize));
        const ImVec2 Mouse = ImGui::GetMousePos();
        const f32 NdcX = (((Mouse.x - ImageMinX) / ImageWidth) * 2.0f) - 1.0f;
        const f32 NdcY = 1.0f - (((Mouse.y - ImageMinY) / ImageHeight) * 2.0f);
        SpawnAtViewportPoint(world::PrefabPath(Path), NdcX, NdcY);
    }
    ImGui::EndDragDropTarget();
}

void ContentBrowserPanel::SpawnAtViewportPoint(const world::PrefabPath& Prefab, f32 NdcX, f32 NdcY) {
    const render::Renderer* const TargetRenderer = RuntimePtr->GetRenderer();
    if (TargetRenderer == nullptr) {
        return;
    }
    const render::CameraData& Camera = TargetRenderer->GetRenderCamera();
    const core::Vec3 Direction = Camera.ComputeViewRayDirection(NdcX, NdcY);
    const physics::RaycastHit Hit = RuntimePtr->GetPhysicsWorld().RaycastClosest(
        physics::RaycastQuery{.Origin = Camera.WorldOrigin, .Direction = Direction, .MaxDistance = DropRayLengthM}
    );
    const f64 Distance = Hit.Hit ? Hit.Distance : MissDistanceM;
    const core::WorldPosition64 Point{
        Camera.WorldOrigin.X + (static_cast<f64>(Direction.x) * Distance),
        Camera.WorldOrigin.Y + (static_cast<f64>(Direction.y) * Distance),
        Camera.WorldOrigin.Z + (static_cast<f64>(Direction.z) * Distance),
    };

    const core::Json Response = Dispatcher->ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "prefab_spawn"},
        {"params", {{"prefab", Prefab.GetPath()}, {"position", {Point.X, Point.Y, Point.Z}}}},
    });
    if (const core::Json* const Error = Response.Find("error"); Error != nullptr) {
        StatusLine = std::format("Spawn failed: {}", Error->StringOr("message", "unknown error"));
        return;
    }
    StatusLine = std::format("Spawned {} at ({:.2f}, {:.2f}, {:.2f})", TileLabel(Prefab), Point.X, Point.Y, Point.Z);
}

}  // namespace plana::devtools
