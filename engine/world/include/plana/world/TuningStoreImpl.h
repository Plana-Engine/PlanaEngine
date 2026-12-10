#pragma once

// Member definitions of world::TuningStore. Include only from the .cpp that explicitly instantiates a store.

#include <format>
#include <string>
#include <string_view>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Reflection.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/TuningStore.h"

namespace plana::world {

template <typename Params>
void TuningStore<Params>::ResetDefaults() {
    Values = ParamsType{};
    ++Revision;
}

template <typename Params>
core::Json TuningStore<Params>::ToJson() const {
    return core::Json{
        {"schema_version", 1},
        {std::string(ParamsType::DomainKey()), ParamsType::DescribeType().ToJson(&Values)},
    };
}

template <typename Params>
core::Result<void> TuningStore<Params>::FromJson(const core::Json& RootJson) {
    const std::string_view DomainKey = ParamsType::DomainKey();
    core::JsonObjectReader Reader(RootJson, std::format("{} tuning", DomainKey));
    i64 SchemaVersion = 1;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("schema_version", "must be 1");
    }
    ParamsType Next{};
    if (const core::Json* Section = Reader.Find(DomainKey); Section != nullptr && !Reader.HasError()) {
        std::string SectionError;
        if (!ParamsType::DescribeType().PatchFromJson(&Next, *Section, SectionError, core::FieldFlags::LiveTunable)) {
            Reader.Fail(DomainKey, SectionError);
        }
    }
    if (std::string Error; !Reader.Finish(Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    Values = Next;
    ++Revision;
    return {};
}

template <typename Params>
core::Result<void> TuningStore<Params>::PatchFromJson(const core::Json& FieldPatch) {
    if (!FieldPatch.IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} tuning patch must be a JSON object of fields", ParamsType::DomainKey())
        );
    }
    ParamsType Candidate = Values;
    if (std::string Error;
        !ParamsType::DescribeType().PatchFromJson(&Candidate, FieldPatch, Error, core::FieldFlags::LiveTunable)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    Values = Candidate;
    ++Revision;
    return {};
}

template <typename Params>
core::Result<void> TuningStore<Params>::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("tuning file not found: '{}'", LogicalOrPhysicalPath));
    }
    std::optional<core::Json> ParsedText = core::Json::Parse(RawText);
    if (!ParsedText.has_value()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("invalid JSON in tuning file '{}'", LogicalOrPhysicalPath)
        );
    }
    return FromJson(*ParsedText);
}

template <typename Params>
core::Result<void> TuningStore<Params>::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath
) const {
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, core::ToCanonicalJsonText(ToJson()))) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("failed to save tuning file '{}'", LogicalOrPhysicalPath)
        );
    }
    return {};
}

template <typename Params>
core::Json TuningStore<Params>::Inspect() const {
    return core::Json{
        {"revision", Revision},
        {"config", ToJson()},
    };
}

}  // namespace plana::world
