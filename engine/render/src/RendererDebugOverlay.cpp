#include "RendererState.h"

namespace plana::render {

void Renderer::ImplState::MergeUiDrawLayers() {
    core::UiDrawList& Merged = Overlay.PendingOverlay;
    Merged.Clear();
    for (usize Layer = 0; Layer < Overlay.PendingLayers.size(); ++Layer) {
        core::UiDrawList& Source = Overlay.PendingLayers[Layer];
        Overlay.PendingDisplaySizes[Layer] =
            core::Vec2{static_cast<f32>(Source.DisplayWidth), static_cast<f32>(Source.DisplayHeight)};
        if (Source.IsEmpty()) {
            Source.Clear();
            if (Layer == static_cast<usize>(UiDrawLayer::Game)) {
                Overlay.PendingGameCommandCount = 0;
            }
            continue;
        }
        const auto VertexBase = static_cast<i32>(Merged.Vertices.size());
        const auto IndexBase = static_cast<u32>(Merged.Indices.size());
        Merged.Vertices.insert(Merged.Vertices.end(), Source.Vertices.begin(), Source.Vertices.end());
        Merged.Indices.insert(Merged.Indices.end(), Source.Indices.begin(), Source.Indices.end());
        for (core::UiDrawCommand Command : Source.Commands) {
            Command.FirstIndex += IndexBase;
            Command.VertexOffset += VertexBase;
            Merged.Commands.push_back(Command);
        }
        if (Layer == static_cast<usize>(UiDrawLayer::Game)) {
            Overlay.PendingGameCommandCount = Merged.Commands.size();
        }
        Source.Clear();
    }
}

bool Renderer::ImplState::PrepareDebugLinesAndOverlay(FrameState& F) {
    u32& DepthLineVertexCount = F.DepthLineVertexCount;
    u32& OverlayLineVertexCount = F.OverlayLineVertexCount;
    std::vector<DebugLineGpuVertex>& DepthVertices = F.DepthVertices;
    std::vector<DebugLineGpuVertex>& OverlayVertices = F.OverlayVertices;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;

    DepthLineVertexCount = 0;
    OverlayLineVertexCount = 0;
    HasDebugLines = !ActiveScene.DebugLines.empty();

    if (HasDebugLines) {
        const usize TotalVertices = ActiveScene.DebugLines.size() * 2ULL;
        if (!EnsureDebugLineBufferCapacity(TotalVertices)) {
            return false;
        }

        DepthVertices.reserve(TotalVertices);
        for (const DebugLineSegment& Segment : ActiveScene.DebugLines) {
            auto& Destination = Segment.DepthTest ? DepthVertices : OverlayVertices;
            Destination.push_back(DebugLineGpuVertex{.Position = Segment.CameraRelativeStart, .Color = Segment.Color});
            Destination.push_back(DebugLineGpuVertex{.Position = Segment.CameraRelativeEnd, .Color = Segment.Color});
        }

        DepthLineVertexCount = static_cast<u32>(DepthVertices.size());
        OverlayLineVertexCount = static_cast<u32>(OverlayVertices.size());
    }

    // 3. Both 2D draw lists in one (game first) and the overlay buffer capacity, BEFORE BeginFrame
    MergeUiDrawLayers();
    HasOverlay = !Overlay.PendingOverlay.IsEmpty();
    if (HasOverlay) {
        if (!EnsureOverlayBufferCapacity(
                Overlay.PendingOverlay.Vertices.size(),
                Overlay.PendingOverlay.Indices.size()
            )) {
            return false;
        }
    }
    return true;
}

void Renderer::ImplState::UploadDebugLinesAndOverlay(FrameState& F) {
    std::vector<DebugLineGpuVertex>& DepthVertices = F.DepthVertices;
    std::vector<DebugLineGpuVertex>& OverlayVertices = F.OverlayVertices;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    u32& RingSlot = F.RingSlot;
    rhi::BufferHandle& ActiveLineBuffer = F.ActiveLineBuffer;
    rhi::BufferHandle& ActiveOverlayVb = F.ActiveOverlayVb;
    rhi::BufferHandle& ActiveOverlayIb = F.ActiveOverlayIb;

    if (HasDebugLines) {
        ActiveLineBuffer = Overlay.DebugLineBuffers[RingSlot];
        if (void* Mapped = RhiDevice.MapBuffer(ActiveLineBuffer); Mapped != nullptr) {
            auto* OutBytes = static_cast<u8*>(Mapped);
            if (!DepthVertices.empty()) {
                std::memcpy(OutBytes, DepthVertices.data(), DepthVertices.size() * sizeof(DebugLineGpuVertex));
            }
            if (!OverlayVertices.empty()) {
                std::memcpy(
                    OutBytes + DepthVertices.size() * sizeof(DebugLineGpuVertex),
                    OverlayVertices.data(),
                    OverlayVertices.size() * sizeof(DebugLineGpuVertex)
                );
            }
            RhiDevice.UnmapBuffer(ActiveLineBuffer);
        }
    }

    if (HasOverlay) {
        ActiveOverlayVb = Overlay.OverlayVertexBuffers[RingSlot];
        ActiveOverlayIb = Overlay.OverlayIndexBuffers[RingSlot];
        if (void* MappedVb = RhiDevice.MapBuffer(ActiveOverlayVb); MappedVb != nullptr) {
            std::memcpy(
                MappedVb,
                Overlay.PendingOverlay.Vertices.data(),
                Overlay.PendingOverlay.Vertices.size() * sizeof(core::UiVertex)
            );
            RhiDevice.UnmapBuffer(ActiveOverlayVb);
        }
        if (void* MappedIb = RhiDevice.MapBuffer(ActiveOverlayIb); MappedIb != nullptr) {
            std::memcpy(
                MappedIb,
                Overlay.PendingOverlay.Indices.data(),
                Overlay.PendingOverlay.Indices.size() * sizeof(u32)
            );
            RhiDevice.UnmapBuffer(ActiveOverlayIb);
        }
    }
}

void Renderer::ImplState::AddSelectionOutlinePass(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    std::vector<SelectedOutlineDrawItem>& SelectedDraws = F.SelectedDraws;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;
    RenderGraphBufferHandle& RenderGraphGlobals = F.RenderGraphGlobals;
    RenderGraphBufferHandle& RenderGraphInstances = F.RenderGraphInstances;
    RenderGraphBufferHandle& RenderGraphMaterials = F.RenderGraphMaterials;
    RenderGraphBufferHandle& RenderGraphSkinVertex = F.RenderGraphSkinVertex;
    RenderGraphBufferHandle& RenderGraphBones = F.RenderGraphBones;
    RenderGraphBufferHandle& RenderGraphMorphDeltas = F.RenderGraphMorphDeltas;
    RenderGraphBufferHandle& RenderGraphActiveMorphs = F.RenderGraphActiveMorphs;
    RenderGraphTextureHandle& RenderGraphSelectionMask = F.RenderGraphSelectionMask;

    RenderGraphSelectionMask =
        Graph.ImportTexture("SelectionMask", Targets.SelectionMaskTexture, Targets.SelectionMaskState);

    Graph.AddPass(
        "SelectionMaskPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RenderGraphSelectionMask, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            if (RenderGraphGlobals.IsValid()) {
                Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphInstances.IsValid()) {
                Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphMaterials.IsValid()) {
                Builder.ReadBuffer(RenderGraphMaterials, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphSkinVertex.IsValid()) {
                Builder.ReadBuffer(RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphBones.IsValid()) {
                Builder.ReadBuffer(RenderGraphBones, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphMorphDeltas.IsValid()) {
                Builder.ReadBuffer(RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphActiveMorphs.IsValid()) {
                Builder.ReadBuffer(RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
            }
        },
        [this, RingSlot, ViewW, ViewH, UnjitteredViewProj, SelectedDraws](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
            PassCommand.BindGraphicsPipeline(Pipelines.SelectionMaskPipeline);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

            const u32 MaterialBufferBindless = AssetCache.GetMaterialBindlessIndex();
            const u32 GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
            const u32 InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
            for (const SelectedOutlineDrawItem& Item : SelectedDraws) {
                SelectionOutlinePushConstants Push{};
                Push.Mvp = UnjitteredViewProj * Item.CameraRelativeModel;
                Push.OutlineColor = core::Vec4{1.0f, 1.0f, 1.0f, Item.TintAlpha};
                Push.UvScale = Item.UvScale;
                Push.MaterialBufferBindless = MaterialBufferBindless;
                Push.MaterialIndex = Item.MaterialIndex;
                Push.GlobalsBufferBindless = GlobalsBufferBindless;
                Push.InstanceBufferBindless = InstanceBufferBindless;
                Push.InstanceIndex = Item.InstanceIndex;
                PassCommand.PushConstants(Pipelines.SelectionMaskPipeline, &Push, sizeof(Push), 0);
                PassCommand.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                ++LastStats.DrawCalls;
            }
        }
    );

    Graph.AddPass(
        "SelectionOutlinePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RenderGraphSelectionMask, rhi::ResourceState::ShaderRead);
            Builder.WriteColor(RenderGraphViewportColor, false);
            if (!HasDebugLines && !HasOverlay && !ViewportCompositionMode && !DoCapture && !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, ViewW, ViewH](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.SelectionOutlinePipeline);

            SelectionOutlinePushConstants Push{};
            Push.OutlineColor = core::Vec4{1.0f, 0.58f, 0.10f, 0.95f};
            Push.InverseResolution = core::Vec2{
                1.0f / static_cast<f32>(std::max(1u, ViewW)),
                1.0f / static_cast<f32>(std::max(1u, ViewH)),
            };
            Push.MaskTextureBindless = Targets.SelectionMaskBindless;
            Push.ThicknessPixels = 2.25f;
            PassCommand.PushConstants(Pipelines.SelectionOutlinePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

void Renderer::ImplState::AddDebugLinePass(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    u32& DepthLineVertexCount = F.DepthLineVertexCount;
    u32& OverlayLineVertexCount = F.OverlayLineVertexCount;
    bool& HasOverlay = F.HasOverlay;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    rhi::BufferHandle& ActiveLineBuffer = F.ActiveLineBuffer;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;

    const RenderGraphBufferHandle RenderGraphDebugVb =
        Graph.ImportBuffer("DebugLineVB", ActiveLineBuffer, rhi::ResourceState::VertexAndIndexBuffer);

    Graph.AddPass(
        "DebugLinePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RenderGraphViewportColor, false);
            Builder.WriteDepth(RenderGraphViewportDepth, false);
            Builder.ReadBuffer(RenderGraphDebugVb, rhi::ResourceState::VertexAndIndexBuffer);
            if (!HasOverlay && !ViewportCompositionMode && !DoCapture && !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, ViewW, ViewH, Camera, ActiveLineBuffer, DepthLineVertexCount, OverlayLineVertexCount](
            rhi::CommandList& PassCommand
        ) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);

            GpuLinePushConstants LinePush{};
            LinePush.CameraRelativeViewProj = Camera.ComputeCameraRelativeViewProj();

            PassCommand.BindVertexBuffer(ActiveLineBuffer);
            if (DepthLineVertexCount > 0) {
                PassCommand.BindGraphicsPipeline(Pipelines.DebugLineDepthPipeline);
                PassCommand.PushConstants(Pipelines.DebugLineDepthPipeline, &LinePush, sizeof(LinePush), 0);
                PassCommand.Draw(DepthLineVertexCount, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
            if (OverlayLineVertexCount > 0) {
                PassCommand.BindGraphicsPipeline(Pipelines.DebugLineOverlayPipeline);
                PassCommand.PushConstants(Pipelines.DebugLineOverlayPipeline, &LinePush, sizeof(LinePush), 0);
                PassCommand.Draw(OverlayLineVertexCount, 1, DepthLineVertexCount, 0);
                ++LastStats.DrawCalls;
            }
            LastStats.DebugLinesSubmitted = (DepthLineVertexCount + OverlayLineVertexCount) / 2u;
        }
    );
}

void Renderer::ImplState::AddOverlayCompositionPass(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    bool& HasOverlay = F.HasOverlay;
    rhi::BufferHandle& ActiveOverlayVb = F.ActiveOverlayVb;
    rhi::BufferHandle& ActiveOverlayIb = F.ActiveOverlayIb;
    RenderGraphTextureHandle& RenderGraphSceneColor = F.RenderGraphSceneColor;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;

    const u32 OutW = TargetWidth;
    const u32 OutH = TargetHeight;
    const bool ClearBg = ViewportCompositionMode;
    const u64 UploadedOverlayIndexCount = Overlay.PendingOverlay.Indices.size();
    Overlay.ActiveDisplaySizes = Overlay.PendingDisplaySizes;
    Overlay.ActiveGameCommandCount = Overlay.PendingGameCommandCount;
    Overlay.ActiveOverlayCommands = std::move(Overlay.PendingOverlay.Commands);
    Overlay.PendingOverlay.Clear();
    const std::span<const core::UiDrawCommand> AllCommands = Overlay.ActiveOverlayCommands;
    const std::span<const core::UiDrawCommand> GameCommands = AllCommands.first(Overlay.ActiveGameCommandCount);
    const std::span<const core::UiDrawCommand> ToolsCommands = AllCommands.subspan(Overlay.ActiveGameCommandCount);
    const core::Vec2 GameDisplay = Overlay.ActiveDisplaySizes[static_cast<usize>(UiDrawLayer::Game)];
    const core::Vec2 ToolsDisplay = Overlay.ActiveDisplaySizes[static_cast<usize>(UiDrawLayer::Tools)];

    RenderGraphBufferHandle RenderGraphOverlayVb{};
    RenderGraphBufferHandle RenderGraphOverlayIb{};
    if (HasOverlay) {
        RenderGraphOverlayVb =
            Graph.ImportBuffer("OverlayVB", ActiveOverlayVb, rhi::ResourceState::VertexAndIndexBuffer);
        RenderGraphOverlayIb =
            Graph.ImportBuffer("OverlayIB", ActiveOverlayIb, rhi::ResourceState::VertexAndIndexBuffer);
    }

    // In viewport composition mode the game UI belongs to the game image, the DevTools viewport texture.
    const bool GameOnViewport = ViewportCompositionMode && !GameCommands.empty();
    if (GameOnViewport) {
        const u32 ViewW = ViewportWidth;
        const u32 ViewH = ViewportHeight;
        Graph.AddPass(
            "GameUi2DPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(RenderGraphOverlayVb, rhi::ResourceState::VertexAndIndexBuffer);
                Builder.ReadBuffer(RenderGraphOverlayIb, rhi::ResourceState::VertexAndIndexBuffer);
                Builder.WriteColor(RenderGraphViewportColor, false, core::Vec4{0.0f});
            },
            [this,
             ViewW,
             ViewH,
             GameCommands,
             GameDisplay,
             ActiveOverlayVb,
             ActiveOverlayIb,
             UploadedOverlayIndexCount](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.OverlayPipeline);
                PassCommand.BindVertexBuffer(ActiveOverlayVb);
                PassCommand.BindIndexBufferU32(ActiveOverlayIb);
                DrawUiCommands(PassCommand, GameCommands, GameDisplay, ViewW, ViewH, UploadedOverlayIndexCount);
            }
        );
    }

    Graph.AddPass(
        "Overlay2DPass",
        [&](RenderGraph::PassBuilder& Builder) {
            if (ViewportCompositionMode) {
                Builder.ReadTexture(RenderGraphViewportColor, rhi::ResourceState::ShaderRead);
            }
            if (HasOverlay) {
                Builder.ReadBuffer(RenderGraphOverlayVb, rhi::ResourceState::VertexAndIndexBuffer);
                Builder.ReadBuffer(RenderGraphOverlayIb, rhi::ResourceState::VertexAndIndexBuffer);
            }
            Builder.WriteColor(RenderGraphSceneColor, ClearBg, core::Vec4{0.09f, 0.10f, 0.12f, 1.0f});
            if (!DoCapture && !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this,
         OutW,
         OutH,
         HasOverlay,
         GameOnViewport,
         GameCommands,
         ToolsCommands,
         GameDisplay,
         ToolsDisplay,
         ActiveOverlayVb,
         ActiveOverlayIb,
         UploadedOverlayIndexCount](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(OutW, OutH, false);
            if (!HasOverlay) {
                return;
            }

            PassCommand.BindGraphicsPipeline(Pipelines.OverlayPipeline);
            PassCommand.BindVertexBuffer(ActiveOverlayVb);
            PassCommand.BindIndexBufferU32(ActiveOverlayIb);
            if (!GameOnViewport) {
                DrawUiCommands(PassCommand, GameCommands, GameDisplay, OutW, OutH, UploadedOverlayIndexCount);
            }
            DrawUiCommands(PassCommand, ToolsCommands, ToolsDisplay, OutW, OutH, UploadedOverlayIndexCount);
        }
    );
}

void Renderer::ImplState::DrawUiCommands(
    rhi::CommandList& PassCommand,
    std::span<const core::UiDrawCommand> Commands,
    core::Vec2 DisplaySize,
    u32 OutW,
    u32 OutH,
    u64 UploadedIndexCount
) {
    // A list without a display size is in the target's pixels.
    const f32 DisplayWidth = DisplaySize.x > 0.0f ? DisplaySize.x : static_cast<f32>(std::max(1u, OutW));
    const f32 DisplayHeight = DisplaySize.y > 0.0f ? DisplaySize.y : static_cast<f32>(std::max(1u, OutH));

    OverlayPushConstants Push{};
    Push.Scale = core::Vec2{2.0f / DisplayWidth, 2.0f / DisplayHeight};
    Push.Translate = core::Vec2{-1.0f, -1.0f};

    for (const core::UiDrawCommand& CommandItem : Commands) {
        if (CommandItem.IndexCount == 0 || CommandItem.Scissor.Width == 0 || CommandItem.Scissor.Height == 0) {
            continue;
        }
        if (static_cast<u64>(CommandItem.FirstIndex) + CommandItem.IndexCount > UploadedIndexCount) {
            continue;
        }
        const i64 X0 = std::clamp<i64>(CommandItem.Scissor.X, 0, static_cast<i64>(OutW));
        const i64 Y0 = std::clamp<i64>(CommandItem.Scissor.Y, 0, static_cast<i64>(OutH));
        const i64 X1 = std::clamp<i64>(
            static_cast<i64>(CommandItem.Scissor.X) + CommandItem.Scissor.Width,
            0,
            static_cast<i64>(OutW)
        );
        const i64 Y1 = std::clamp<i64>(
            static_cast<i64>(CommandItem.Scissor.Y) + CommandItem.Scissor.Height,
            0,
            static_cast<i64>(OutH)
        );
        if (X1 <= X0 || Y1 <= Y0) {
            continue;
        }

        PassCommand.SetScissorRect(
            static_cast<i32>(X0),
            static_cast<i32>(Y0),
            static_cast<u32>(X1 - X0),
            static_cast<u32>(Y1 - Y0)
        );
        Push.BindlessTextureIndex = (CommandItem.BindlessTextureIndex == core::UiNoTexture)
            ? AssetCache.GetDefaultWhiteBindlessIndex()
            : CommandItem.BindlessTextureIndex;
        Push.ShapeKind = static_cast<u32>(CommandItem.Kind);
        Push.RectMin = CommandItem.Rect.Min;
        Push.RectSize = CommandItem.Rect.Size;
        Push.CornerRadii = CommandItem.Rect.CornerRadii;
        Push.BorderWidth = CommandItem.Rect.BorderWidth;
        Push.BorderColorRgba8 = CommandItem.Rect.BorderColorRgba8;
        Push.GradientDirection = CommandItem.Rect.GradientDirection;
        Push.GradientEndColorRgba8 = CommandItem.Rect.GradientEndColorRgba8;
        Push.RectRotationRadians = CommandItem.Rect.Rotation.Value;
        PassCommand.PushConstants(Pipelines.OverlayPipeline, &Push, sizeof(Push), 0);
        PassCommand.DrawIndexed(CommandItem.IndexCount, 1, CommandItem.FirstIndex, CommandItem.VertexOffset, 0);
        ++LastStats.DrawCalls;
        ++LastStats.OverlayDrawCalls;
    }
}

}  // namespace plana::render
