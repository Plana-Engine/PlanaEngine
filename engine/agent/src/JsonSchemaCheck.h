#pragma once

// Checks RPC params against the tool's InputSchema, so a misspelled or unknown parameter is an error instead of being
// ignored. Supports the JSON Schema subset the tool catalog uses: type (name or list), enum, minimum, maximum,
// properties, required, additionalProperties (false or a schema), items, minItems and maxItems.

#include <string>
#include <string_view>

#include "plana/core/Json.h"

namespace plana::agent {

// True when Value matches Schema; otherwise false with OutError naming the path (e.g. "params.inputs.keys[2]").
[[nodiscard]] bool CheckJsonAgainstSchema(
    const core::Json& Value,
    const core::Json& Schema,
    std::string_view Path,
    std::string& OutError
);

// Marks every object schema that lists "properties" and says nothing about other keys as closed
// ("additionalProperties": false), so the schema MCP clients see and the check above agree.
void CloseObjectSchemas(core::Json& Schema);

}  // namespace plana::agent
