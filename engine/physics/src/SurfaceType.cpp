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

void AddFirstSurfaceFields(core::TypeBuilder<SurfaceMaterialsTuningParams>& Builder) {
    using Self = SurfaceMaterialsTuningParams;
    Builder.Field("Default.Friction", &Self::Default, &SurfaceMaterialParams::Friction)
        .Describe("Default: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Default.Restitution", &Self::Default, &SurfaceMaterialParams::Restitution)
        .Describe("Default: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Default.TractionScale", &Self::Default, &SurfaceMaterialParams::TractionScale)
        .Describe("Default: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Asphalt.Friction", &Self::Asphalt, &SurfaceMaterialParams::Friction)
        .Describe("Asphalt: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Asphalt.Restitution", &Self::Asphalt, &SurfaceMaterialParams::Restitution)
        .Describe("Asphalt: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Asphalt.TractionScale", &Self::Asphalt, &SurfaceMaterialParams::TractionScale)
        .Describe("Asphalt: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Concrete.Friction", &Self::Concrete, &SurfaceMaterialParams::Friction)
        .Describe("Concrete: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Concrete.Restitution", &Self::Concrete, &SurfaceMaterialParams::Restitution)
        .Describe("Concrete: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Concrete.TractionScale", &Self::Concrete, &SurfaceMaterialParams::TractionScale)
        .Describe("Concrete: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Dirt.Friction", &Self::Dirt, &SurfaceMaterialParams::Friction)
        .Describe("Dirt: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Dirt.Restitution", &Self::Dirt, &SurfaceMaterialParams::Restitution)
        .Describe("Dirt: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Dirt.TractionScale", &Self::Dirt, &SurfaceMaterialParams::TractionScale)
        .Describe("Dirt: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Grass.Friction", &Self::Grass, &SurfaceMaterialParams::Friction)
        .Describe("Grass: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Grass.Restitution", &Self::Grass, &SurfaceMaterialParams::Restitution)
        .Describe("Grass: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Grass.TractionScale", &Self::Grass, &SurfaceMaterialParams::TractionScale)
        .Describe("Grass: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Gravel.Friction", &Self::Gravel, &SurfaceMaterialParams::Friction)
        .Describe("Gravel: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Gravel.Restitution", &Self::Gravel, &SurfaceMaterialParams::Restitution)
        .Describe("Gravel: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Gravel.TractionScale", &Self::Gravel, &SurfaceMaterialParams::TractionScale)
        .Describe("Gravel: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Sand.Friction", &Self::Sand, &SurfaceMaterialParams::Friction)
        .Describe("Sand: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Sand.Restitution", &Self::Sand, &SurfaceMaterialParams::Restitution)
        .Describe("Sand: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Sand.TractionScale", &Self::Sand, &SurfaceMaterialParams::TractionScale)
        .Describe("Sand: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01);
}

void AddSecondSurfaceFields(core::TypeBuilder<SurfaceMaterialsTuningParams>& Builder) {
    using Self = SurfaceMaterialsTuningParams;
    Builder.Field("Metal.Friction", &Self::Metal, &SurfaceMaterialParams::Friction)
        .Describe("Metal: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Metal.Restitution", &Self::Metal, &SurfaceMaterialParams::Restitution)
        .Describe("Metal: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Metal.TractionScale", &Self::Metal, &SurfaceMaterialParams::TractionScale)
        .Describe("Metal: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Wood.Friction", &Self::Wood, &SurfaceMaterialParams::Friction)
        .Describe("Wood: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Wood.Restitution", &Self::Wood, &SurfaceMaterialParams::Restitution)
        .Describe("Wood: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Wood.TractionScale", &Self::Wood, &SurfaceMaterialParams::TractionScale)
        .Describe("Wood: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Glass.Friction", &Self::Glass, &SurfaceMaterialParams::Friction)
        .Describe("Glass: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Glass.Restitution", &Self::Glass, &SurfaceMaterialParams::Restitution)
        .Describe("Glass: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Glass.TractionScale", &Self::Glass, &SurfaceMaterialParams::TractionScale)
        .Describe("Glass: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Water.Friction", &Self::Water, &SurfaceMaterialParams::Friction)
        .Describe("Water: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Water.Restitution", &Self::Water, &SurfaceMaterialParams::Restitution)
        .Describe("Water: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Water.TractionScale", &Self::Water, &SurfaceMaterialParams::TractionScale)
        .Describe("Water: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Ice.Friction", &Self::Ice, &SurfaceMaterialParams::Friction)
        .Describe("Ice: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Ice.Restitution", &Self::Ice, &SurfaceMaterialParams::Restitution)
        .Describe("Ice: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Ice.TractionScale", &Self::Ice, &SurfaceMaterialParams::TractionScale)
        .Describe("Ice: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Rubber.Friction", &Self::Rubber, &SurfaceMaterialParams::Friction)
        .Describe("Rubber: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Rubber.Restitution", &Self::Rubber, &SurfaceMaterialParams::Restitution)
        .Describe("Rubber: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Rubber.TractionScale", &Self::Rubber, &SurfaceMaterialParams::TractionScale)
        .Describe("Rubber: scales a character's ground acceleration and deceleration")
        .AtLeast(0.01)
        .Field("Character.Friction", &Self::Character, &SurfaceMaterialParams::Friction)
        .Describe("Character: Coulomb friction coefficient")
        .AtLeast(0.0)
        .Field("Character.Restitution", &Self::Character, &SurfaceMaterialParams::Restitution)
        .Describe("Character: elastic bounce [0..1]")
        .Range(0.0, 1.0)
        .Field("Character.TractionScale", &Self::Character, &SurfaceMaterialParams::TractionScale)
        .Describe("Character: scales a character's ground acceleration and deceleration")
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
