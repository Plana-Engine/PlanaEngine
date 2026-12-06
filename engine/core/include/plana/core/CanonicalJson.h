#pragma once

#include <nlohmann/json.hpp>
#include <string>

namespace plana::core {

// Canonical text form for every JSON file the engine, tools, and AI agents write into the repository
// (.scene.json, tuning/config JSON, project descriptors). Two writers that hold the same data always
// produce byte-identical text, so a change touches only the lines of the values that changed and
// concurrent edits to different values merge cleanly in git.
//
// Rules (scripts/format_json.py implements the same rules; keep them in sync):
// - 2-space indent, LF line endings, one trailing newline.
// - Object keys: keys whose value fits on one line (scalars, empty containers, arrays of scalars) come
//   first, then keys whose value spans several lines; each group is sorted by key (byte order).
// - Arrays whose elements are all scalars are written on one line: [1.0, 2.0, 3.0].
// - Integers are written as integers. Floating-point values use the shortest decimal that reads back to
//   the same float when the value is exactly representable as a 32-bit float (so a glm::vec3 component
//   of 0.1f is written as 0.1, not 0.10000000149011612), otherwise the shortest that reads back to the
//   same double. Floats always carry a '.' or an exponent (1.0, 2.5e-7). Non-finite values become null.
// - Strings keep UTF-8 as is and escape only quotes, backslashes, and control characters.
[[nodiscard]] std::string ToCanonicalJsonText(const nlohmann::json& Value);

// One-line JSON with no added whitespace, for wire messages (JSON-RPC, MCP, ACP). Invalid UTF-8 inside strings
// becomes U+FFFD instead of throwing, so text from outside the engine can never abort a reply.
[[nodiscard]] std::string ToCompactJsonText(const nlohmann::json& Value);

}  // namespace plana::core
