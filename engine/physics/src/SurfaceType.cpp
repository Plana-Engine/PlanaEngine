#include "plana/physics/SurfaceType.h"

#include <format>
#include <string_view>

namespace plana::physics {

const SurfaceMaterialParams& SurfaceMaterialsTuningParams::Get(SurfaceType Type) const noexcept {
    switch (Type) {
        case SurfaceType::Default:
            return Default;
        case SurfaceType::Asphalt:
            return Asphalt;
        case SurfaceType::Concrete:
            return Concrete;
        case SurfaceType::Dirt:
            return Dirt;
        case SurfaceType::Grass:
            return Grass;
        case SurfaceType::Gravel:
            return Gravel;
        case SurfaceType::Sand:
            return Sand;
        case SurfaceType::Metal:
            return Metal;
        case SurfaceType::Wood:
            return Wood;
        case SurfaceType::Glass:
            return Glass;
        case SurfaceType::Water:
            return Water;
        case SurfaceType::Ice:
            return Ice;
        case SurfaceType::Rubber:
            return Rubber;
        case SurfaceType::Character:
            return Character;
        case SurfaceType::Count:
            return Default;
    }
    return Default;
}

const core::TypeDescriptor& SurfaceMaterialsTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = [] {
        using Self = SurfaceMaterialsTuningParams;
        core::TypeBuilder<Self> Builder("Friction, bounce and character traction of every surface type");
        const auto AddSurface = [&Builder](std::string_view Name, SurfaceMaterialParams Self::* Surface) {
            Builder.Field(std::format("{}.Friction", Name), Surface, &SurfaceMaterialParams::Friction)
                .Describe(std::format("{}: Coulomb friction coefficient", Name))
                .AtLeast(0.0)
                .Field(std::format("{}.Restitution", Name), Surface, &SurfaceMaterialParams::Restitution)
                .Describe(std::format("{}: elastic bounce [0..1]", Name))
                .Range(0.0, 1.0)
                .Field(std::format("{}.TractionScale", Name), Surface, &SurfaceMaterialParams::TractionScale)
                .Describe(std::format("{}: scales a character's ground acceleration and deceleration", Name))
                .AtLeast(0.01);
        };
        AddSurface("Default", &Self::Default);
        AddSurface("Asphalt", &Self::Asphalt);
        AddSurface("Concrete", &Self::Concrete);
        AddSurface("Dirt", &Self::Dirt);
        AddSurface("Grass", &Self::Grass);
        AddSurface("Gravel", &Self::Gravel);
        AddSurface("Sand", &Self::Sand);
        AddSurface("Metal", &Self::Metal);
        AddSurface("Wood", &Self::Wood);
        AddSurface("Glass", &Self::Glass);
        AddSurface("Water", &Self::Water);
        AddSurface("Ice", &Self::Ice);
        AddSurface("Rubber", &Self::Rubber);
        AddSurface("Character", &Self::Character);
        return Builder.Build();
    }();
    return Descriptor;
}

}  // namespace plana::physics
