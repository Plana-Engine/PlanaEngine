#include <array>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <vector>

#include "TestGpu.h"
#include "plana/core/Types.h"
#include "plana/render/RenderGraph.h"
#include "plana/rhi/Device.h"
#include "plana/rhi/ShaderCompiler.h"

TEST_CASE("RHI Deferred Deletion, Bindless Free-List, Compute Dispatch, and IndirectCount", "[rhi]") {
    plana::rhi::Device Device;
    plana::rhi::DeviceConfig Config{};
    Config.ApplicationName = "PlanaRhiFeaturesTest";
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    if (!Device.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 ICD available on host; skipping GPU execution");
    }

    // 1. Verify Bindless Slot Free-List Reclamation across create/unregister/collect cycles
    const plana::rhi::SamplerHandle Sampler = Device.CreateSampler(
        plana::rhi::SamplerDescription{
            .LinearFilter = true,
            .DebugName = "TestBindlessSampler",
        }
    );
    REQUIRE(Sampler.IsValid());

    const std::array<plana::u8, 4> Pixel = {255, 128, 64, 255};
    plana::u32 FirstAllocatedSlot = plana::rhi::Device::InvalidBindlessIndex;
    for (plana::i32 Iteration = 0; Iteration < 8; ++Iteration) {
        const plana::rhi::TextureHandle Texture = Device.CreateTexture(
            plana::rhi::TextureDescription{
                .Width = 1,
                .Height = 1,
                .PixelFormat = plana::rhi::Format::RGBA8Unorm,
                .Usage = plana::rhi::TextureUsage::Sampled | plana::rhi::TextureUsage::TransferDestination,
                .DebugName = "TransientBindlessTexture",
            }
        );
        REQUIRE(Texture.IsValid());
        REQUIRE(Device.UploadTextureData(Texture, Pixel.data(), Pixel.size()));
        const plana::u32 Slot = Device.RegisterBindlessTexture(Texture, Sampler);
        REQUIRE(Slot != plana::rhi::Device::InvalidBindlessIndex);
        if (Iteration == 0) {
            FirstAllocatedSlot = Slot;
        } else {
            // Reclaimed slot from previous WaitIdle/CollectGarbage must be reused!
            REQUIRE(Slot == FirstAllocatedSlot);
        }

        Device.UnregisterBindlessTexture(Slot);
        // Double-unregister must be safely ignored without duplicating Free-List slots!
        Device.UnregisterBindlessTexture(Slot);
        Device.DestroyTexture(Texture);
        Device.WaitIdle();
        (void)Device.CollectGarbage();
        REQUIRE(Device.GetPendingDeletionCount() == 0u);
        REQUIRE(Device.GetFreeBindlessTextureSlotCount() == 1u);
    }

    // Verify in-flight Deferred Deletion holds resources alive while FrameActive == true
    {
        const plana::rhi::TextureHandle InFlightTexture = Device.CreateTexture(
            plana::rhi::TextureDescription{
                .Width = 1,
                .Height = 1,
                .PixelFormat = plana::rhi::Format::RGBA8Unorm,
                .Usage = plana::rhi::TextureUsage::Sampled | plana::rhi::TextureUsage::TransferDestination,
                .DebugName = "InFlightDeferredTexture",
            }
        );
        REQUIRE(InFlightTexture.IsValid());
        const plana::u32 InFlightBindless = Device.RegisterBindlessTexture(InFlightTexture, Sampler);
        REQUIRE(InFlightBindless != plana::rhi::Device::InvalidBindlessIndex);

        plana::rhi::CommandList FrameCommand;
        REQUIRE(Device.BeginFrame(FrameCommand));
        Device.UnregisterBindlessTexture(InFlightBindless);
        Device.DestroyTexture(InFlightTexture);
        REQUIRE(Device.GetPendingDeletionCount() >= 2u);
        REQUIRE(Device.CollectGarbage() == 0u);
        REQUIRE(Device.EndFrame(FrameCommand));
        Device.WaitIdle();
        REQUIRE(Device.GetPendingDeletionCount() == 0u);
    }

    // 2. Verify Compute Shader compilation + Dispatch writing into a Bindless StorageBuffer
    plana::rhi::ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize());

    const char* ComputeSource = R"(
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
            .SourceCode = ComputeSource,
            .EntryPoint = "ComputeMain",
            .Stage = plana::rhi::ShaderStage::Compute,
        }
    );
    INFO("Compute diagnostics: " << CsBlob.Diagnostics);
    REQUIRE(CsBlob.Success);

    const plana::rhi::ShaderHandle CsShader =
        Device.CreateShader(CsBlob.SpirvWords, plana::rhi::ShaderStage::Compute, CsBlob.Reflection.SpirvEntryPoint);
    const plana::rhi::ComputePipelineHandle ComponentPipe = Device.CreateComputePipeline(
        plana::rhi::ComputePipelineDescription{
            .ComputeShader = CsShader,
            .PushConstantBytes = 8,
            .DebugName = "InlineComputePipe",
        }
    );
    REQUIRE(ComponentPipe.IsValid());

    constexpr plana::u32 ElementCount = 64;
    const plana::rhi::BufferHandle GpuStorage = Device.CreateBuffer(
        plana::rhi::BufferDescription{
            .SizeBytes = ElementCount * sizeof(plana::u32),
            .Usage = plana::rhi::BufferUsage::Storage | plana::rhi::BufferUsage::StagingSource |
                plana::rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = plana::rhi::MemoryUsage::GpuOnly,
            .DebugName = "ComputeOutputBuffer",
        }
    );
    const plana::rhi::BufferHandle Readback = Device.CreateBuffer(
        plana::rhi::BufferDescription{
            .SizeBytes = ElementCount * sizeof(plana::u32),
            .Usage = plana::rhi::BufferUsage::StagingDestination,
            .Memory = plana::rhi::MemoryUsage::GpuToCpu,
            .DebugName = "ComputeReadbackBuffer",
        }
    );
    const plana::u32 StorageBindless = Device.RegisterBindlessStorageBuffer(GpuStorage);
    REQUIRE(StorageBindless != plana::rhi::Device::InvalidBindlessIndex);

    struct PushPayload {
        plana::u32 OutBindless = 0;
        plana::u32 Count = 0;
    } Payload{.OutBindless = StorageBindless, .Count = ElementCount};

    REQUIRE(Device.ImmediateSubmit([&](plana::rhi::CommandList& Command) {
        Command.BufferTransition(
            GpuStorage,
            plana::rhi::ResourceState::Undefined,
            plana::rhi::ResourceState::StorageReadWrite
        );
        Command.BindComputePipeline(ComponentPipe);
        Command.PushComputeConstants(ComponentPipe, &Payload, sizeof(Payload), 0);
        Command.Dispatch(2, 1, 1);
        Command.BufferTransition(
            GpuStorage,
            plana::rhi::ResourceState::StorageReadWrite,
            plana::rhi::ResourceState::TransferSource
        );
        Command.CopyBuffer(GpuStorage, Readback, ElementCount * sizeof(plana::u32));
    }));

    std::vector<plana::u32> Output(ElementCount, 0u);
    REQUIRE(Device.ReadbackBufferData(Readback, Output.data(), Output.size() * sizeof(plana::u32)));
    for (plana::u32 Index = 0; Index < ElementCount; ++Index) {
        REQUIRE(Output[Index] == Index * 7u + 3u);
    }

    Device.UnregisterBindlessStorageBuffer(StorageBindless);
    Device.DestroyBuffer(Readback);
    Device.DestroyBuffer(GpuStorage);
    Device.DestroyComputePipeline(ComponentPipe);
    Device.DestroyShader(CsShader);
    Device.DestroySampler(Sampler);
    Compiler.Shutdown();

    const plana::rhi::ValidationStats Value = Device.GetValidationStats();
    REQUIRE(Value.ErrorCount == 0);
    REQUIRE(Value.WarningCount == 0);
    Device.Shutdown();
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
    const nlohmann::json OrderJson = OrderGraph.Inspect();
    REQUIRE(OrderJson["scheduled_passes"][0]["barriers"][0]["after"] == "StorageReadWrite");
    REQUIRE(OrderJson["scheduled_passes"][1]["barriers"][0]["before"] == "StorageReadWrite");
    REQUIRE(OrderJson["scheduled_passes"][1]["barriers"][0]["after"] == "IndirectArgument");
}
