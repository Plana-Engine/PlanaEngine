#include "plana/editor/EditorApp.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <iostream>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <vector>

#include "plana/agent/AgentIpcServer.h"
#include "plana/anim/AnimComponents.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/render/OverlayTypes.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/world/Components.h"

namespace plana::editor {

namespace {

constexpr ImTextureID EncodeBindlessTexId(u32 BindlessIndex) noexcept {
    if (BindlessIndex == rhi::Device::InvalidBindlessIndex) {
        return ImTextureID_Invalid;
    }
    return static_cast<ImTextureID>(BindlessIndex) + 1ULL;
}

constexpr u32 DecodeBindlessTexId(ImTextureID TexId) noexcept {
    if (TexId == ImTextureID_Invalid || TexId == 0ULL) {
        return rhi::Device::InvalidBindlessIndex;
    }
    return static_cast<u32>(TexId - 1ULL);
}

struct ManagedImGuiTexture {
    rhi::TextureHandle GpuTexture{};
    u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
};

bool DrawReflectedStructFields(const core::TypeDescriptor& TypeDesc, void* RawInstance) {
    bool AnyEdited = false;

    for (const core::FieldDescriptor& Field : TypeDesc.Fields) {
        if (!core::HasFieldFlag(Field.Flags, core::FieldFlags::Inspectable)) {
            continue;
        }

        ImGui::PushID(Field.JsonKey.c_str());
        const nlohmann::json CurrentVal = Field.ReadJson(RawInstance);
        std::string WriteErr;

        switch (Field.Kind) {
            case core::FieldKind::Bool: {
                bool Val = CurrentVal.is_boolean() ? CurrentVal.get<bool>() : false;
                if (ImGui::Checkbox(Field.CppName.c_str(), &Val)) {
                    AnyEdited |= Field.WriteJson(RawInstance, Val, WriteErr);
                }
                break;
            }
            case core::FieldKind::Int32:
            case core::FieldKind::Int64: {
                i64 Val = CurrentVal.is_number_integer() ? CurrentVal.get<i64>() : 0;
                int IntVal = static_cast<int>(Val);
                if (ImGui::DragInt(Field.CppName.c_str(), &IntVal, 1.0f)) {
                    AnyEdited |= Field.WriteJson(RawInstance, static_cast<i64>(IntVal), WriteErr);
                }
                break;
            }
            case core::FieldKind::UInt32:
            case core::FieldKind::UInt64: {
                u64 Val = CurrentVal.is_number_unsigned() ? CurrentVal.get<u64>() : 0ULL;
                if (ImGui::InputScalar(Field.CppName.c_str(), ImGuiDataType_U64, &Val)) {
                    AnyEdited |= Field.WriteJson(RawInstance, Val, WriteErr);
                }
                break;
            }
            case core::FieldKind::Float32: {
                f32 Val = CurrentVal.is_number() ? CurrentVal.get<f32>() : 0.0f;
                if (ImGui::DragFloat(Field.CppName.c_str(), &Val, 0.02f, 0.0f, 0.0f, "%.4f")) {
                    AnyEdited |= Field.WriteJson(RawInstance, Val, WriteErr);
                }
                break;
            }
            case core::FieldKind::Float64: {
                f64 Val = CurrentVal.is_number() ? CurrentVal.get<f64>() : 0.0;
                if (ImGui::InputDouble(Field.CppName.c_str(), &Val, 0.05, 0.5, "%.4f")) {
                    AnyEdited |= Field.WriteJson(RawInstance, Val, WriteErr);
                }
                break;
            }
            case core::FieldKind::String:
            case core::FieldKind::Uuid: {
                std::string Text = CurrentVal.is_string() ? CurrentVal.get<std::string>() : "";
                std::array<char, 256> Buffer{};
                const usize CopyLen = std::min(Text.size(), Buffer.size() - 1u);
                std::memcpy(Buffer.data(), Text.data(), CopyLen);
                if (ImGui::InputText(
                        Field.CppName.c_str(),
                        Buffer.data(),
                        Buffer.size(),
                        ImGuiInputTextFlags_EnterReturnsTrue
                    )) {
                    AnyEdited |= Field.WriteJson(RawInstance, std::string(Buffer.data()), WriteErr);
                }
                break;
            }
            case core::FieldKind::Vec2: {
                std::array<f32, 2> Vec = {0.0f, 0.0f};
                if (CurrentVal.is_array() && CurrentVal.size() == 2) {
                    Vec[0] = CurrentVal[0].get<f32>();
                    Vec[1] = CurrentVal[1].get<f32>();
                }
                if (ImGui::DragFloat2(Field.CppName.c_str(), Vec.data(), 0.05f)) {
                    AnyEdited |= Field.WriteJson(RawInstance, nlohmann::json{Vec[0], Vec[1]}, WriteErr);
                }
                break;
            }
            case core::FieldKind::Vec3: {
                std::array<f32, 3> Vec = {0.0f, 0.0f, 0.0f};
                if (CurrentVal.is_array() && CurrentVal.size() == 3) {
                    Vec[0] = CurrentVal[0].get<f32>();
                    Vec[1] = CurrentVal[1].get<f32>();
                    Vec[2] = CurrentVal[2].get<f32>();
                }
                const bool IsColorField = Field.JsonKey.find("color") != std::string::npos ||
                    Field.CppName.find("Color") != std::string::npos;
                const bool Changed = IsColorField ? ImGui::ColorEdit3(Field.CppName.c_str(), Vec.data())
                                                  : ImGui::DragFloat3(Field.CppName.c_str(), Vec.data(), 0.05f);
                if (Changed) {
                    AnyEdited |= Field.WriteJson(RawInstance, nlohmann::json{Vec[0], Vec[1], Vec[2]}, WriteErr);
                }
                break;
            }
            case core::FieldKind::Vec4: {
                std::array<f32, 4> Vec = {1.0f, 1.0f, 1.0f, 1.0f};
                if (CurrentVal.is_array() && CurrentVal.size() == 4) {
                    for (usize Idx = 0; Idx < 4; ++Idx) {
                        Vec[Idx] = CurrentVal[Idx].get<f32>();
                    }
                }
                const bool IsColorField = Field.JsonKey.find("color") != std::string::npos ||
                    Field.CppName.find("Color") != std::string::npos;
                const bool Changed = IsColorField ? ImGui::ColorEdit4(Field.CppName.c_str(), Vec.data())
                                                  : ImGui::DragFloat4(Field.CppName.c_str(), Vec.data(), 0.05f);
                if (Changed) {
                    AnyEdited |= Field.WriteJson(RawInstance, nlohmann::json{Vec[0], Vec[1], Vec[2], Vec[3]}, WriteErr);
                }
                break;
            }
            case core::FieldKind::Quat: {
                core::Quat Rot{1.0f, 0.0f, 0.0f, 0.0f};
                if (CurrentVal.is_array() && CurrentVal.size() == 4) {
                    Rot.w = CurrentVal[0].get<f32>();
                    Rot.x = CurrentVal[1].get<f32>();
                    Rot.y = CurrentVal[2].get<f32>();
                    Rot.z = CurrentVal[3].get<f32>();
                }
                core::Vec3 EulerDeg = glm::degrees(glm::eulerAngles(glm::normalize(Rot)));
                std::array<f32, 3> RawEuler = {EulerDeg.x, EulerDeg.y, EulerDeg.z};
                const std::string Label = Field.CppName + " (Deg)";
                if (ImGui::DragFloat3(Label.c_str(), RawEuler.data(), 0.5f)) {
                    const core::Quat Updated =
                        glm::quat(glm::radians(core::Vec3{RawEuler[0], RawEuler[1], RawEuler[2]}));
                    AnyEdited |= Field.WriteJson(
                        RawInstance,
                        nlohmann::json{Updated.w, Updated.x, Updated.y, Updated.z},
                        WriteErr
                    );
                }
                break;
            }
            case core::FieldKind::WorldPos64: {
                std::array<f64, 3> Coords = {0.0, 0.0, 0.0};
                if (CurrentVal.is_array() && CurrentVal.size() == 3) {
                    Coords[0] = CurrentVal[0].get<f64>();
                    Coords[1] = CurrentVal[1].get<f64>();
                    Coords[2] = CurrentVal[2].get<f64>();
                }
                if (ImGui::InputScalarN(
                        Field.CppName.c_str(),
                        ImGuiDataType_Double,
                        Coords.data(),
                        3,
                        nullptr,
                        nullptr,
                        "%.3f"
                    )) {
                    AnyEdited |=
                        Field.WriteJson(RawInstance, nlohmann::json{Coords[0], Coords[1], Coords[2]}, WriteErr);
                }
                break;
            }
            case core::FieldKind::Enum: {
                std::string CurrentName = CurrentVal.is_string() ? CurrentVal.get<std::string>() : "";
                if (ImGui::BeginCombo(Field.CppName.c_str(), CurrentName.c_str())) {
                    for (const core::EnumEntry& Opt : Field.EnumOptions) {
                        const bool Selected = (Opt.Name == CurrentName);
                        if (ImGui::Selectable(Opt.Name.c_str(), Selected)) {
                            AnyEdited |= Field.WriteJson(RawInstance, Opt.Name, WriteErr);
                        }
                        if (Selected) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
                break;
            }
        }

        if (!Field.Description.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
            ImGui::SetTooltip("%s", Field.Description.c_str());
        }
        ImGui::PopID();
    }

    return AnyEdited;
}

void ApplyEditorTheme(ImGuiStyle& Style) {
    ImGui::StyleColorsDark(&Style);
    Style.WindowRounding = 5.0f;
    Style.FrameRounding = 3.0f;
    Style.GrabRounding = 3.0f;
    Style.TabRounding = 4.0f;
    Style.WindowBorderSize = 1.0f;
    Style.FrameBorderSize = 0.0f;

    ImVec4* Colors = Style.Colors;
    Colors[ImGuiCol_WindowBg] = ImVec4{0.11f, 0.12f, 0.15f, 0.98f};
    Colors[ImGuiCol_Header] = ImVec4{0.20f, 0.30f, 0.46f, 0.70f};
    Colors[ImGuiCol_HeaderHovered] = ImVec4{0.25f, 0.38f, 0.58f, 0.85f};
    Colors[ImGuiCol_HeaderActive] = ImVec4{0.28f, 0.44f, 0.68f, 1.00f};
    Colors[ImGuiCol_FrameBg] = ImVec4{0.16f, 0.18f, 0.22f, 1.00f};
    Colors[ImGuiCol_FrameBgHovered] = ImVec4{0.21f, 0.25f, 0.32f, 1.00f};
    Colors[ImGuiCol_Button] = ImVec4{0.20f, 0.32f, 0.50f, 0.85f};
    Colors[ImGuiCol_ButtonHovered] = ImVec4{0.26f, 0.41f, 0.64f, 1.00f};
    Colors[ImGuiCol_TitleBgActive] = ImVec4{0.14f, 0.20f, 0.30f, 1.00f};
    Colors[ImGuiCol_TabActive] = ImVec4{0.22f, 0.35f, 0.54f, 1.00f};
}

}  // namespace

struct EditorSession::ImplState {
    runtime::Runtime* RuntimePtr = nullptr;
    EditorConfig Config{};
    ImGuiContext* Context = nullptr;
    bool Sdl3BackendInitialized = false;
    bool Initialized = false;
    bool DockLayoutBuilt = false;
    u64 InputCallbackId = 0;
    u64 RenderSyncCallbackId = 0;

    rhi::SamplerHandle UiLinearSampler{};
    std::unordered_map<int, ManagedImGuiTexture> ManagedTextures;

    world::EntityId SelectedEntity{};
    bool InitialSelectionDone = false;
    std::array<char, 256> ScenePathBuffer{};
    std::string StatusBanner = "Ready";
    u64 BuiltFrames = 0;

    void SetScenePathText(std::string_view PathText) noexcept {
        ScenePathBuffer.fill('\0');
        const usize CopyLen = std::min(PathText.size(), ScenePathBuffer.size() - 1u);
        if (CopyLen > 0) {
            std::memcpy(ScenePathBuffer.data(), PathText.data(), CopyLen);
        }
    }

    void DestroyManagedTexture(ManagedImGuiTexture& Entry) {
        if (RuntimePtr == nullptr || RuntimePtr->GetRenderer() == nullptr) {
            return;
        }
        rhi::Device& Dev = RuntimePtr->GetRenderer()->GetDevice();
        if (Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
            Dev.UnregisterBindlessTexture(Entry.BindlessIndex);
            Entry.BindlessIndex = rhi::Device::InvalidBindlessIndex;
        }
        if (Entry.GpuTexture.IsValid()) {
            Dev.DestroyTexture(Entry.GpuTexture);
            Entry.GpuTexture = {};
        }
    }

    void SyncImGuiTextures(const ImDrawData* DrawData) {
        if (DrawData == nullptr || DrawData->Textures == nullptr || RuntimePtr == nullptr ||
            RuntimePtr->GetRenderer() == nullptr) {
            return;
        }

        rhi::Device& Dev = RuntimePtr->GetRenderer()->GetDevice();
        for (ImTextureData* TexData : *DrawData->Textures) {
            if (TexData == nullptr || TexData->Status == ImTextureStatus_OK ||
                TexData->Status == ImTextureStatus_Destroyed) {
                continue;
            }

            ManagedImGuiTexture& Slot = ManagedTextures[TexData->UniqueID];
            if (TexData->Status == ImTextureStatus_WantDestroy) {
                DestroyManagedTexture(Slot);
                ManagedTextures.erase(TexData->UniqueID);
                TexData->SetTexID(ImTextureID_Invalid);
                TexData->SetStatus(ImTextureStatus_Destroyed);
                continue;
            }

            if (TexData->Status == ImTextureStatus_WantCreate || TexData->Status == ImTextureStatus_WantUpdates) {
                DestroyManagedTexture(Slot);
                TexData->SetTexID(ImTextureID_Invalid);

                const auto Width = static_cast<u32>(std::max(1, TexData->Width));
                const auto Height = static_cast<u32>(std::max(1, TexData->Height));
                std::vector<u8> RgbaBytes;
                const void* UploadPtr = TexData->GetPixels();
                auto UploadSize = static_cast<usize>(TexData->GetSizeInBytes());

                if (TexData->BytesPerPixel == 1) {
                    const auto* AlphaSrc = static_cast<const u8*>(TexData->GetPixels());
                    const usize Count = static_cast<usize>(Width) * Height;
                    RgbaBytes.resize(Count * 4u);
                    for (usize Idx = 0; Idx < Count; ++Idx) {
                        RgbaBytes[Idx * 4u + 0u] = 255u;
                        RgbaBytes[Idx * 4u + 1u] = 255u;
                        RgbaBytes[Idx * 4u + 2u] = 255u;
                        RgbaBytes[Idx * 4u + 3u] = AlphaSrc[Idx];
                    }
                    UploadPtr = RgbaBytes.data();
                    UploadSize = RgbaBytes.size();
                }

                Slot.GpuTexture = Dev.CreateTexture(
                    rhi::TextureDesc{
                        .Width = Width,
                        .Height = Height,
                        .PixelFormat = rhi::Format::RGBA8Unorm,
                        .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                        .DebugName = "ImGuiDynamicFontAtlas",
                    }
                );
                if (Slot.GpuTexture.IsValid() &&
                    Dev.UploadTextureData(Slot.GpuTexture, UploadPtr, UploadSize, rhi::ResourceState::ShaderRead)) {
                    Slot.BindlessIndex = Dev.RegisterBindlessTexture(Slot.GpuTexture, UiLinearSampler);
                    TexData->SetTexID(EncodeBindlessTexId(Slot.BindlessIndex));
                    TexData->SetStatus(ImTextureStatus_OK);
                }
            }
        }
    }

    render::OverlayDrawList BuildOverlayDrawList(const ImDrawData* DrawData) {
        render::OverlayDrawList Out{};
        if (DrawData == nullptr || DrawData->CmdListsCount <= 0) {
            return Out;
        }

        const f32 FbScaleX = DrawData->FramebufferScale.x;
        const f32 FbScaleY = DrawData->FramebufferScale.y;
        const i32 FbWidth = static_cast<i32>(DrawData->DisplaySize.x * FbScaleX);
        const i32 FbHeight = static_cast<i32>(DrawData->DisplaySize.y * FbScaleY);
        if (FbWidth <= 0 || FbHeight <= 0) {
            return Out;
        }

        Out.DisplayWidth = static_cast<u32>(std::max(1.0f, DrawData->DisplaySize.x));
        Out.DisplayHeight = static_cast<u32>(std::max(1.0f, DrawData->DisplaySize.y));
        Out.Vertices.reserve(static_cast<usize>(std::max(0, DrawData->TotalVtxCount)));
        Out.Indices.reserve(static_cast<usize>(std::max(0, DrawData->TotalIdxCount)));

        const ImVec2 ClipOff = DrawData->DisplayPos;
        const ImVec2 ClipScale = DrawData->FramebufferScale;

        for (int ListIdx = 0; ListIdx < DrawData->CmdListsCount; ++ListIdx) {
            const ImDrawList* CmdList = DrawData->CmdLists[ListIdx];
            const auto GlobalVtxBase = static_cast<i32>(Out.Vertices.size());
            const auto GlobalIdxBase = static_cast<u32>(Out.Indices.size());

            for (int VIdx = 0; VIdx < CmdList->VtxBuffer.Size; ++VIdx) {
                const ImDrawVert& Src = CmdList->VtxBuffer[VIdx];
                Out.Vertices.push_back(
                    render::OverlayVertex{
                        .Position = core::Vec2{Src.pos.x - ClipOff.x, Src.pos.y - ClipOff.y},
                        .Uv = core::Vec2{Src.uv.x, Src.uv.y},
                        .ColorRgba8 = Src.col,
                    }
                );
            }

            for (int IIdx = 0; IIdx < CmdList->IdxBuffer.Size; ++IIdx) {
                Out.Indices.push_back(static_cast<u32>(CmdList->IdxBuffer[IIdx]));
            }

            for (int CIdx = 0; CIdx < CmdList->CmdBuffer.Size; ++CIdx) {
                const ImDrawCmd& SrcCmd = CmdList->CmdBuffer[CIdx];
                if (SrcCmd.UserCallback != nullptr) {
                    continue;
                }

                const ImVec2 ClipMin{
                    (SrcCmd.ClipRect.x - ClipOff.x) * ClipScale.x,
                    (SrcCmd.ClipRect.y - ClipOff.y) * ClipScale.y
                };
                const ImVec2 ClipMax{
                    (SrcCmd.ClipRect.z - ClipOff.x) * ClipScale.x,
                    (SrcCmd.ClipRect.w - ClipOff.y) * ClipScale.y
                };

                const i32 ScissorX = std::max(0, static_cast<i32>(std::floor(ClipMin.x)));
                const i32 ScissorY = std::max(0, static_cast<i32>(std::floor(ClipMin.y)));
                const i32 ScissorRight = std::min(FbWidth, static_cast<i32>(std::ceil(ClipMax.x)));
                const i32 ScissorBottom = std::min(FbHeight, static_cast<i32>(std::ceil(ClipMax.y)));

                if (ScissorRight <= ScissorX || ScissorBottom <= ScissorY) {
                    continue;
                }

                Out.Commands.push_back(
                    render::OverlayDrawCmd{
                        .FirstIndex = GlobalIdxBase + SrcCmd.IdxOffset,
                        .IndexCount = SrcCmd.ElemCount,
                        .VertexOffset = GlobalVtxBase + static_cast<i32>(SrcCmd.VtxOffset),
                        .ScissorX = ScissorX,
                        .ScissorY = ScissorY,
                        .ScissorWidth = static_cast<u32>(ScissorRight - ScissorX),
                        .ScissorHeight = static_cast<u32>(ScissorBottom - ScissorY),
                        .BindlessTextureIndex = DecodeBindlessTexId(SrcCmd.GetTexID()),
                    }
                );
            }
        }

        return Out;
    }

    void DrawMainMenuBar() {
        if (!ImGui::BeginMainMenuBar()) {
            return;
        }

        if (ImGui::BeginMenu("Scene")) {
            ImGui::InputText("Path", ScenePathBuffer.data(), ScenePathBuffer.size());
            if (ImGui::MenuItem("Load Scene")) {
                std::string Err;
                if (RuntimePtr->LoadScene(ScenePathBuffer.data(), Err)) {
                    SelectedEntity = {};
                    InitialSelectionDone = false;
                    StatusBanner = std::format("Loaded '{}'", ScenePathBuffer.data());
                } else {
                    StatusBanner = std::format("Load failed: {}", Err);
                }
            }
            if (ImGui::MenuItem("Save Scene")) {
                std::string Err;
                if (RuntimePtr->SaveScene(ScenePathBuffer.data(), Err)) {
                    StatusBanner = std::format("Saved '{}'", ScenePathBuffer.data());
                } else {
                    StatusBanner = std::format("Save failed: {}", Err);
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Open Default Sandbox")) {
                std::string Err;
                if (RuntimePtr->LoadScene("scenes/default_sandbox.scene.json", Err)) {
                    SetScenePathText("scenes/default_sandbox.scene.json");
                    StatusBanner = "Loaded 'scenes/default_sandbox.scene.json'";
                } else {
                    StatusBanner = std::format("Load failed: {}", Err);
                }
                SelectedEntity = {};
                InitialSelectionDone = false;
            }
            if (ImGui::MenuItem("Open M3 PBR Showcase")) {
                std::string Err;
                if (RuntimePtr->LoadScene("scenes/m3_pbr_showcase.scene.json", Err)) {
                    SetScenePathText("scenes/m3_pbr_showcase.scene.json");
                    StatusBanner = "Loaded 'scenes/m3_pbr_showcase.scene.json'";
                } else {
                    StatusBanner = std::format("Load failed: {}", Err);
                }
                SelectedEntity = {};
                InitialSelectionDone = false;
            }
            if (ImGui::MenuItem("Open M4 Vehicle Sandbox")) {
                std::string Err;
                if (RuntimePtr->LoadScene("scenes/m4_vehicle_sandbox.scene.json", Err)) {
                    SetScenePathText("scenes/m4_vehicle_sandbox.scene.json");
                    StatusBanner = "Loaded 'scenes/m4_vehicle_sandbox.scene.json'";
                } else {
                    StatusBanner = std::format("Load failed: {}", Err);
                }
                SelectedEntity = {};
                InitialSelectionDone = false;
            }
            if (ImGui::MenuItem("New Empty Scene")) {
                RuntimePtr->ClearWorldScene("empty");
                SetScenePathText("scenes/untitled.scene.json");
                StatusBanner = "Created new empty scene";
                SelectedEntity = {};
                InitialSelectionDone = false;
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Simulation")) {
            const bool Paused = RuntimePtr->IsSimulationPaused();
            if (ImGui::MenuItem(Paused ? "Resume" : "Pause")) {
                RuntimePtr->SetSimulationPaused(!Paused);
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Panels")) {
            ImGui::MenuItem("Scene Hierarchy", nullptr, &Config.ShowSceneHierarchy);
            ImGui::MenuItem("Inspector", nullptr, &Config.ShowInspector);
            ImGui::MenuItem("Live Tuning & PostFX", nullptr, &Config.ShowLiveTuning);
            ImGui::MenuItem("Diagnostics & RenderGraph", nullptr, &Config.ShowDiagnostics);
            ImGui::EndMenu();
        }

        ImGui::Separator();
        ImGui::TextDisabled(
            "%s | Tick %llu",
            StatusBanner.c_str(),
            static_cast<unsigned long long>(RuntimePtr->GetStats().SimTicksExecuted)
        );
        ImGui::EndMainMenuBar();
    }

    void SetupInitialDockLayout(ImGuiID DockspaceId, ImVec2 WorkSize) {
        ImGui::DockBuilderRemoveNode(DockspaceId);
        ImGui::DockBuilderAddNode(DockspaceId, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(DockspaceId, WorkSize);

        ImGuiID MainId = DockspaceId;
        ImGuiID LeftId = ImGui::DockBuilderSplitNode(MainId, ImGuiDir_Left, 0.19f, nullptr, &MainId);
        ImGuiID RightId = ImGui::DockBuilderSplitNode(MainId, ImGuiDir_Right, 0.27f, nullptr, &MainId);
        ImGuiID BottomId = ImGui::DockBuilderSplitNode(MainId, ImGuiDir_Down, 0.26f, nullptr, &MainId);
        ImGuiID RightBottomId = ImGui::DockBuilderSplitNode(RightId, ImGuiDir_Down, 0.46f, nullptr, &RightId);

        ImGui::DockBuilderDockWindow("Scene Hierarchy", LeftId);
        ImGui::DockBuilderDockWindow("3D Viewport", MainId);
        ImGui::DockBuilderDockWindow("Inspector", RightId);
        ImGui::DockBuilderDockWindow("Live Tuning & PostFX", RightBottomId);
        ImGui::DockBuilderDockWindow("Diagnostics & RenderGraph", BottomId);
        ImGui::DockBuilderFinish(DockspaceId);
    }

    void DrawViewportWindow() {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f, 0.0f});
        const bool Open = ImGui::Begin("3D Viewport");
        ImGui::PopStyleVar();

        if (Open && RuntimePtr->GetRenderer() != nullptr) {
            render::Renderer& Ren = *RuntimePtr->GetRenderer();
            const ImVec2 Avail = ImGui::GetContentRegionAvail();
            const u32 PanelW = static_cast<u32>(std::max(64.0f, Avail.x));
            const u32 PanelH = static_cast<u32>(std::max(64.0f, Avail.y));
            Ren.SetViewportSize(PanelW, PanelH);

            const u32 ViewBindless = Ren.GetViewportBindlessTextureIndex();
            if (ViewBindless != rhi::Device::InvalidBindlessIndex) {
                ImGui::Image(
                    EncodeBindlessTexId(ViewBindless),
                    ImVec2{static_cast<f32>(PanelW), static_cast<f32>(PanelH)}
                );
            }

            const ImGuiIO& Io = ImGui::GetIO();
            const bool KeyboardCapturedByWidget = Io.WantTextInput || Io.WantCaptureKeyboard;
            const bool Hovered = ImGui::IsItemHovered();
            const bool RightDown = ImGui::IsMouseDown(ImGuiMouseButton_Right);
            RuntimePtr->SetFreeCameraEnabled(
                !KeyboardCapturedByWidget && (Hovered || (ImGui::IsWindowFocused() && RightDown))
            );
        } else {
            RuntimePtr->SetFreeCameraEnabled(false);
        }

        ImGui::End();
    }

    void DrawHierarchyWindow() {
        if (!Config.ShowSceneHierarchy) {
            return;
        }
        if (ImGui::Begin("Scene Hierarchy", &Config.ShowSceneHierarchy)) {
            world::World& WorldRef = RuntimePtr->GetWorld();
            if (ImGui::Button("+ Spawn")) {
                RuntimePtr->SetSceneMode(render::DemoSceneKind::WorldScene);
                const world::EntityId NewEnt = WorldRef.CreateEntity("NewEntity");
                WorldRef.AddOrReplace<world::TransformComponent>(NewEnt);
                WorldRef.AddOrReplace<world::ProceduralMeshComponent>(NewEnt);
                SelectedEntity = NewEnt;
                InitialSelectionDone = true;
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!WorldRef.IsAlive(SelectedEntity));
            if (ImGui::Button("Deselect")) {
                SelectedEntity = {};
                InitialSelectionDone = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Delete")) {
                (void)WorldRef.DestroyEntity(SelectedEntity);
                SelectedEntity = {};
                InitialSelectionDone = true;
            }
            ImGui::EndDisabled();

            ImGui::Separator();
            const std::vector<world::EntityId> Entities = WorldRef.GetAliveEntitiesSorted();
            if (!InitialSelectionDone && !WorldRef.IsAlive(SelectedEntity) && !Entities.empty()) {
                SelectedEntity = Entities.front();
                InitialSelectionDone = true;
            }

            for (const world::EntityId Ent : Entities) {
                const auto* NameComp = WorldRef.TryGet<world::NameComponent>(Ent);
                const std::string Display = (NameComp != nullptr && !NameComp->Name.empty())
                    ? std::format("{} [{}]", NameComp->Name, Ent.Index)
                    : std::format("Entity #{}", Ent.Index);
                const bool IsSel = (Ent == SelectedEntity);
                if (ImGui::Selectable(Display.c_str(), IsSel)) {
                    SelectedEntity = IsSel ? world::EntityId{} : Ent;
                    InitialSelectionDone = true;
                }
            }
        }
        ImGui::End();
    }

    void DrawInspectorWindow() {
        if (!Config.ShowInspector) {
            return;
        }
        if (ImGui::Begin("Inspector", &Config.ShowInspector)) {
            world::World& WorldRef = RuntimePtr->GetWorld();
            if (!WorldRef.IsAlive(SelectedEntity)) {
                ImGui::TextDisabled("Select an entity in Scene Hierarchy.");
                ImGui::End();
                return;
            }

            const core::Uuid EntUuid = WorldRef.GetUuid(SelectedEntity);
            ImGui::Text("Entity #%u (gen %u)", SelectedEntity.Index, SelectedEntity.Generation);
            ImGui::TextDisabled("UUID: %s", EntUuid.ToString().c_str());
            ImGui::Separator();

            const std::vector<const core::TypeDescriptor*> Registered = WorldRef.GetRegisteredComponents();

            if (ImGui::BeginCombo("+ Add Component", "Choose component...")) {
                for (const core::TypeDescriptor* CompDesc : Registered) {
                    world::IComponentPool* Pool = WorldRef.FindPoolByName(CompDesc->Name);
                    if (Pool != nullptr && !Pool->Contains(SelectedEntity)) {
                        if (ImGui::Selectable(CompDesc->Name.c_str(), false)) {
                            (void)Pool->EmplaceDefault(SelectedEntity);
                        }
                    }
                }
                ImGui::EndCombo();
            }

            for (const core::TypeDescriptor* CompDesc : Registered) {
                world::IComponentPool* Pool = WorldRef.FindPoolByName(CompDesc->Name);
                if (Pool == nullptr || !Pool->Contains(SelectedEntity)) {
                    continue;
                }

                ImGui::PushID(CompDesc->Name.c_str());
                bool KeepComponent = true;
                const bool HeaderOpen =
                    ImGui::CollapsingHeader(CompDesc->Name.c_str(), &KeepComponent, ImGuiTreeNodeFlags_DefaultOpen);
                if (!KeepComponent) {
                    (void)Pool->Remove(SelectedEntity);
                    ImGui::PopID();
                    continue;
                }
                if (HeaderOpen) {
                    void* RawComp = Pool->GetRaw(SelectedEntity);
                    if (RawComp != nullptr) {
                        (void)DrawReflectedStructFields(*CompDesc, RawComp);
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::End();
    }

    void DrawLiveTuningWindow() {
        if (!Config.ShowLiveTuning) {
            return;
        }
        if (ImGui::Begin("Live Tuning & PostFX", &Config.ShowLiveTuning)) {
            if (ImGui::CollapsingHeader("Engine & PostFX", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::PushID("EngineTuningSection");
                world::TuningStore& Store = RuntimePtr->GetTuning();
                world::EngineTuningParams& Params = Store.GetEngineParamsMutable();
                if (DrawReflectedStructFields(world::EngineTuningParams::DescribeType(), &Params)) {
                    Store.BumpRevision();
                }
                if (ImGui::Button("Save config/engine_tuning.json")) {
                    std::string Err;
                    if (RuntimePtr->SaveTuning("config/engine_tuning.json", Err)) {
                        StatusBanner = "Saved config/engine_tuning.json";
                    } else {
                        StatusBanner = std::format("Save tuning failed: {}", Err);
                    }
                }
                ImGui::PopID();
            }

            if (ImGui::CollapsingHeader("Vehicle Tuning")) {
                ImGui::PushID("VehicleTuningSection");
                physics::VehicleTuningStore& VehStore = RuntimePtr->GetPhysics().GetVehicleTuning();
                constexpr std::array<const char*, 2> VehProfiles = {"sports_coupe", "offroad_suv"};
                for (const char* ProfileName : VehProfiles) {
                    if (ImGui::TreeNode(ProfileName)) {
                        physics::VehicleTuningParams ProfileCopy = VehStore.GetProfile(ProfileName);
                        if (DrawReflectedStructFields(physics::VehicleTuningParams::DescribeType(), &ProfileCopy)) {
                            VehStore.SetProfile(ProfileName, ProfileCopy);
                        }
                        ImGui::TreePop();
                    }
                }
                if (ImGui::Button("Save config/vehicle_tuning.json")) {
                    std::string Err;
                    if (VehStore.SaveToFile(RuntimePtr->GetVfs(), "config/vehicle_tuning.json", Err)) {
                        StatusBanner = "Saved config/vehicle_tuning.json";
                    } else {
                        StatusBanner = std::format("Save vehicle tuning failed: {}", Err);
                    }
                }
                ImGui::PopID();
            }

            if (ImGui::CollapsingHeader("Character Tuning")) {
                ImGui::PushID("CharacterTuningSection");
                physics::CharacterTuningStore& CharStore = RuntimePtr->GetPhysics().GetCharacterTuning();
                physics::CharacterTuningParams CharCopy = CharStore.GetProfile("default");
                if (DrawReflectedStructFields(physics::CharacterTuningParams::DescribeType(), &CharCopy)) {
                    CharStore.SetProfile("default", CharCopy);
                }
                if (ImGui::Button("Save config/character_tuning.json")) {
                    std::string Err;
                    if (CharStore.SaveToFile(RuntimePtr->GetVfs(), "config/character_tuning.json", Err)) {
                        StatusBanner = "Saved config/character_tuning.json";
                    } else {
                        StatusBanner = std::format("Save character tuning failed: {}", Err);
                    }
                }
                ImGui::PopID();
            }

            if (ImGui::CollapsingHeader("Camera Rig Tuning")) {
                ImGui::PushID("CameraTuningSection");
                runtime::CameraTuningStore& CamStore = RuntimePtr->GetCameraRig().GetTuning();
                runtime::CameraTuningParams CamCopy = CamStore.GetProfile("default");
                if (DrawReflectedStructFields(runtime::CameraTuningParams::DescribeType(), &CamCopy)) {
                    CamStore.SetProfile("default", CamCopy);
                }
                if (ImGui::Button("Save config/camera_tuning.json")) {
                    std::string Err;
                    if (CamStore.SaveToFile(RuntimePtr->GetVfs(), "config/camera_tuning.json", Err)) {
                        StatusBanner = "Saved config/camera_tuning.json";
                    } else {
                        StatusBanner = std::format("Save camera tuning failed: {}", Err);
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::End();
    }

    void DrawDiagnosticsWindow() {
        if (!Config.ShowDiagnostics) {
            return;
        }
        if (ImGui::Begin("Diagnostics & RenderGraph", &Config.ShowDiagnostics)) {
            const runtime::RuntimeStats& RStats = RuntimePtr->GetStats();
            const f64 Fps = (RStats.LastFrameTimeMs > 0.001) ? (1000.0 / RStats.LastFrameTimeMs) : 0.0;
            ImGui::Text(
                "CPU Wall: %.2f ms (%.1f FPS) | Avg: %.2f ms | Hot-Reloads: %llu",
                RStats.LastFrameTimeMs,
                Fps,
                RStats.AvgFrameTimeMs,
                static_cast<unsigned long long>(RStats.HotReloadEventsApplied)
            );

            if (RuntimePtr->GetRenderer() != nullptr) {
                const render::Renderer& Ren = *RuntimePtr->GetRenderer();
                const render::RenderFrameStats& FStats = Ren.GetLastFrameStats();
                const rhi::Device& Dev = Ren.GetDevice();
                ImGui::Text(
                    "GPU Frame: %.2f ms | Draws: %u | Instances: %u | Tris: %u | CSM Cascades: %u",
                    FStats.GpuFrameTimeMs,
                    FStats.DrawCalls,
                    FStats.InstancesSubmitted,
                    FStats.TrianglesSubmitted,
                    FStats.ShadowCascadesRendered
                );
                ImGui::Text(
                    "RHI Pending Deletions: %u | Free Bindless Tex Slots: %u | Async Jobs: %u",
                    Dev.GetPendingDeletionCount(),
                    Dev.GetFreeBindlessTextureSlotCount(),
                    RuntimePtr->GetAssetManager().GetPendingAsyncCount()
                );

                const physics::PhysicsWorld& PhysRef = RuntimePtr->GetPhysics();
                ImGui::Text(
                    "Input Context: %s | Jolt Bodies: %u active / %u total | Contacts: %zu",
                    platform::InputContextToString(RuntimePtr->GetInputActions().GetActiveContext()),
                    PhysRef.GetActiveBodyCount(),
                    PhysRef.GetTotalBodyCount(),
                    PhysRef.GetLastStepContacts().size()
                );

                RuntimePtr->GetWorld().EachDeterministic<physics::VehicleComponent>(
                    [&](world::EntityId VehEnt, const physics::VehicleComponent& Veh) {
                        ImGui::Text(
                            "Vehicle #%u [%s] : %.1f km/h | %.0f RPM | Gear %d | Steer %.1f deg%s",
                            VehEnt.Index,
                            Veh.TuningProfile.c_str(),
                            Veh.SpeedKmh,
                            Veh.EngineRpm,
                            Veh.CurrentGear,
                            Veh.CurrentSteerAngleDeg,
                            Veh.IsDrifting ? " [DRIFT]" : ""
                        );
                    }
                );

                RuntimePtr->GetWorld().EachDeterministic<physics::CharacterControllerComponent>(
                    [&](world::EntityId CharEnt, const physics::CharacterControllerComponent& Char) {
                        ImGui::Text(
                            "Character #%u : State=%s | HorizSpeed=%.2f m/s | Grounded=%s",
                            CharEnt.Index,
                            physics::CharacterMovementStateToString(Char.State),
                            Char.HorizontalSpeedMps,
                            Char.IsGrounded ? "Yes" : "No"
                        );
                    }
                );

                if (ImGui::CollapsingHeader(
                        "GPU Pass Timings (Vulkan 1.3 Timestamps)",
                        ImGuiTreeNodeFlags_DefaultOpen
                    )) {
                    for (const rhi::GpuPassTiming& Pass : Dev.GetLastGpuPassTimings()) {
                        ImGui::BulletText("%-28s : %.3f ms", Pass.Name.c_str(), Pass.DurationMs);
                    }
                }
            }
        }
        ImGui::End();
    }

    void OnRenderSyncStage(const runtime::FrameContext& FrameCtx) {
        PLANA_PROFILE_SCOPE("EditorSession::OnRenderSyncStage");
        if (!Initialized || RuntimePtr == nullptr || RuntimePtr->GetRenderer() == nullptr) {
            return;
        }

        ImGui::SetCurrentContext(ContextPtr());
        ImGuiIO& Io = ImGui::GetIO();

        if (Sdl3BackendInitialized) {
            ImGui_ImplSDL3_NewFrame();
        } else {
            const u32 TargetW = std::max(1u, RuntimePtr->GetRenderer()->GetTargetWidth());
            const u32 TargetH = std::max(1u, RuntimePtr->GetRenderer()->GetTargetHeight());
            Io.DisplaySize = ImVec2{static_cast<f32>(TargetW), static_cast<f32>(TargetH)};
            Io.DisplayFramebufferScale = ImVec2{1.0f, 1.0f};
            Io.DeltaTime = static_cast<f32>(std::max(1.0 / 240.0, FrameCtx.FrameDeltaSeconds));
        }

        ImGui::NewFrame();

        DrawMainMenuBar();

        if (Config.EnableDocking) {
            const ImGuiViewport* MainVp = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(MainVp->WorkPos);
            ImGui::SetNextWindowSize(MainVp->WorkSize);
            ImGui::SetNextWindowViewport(MainVp->ID);

            constexpr ImGuiWindowFlags HostFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
                ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground;

            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f, 0.0f});
            (void)ImGui::Begin("PlanaEditorDockHost", nullptr, HostFlags);
            ImGui::PopStyleVar(3);

            const ImGuiID DockspaceId = ImGui::GetID("PlanaEditorMainDockSpace");
            if (!DockLayoutBuilt && MainVp->WorkSize.x > 64.0f && MainVp->WorkSize.y > 64.0f) {
                SetupInitialDockLayout(DockspaceId, MainVp->WorkSize);
                DockLayoutBuilt = true;
            }
            ImGui::DockSpace(DockspaceId, ImVec2{0.0f, 0.0f}, ImGuiDockNodeFlags_None);
            ImGui::End();
        }

        DrawViewportWindow();
        DrawHierarchyWindow();
        DrawInspectorWindow();
        DrawLiveTuningWindow();
        DrawDiagnosticsWindow();

        world::World& WorldRef = RuntimePtr->GetWorld();
        const u64 SelectedPacked = WorldRef.IsAlive(SelectedEntity) ? SelectedEntity.Pack64() : 0ULL;
        RuntimePtr->GetRenderer()->SetSelectedEntityId(SelectedPacked);

        ImGui::Render();
        const ImDrawData* DrawData = ImGui::GetDrawData();
        SyncImGuiTextures(DrawData);
        RuntimePtr->GetRenderer()->SetOverlayDrawList(BuildOverlayDrawList(DrawData));
        ++BuiltFrames;
    }

    void OnInputStage() {
        if (!Initialized || RuntimePtr == nullptr) {
            return;
        }
        if (Context != nullptr) {
            ImGui::SetCurrentContext(Context);
            const ImGuiIO& Io = ImGui::GetIO();
            const bool SuppressSimInput = Io.WantTextInput || Io.WantCaptureKeyboard;
            RuntimePtr->SetSimulationInputSuppressed(SuppressSimInput);
            if (SuppressSimInput) {
                RuntimePtr->SetFreeCameraEnabled(false);
            }
        }
        world::World& WorldRef = RuntimePtr->GetWorld();
        if (!WorldRef.IsAlive(SelectedEntity)) {
            return;
        }
        const bool HasRenderableMesh = (WorldRef.TryGet<world::StaticMeshComponent>(SelectedEntity) != nullptr) ||
            (WorldRef.TryGet<world::ProceduralMeshComponent>(SelectedEntity) != nullptr) ||
            (WorldRef.TryGet<anim::SkeletalMeshComponent>(SelectedEntity) != nullptr);
        if (!HasRenderableMesh) {
            if (const auto* Trans = WorldRef.TryGet<world::TransformComponent>(SelectedEntity); Trans != nullptr) {
                WorldRef.GetDebugDraw().AddWireBox(
                    Trans->Position,
                    core::Vec3{0.35f, 0.35f, 0.35f},
                    Trans->Rotation,
                    core::Vec4{1.0f, 0.58f, 0.10f, 0.95f},
                    false,
                    1
                );
                WorldRef.GetDebugDraw().AddWorldAxes(Trans->Position, 0.65f, false, 1);
            }
        }
    }

    [[nodiscard]] ImGuiContext* ContextPtr() const noexcept {
        return Context;
    }
};

EditorSession::EditorSession()
    : Impl(std::make_unique<ImplState>()) {}

EditorSession::~EditorSession() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][Editor] Exception during destructor Shutdown\n", stderr);
    }
}

bool EditorSession::Initialize(runtime::Runtime& TargetRuntime, const EditorConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }
    if (!TargetRuntime.IsInitialized() || TargetRuntime.GetRenderer() == nullptr) {
        PLANA_LOG_ERROR("Editor", "EditorSession requires an initialized Runtime with GPU Renderer");
        return false;
    }

    Impl->RuntimePtr = &TargetRuntime;
    Impl->Config = Config;
    Impl->BuiltFrames = 0;
    Impl->DockLayoutBuilt = false;

    const std::string DefaultPath = TargetRuntime.GetConfig().InitialScenePath.empty()
        ? "scenes/m3_pbr_showcase.scene.json"
        : TargetRuntime.GetConfig().InitialScenePath;
    Impl->SetScenePathText(DefaultPath);

    IMGUI_CHECKVERSION();
    Impl->Context = ImGui::CreateContext();
    ImGui::SetCurrentContext(Impl->Context);

    ImGuiIO& Io = ImGui::GetIO();
    Io.IniFilename = nullptr;
    if (Config.EnableDocking) {
        Io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    }
    Io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    Io.BackendRendererName = "plana_overlay2d_bindless";

    ApplyEditorTheme(ImGui::GetStyle());

    rhi::Device& Dev = TargetRuntime.GetRenderer()->GetDevice();
    Impl->UiLinearSampler = Dev.CreateSampler(
        rhi::SamplerDesc{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .DebugName = "ImGuiLinearClampSampler",
        }
    );

    void* NativeWindow = TargetRuntime.GetPlatform().GetNativeWindowHandle();
    if (NativeWindow != nullptr) {
        if (!ImGui_ImplSDL3_InitForVulkan(static_cast<SDL_Window*>(NativeWindow))) {
            if (Impl->UiLinearSampler.IsValid()) {
                Dev.DestroySampler(Impl->UiLinearSampler);
                Impl->UiLinearSampler = {};
            }
            ImGui::DestroyContext(Impl->Context);
            Impl->Context = nullptr;
            return false;
        }
        Impl->Sdl3BackendInitialized = true;
        TargetRuntime.GetPlatform().SetNativeEventCallback(
            [](const void* RawEvent, void* UserData) {
                const auto* State = static_cast<const ImplState*>(UserData);
                if (State != nullptr && State->Context != nullptr && RawEvent != nullptr) {
                    ImGui::SetCurrentContext(State->Context);
                    ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(RawEvent));
                }
            },
            Impl.get()
        );
    }

    TargetRuntime.GetRenderer()->SetEditorCompositionMode(true);
    Impl->InputCallbackId = TargetRuntime.RegisterStageCallback(
        runtime::FrameStage::Input,
        [this](const runtime::FrameContext&, core::JobSystem&, core::LinearAllocator&) {
            Impl->OnInputStage();
        }
    );
    Impl->RenderSyncCallbackId = TargetRuntime.RegisterStageCallback(
        runtime::FrameStage::RenderSync,
        [this](const runtime::FrameContext& Ctx, core::JobSystem&, core::LinearAllocator&) {
            Impl->OnRenderSyncStage(Ctx);
        }
    );

    Impl->Initialized = true;
    PLANA_LOG_INFO("Editor", "Initialized Dear ImGui EditorSession (sdl3_window={})", Impl->Sdl3BackendInitialized);
    return true;
}

void EditorSession::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

    if (Impl->RuntimePtr != nullptr) {
        Impl->RuntimePtr->UnregisterStageCallback(runtime::FrameStage::Input, Impl->InputCallbackId);
        Impl->RuntimePtr->UnregisterStageCallback(runtime::FrameStage::RenderSync, Impl->RenderSyncCallbackId);
        Impl->InputCallbackId = 0;
        Impl->RenderSyncCallbackId = 0;
        Impl->RuntimePtr->GetPlatform().SetNativeEventCallback(nullptr, nullptr);
        Impl->RuntimePtr->SetFreeCameraEnabled(true);
        Impl->RuntimePtr->SetSimulationInputSuppressed(false);
        Impl->RuntimePtr->SetSimulationPaused(false);
        if (Impl->RuntimePtr->GetRenderer() != nullptr && Impl->RuntimePtr->GetRenderer()->IsInitialized()) {
            Impl->RuntimePtr->GetRenderer()->SetSelectedEntityId(0ULL);
            Impl->RuntimePtr->GetRenderer()->SetEditorCompositionMode(false);
            for (auto& [Id, Entry] : Impl->ManagedTextures) {
                Impl->DestroyManagedTexture(Entry);
            }
            if (Impl->UiLinearSampler.IsValid()) {
                Impl->RuntimePtr->GetRenderer()->GetDevice().DestroySampler(Impl->UiLinearSampler);
                Impl->UiLinearSampler = {};
            }
        }
    }
    Impl->ManagedTextures.clear();

    if (Impl->Context != nullptr) {
        ImGuiContext* PrevCtx = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(Impl->Context);
        if (Impl->Sdl3BackendInitialized) {
            ImGui_ImplSDL3_Shutdown();
            Impl->Sdl3BackendInitialized = false;
        }
        ImGui::DestroyContext(Impl->Context);
        if (PrevCtx != nullptr && PrevCtx != Impl->Context) {
            ImGui::SetCurrentContext(PrevCtx);
        }
        Impl->Context = nullptr;
    }

    Impl->RuntimePtr = nullptr;
    Impl->Initialized = false;
}

bool EditorSession::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void EditorSession::SelectEntity(world::EntityId Entity) noexcept {
    if (Impl) {
        Impl->SelectedEntity = Entity;
    }
}

world::EntityId EditorSession::GetSelectedEntity() const noexcept {
    return Impl ? Impl->SelectedEntity : world::EntityId{};
}

u64 EditorSession::GetBuiltFrames() const noexcept {
    return Impl ? Impl->BuiltFrames : 0ULL;
}

int RunStandaloneEditor(std::span<const std::string_view> Args) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-editor";
    Config.Mode = runtime::RuntimeMode::Window;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.Window.Title = "PlanaEngine Editor";
    Config.Window.Width = 1600;
    Config.Window.Height = 900;
    Config.Window.Maximized = true;
    Config.InitialScenePath = "scenes/m4_vehicle_sandbox.scene.json";

    for (usize Idx = 0; Idx < Args.size(); ++Idx) {
        const std::string_view Arg = Args[Idx];
        if ((Arg == "-h" || Arg == "--help")) {
            std::cout << "Usage: plana_editor [--scene <PATH>] [--content-root <DIR>] [--frames <N>] "
                         "[--agent-port <PORT>] [--headless]\n";
            return 0;
        }
        if (Arg == "--headless") {
            Config.Mode = runtime::RuntimeMode::Headless;
        } else if (Arg == "--scene" && Idx + 1 < Args.size()) {
            const std::string_view Val = Args[++Idx];
            if (Val == "sandbox") {
                Config.InitialScenePath = "scenes/default_sandbox.scene.json";
            } else if (Val == "empty") {
                Config.InitialScenePath.clear();
            } else {
                Config.InitialScenePath = std::string(Val);
            }
        } else if (Arg == "--content-root" && Idx + 1 < Args.size()) {
            Config.ContentRootDir = std::string(Args[++Idx]);
        } else if (Arg == "--frames" && Idx + 1 < Args.size()) {
            const std::string_view Val = Args[++Idx];
            u64 ParsedFrames = 0;
            (void)std::from_chars(Val.data(), Val.data() + Val.size(), ParsedFrames);
            Config.MaxFrames = ParsedFrames;
        } else if (Arg == "--agent-port" && Idx + 1 < Args.size()) {
            const std::string_view Val = Args[++Idx];
            u16 Port = 0;
            (void)std::from_chars(Val.data(), Val.data() + Val.size(), Port);
            Config.EnableAgentIpc = true;
            Config.AgentIpcPort = Port;
        }
    }

    if (Config.Mode == runtime::RuntimeMode::Headless && Config.MaxFrames == 0) {
        Config.MaxFrames = 2;
    }

    runtime::Runtime EngineRuntime;
    if (!EngineRuntime.Initialize(Config)) {
        PLANA_LOG_ERROR("Editor", "Failed to initialize Runtime for plana_editor");
        return 1;
    }
    if (Config.InitialScenePath.empty()) {
        EngineRuntime.ClearWorldScene("empty");
    }

    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    if (Config.EnableAgentIpc) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(EngineRuntime);
        (void)IpcServer->Start(agent::AgentIpcServerConfig{.Port = Config.AgentIpcPort});
    }

    EditorSession Session;
    if (!Session.Initialize(EngineRuntime)) {
        if (IpcServer) {
            IpcServer->Stop();
        }
        EngineRuntime.Shutdown();
        return 1;
    }

    (void)EngineRuntime.Run();

    Session.Shutdown();
    if (IpcServer) {
        IpcServer->Stop();
    }
    EngineRuntime.Shutdown();
    return 0;
}

}  // namespace plana::editor
