#pragma once

// Member definitions of world::TuningStore. Include only from the .cpp that explicitly instantiates a store.

#include <format>
#include <nlohmann/json.hpp>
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
nlohmann::json TuningStore<Params>::ToJson() const {
    return nlohmann::json{
        {"schema_version", 1},
        {std::string(ParamsType::DomainKey()), ParamsType::DescribeType().SerializeToJson(&Values)},
    };
}

template <typename Params>
bool TuningStore<Params>::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    const std::string_view DomainKey = ParamsType::DomainKey();
    core::JsonObjectReader Reader(RootJson, std::format("{} tuning", DomainKey));
    i64 SchemaVersion = 1;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("schema_version", "must be 1");
    }
    ParamsType Next{};
    if (const nlohmann::json* Section = Reader.Find(DomainKey); Section != nullptr && !Reader.HasError()) {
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
bool TuningStore<Params>::PatchFromJson(const nlohmann::json& FieldPatch, std::string& OutError) {
    if (!FieldPatch.is_object()) {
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
    const nlohmann::json Parsed = nlohmann::json::parse(RawText, nullptr, false);
    if (Parsed.is_discarded()) {
        OutError = std::format("invalid JSON in tuning file '{}'", LogicalOrPhysicalPath);
        return false;
    }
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
nlohmann::json TuningStore<Params>::Inspect() const {
    return nlohmann::json{
        {"revision", Revision},
        {"config", ToJson()},
    };
}

}  // namespace plana::world
