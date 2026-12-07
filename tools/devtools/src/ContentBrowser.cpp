#include "ContentBrowser.h"

#include <imgui.h>

#include <algorithm>
#include <format>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

#include "plana/agent/AgentDispatcher.h"
#include "plana/core/JsonRead.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"

namespace plana::devtools {

namespace {

constexpr const char* PrefabPayloadType = "PLANA_PREFAB";
constexpr f32 TileSize = 96.0f;
// Where a drop that hits nothing places the prefab, along the view ray.
constexpr f64 MissDistanceM = 10.0;
constexpr f64 DropRayLengthM = 500.0;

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

}  // namespace

ContentBrowserPanel::ContentBrowserPanel(runtime::Runtime& InRuntime)
    : RuntimePtr(&InRuntime)
    , Dispatcher(std::make_unique<agent::AgentDispatcher>(InRuntime)) {}

ContentBrowserPanel::~ContentBrowserPanel() = default;

void ContentBrowserPanel::Refresh() {
    Prefabs = world::ListPrefabPaths(RuntimePtr->GetVfs());
    Listed = true;
}

void ContentBrowserPanel::Draw(bool* Open) {
    if (!*Open) {
        return;
    }
    if (ImGui::Begin("Content Browser", Open)) {
        if (!Listed) {
            Refresh();
        }
        if (ImGui::Button("Refresh")) {
            Refresh();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Drag a prefab onto the 3D Viewport to spawn it there.");
        if (Prefabs.empty()) {
            ImGui::TextDisabled("No prefabs in engine://prefabs or game://prefabs.");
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
            (void)ImGui::Button(TileLabel(Prefab).c_str(), ImVec2{TileSize, TileSize});
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", Prefab.GetPath().c_str());
            }
            if (ImGui::BeginDragDropSource()) {
                (void)ImGui::SetDragDropPayload(PrefabPayloadType, Prefab.GetPath().data(), Prefab.GetPath().size());
                ImGui::TextUnformatted(TileLabel(Prefab).c_str());
                ImGui::EndDragDropSource();
            }
            ImGui::PopID();
        }
        if (!StatusLine.empty()) {
            ImGui::TextWrapped("%s", StatusLine.c_str());
        }
    }
    ImGui::End();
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
    const physics::RaycastHit Hit = RuntimePtr->GetPhysics().RaycastClosest(
        physics::RaycastQuery{.Origin = Camera.WorldOrigin, .Direction = Direction, .MaxDistance = DropRayLengthM}
    );
    const f64 Distance = Hit.Hit ? Hit.Distance : MissDistanceM;
    const core::WorldPosition64 Point{
        Camera.WorldOrigin.X + (static_cast<f64>(Direction.x) * Distance),
        Camera.WorldOrigin.Y + (static_cast<f64>(Direction.y) * Distance),
        Camera.WorldOrigin.Z + (static_cast<f64>(Direction.z) * Distance),
    };

    const nlohmann::json Response = Dispatcher->ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "prefab_spawn"},
        {"params", {{"prefab", Prefab.GetPath()}, {"position", {Point.X, Point.Y, Point.Z}}}},
    });
    if (const nlohmann::json* const Error = core::JsonFind(Response, "error"); Error != nullptr) {
        StatusLine = std::format("Spawn failed: {}", core::JsonStringOr(*Error, "message", "unknown error"));
        return;
    }
    StatusLine = std::format("Spawned {} at ({:.2f}, {:.2f}, {:.2f})", TileLabel(Prefab), Point.X, Point.Y, Point.Z);
}

}  // namespace plana::devtools
