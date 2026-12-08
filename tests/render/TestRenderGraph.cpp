#include <catch2/catch_test_macros.hpp>

#include "plana/core/Json.h"
#include "plana/render/RenderGraph.h"
#include "plana/rhi/CommandList.h"
#include "plana/rhi/Device.h"

TEST_CASE("Render Graph v1 schedules passes, culls dead passes, and synthesizes Sync2 barriers", "[render][graph]") {
    using plana::render::RenderGraph;
    using plana::rhi::ResourceState;

    RenderGraph Graph;
    const auto ColorTarget = Graph.ImportTexture(
        "SceneColor",
        plana::rhi::TextureHandle{.Index = 1, .Generation = 1},
        ResourceState::Undefined
    );
    const auto DepthTarget = Graph.ImportTexture(
        "SceneDepth",
        plana::rhi::TextureHandle{.Index = 2, .Generation = 1},
        ResourceState::Undefined
    );
    const auto PostColorTarget = Graph.ImportTexture(
        "PostColor",
        plana::rhi::TextureHandle{.Index = 4, .Generation = 1},
        ResourceState::Undefined
    );
    const auto DeadTexture = Graph.ImportTexture(
        "UnusedScratch",
        plana::rhi::TextureHandle{.Index = 3, .Generation = 1},
        ResourceState::Undefined
    );
    const auto ReadbackBuffer =
        Graph.ImportBuffer("Readback", plana::rhi::BufferHandle{.Index = 1, .Generation = 1}, ResourceState::Undefined);

    Graph.AddPass(
        "DeadUnusedPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(DeadTexture, true);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "BaseOpaquePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(ColorTarget, true);
            Builder.WriteDepth(DepthTarget, true);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "PostProcessPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(ColorTarget, ResourceState::ShaderRead);
            Builder.ReadTexture(DepthTarget, ResourceState::DepthAttachmentRead);
            Builder.WriteColor(PostColorTarget, true);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "FinalReadbackPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(PostColorTarget, ResourceState::TransferSource);
            Builder.WriteBuffer(ReadbackBuffer, ResourceState::TransferDestination);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );

    REQUIRE(Graph.Compile());
    REQUIRE(Graph.GetCulledPassCount() == 1);

    const auto Order = Graph.GetScheduledPassOrder();
    REQUIRE(Order.size() == 3);
    REQUIRE(Graph.GetPassName(Order[0]) == "BaseOpaquePass");
    REQUIRE(Graph.GetPassName(Order[1]) == "PostProcessPass");
    REQUIRE(Graph.GetPassName(Order[2]) == "FinalReadbackPass");
    REQUIRE(Graph.GetTotalBarrierCount() == 7);

    const plana::core::Json GraphJson = Graph.Inspect();
    REQUIRE(GraphJson["compiled"] == true);
    REQUIRE(GraphJson["culled_pass_count"] == 1);
    REQUIRE(GraphJson["culled_passes"][0] == "DeadUnusedPass");

    // Verify cycle rejection
    RenderGraph CyclicGraph;
    const auto TextureA = CyclicGraph.ImportTexture(
        "TextureA",
        plana::rhi::TextureHandle{.Index = 1, .Generation = 1},
        ResourceState::Undefined
    );
    const auto TextureB = CyclicGraph.ImportTexture(
        "TextureB",
        plana::rhi::TextureHandle{.Index = 2, .Generation = 1},
        ResourceState::Undefined
    );

    CyclicGraph.AddPass(
        "PassA",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(TextureB);
            Builder.WriteColor(TextureA);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );

    CyclicGraph.AddPass(
        "PassB",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(TextureA);
            Builder.WriteColor(TextureB);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );

    REQUIRE_FALSE(CyclicGraph.Compile());
}

TEST_CASE("RenderGraph synthesizes disjoint subresource barriers and merges same-pass accesses", "[render][rhi]") {
    plana::render::RenderGraph Graph;
    const plana::rhi::TextureHandle DummyArrayTexture{.Index = 1, .Generation = 1};
    const plana::rhi::BufferHandle DummyBuffer{.Index = 2, .Generation = 1};

    // Import a 4-layer shadow array where only layers 0 and 1 are written before whole-array read.
    const auto RenderGraphArray =
        Graph.ImportTexture("ShadowArray", DummyArrayTexture, plana::rhi::ResourceState::Undefined, 1u, 4u);
    const auto RenderGraphBuffer =
        Graph.ImportBuffer("ScratchBuffer", DummyBuffer, plana::rhi::ResourceState::Undefined);

    Graph.AddPass(
        "WriteLayer0",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.WriteDepthSubresource(RenderGraphArray, 0u, 0u, true, 1.0f);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "WriteLayer1",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.WriteDepthSubresource(RenderGraphArray, 0u, 1u, true, 1.0f);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "ReadWholeArrayAndDoubleTouchBuffer",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RenderGraphArray, plana::rhi::ResourceState::ShaderRead);
            // Declare two state transitions on the same buffer in one pass -> must coalesce to 1!
            Builder.ReadBuffer(RenderGraphBuffer, plana::rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(RenderGraphBuffer, plana::rhi::ResourceState::StorageReadWrite);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );

    REQUIRE(Graph.Compile());
    REQUIRE(Graph.GetCulledPassCount() == 0u);
    REQUIRE(Graph.GetFinalTextureState(RenderGraphArray) == plana::rhi::ResourceState::ShaderRead);

    const plana::core::Json Inspected = Graph.Inspect();
    const auto& Scheduled = Inspected["scheduled_passes"];
    REQUIRE(Scheduled.Size() == 3u);
    // WriteLayer0 and WriteLayer1 each emit 1 subresource barrier (Undefined ->
    // DepthAttachmentWrite)
    REQUIRE(Scheduled[0]["barriers"].Size() == 1u);
    REQUIRE(Scheduled[1]["barriers"].Size() == 1u);
    REQUIRE(Scheduled[1]["barriers"][0]["before"] == "Undefined");
    // ReadWholeArray reconciles layers 0..1 (DepthAttachmentWrite -> ShaderRead), layers 2..3
    // (Undefined -> ShaderRead), plus 1 coalesced buffer barrier (preserving StorageReadWrite!)
    REQUIRE(Scheduled[2]["barriers"].Size() == 3u);

    // Verify WriteBuffer followed by ReadBuffer in same pass preserves StorageReadWrite state for
    // downstream passes!
    plana::render::RenderGraph OrderGraph;
    const auto RenderGraphReadWriteBuffer =
        OrderGraph.ImportBuffer("ReadWriteBuffer", DummyBuffer, plana::rhi::ResourceState::ShaderRead);
    OrderGraph.AddPass(
        "ComputeWriteThenRead",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(RenderGraphReadWriteBuffer, plana::rhi::ResourceState::StorageReadWrite);
            Builder.ReadBuffer(RenderGraphReadWriteBuffer, plana::rhi::ResourceState::ShaderRead);
        },
        [](plana::rhi::CommandList&) {}
    );
    OrderGraph.AddPass(
        "DownstreamConsumer",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(RenderGraphReadWriteBuffer, plana::rhi::ResourceState::IndirectArgument);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );
    REQUIRE(OrderGraph.Compile());
    const plana::core::Json OrderJson = OrderGraph.Inspect();
    REQUIRE(OrderJson["scheduled_passes"][0]["barriers"][0]["after"] == "StorageReadWrite");
    REQUIRE(OrderJson["scheduled_passes"][1]["barriers"][0]["before"] == "StorageReadWrite");
    REQUIRE(OrderJson["scheduled_passes"][1]["barriers"][0]["after"] == "IndirectArgument");
}
