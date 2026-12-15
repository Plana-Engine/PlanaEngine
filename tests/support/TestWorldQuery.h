#pragma once

#include <map>
#include <string>

#include "plana/core/Json.h"

namespace plana::test {

class WorldQueryNames {
public:
    explicit WorldQueryNames(const core::Json& Entities) {
        for (const core::Json& Entity : Entities.Elements()) {
            const std::string* Uuid = Entity["uuid"].AsString();
            const std::string* Name = Entity["name"].AsString();
            if (Uuid != nullptr && Name != nullptr) {
                NameByUuid.emplace(*Uuid, *Name);
            }
        }
    }

    [[nodiscard]] bool Resolves(const core::Json& Ref) const {
        const std::string* Uuid = Ref.AsString();
        return Uuid != nullptr && NameByUuid.contains(*Uuid);
    }

    [[nodiscard]] std::string NameOf(const core::Json& Ref) const {
        const std::string* Uuid = Ref.AsString();
        if (Uuid == nullptr) {
            return {};
        }
        const auto Found = NameByUuid.find(*Uuid);
        return Found != NameByUuid.end() ? Found->second : std::string{};
    }

private:
    std::map<std::string, std::string> NameByUuid;
};

}  // namespace plana::test
