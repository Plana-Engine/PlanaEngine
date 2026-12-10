#include "plana/physics/SurfaceType.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string>

#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/platform/FileSystem.h"

namespace plana::physics {

const core::TypeDescriptor& SurfaceMaterialParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SurfaceMaterialParams>(
            "SurfaceMaterialParams",
            "Physical friction, bounce and character ground traction of a surface"
        )
            .Field(
                "Friction",
                &SurfaceMaterialParams::Friction,
                core::FieldFlags::Default,
                "Coulomb friction coefficient (>= 0)"
            )
            .AtLeast(0.0)
            .Field(
                "Restitution",
                &SurfaceMaterialParams::Restitution,
                core::FieldFlags::Default,
                "Elastic bounce restitution [0..1]"
            )
            .Range(0.0, 1.0)
            .Field(
                "TractionScale",
                &SurfaceMaterialParams::TractionScale,
                core::FieldFlags::Default,
                "Scales a character's ground acceleration and deceleration on this surface"
            )
            .AtLeast(0.01)
            .Build();
    return Descriptor;
}

SurfaceMaterialTable::SurfaceMaterialTable() {
    ResetDefaults();
}

void SurfaceMaterialTable::ResetDefaults() {
    Entries[static_cast<usize>(SurfaceType::Default)] = {
        .Friction = 0.65f,
        .Restitution = 0.15f,
        .TractionScale = 1.0f,
    };
    Entries[static_cast<usize>(SurfaceType::Asphalt)] = {
        .Friction = 0.90f,
        .Restitution = 0.10f,
        .TractionScale = 1.05f,
    };
    Entries[static_cast<usize>(SurfaceType::Concrete)] = {
        .Friction = 0.85f,
        .Restitution = 0.12f,
        .TractionScale = 1.0f,
    };
    Entries[static_cast<usize>(SurfaceType::Dirt)] = {
        .Friction = 0.60f,
        .Restitution = 0.08f,
        .TractionScale = 0.76f,
    };
    Entries[static_cast<usize>(SurfaceType::Grass)] = {
        .Friction = 0.52f,
        .Restitution = 0.06f,
        .TractionScale = 0.68f,
    };
    Entries[static_cast<usize>(SurfaceType::Gravel)] = {
        .Friction = 0.58f,
        .Restitution = 0.10f,
        .TractionScale = 0.72f,
    };
    Entries[static_cast<usize>(SurfaceType::Sand)] = {
        .Friction = 0.48f,
        .Restitution = 0.04f,
        .TractionScale = 0.58f,
    };
    Entries[static_cast<usize>(SurfaceType::Metal)] = {
        .Friction = 0.45f,
        .Restitution = 0.30f,
        .TractionScale = 0.82f,
    };
    Entries[static_cast<usize>(SurfaceType::Wood)] = {
        .Friction = 0.55f,
        .Restitution = 0.22f,
        .TractionScale = 0.85f,
    };
    Entries[static_cast<usize>(SurfaceType::Glass)] = {
        .Friction = 0.30f,
        .Restitution = 0.35f,
        .TractionScale = 0.65f,
    };
    Entries[static_cast<usize>(SurfaceType::Water)] = {
        .Friction = 0.25f,
        .Restitution = 0.02f,
        .TractionScale = 0.45f,
    };
    Entries[static_cast<usize>(SurfaceType::Ice)] = {
        .Friction = 0.10f,
        .Restitution = 0.15f,
        .TractionScale = 0.22f,
    };
    Entries[static_cast<usize>(SurfaceType::Rubber)] = {
        .Friction = 0.95f,
        .Restitution = 0.55f,
        .TractionScale = 1.10f,
    };
    Entries[static_cast<usize>(SurfaceType::Character)] = {
        .Friction = 0.0f,
        .Restitution = 0.0f,
        .TractionScale = 1.0f,
    };
    ++Revision;
}

const SurfaceMaterialParams& SurfaceMaterialTable::Get(SurfaceType Type) const noexcept {
    const auto Index = static_cast<usize>(Type);
    if (Index >= Entries.size()) {
        return Entries[0];
    }
    return Entries[Index];
}

core::Json SurfaceMaterialTable::ToJson() const {
    const core::TypeDescriptor& Descriptor = SurfaceMaterialParams::DescribeType();
    core::Json SurfacesObject = core::Json::MakeObject();
    for (u8 Index = 0; Index < static_cast<u8>(SurfaceType::Count); ++Index) {
        const auto Type = static_cast<SurfaceType>(Index);
        SurfacesObject[std::string(core::EnumName(Type))] = Descriptor.ToJson(&Entries[Index]);
    }
    return core::Json{
        {"schema_version", 1},
        {"surfaces", std::move(SurfacesObject)},
    };
}

core::Result<void> SurfaceMaterialTable::FromJson(const core::Json& RootJson) {
    core::JsonObjectReader Reader(RootJson, "physics surfaces");
    i64 SchemaVersion = 1;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("schema_version", "must be 1");
    }
    SurfaceMaterialTable Staged;
    if (const core::Json* Surfaces = Reader.Find("surfaces"); Surfaces != nullptr && !Reader.HasError()) {
        if (const core::Result<void> Patched = Staged.PatchFromJson(*Surfaces); !Patched) {
            Reader.Fail("surfaces", Patched.error().Message);
        }
    }
    if (std::string Error; !Reader.Finish(Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    Entries = Staged.Entries;
    ++Revision;
    return {};
}

core::Result<void> SurfaceMaterialTable::PatchFromJson(const core::Json& SurfacePatch) {
    if (!SurfacePatch.IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "physics surfaces patch must be a JSON object of surface name -> fields"
        );
    }
    auto Staged = Entries;
    const core::TypeDescriptor& Descriptor = SurfaceMaterialParams::DescribeType();
    for (const auto& [Key, Value] : SurfacePatch.Members()) {
        const std::optional<SurfaceType> Type = core::EnumFromName<SurfaceType>(Key);
        if (!Type.has_value()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("unknown SurfaceType '{}'", Key));
        }
        if (!Value.IsObject()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("surface '{}' must be an object", Key));
        }
        SurfaceMaterialParams Candidate = Staged[static_cast<usize>(*Type)];
        std::string FieldError;
        if (!Descriptor.PatchFromJson(&Candidate, Value, FieldError, core::FieldFlags::LiveTunable)) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("surface '{}': {}", Key, FieldError));
        }
        Staged[static_cast<usize>(*Type)] = Candidate;
    }

    Entries = Staged;
    ++Revision;
    return {};
}

core::Result<void> SurfaceMaterialTable::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("failed to read surface config '{}'", LogicalOrPhysicalPath)
        );
    }
    const std::optional<core::Json> Parsed = core::Json::Parse(RawText);
    if (!Parsed.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("malformed JSON in '{}'", LogicalOrPhysicalPath));
    }
    return FromJson(*Parsed);
}

core::Result<void> SurfaceMaterialTable::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath
) const {
    const std::string Formatted = core::ToCanonicalJsonText(ToJson());
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Formatted)) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("failed to write surface config '{}'", LogicalOrPhysicalPath)
        );
    }
    return {};
}

core::Json SurfaceMaterialTable::Inspect() const {
    core::Json Out = ToJson();
    Out["revision"] = Revision;
    return Out;
}

}  // namespace plana::physics
