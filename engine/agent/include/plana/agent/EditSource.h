#pragma once

#include <string>
#include <utility>

#include "plana/core/Types.h"

namespace plana::agent {

// Who runs an editor command: the person at the Editor, or one agent session. The entry point a command comes in by
// fills it (the Editor: Human, AgentDispatcher: Agent). It has no default and is never a command parameter, so a
// call that does not say who runs it does not compile and an agent cannot claim to be the person.
class EditSource {
public:
    enum class Kind : u8 { Human, Agent };

    [[nodiscard]] static EditSource Human() {
        return {Kind::Human, std::string()};
    }
    [[nodiscard]] static EditSource Agent(std::string SessionId) {
        return {Kind::Agent, std::move(SessionId)};
    }

    [[nodiscard]] Kind GetKind() const noexcept {
        return SourceKind;
    }
    // Which agent session; empty for the person.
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
