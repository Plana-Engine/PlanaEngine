// TypeName and ReflectedName (plana/core/TypeName.h): a reflected type's name comes from its C++ type.

#include <catch2/catch_test_macros.hpp>
#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/TypeName.h"

namespace plana::test_type_name {

struct DoorComponent {};
struct DoorRuntimeComponent {
    using RuntimeOf = DoorComponent;
    bool IsOpen = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<DoorRuntimeComponent>().Field("IsOpen", &DoorRuntimeComponent::IsOpen).Build();
        return Descriptor;
    }
};
struct ScoreResource {};
struct KeyPickedUpMessage {};
struct LookParams {};

}  // namespace plana::test_type_name

namespace {

struct HiddenComponent {};

}  // namespace

TEST_CASE("TypeName drops namespaces and ReflectedName drops a trailing Component or Resource", "[core]") {
    using namespace plana;
    STATIC_CHECK(core::TypeName<test_type_name::DoorComponent>() == "DoorComponent");
    STATIC_CHECK(core::ReflectedName<test_type_name::DoorComponent>() == "Door");
    STATIC_CHECK(core::ReflectedName<test_type_name::DoorRuntimeComponent>() == "DoorRuntime");
    STATIC_CHECK(core::ReflectedName<test_type_name::ScoreResource>() == "Score");
    STATIC_CHECK(core::ReflectedName<test_type_name::KeyPickedUpMessage>() == "KeyPickedUpMessage");
    STATIC_CHECK(core::ReflectedName<test_type_name::LookParams>() == "LookParams");
    STATIC_CHECK(core::ReflectedName<HiddenComponent>() == "Hidden");

    struct LocalComponent {};
    STATIC_CHECK(core::ReflectedName<LocalComponent>() == "Local");
}

TEST_CASE("A reflected name views a null-terminated string", "[core]") {
    const std::string_view Name = plana::core::ReflectedName<plana::test_type_name::DoorComponent>();
    CHECK(Name.data()[Name.size()] == '\0');
}

TEST_CASE("TypeBuilder names the type and marks a <Name>Runtime component runtime-only", "[core]") {
    const plana::core::TypeDescriptor& Descriptor = plana::test_type_name::DoorRuntimeComponent::DescribeType();
    CHECK(Descriptor.Name == "DoorRuntime");
    CHECK(Descriptor.RuntimeOnly);
}
