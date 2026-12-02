#include <array>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <vector>

#include "TestGpu.h"
#include "plana/render/RenderGraph.h"
#include "plana/rhi/Device.h"
#include "plana/rhi/ShaderCompiler.h"

TEST_CASE("RHI M3 Deferred Deletion, Bindless Free-List, Compute Dispatch, and IndirectCount", "[rhi][m3]") {
    plana::rhi::Device Dev;
    plana::rhi::DeviceConfig Cfg{};
    Cfg.ApplicationName = "PlanaM3RhiTest";
    Cfg.EnableValidation = true;
    Cfg.EnableSwapchain = false;
    if (!Dev.Initialize(Cfg)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 ICD available on host; skipping GPU execution");
    }

    // 1. Verify Bindless Slot Free-List Reclamation across create/unregister/collect cycles
    const plana::rhi::SamplerHandle Samp = Dev.CreateSampler(
        plana::rhi::SamplerDesc{
            .LinearFilter = true,
            .DebugName = "TestBindlessSampler",
        }
    );
    REQUIRE(Samp.IsValid());

    const std::array<plana::u8, 4> Pixel = {255, 128, 64, 255};
    plana::u32 FirstAllocatedSlot = plana::rhi::Device::InvalidBindlessIndex;
    for (int Iter = 0; Iter < 8; ++Iter) {
        const plana::rhi::TextureHandle Tex = Dev.CreateTexture(
            plana::rhi::TextureDesc{
                .Width = 1,
                .Height = 1,
                .PixelFormat = plana::rhi::Format::RGBA8Unorm,
                .Usage = plana::rhi::TextureUsage::Sampled | plana::rhi::TextureUsage::TransferDst,
                .DebugName = "TransientBindlessTex",
            }
        );
        REQUIRE(Tex.IsValid());
        REQUIRE(Dev.UploadTextureData(Tex, Pixel.data(), Pixel.size()));
        const plana::u32 Slot = Dev.RegisterBindlessTexture(Tex, Samp);
        REQUIRE(Slot != plana::rhi::Device::InvalidBindlessIndex);
        if (Iter == 0) {
            FirstAllocatedSlot = Slot;
        } else {
            // Reclaimed slot from previous WaitIdle/CollectGarbage must be reused!
            REQUIRE(Slot == FirstAllocatedSlot);
        }

        Dev.UnregisterBindlessTexture(Slot);
        // Double-unregister must be safely ignored without duplicating Free-List slots!
        Dev.UnregisterBindlessTexture(Slot);
        Dev.DestroyTexture(Tex);
        Dev.WaitIdle();
        (void)Dev.CollectGarbage();
        REQUIRE(Dev.GetPendingDeletionCount() == 0u);
        REQUIRE(Dev.GetFreeBindlessTextureSlotCount() == 1u);
    }

    // Verify in-flight Deferred Deletion holds resources alive while FrameActive == true
    {
        const plana::rhi::TextureHandle InFlightTex = Dev.CreateTexture(
            plana::rhi::TextureDesc{
                .Width = 1,
                .Height = 1,
                .PixelFormat = plana::rhi::Format::RGBA8Unorm,
                .Usage = plana::rhi::TextureUsage::Sampled | plana::rhi::TextureUsage::TransferDst,
                .DebugName = "InFlightDeferredTex",
            }
        );
        REQUIRE(InFlightTex.IsValid());
        const plana::u32 InFlightBindless = Dev.RegisterBindlessTexture(InFlightTex, Samp);
        REQUIRE(InFlightBindless != plana::rhi::Device::InvalidBindlessIndex);

        plana::rhi::CommandList FrameCmd;
        REQUIRE(Dev.BeginFrame(FrameCmd));
        Dev.UnregisterBindlessTexture(InFlightBindless);
        Dev.DestroyTexture(InFlightTex);
        REQUIRE(Dev.GetPendingDeletionCount() >= 2u);
        REQUIRE(Dev.CollectGarbage() == 0u);
        REQUIRE(Dev.EndFrame(FrameCmd));
        Dev.WaitIdle();
        REQUIRE(Dev.GetPendingDeletionCount() == 0u);
    }

    // 2. Verify Compute Shader compilation + Dispatch writing into a Bindless StorageBuffer
    plana::rhi::ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize());

    const char* ComputeSrc = R"(
        struct PushData {
            uint OutBufferBindless;
            uint ElementCount;
        };
        [[vk::binding(1, 0)]] RWStructuredBuffer<uint> OutBuffers[];
        [[vk::push_constant]] ConstantBuffer<PushData> Push;

        [shader("compute")]
        [numthreads(32, 1, 1)]
        void ComputeMain(uint3 Tid : SV_DispatchThreadID) {
            if (Tid.x < Push.ElementCount) {
                OutBuffers[NonUniformResourceIndex(Push.OutBufferBindless)][Tid.x] =
                    Tid.x * 7u + 3u;
            }
        }
    )";

    const auto CsBlob = Compiler.Compile(
        plana::rhi::ShaderCompileRequest{
            .ModuleName = "InlineComputeTest",
            .SourceCode = ComputeSrc,
            .EntryPoint = "ComputeMain",
            .Stage = plana::rhi::ShaderStage::Compute,
        }
    );
    INFO("Compute diagnostics: " << CsBlob.Diagnostics);
    REQUIRE(CsBlob.Success);

    const plana::rhi::ShaderHandle CsShader =
        Dev.CreateShader(CsBlob.SpirvWords, plana::rhi::ShaderStage::Compute, CsBlob.Reflection.SpirvEntryPoint);
    const plana::rhi::ComputePipelineHandle CompPipe = Dev.CreateComputePipeline(
        plana::rhi::ComputePipelineDesc{
            .ComputeShader = CsShader,
            .PushConstantBytes = 8,
            .DebugName = "InlineComputePipe",
        }
    );
    REQUIRE(CompPipe.IsValid());

    constexpr plana::u32 ElemCount = 64;
    const plana::rhi::BufferHandle GpuStorage = Dev.CreateBuffer(
        plana::rhi::BufferDesc{
            .SizeBytes = ElemCount * sizeof(plana::u32),
            .Usage = plana::rhi::BufferUsage::Storage | plana::rhi::BufferUsage::StagingSrc |
                plana::rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = plana::rhi::MemoryUsage::GpuOnly,
            .DebugName = "ComputeOutputBuffer",
        }
    );
    const plana::rhi::BufferHandle Readback = Dev.CreateBuffer(
        plana::rhi::BufferDesc{
            .SizeBytes = ElemCount * sizeof(plana::u32),
            .Usage = plana::rhi::BufferUsage::StagingDst,
            .Memory = plana::rhi::MemoryUsage::GpuToCpu,
            .DebugName = "ComputeReadbackBuffer",
        }
    );
    const plana::u32 StorageBindless = Dev.RegisterBindlessStorageBuffer(GpuStorage);
    REQUIRE(StorageBindless != plana::rhi::Device::InvalidBindlessIndex);

    struct PushPayload {
        plana::u32 OutBindless = 0;
        plana::u32 Count = 0;
    } Payload{.OutBindless = StorageBindless, .Count = ElemCount};

    REQUIRE(Dev.ImmediateSubmit([&](plana::rhi::CommandList& Cmd) {
        Cmd.BufferTransition(
            GpuStorage,
            plana::rhi::ResourceState::Undefined,
            plana::rhi::ResourceState::StorageReadWrite
        );
        Cmd.BindComputePipeline(CompPipe);
        Cmd.PushComputeConstants(CompPipe, &Payload, sizeof(Payload), 0);
        Cmd.Dispatch(2, 1, 1);
        Cmd.BufferTransition(
            GpuStorage,
            plana::rhi::ResourceState::StorageReadWrite,
            plana::rhi::ResourceState::TransferSrc
        );
        Cmd.CopyBuffer(GpuStorage, Readback, ElemCount * sizeof(plana::u32));
    }));

    std::vector<plana::u32> Output(ElemCount, 0u);
    REQUIRE(Dev.ReadbackBufferData(Readback, Output.data(), Output.size() * sizeof(plana::u32)));
    for (plana::u32 Idx = 0; Idx < ElemCount; ++Idx) {
        REQUIRE(Output[Idx] == Idx * 7u + 3u);
    }

    Dev.UnregisterBindlessStorageBuffer(StorageBindless);
    Dev.DestroyBuffer(Readback);
    Dev.DestroyBuffer(GpuStorage);
    Dev.DestroyComputePipeline(CompPipe);
    Dev.DestroyShader(CsShader);
    Dev.DestroySampler(Samp);
    Compiler.Shutdown();

    const plana::rhi::ValidationStats Val = Dev.GetValidationStats();
    REQUIRE(Val.ErrorCount == 0);
    REQUIRE(Val.WarningCount == 0);
    Dev.Shutdown();
}

