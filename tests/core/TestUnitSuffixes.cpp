#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/asset/MaterialRule.h"
#include "plana/core/Angle.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace {

constexpr std::array<std::string_view, 31> UnitSuffixes{
    "M",     "Mm",     "Kg",   "Sec",    "Ms",    "Deg",   "Rad", "Mps", "Mps2",       "Kmh",    "Hz",
    "Nm",    "N",      "Ns",   "Rpm",    "Ev",    "Ev100", "Lux", "Lm",  "Nits",       "Pixels", "Frames",
    "Ticks", "PerSec", "PerM", "PerMps", "FStop", "Db",    "Uv",  "Ndc", "DegPerUnit",
};

constexpr std::array<std::string_view, 30> UnitlessSuffixes{
    "Scale",    "Ratio", "Strength",  "Factor",     "Multiplier", "Coefficient", "Weight",   "Fraction",
    "Blend",    "Alpha", "Exponent",  "Saturation", "Tint",       "Color",       "Opacity",  "Albedo",
    "Phase",    "Input", "Direction", "Axis",       "Normal",     "Contrast",    "Friction", "Restitution",
    "Deadzone", "Pivot", "Split",     "Roughness",  "Params",     "Anisotropy",
};

std::vector<std::string> SplitWords(std::string_view Name) {
    const plana::usize Dot = Name.rfind('.');
    if (Dot != std::string_view::npos) {
        Name = Name.substr(Dot + 1u);
    }
    std::vector<std::string> Words;
    for (const char C : Name) {
        if ((C >= 'A' && C <= 'Z') || Words.empty()) {
            Words.emplace_back();
        }
        Words.back().push_back(C);
    }
    return Words;
}

bool EndsWithKnownSuffix(std::string_view CppName) {
    const std::vector<std::string> Words = SplitWords(CppName);
    for (plana::usize Count = 1u; Count <= 3u && Count <= Words.size(); ++Count) {
        std::string Suffix;
        for (plana::usize Index = Words.size() - Count; Index < Words.size(); ++Index) {
            Suffix += Words[Index];
        }
        for (const std::string_view Known : UnitSuffixes) {
            if (Suffix == Known) {
                return true;
            }
        }
        for (const std::string_view Known : UnitlessSuffixes) {
            if (Suffix == Known) {
                return true;
            }
        }
    }
    return false;
}

bool IsMeasuredKind(plana::core::FieldKind Kind) {
    using plana::core::FieldKind;
    return Kind == FieldKind::Float32 || Kind == FieldKind::Float64 || Kind == FieldKind::Vector2 ||
        Kind == FieldKind::Vector3 || Kind == FieldKind::Vector4;
}

// A headless engine with the first-person sample's types.
struct SampleEngine {
    bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::games::first_person_sample::FirstPersonSampleModule GameModule;
    plana::runtime::Runtime Engine;

    SampleEngine() {
        plana::core::Logger::SetConsoleEnabled(false);
        plana::runtime::RuntimeConfig Config{};
        Config.Mode = plana::runtime::RuntimeMode::Headless;
        Config.Graphics = plana::runtime::GraphicsMode::Disabled;
        Config.GameModule = &GameModule;
#if defined(PLANA_TEST_CONTENT_DIR)
        Config.ContentRootDirectory = PLANA_TEST_CONTENT_DIR;
#endif
        REQUIRE(Engine.Initialize(Config));
    }

    ~SampleEngine() {
        Engine.Shutdown();
        plana::core::Logger::SetConsoleEnabled(PreviousConsole);
    }

    SampleEngine(const SampleEngine&) = delete;
    SampleEngine& operator=(const SampleEngine&) = delete;

    [[nodiscard]] std::vector<const plana::core::TypeDescriptor*> ListComponentsAndTunings() const {
        std::vector<const plana::core::TypeDescriptor*> Types = Engine.GetWorld().GetRegisteredComponents();
        for (const plana::world::TuningSlot& Domain : Engine.GetWorld().GetTunings()) {
            if (Domain.Descriptor != nullptr) {
                Types.push_back(Domain.Descriptor);
            }
        }
        return Types;
    }
};

}  // namespace

