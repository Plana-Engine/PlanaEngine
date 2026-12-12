#include "plana/physics/SurfaceType.h"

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

namespace {

// Default through Sand: the ground surfaces.
void AddFirstSurfaceFields(core::TypeBuilder<SurfaceMaterialsTuningParams>& Builder) {
    using Self = SurfaceMaterialsTuningParams;
    Builder
        .Field(
            "Default.Friction",
            &Self::Default,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Default: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Default.Restitution",
            &Self::Default,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Default: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Default.TractionScale",
            &Self::Default,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Default: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Asphalt.Friction",
            &Self::Asphalt,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Asphalt: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Asphalt.Restitution",
            &Self::Asphalt,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Asphalt: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Asphalt.TractionScale",
            &Self::Asphalt,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Asphalt: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Concrete.Friction",
            &Self::Concrete,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Concrete: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Concrete.Restitution",
            &Self::Concrete,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Concrete: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Concrete.TractionScale",
            &Self::Concrete,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Concrete: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Dirt.Friction",
            &Self::Dirt,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Dirt: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Dirt.Restitution",
            &Self::Dirt,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Dirt: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Dirt.TractionScale",
            &Self::Dirt,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Dirt: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Grass.Friction",
            &Self::Grass,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Grass: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Grass.Restitution",
            &Self::Grass,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Grass: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Grass.TractionScale",
            &Self::Grass,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Grass: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Gravel.Friction",
            &Self::Gravel,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Gravel: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Gravel.Restitution",
            &Self::Gravel,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Gravel: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Gravel.TractionScale",
            &Self::Gravel,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Gravel: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Sand.Friction",
            &Self::Sand,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Sand: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Sand.Restitution",
            &Self::Sand,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Sand: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Sand.TractionScale",
            &Self::Sand,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Sand: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01);
}

// Metal through Character: the built and special surfaces.
void AddSecondSurfaceFields(core::TypeBuilder<SurfaceMaterialsTuningParams>& Builder) {
    using Self = SurfaceMaterialsTuningParams;
    Builder
        .Field(
            "Metal.Friction",
            &Self::Metal,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Metal: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Metal.Restitution",
            &Self::Metal,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Metal: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Metal.TractionScale",
            &Self::Metal,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Metal: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Wood.Friction",
            &Self::Wood,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Wood: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Wood.Restitution",
            &Self::Wood,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Wood: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Wood.TractionScale",
            &Self::Wood,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Wood: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Glass.Friction",
            &Self::Glass,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Glass: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Glass.Restitution",
            &Self::Glass,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Glass: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Glass.TractionScale",
            &Self::Glass,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Glass: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Water.Friction",
            &Self::Water,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Water: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Water.Restitution",
            &Self::Water,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Water: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Water.TractionScale",
            &Self::Water,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Water: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Ice.Friction",
            &Self::Ice,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Ice: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Ice.Restitution",
            &Self::Ice,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Ice: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Ice.TractionScale",
            &Self::Ice,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Ice: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Rubber.Friction",
            &Self::Rubber,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Rubber: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Rubber.Restitution",
            &Self::Rubber,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Rubber: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Rubber.TractionScale",
            &Self::Rubber,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Rubber: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01)
        .Field(
            "Character.Friction",
            &Self::Character,
            &SurfaceMaterialParams::Friction,
            core::FieldFlags::Default,
            "Character: Coulomb friction coefficient"
        )
        .AtLeast(0.0)
        .Field(
            "Character.Restitution",
            &Self::Character,
            &SurfaceMaterialParams::Restitution,
            core::FieldFlags::Default,
            "Character: elastic bounce [0..1]"
        )
        .Range(0.0, 1.0)
        .Field(
            "Character.TractionScale",
            &Self::Character,
            &SurfaceMaterialParams::TractionScale,
            core::FieldFlags::Default,
            "Character: scales a character's ground acceleration and deceleration"
        )
        .AtLeast(0.01);
}

}  // namespace

const core::TypeDescriptor& SurfaceMaterialsTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = [] {
        core::TypeBuilder<SurfaceMaterialsTuningParams> Builder(
            "SurfaceMaterialsTuningParams",
            "Friction, bounce and character traction of every surface type"
        );
        AddFirstSurfaceFields(Builder);
        AddSecondSurfaceFields(Builder);
        return Builder.Build();
    }();
    return Descriptor;
}

}  // namespace plana::physics