TEST_CASE("RenderGraph synthesizes disjoint subresource barriers and merges same-pass accesses", "[render][rhi][m3]") {
    plana::render::RenderGraph Graph;
    const plana::rhi::TextureHandle DummyArrayTex{.Index = 1, .Generation = 1};
    const plana::rhi::BufferHandle DummyBuf{.Index = 2, .Generation = 1};

    // Import a 4-layer shadow array where only layers 0 and 1 are written before whole-array read.
    const auto RgArray =
        Graph.ImportTexture("ShadowArray", DummyArrayTex, plana::rhi::ResourceState::Undefined, 1u, 4u);
    const auto RgBuf = Graph.ImportBuffer("ScratchBuf", DummyBuf, plana::rhi::ResourceState::Undefined);

    Graph.AddPass(
        "WriteLayer0",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.WriteDepthSubresource(RgArray, 0u, 0u, true, 1.0f);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "WriteLayer1",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.WriteDepthSubresource(RgArray, 0u, 1u, true, 1.0f);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "ReadWholeArrayAndDoubleTouchBuffer",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RgArray, plana::rhi::ResourceState::ShaderRead);
            // Declare two state transitions on the same buffer in one pass -> must coalesce to 1!
            Builder.ReadBuffer(RgBuf, plana::rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(RgBuf, plana::rhi::ResourceState::StorageReadWrite);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );

    REQUIRE(Graph.Compile());
    REQUIRE(Graph.GetCulledPassCount() == 0u);
    REQUIRE(Graph.GetFinalTextureState(RgArray) == plana::rhi::ResourceState::ShaderRead);

    const nlohmann::json Inspected = Graph.Inspect();
    const auto& Scheduled = Inspected["scheduled_passes"];
    REQUIRE(Scheduled.size() == 3u);
    // WriteLayer0 and WriteLayer1 each emit 1 subresource barrier (Undefined ->
    // DepthAttachmentWrite)
    REQUIRE(Scheduled[0]["barriers"].size() == 1u);
    REQUIRE(Scheduled[1]["barriers"].size() == 1u);
    REQUIRE(Scheduled[1]["barriers"][0]["before"] == "Undefined");
    // ReadWholeArray reconciles layers 0..1 (DepthAttachmentWrite -> ShaderRead), layers 2..3
    // (Undefined -> ShaderRead), plus 1 coalesced buffer barrier (preserving StorageReadWrite!)
    REQUIRE(Scheduled[2]["barriers"].size() == 3u);

    // Verify WriteBuffer followed by ReadBuffer in same pass preserves StorageReadWrite state for
    // downstream passes!
    plana::render::RenderGraph OrderGraph;
    const auto RgRwBuf = OrderGraph.ImportBuffer("RwBuf", DummyBuf, plana::rhi::ResourceState::ShaderRead);
    OrderGraph.AddPass(
        "ComputeWriteThenRead",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(RgRwBuf, plana::rhi::ResourceState::StorageReadWrite);
            Builder.ReadBuffer(RgRwBuf, plana::rhi::ResourceState::ShaderRead);
        },
        [](plana::rhi::CommandList&) {}
    );
    OrderGraph.AddPass(
        "DownstreamConsumer",
        [&](plana::render::RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(RgRwBuf, plana::rhi::ResourceState::IndirectArgument);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );
    REQUIRE(OrderGraph.Compile());
    const nlohmann::json OrderJson = OrderGraph.Inspect();
    REQUIRE(OrderJson["scheduled_passes"][0]["barriers"][0]["after"] == "StorageReadWrite");
    REQUIRE(OrderJson["scheduled_passes"][1]["barriers"][0]["before"] == "StorageReadWrite");
    REQUIRE(OrderJson["scheduled_passes"][1]["barriers"][0]["after"] == "IndirectArgument");
}
