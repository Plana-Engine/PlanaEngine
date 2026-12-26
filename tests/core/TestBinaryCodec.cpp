#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/BinaryCodec.h"
#include "plana/core/Random.h"
#include "plana/core/Reflection.h"

namespace plana {
namespace {

enum class Mood : u8 { Calm, Angry = 7, Afraid };

struct Sample {
    f32 HealthPoints = 100.0f;
    core::WorldPosition64 Position{};
    i32 Local = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Description =
            core::TypeBuilder<Sample>()
                .Field("HealthPoints", &Sample::HealthPoints, core::Replicated{})
                .Field(
                    "Position",
                    &Sample::Position,
                    core::Replicated{.DecidedBy = core::FieldDecider::Owner, .Precision = 0.001}
                )
                .Field("Local", &Sample::Local)
                .Build();
        return Description;
    }
};

template <typename ValueType>
[[nodiscard]] std::optional<ValueType> SendAndReceive(const ValueType& Value, f64 Precision = 0.0) {
    core::BitWriter Writer;
    core::BinaryCodec<ValueType>::Write(Writer, Value, Precision);
    core::BitReader Reader(Writer.GetBytes());
    ValueType Received{};
    if (!core::BinaryCodec<ValueType>::Read(Reader, Received, Precision)) {
        return std::nullopt;
    }
    CHECK(Reader.GetBitsLeft() < 8u);
    return Received;
}

template <typename ValueType>
[[nodiscard]] ValueType Taken(const std::optional<ValueType>& Received) {
    REQUIRE(Received.has_value());
    return Received.value_or(ValueType{});
}

}  // namespace

TEST_CASE("Values come back from their binary form", "[core][net]") {
    CHECK(SendAndReceive(true) == true);
    CHECK(SendAndReceive<i32>(std::numeric_limits<i32>::min()) == std::numeric_limits<i32>::min());
    CHECK(SendAndReceive<u64>(std::numeric_limits<u64>::max()) == std::numeric_limits<u64>::max());
    CHECK(SendAndReceive(0.1f) == 0.1f);
    CHECK(SendAndReceive(-1.0e300) == -1.0e300);
    CHECK(SendAndReceive(core::Degrees{33.3f}) == core::Degrees{33.3f});
    CHECK(SendAndReceive(core::Vec3{1.0f, -2.5f, 1.0e-20f}) == core::Vec3{1.0f, -2.5f, 1.0e-20f});
    CHECK(SendAndReceive(std::string("문을 연다")) == "문을 연다");
    CHECK(SendAndReceive("Wave"_id) == "Wave"_id);
    CHECK(SendAndReceive(core::StringId{}) == core::StringId{});
    CHECK(SendAndReceive(Mood::Afraid) == Mood::Afraid);
    CHECK_FALSE(Taken(SendAndReceive(std::optional<i32>{})).has_value());
    CHECK(Taken(SendAndReceive(std::optional<i32>{-3})) == -3);
    CHECK(SendAndReceive(std::vector<i32>{1, 2, 3}) == std::vector<i32>{1, 2, 3});
    CHECK(SendAndReceive(core::Uuid{}) == core::Uuid{});
    CHECK(SendAndReceive(core::Uuid{5u, 9u}) == core::Uuid{5u, 9u});
    const core::PrefabPath Path("game://prefabs/crate.prefab.json");
    CHECK(SendAndReceive(Path) == Path);
}

TEST_CASE("A rounded number stays within half a step", "[core][net]") {
    const core::WorldPosition64 Far{123456.78949, -0.00049, 3.0};
    const core::WorldPosition64 Received = Taken(SendAndReceive(Far, 0.001));
    CHECK(Received.X == Catch::Approx(Far.X).margin(0.00051));
    CHECK(Received.Y == Catch::Approx(Far.Y).margin(0.00051));
    CHECK(Received.Z == Catch::Approx(Far.Z).margin(1.0e-9));
}

TEST_CASE("Rotations come back turning the same way", "[core][net]") {
    core::RandomStream Random(7u);
    for (i32 Round = 0; Round < 500; ++Round) {
        const core::Quat Rotation = glm::normalize(
            core::Quat{
                Random.NextFloatInRange(-1.0f, 1.0f),
                Random.NextFloatInRange(-1.0f, 1.0f),
                Random.NextFloatInRange(-1.0f, 1.0f),
                Random.NextFloatInRange(-1.0f, 1.0f),
            }
        );
        const core::Quat Received = Taken(SendAndReceive(Rotation, 0.0005));
        CHECK(std::abs(glm::dot(Received, Rotation)) > 0.99999f);
    }
    CHECK(SendAndReceive(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, 0.0005) == core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
}

TEST_CASE("A made-up value is refused", "[core][net]") {
    const std::array<u8, 16> Ones{
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
        0xFF,
    };
    const auto Refuses = [&Ones]<typename ValueType>(ValueType Value) {
        core::BitReader Reader(Ones);
        return !core::BinaryCodec<ValueType>::Read(Reader, Value, 0.0);
    };
    CHECK(Refuses(Mood::Calm));
    CHECK(Refuses(0.0f));
    CHECK(Refuses(u8{0}));
    CHECK(Refuses(std::string{}));
    CHECK(Refuses(std::vector<i32>{}));
    CHECK(Refuses(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}));
}

TEST_CASE("A field marked Replicated reads and writes its binary form", "[core][net]") {
    const core::TypeDescriptor& Type = Sample::DescribeType();
    CHECK_FALSE(Type.FindField("local")->Replication.has_value());
    const core::FieldDescriptor& Position = *Type.FindField("position");
    REQUIRE(Position.Replication.has_value());
    const core::FieldReplication Replication = Position.Replication.value_or(core::FieldReplication{});
    CHECK(Replication.Rule.DecidedBy == core::FieldDecider::Owner);

    const Sample Source{.HealthPoints = 3.0f, .Position = core::WorldPosition64{4.0, 5.0, 6.0}, .Local = 1};
    core::BitWriter Writer;
    Replication.Write(&Source, Writer);
    Sample Target{};
    core::BitReader Reader(Writer.GetBytes());
    REQUIRE(Replication.Read(&Target, Reader));
    CHECK(Target.Position.ToDVec3() == core::DVec3{4.0, 5.0, 6.0});
    CHECK(Target.HealthPoints == 100.0f);
}

}  // namespace plana
