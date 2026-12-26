#include "RendererState.h"
#include "plana/core/UiDrawList.h"

namespace plana::render {

namespace {

// UI colors are blended as stored, so an sRGB image is read without conversion.
std::optional<rhi::Format> UiImageFormat(asset::CookedPixelFormat Format) {
    switch (Format) {
        case asset::CookedPixelFormat::RGBA8Unorm:
        case asset::CookedPixelFormat::RGBA8Srgb:
            return rhi::Format::RGBA8Unorm;
        case asset::CookedPixelFormat::BC7Unorm:
        case asset::CookedPixelFormat::BC7Srgb:
            return rhi::Format::BC7Unorm;
        case asset::CookedPixelFormat::Undefined:
        case asset::CookedPixelFormat::RG16Float:
        case asset::CookedPixelFormat::RGBA16Float:
        case asset::CookedPixelFormat::RGBA32Float:
        case asset::CookedPixelFormat::BC5Unorm:
            return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace

bool Renderer::ImplState::UploadDebugLines(FrameState& F) {
    std::vector<DebugLineGpuVertex> Vertices;
    Vertices.reserve(ActiveScene.DebugLines.size() * 2u);
    const auto AppendLines = [&](bool DepthTested) {
        for (const DebugLineSegment& Line : ActiveScene.DebugLines) {
            if (Line.DepthTest == DepthTested) {
                Vertices.push_back(DebugLineGpuVertex{.Position = Line.CameraRelativeStart, .Color = Line.Color});
                Vertices.push_back(DebugLineGpuVertex{.Position = Line.CameraRelativeEnd, .Color = Line.Color});
            }
        }
    };
    AppendLines(true);
    F.DepthTestedLineVertices = static_cast<u32>(Vertices.size());
    AppendLines(false);
    F.LineVertices = static_cast<u32>(Vertices.size());
    return Vertices.empty() || Overlay.DebugLines.Upload(RhiDevice, F.RingSlot, std::as_bytes(std::span(Vertices)));
}

// Takes the draw lists that were set since the last frame and puts their vertices one after the other.
bool Renderer::ImplState::UploadUiDrawLists(FrameState& F) {
    usize VertexCount = 0;
    usize IndexCount = 0;
    for (const core::UiDrawList& List : Overlay.NextLists) {
        VertexCount += List.Vertices.size();
        IndexCount += List.Indices.size();
    }
    if (VertexCount == 0u || IndexCount == 0u) {
        return true;
    }
    auto* const Vertices = static_cast<core::UiVertex*>(
        Overlay.UiVertices.BeginWrites(RhiDevice, F.RingSlot, VertexCount * sizeof(core::UiVertex))
    );
    auto* const Indices =
        static_cast<u32*>(Overlay.UiIndices.BeginWrites(RhiDevice, F.RingSlot, IndexCount * sizeof(u32)));
    if (Vertices == nullptr || Indices == nullptr) {
        return false;
    }
    u32 FirstVertex = 0;
    u32 FirstIndex = 0;
    for (usize Layer = 0; Layer < Overlay.NextLists.size(); ++Layer) {
        core::UiDrawList& List = Overlay.NextLists[Layer];
        std::ranges::copy(List.Vertices, Vertices + FirstVertex);
        std::ranges::copy(List.Indices, Indices + FirstIndex);
        F.UiLayers[Layer] = UiLayerDraws{
            .Commands = std::move(List.Commands),
            .DisplaySize = core::Vec2{static_cast<f32>(List.DisplayWidth), static_cast<f32>(List.DisplayHeight)},
            .FirstVertex = static_cast<i32>(FirstVertex),
            .FirstIndex = FirstIndex,
            .IndexCount = static_cast<u32>(List.Indices.size()),
        };
        FirstVertex += static_cast<u32>(List.Vertices.size());
        FirstIndex += static_cast<u32>(List.Indices.size());
        List.Clear();
    }
    Overlay.UiVertices.FinishWrites(RhiDevice, F.RingSlot);
    Overlay.UiIndices.FinishWrites(RhiDevice, F.RingSlot);
    return true;
}

void Renderer::ImplState::AddSelectionOutlinePass(FrameState& F) {
    Graph.AddPass(
        "SelectionMaskPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteClearedColor(Targets.SelectionMask, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            Builder.ReadBuffer(AssetCache.GetVertexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
            Builder.ReadBuffer(AssetCache.GetIndexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
            SelectionOutlinePushConstants Push{};
            Push.MaterialBufferBindless = Builder.ReadBuffer(AssetCache.GetMaterialBuffer());
            return Push;
        },
        [this, &F](rhi::CommandList& PassCommand, SelectionOutlinePushConstants Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            PassCommand.BindGraphicsPipeline(Pipelines.SelectionMaskPipeline);
            BindMeshBuffers(PassCommand);

            for (const SelectedOutlineDrawItem& Item : F.SelectedDraws) {
                Push.Mvp = F.UnjitteredViewProj * Item.CameraRelativeModel;
                Push.OutlineColor = core::Vec4{1.0f, 1.0f, 1.0f, Item.TintAlpha};
                Push.UvScale = Item.UvScale;
                Push.MaterialIndex = Item.MaterialIndex;
                PassCommand.PushConstants(Pipelines.SelectionMaskPipeline, &Push, sizeof(Push), 0);
                DrawInstance(PassCommand, F.CpuInstances[Item.InstanceIndex]);
                ++LastStats.DrawCalls;
            }
        }
    );

    AddFullscreenPass(
        "SelectionOutlinePass",
        Pipelines.SelectionOutlinePipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            SelectionOutlinePushConstants Push{};
            Push.OutlineColor = core::Vec4{1.0f, 0.58f, 0.10f, 0.95f};
            Push.InverseResolution = F.InverseViewSize;
            Push.MaskTextureBindless = Builder.ReadTexture(Targets.SelectionMask);
            Push.ThicknessPixels = 2.25f;
            Builder.WriteOverColor(*F.ViewportColor);
            return Push;
        }
    );
}

void Renderer::ImplState::AddDebugLinePass(FrameState& F) {
    Graph.AddPass(
        "DebugLinePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteOverColor(*F.ViewportColor);
            Builder.WriteOverDepth(*F.ViewportDepth);
        },
        [this, &F](rhi::CommandList& PassCommand) {
            LinePushConstants Push{};
            Push.CameraRelativeViewProj = F.Camera.ComputeCameraRelativeViewProj();
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            PassCommand.BindVertexBuffer(Overlay.DebugLines.GetHandle(F.RingSlot));
            const auto DrawLines = [&](rhi::GraphicsPipelineHandle Pipeline, u32 FirstVertex, u32 EndVertex) {
                if (FirstVertex == EndVertex) {
                    return;
                }
                PassCommand.BindGraphicsPipeline(Pipeline);
                PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(EndVertex - FirstVertex, 1, FirstVertex, 0);
                ++LastStats.DrawCalls;
            };
            DrawLines(Pipelines.DebugLineDepthPipeline, 0u, F.DepthTestedLineVertices);
            DrawLines(Pipelines.DebugLineOverlayPipeline, F.DepthTestedLineVertices, F.LineVertices);
            LastStats.DebugLinesSubmitted = F.LineVertices / 2u;
        }
    );
}

void Renderer::ImplState::AddUiPasses(FrameState& F) {
    const UiLayerDraws& GameUi = F.UiLayers[static_cast<usize>(UiDrawLayer::Game)];
    const UiLayerDraws& ToolsUi = F.UiLayers[static_cast<usize>(UiDrawLayer::Tools)];
    if (!ViewportCompositionMode && GameUi.Commands.empty() && ToolsUi.Commands.empty()) {
        return;
    }

    if (ViewportCompositionMode && !GameUi.Commands.empty()) {
        Graph.AddPass(
            "GameUi2DPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteOverColor(*F.ViewportColor);
            },
            [this, &F, &GameUi](rhi::CommandList& PassCommand) {
                DrawUiLayer(PassCommand, F, GameUi, F.ViewW, F.ViewH);
            }
        );
    }

