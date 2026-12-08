#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

// One-struct `Tuning` store for an engine-wide domain without profiles ("engine", "render"): every scene shares its
// values. File format: `{"schema_version": 1, "<domain>": {fields}}`; a field missing from the file takes the struct
// default.
//
// `Params` supplies:
//   static const core::TypeDescriptor& DescribeType();
//   static std::string_view DomainKey();   // domain name, the file's section key and the config file stem
//
// Member definitions live in TuningStoreImpl.h; the .cpp that defines Params includes it and explicitly instantiates
// the store (`template class TuningStore<Params>;`), so headers that only name the store keep depending on
// <nlohmann/json_fwd.hpp>.
template <typename Params>
class TuningStore {
public:
    using ParamsType = Params;

    [[nodiscard]] const ParamsType& GetParams() const noexcept {
        return Values;
    }
    // The one way to change the values in code: Edit gets the params, then the revision goes up so readers that cache
    // on GetRevision() pick the change up.
    template <typename EditFunction>
    void EditParams(EditFunction&& Edit) {
        std::forward<EditFunction>(Edit)(Values);
        ++Revision;
    }
    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    void ResetDefaults();

    [[nodiscard]] nlohmann::json ToJson() const;
    // Replaces every value from the file format. On failure the store is left untouched.
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    // Patches fields: a JSON object of ParamsType fields, never the file format. On failure the store is left
    // untouched.
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& FieldPatch, std::string& OutError);

    [[nodiscard]] bool LoadFromFile(
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );
    [[nodiscard]] bool SaveToFile(
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    ) const;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    ParamsType Values{};
    u64 Revision = 1;
};

}  // namespace plana::world