TEST_CASE("Every reflected measurement names its unit", "[core][reflection][guardrails]") {
    using namespace plana;

    const SampleEngine Sample;
    const runtime::Runtime& Engine = Sample.Engine;
    std::vector<const core::TypeDescriptor*> Types = Sample.ListComponentsAndTunings();
    const std::vector<const core::TypeDescriptor*> MessageTypes = Engine.GetWorld().GetMessageTypes();
    Types.insert(Types.end(), MessageTypes.begin(), MessageTypes.end());
    Types.push_back(&platform::GamepadCurveParams::DescribeType());

    std::set<std::string, std::less<>> Seen;
    std::ostringstream Missing;
    for (const core::TypeDescriptor* Type : Types) {
        REQUIRE(Type != nullptr);
        if (!Seen.insert(Type->Name).second) {
            continue;
        }
        for (const core::FieldDescriptor& Field : Type->Fields) {
            if (!IsMeasuredKind(Field.Kind) || EndsWithKnownSuffix(Field.CppName)) {
                continue;
            }
            Missing << "\n  " << Type->Name << "." << Field.CppName;
        }
    }
    INFO(
        "Name the unit at the end of each field (AGENTS.md rule `names`; allowed: M, Kg, Sec, Deg, Rad, Mps, "
        "Kmh, Hz, ... or a unitless word such as Scale/Ratio/Weight, see TestUnitSuffixes.cpp):"
        << Missing.str()
    );
    CHECK(Missing.str().empty());
}

TEST_CASE(
    "Every saved color field is marked as one, so the Editor shows its color picker",
    "[core][reflection][guardrails]"
) {
    using namespace plana;

    const SampleEngine Sample;
    std::vector<const core::TypeDescriptor*> Types = Sample.ListComponentsAndTunings();
    Types.push_back(&asset::MaterialLook::DescribeType());
    std::ostringstream Missing;
    for (const core::TypeDescriptor* Type : Types) {
        for (const core::FieldDescriptor& Field : Type->Fields) {
            const std::string_view Name = Field.CppName;
            const bool Vector = Field.Kind == core::FieldKind::Vector3 || Field.Kind == core::FieldKind::Vector4;
            const bool Named = Name.ends_with("Color") || Name.ends_with("Tint") || Name.ends_with("Albedo");
            const bool Marked = core::HasFieldFlag(Field.Flags, core::FieldFlags::LinearColor);
            if (Vector && Named && !Marked && Field.PassesFilter(core::FieldFilter::Saved)) {
                Missing << "\n  " << Type->Name << "." << Name;
            }
        }
    }
    INFO("Add .LinearColor() after the field:" << Missing.str());
    CHECK(Missing.str().empty());
}

TEST_CASE("Angle types convert only through ToRadians / ToDegrees", "[core][units]") {
    using plana::core::Degrees;
    using plana::core::Radians;
    static_assert(!std::is_convertible_v<plana::f32, Degrees>);
    static_assert(!std::is_convertible_v<Degrees, plana::f32>);
    static_assert(!std::is_convertible_v<Degrees, Radians>);
    static_assert(!std::is_convertible_v<Radians, Degrees>);

    CHECK(plana::core::ToRadians(Degrees{180.0f}).Value == Catch::Approx(3.14159265f));
    CHECK(plana::core::ToDegrees(Radians{3.14159265f}).Value == Catch::Approx(180.0f));
    CHECK(plana::core::ToRadians(Degrees{37.5f}).Value == glm::radians(37.5f));
    CHECK(plana::core::Lerp(Degrees{10.0f}, Degrees{30.0f}, 0.25f).Value == glm::mix(10.0f, 30.0f, 0.25f));
    CHECK(std::clamp(Degrees{200.0f}, Degrees{-90.0f}, Degrees{90.0f}) == Degrees{90.0f});
}
