#pragma once

#include <string>
#include <utility>

#include "plana/core/Types.h"

namespace plana::agent {

class EditSource {
public:
    enum class Kind : u8 { Person, Agent };

    [[nodiscard]] static EditSource Person() {
        return {Kind::Person, std::string()};
    }
    [[nodiscard]] static EditSource Agent(std::string SessionId) {
        return {Kind::Agent, std::move(SessionId)};
    }

    [[nodiscard]] Kind GetKind() const noexcept {
        return SourceKind;
    }
    [[nodiscard]] const std::string& GetSessionId() const noexcept {
        return SessionId;
    }

    [[nodiscard]] bool operator==(const EditSource&) const noexcept = default;

private:
    EditSource(Kind InKind, std::string InSessionId)
        : SourceKind(InKind)
        , SessionId(std::move(InSessionId)) {}

    Kind SourceKind;
    std::string SessionId;
};

}  // namespace plana::agent