    Graph.AddPass(
        "Overlay2DPass",
        [&](RenderGraph::PassBuilder& Builder) {
            if (ViewportCompositionMode) {
                Builder.ReadTexture(*F.ViewportColor);
                Builder.WriteClearedColor(Targets.SceneColor, core::Vec4{0.09f, 0.10f, 0.12f, 1.0f});
            } else {
                Builder.WriteOverColor(Targets.SceneColor);
            }
        },
        [this, &F, &GameUi, &ToolsUi](rhi::CommandList& PassCommand) {
            if (!ViewportCompositionMode) {
                DrawUiLayer(PassCommand, F, GameUi, TargetWidth, TargetHeight);
            }
            DrawUiLayer(PassCommand, F, ToolsUi, TargetWidth, TargetHeight);
        }
    );
}

namespace {

struct PixelRect {
    i32 X = 0;
    i32 Y = 0;
    u32 Width = 0;
    u32 Height = 0;
};

PixelRect ClampScissorToTarget(const core::UiScissor& Scissor, u32 TargetWidth, u32 TargetHeight) {
    const i64 Left = std::clamp<i64>(Scissor.X, 0, TargetWidth);
    const i64 Top = std::clamp<i64>(Scissor.Y, 0, TargetHeight);
    const i64 Right = std::clamp<i64>(static_cast<i64>(Scissor.X) + Scissor.Width, Left, TargetWidth);
    const i64 Bottom = std::clamp<i64>(static_cast<i64>(Scissor.Y) + Scissor.Height, Top, TargetHeight);
    return PixelRect{
        .X = static_cast<i32>(Left),
        .Y = static_cast<i32>(Top),
        .Width = static_cast<u32>(Right - Left),
        .Height = static_cast<u32>(Bottom - Top),
    };
}

}  // namespace

void Renderer::ImplState::DrawUiLayer(
    rhi::CommandList& PassCommand,
    const FrameState& F,
    const UiLayerDraws& Layer,
    u32 OutW,
    u32 OutH
) {
    if (Layer.Commands.empty()) {
        return;
    }
    PassCommand.SetFullscreenViewport(OutW, OutH);
    PassCommand.BindGraphicsPipeline(Pipelines.OverlayPipeline);
    PassCommand.BindVertexBuffer(Overlay.UiVertices.GetHandle(F.RingSlot));
    PassCommand.BindIndexBufferU32(Overlay.UiIndices.GetHandle(F.RingSlot));

    const f32 DisplayWidth = Layer.DisplaySize.x > 0.0f ? Layer.DisplaySize.x : static_cast<f32>(OutW);
    const f32 DisplayHeight = Layer.DisplaySize.y > 0.0f ? Layer.DisplaySize.y : static_cast<f32>(OutH);
    OverlayPushConstants Push{};
    Push.Scale = core::Vec2{2.0f / DisplayWidth, 2.0f / DisplayHeight};
    Push.Translate = core::Vec2{-1.0f, -1.0f};

    for (const core::UiDrawCommand& CommandItem : Layer.Commands) {
        const PixelRect Scissor = ClampScissorToTarget(CommandItem.Scissor, OutW, OutH);
        const bool HasItsIndices =
            static_cast<u64>(CommandItem.FirstIndex) + CommandItem.IndexCount <= Layer.IndexCount;
        if (CommandItem.IndexCount == 0u || Scissor.Width == 0u || Scissor.Height == 0u || !HasItsIndices) {
            continue;
        }
        PassCommand.SetScissorRect(Scissor.X, Scissor.Y, Scissor.Width, Scissor.Height);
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
        Push.RadialFraction = CommandItem.Rect.RadialFraction;
        Push.RadialStartRadians = CommandItem.Rect.RadialStart.Value;
        Push.TextGrowPixels = CommandItem.TextGrowPixels;
        Push.ChromaBlueTextureIndex = CommandItem.Video.ChromaBlueTextureIndex;
        Push.ChromaRedTextureIndex = CommandItem.Video.ChromaRedTextureIndex;
        PassCommand.PushConstants(Pipelines.OverlayPipeline, &Push, sizeof(Push), 0);
        PassCommand.DrawIndexed(
            CommandItem.IndexCount,
            1,
            Layer.FirstIndex + CommandItem.FirstIndex,
            Layer.FirstVertex + CommandItem.VertexOffset,
            0
        );
        ++LastStats.DrawCalls;
        ++LastStats.OverlayDrawCalls;
    }
}

std::optional<u32> Renderer::ImplState::AddUiTexture(
    core::UVec2 Size,
    rhi::Format Format,
    std::span<const std::byte> Pixels,
    std::string DebugName
) {
    const core::Result<SampledTexture> Created =
        CreateSampledTexture2D(RhiDevice, LinearClampSampler, Size, Format, Pixels, std::move(DebugName));
    if (!Created) {
        PLANA_LOG_ERROR("{}", Created.error().Message);
        return std::nullopt;
    }
    Overlay.UiTextures.push_back(UiTexture{.Gpu = *Created, .SizeBytes = Pixels.size()});
    return Created->BindlessIndex;
}

const UiTexture* Renderer::ImplState::FindUiTexture(u32 BindlessIndex) const {
    for (const UiTexture& Texture : Overlay.UiTextures) {
        if (Texture.Gpu.BindlessIndex == BindlessIndex) {
            return &Texture;
        }
    }
    return nullptr;
}

core::Result<UiImageTextureInfo> Renderer::ImplState::LoadUiImage(const std::string& CookedTextureKey, UiImage& Image) {
    Image.Lease = Assets->LoadTextureSync(CookedTextureKey);
    const asset::TextureAssetPtr Cooked = Assets->GetTexture(Image.Lease.Get());
    if (!Cooked) {
        return core::Fail(core::ErrorCode::NotFound, "no cooked texture has this key");
    }
    const auto Top = std::ranges::find_if(Cooked->Mips, [](const asset::TextureMipPayload& Mip) {
        return Mip.MipLevel == 0 && Mip.ArrayLayer == 0;
    });
    const std::optional<rhi::Format> Format = UiImageFormat(Cooked->Header.PixelFormat);
    if (!Format || Cooked->Header.IsCubemap != 0 || Top == Cooked->Mips.end()) {
        return core::Fail(core::ErrorCode::Unsupported, "a UI image is a 2D RGBA8 or BC7 texture");
    }
    const std::optional<u32> BindlessIndex = AddUiTexture(
        core::UVec2{Top->Width, Top->Height},
        *Format,
        std::as_bytes(std::span(Top->Pixels)),
        CookedTextureKey
    );
    if (!BindlessIndex) {
        return core::Fail(core::ErrorCode::DeviceLost, "the GPU refused the texture");
    }
    return UiImageTextureInfo{
        .BindlessTextureIndex = *BindlessIndex,
        .WidthPixels = Top->Width,
        .HeightPixels = Top->Height,
    };
}

}  // namespace plana::render
