#include "RendererState.h"

namespace plana::render {

namespace {

constexpr usize MaxContactsPerStep = 64;

[[nodiscard]] core::WorldPosition64 WindowCornerAround(const core::WorldPosition64& Center) {
    const auto Snap = [](f64 Value) {
        const f64 CellM = static_cast<f64>(WaterRippleCellM);
        return (std::floor(Value / CellM) - 0.5 * static_cast<f64>(WaterRippleCells)) * CellM;
    };
    return {Snap(Center.X), 0.0, Snap(Center.Z)};
}

[[nodiscard]] GpuWaterContact ToGpuContact(const RenderWaterContact& Contact, const core::WorldPosition64& Corner) {
    const core::WorldPosition64 Origin{Corner.X, Contact.SurfaceY, Corner.Z};
    return GpuWaterContact{
        .CenterAndHalfWidth = core::Vec4{Contact.Center.ToCameraRelative(Origin), Contact.HalfWidthM},
        .MovedAndHalfHeight = core::Vec4{Contact.MovedM, Contact.HalfHeightM},
        .FlowMps = core::Vec2{Contact.WaterVelocityMps.x, Contact.WaterVelocityMps.z},
    };
}

}  // namespace

bool Renderer::ImplState::CreateWaterRippleTargets() {
    return std::ranges::all_of(Ripples.Heights, [this](GraphTexture& Heights) {
        return Heights.IsValid() ||
            Heights.Create(
                RhiDevice,
                rhi::TextureDescription{
                    .Width = WaterRippleCells,
                    .Height = WaterRippleCells,
                    .PixelFormat = WaterRippleFormat,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = "WaterRippleHeights",
                },
                LinearClampSampler
            );
    });
}

void Renderer::ImplState::MoveWaterRippleWindow(const core::WorldPosition64& Center) {
    const core::WorldPosition64 Corner = WindowCornerAround(Center);
    const core::DVec3 MovedCells = Corner.OffsetFrom(Ripples.Corner) / static_cast<f64>(WaterRippleCellM);
    const f64 Farthest = std::max(std::abs(MovedCells.x), std::abs(MovedCells.z));
    Ripples.StartsStill = Ripples.LifeLeftSec <= 0.0f || Farthest >= static_cast<f64>(WaterRippleCells);
    Ripples.WindowMoveCells = Ripples.StartsStill
        ? core::IVec2{0, 0}
        : core::IVec2{static_cast<i32>(std::round(MovedCells.x)), static_cast<i32>(std::round(MovedCells.z))};
    Ripples.Corner = Corner;
}

bool Renderer::ImplState::UploadWaterContacts(std::span<const RenderWaterStep> Steps, u32 RingSlot) {
    std::vector<GpuWaterContact> Contacts;
    for (const RenderWaterStep& Step : Steps) {
        Ripples.LifeLeftSec = Step.Contacts.empty() ? Ripples.LifeLeftSec - Step.DeltaSec : WaterRippleLifeSec;
        if (Ripples.LifeLeftSec <= 0.0f || Step.DeltaSec <= 0.0f) {
            continue;
        }
        const usize Count = std::min(Step.Contacts.size(), MaxContactsPerStep);
        Ripples.FrameSteps.push_back({
            .DeltaSec = Step.DeltaSec,
            .FirstContact = static_cast<u32>(Contacts.size()),
            .ContactCount = static_cast<u32>(Count),
        });
        for (const RenderWaterContact& Contact : std::span(Step.Contacts).first(Count)) {
            Contacts.push_back(ToGpuContact(Contact, Ripples.Corner));
        }
    }
    Ripples.Newest = (Ripples.Newest + static_cast<u32>(Ripples.FrameSteps.size())) % 2u;
    if (!Contacts.empty() && !Ripples.Contacts.Upload(RhiDevice, RingSlot, std::as_bytes(std::span(Contacts)))) {
        PLANA_LOG_ERROR("The {} water contacts of this frame could not be uploaded", Contacts.size());
        return false;
    }
    return true;
}

bool Renderer::ImplState::PrepareWaterRipples(const FrameState& F, GpuSceneGlobals& Globals) {
    Ripples.FrameSteps.clear();
    const std::vector<RenderWaterStep>& Recent = ActiveScene.WaterSteps;
    if (!Recent.empty() && Recent.back().Tick < Ripples.LastTick) {
        // Another scene, or an earlier moment of this one.
        Ripples.LastTick = 0;
        Ripples.LifeLeftSec = 0.0f;
    }
    const auto FirstNew = std::ranges::find_if(Recent, [this](const RenderWaterStep& Step) {
        return Step.Tick > Ripples.LastTick;
    });
    const auto Steps = std::span(Recent).subspan(static_cast<usize>(FirstNew - Recent.begin()));
    const bool Touched = std::ranges::any_of(Steps, [](const RenderWaterStep& Step) {
        return !Step.Contacts.empty();
    });
    if (Touched && !CreateWaterRippleTargets()) {
        PLANA_LOG_ERROR("The textures for water ripples could not be created");
        return false;
    }
    if (!Steps.empty() && (Touched || Ripples.LifeLeftSec > 0.0f)) {
        MoveWaterRippleWindow(F.Camera.WorldOrigin);
        if (!UploadWaterContacts(Steps, F.RingSlot)) {
            return false;
        }
    }
    if (!Steps.empty()) {
        Ripples.LastTick = Steps.back().Tick;
    }
    if (Ripples.LifeLeftSec > 0.0f) {
        const core::Vec3 Corner = Ripples.Corner.ToCameraRelative(F.Camera.WorldOrigin);
        Globals.WaterRippleBindless = Ripples.Heights[Ripples.Newest].GetIndexForGpuTable();
        Globals.WaterRippleCorner = core::Vec2{Corner.x, Corner.z};
    }
    return true;
}

void Renderer::ImplState::AddWaterRipplePasses(const FrameState& F) {
    const u32 StepCount = static_cast<u32>(Ripples.FrameSteps.size());
    for (u32 Index = 0; Index < StepCount; ++Index) {
        const WaterRippleStep& Step = Ripples.FrameSteps[Index];
        const u32 Target = (Ripples.Newest + StepCount - 1u - Index) % 2u;
        const bool First = Index == 0u;
        AddFullscreenPass(
            "WaterRipplesPass",
            Pipelines.WaterRipplesPipeline,
            WaterRippleCells,
            WaterRippleCells,
            [&](RenderGraph::PassBuilder& Builder) {
                WaterRipplesPushConstants Push{};
                if (!First || !Ripples.StartsStill) {
                    Push.SourceBindless = Builder.ReadTexture(Ripples.Heights[1u - Target]);
                }
                Push.ContactBufferBindless = Ripples.Contacts.GetBindlessIndex(F.RingSlot);
                Push.FirstContact = Step.FirstContact;
                Push.ContactCount = Step.ContactCount;
                Push.WindowMoveCells = First ? Ripples.WindowMoveCells : core::IVec2{0, 0};
                Push.DeltaSec = Step.DeltaSec;
                Builder.WriteOverColor(Ripples.Heights[Target]);
                return Push;
            }
        );
    }
}

}  // namespace plana::render
