#pragma once

// Member definitions of world::TuningStore. Include only from the .cpp that explicitly instantiates a store.

#include <format>
#include "plana/core/Json.h"
#include <string>
#include <string_view>

#include "plana/core/CanonicalJson.h"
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
        {std::string(ParamsType::DomainKey()), ParamsType::DescribeType().SerializeToJson(&Values)},
    };
}

template <typename Params>
bool TuningStore<Params>::LoadFromJson(const core::Json& RootJson, std::string& OutError) {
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
    if (!Reader.Finish(OutError)) {
        return false;
    }
    Values = Next;
    ++Revision;
    return true;
}

template <typename Params>
bool TuningStore<Params>::PatchFromJson(const core::Json& FieldPatch, std::string& OutError) {
    if (!FieldPatch.IsObject()) {
        OutError = std::format("{} tuning patch must be a JSON object of fields", ParamsType::DomainKey());
        return false;
    }
    ParamsType Candidate = Values;
    if (!ParamsType::DescribeType().PatchFromJson(&Candidate, FieldPatch, OutError, core::FieldFlags::LiveTunable)) {
        return false;
    }
    Values = Candidate;
    ++Revision;
    return true;
}

template <typename Params>
bool TuningStore<Params>::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("tuning file not found: '{}'", LogicalOrPhysicalPath);
        return false;
    }
    std::optional<core::Json> ParsedText = core::Json::Parse(RawText);
    if (!ParsedText.has_value()) {
        OutError = std::format("invalid JSON in tuning file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    const core::Json& Parsed = *ParsedText;
    return LoadFromJson(Parsed, OutError);
}

template <typename Params>
bool TuningStore<Params>::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) const {
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, core::ToCanonicalJsonText(ToJson()))) {
        OutError = std::format("failed to save tuning file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

template <typename Params>
core::Json TuningStore<Params>::Inspect() const {
    return core::Json{
        {"revision", Revision},
        {"config", ToJson()},
    };
}

}  // namespace plana::world
