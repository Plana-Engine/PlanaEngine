#pragma once

// Strict reader for the engine's own hand-written JSON formats (animation graphs, rigs, project files): every key the
// parser does not read is an error, and so is a value of the wrong type or a non-finite number. A missing key keeps
// the value the caller passed in (its default). Foreign formats (glTF, VRM, external protocols) use JsonRead.h.
//
//   core::JsonObjectReader Reader(Object, "turn_around");
//   Reader.Read("duration_sec", Parsed.DurationSec);
//   if (!Reader.Finish(OutError)) { return false; }   // "turn_around: unknown key 'duraton_sec' (known: ...)"

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::core {

class JsonObjectReader final {
public:
    // Path names the object in error messages ("profiles.default.states.jump").
    JsonObjectReader(const nlohmann::json& InObject, std::string InPath);

    void Read(std::string_view Key, bool& InOutValue);
    void Read(std::string_view Key, f32& InOutValue);
    void Read(std::string_view Key, i64& InOutValue);
    void Read(std::string_view Key, u32& InOutValue);
    void Read(std::string_view Key, std::string& InOutValue);
    void Read(std::string_view Key, std::vector<std::string>& InOutValue);
    void Read(std::string_view Key, Vec2& InOutValue);
    void Read(std::string_view Key, Vec3& InOutValue);

    // Like Read, but a missing key is an error.
    template <typename ValueType>
    void ReadRequired(std::string_view Key, ValueType& OutValue) {
        if (!Object.is_object() || !Object.contains(Key)) {
            Fail(std::string(Key), "is required");
            return;
        }
        Read(Key, OutValue);
    }

    // The raw value of Key for nested parsing (marked as read), or null when the key is absent.
    [[nodiscard]] const nlohmann::json* Find(std::string_view Key);

    // Records an error for Key (the first error wins); use it for checks the typed Read calls cannot express.
    void Fail(std::string_view Key, std::string_view Message);

    [[nodiscard]] std::string ChildPath(std::string_view Key) const;

    [[nodiscard]] bool HasError() const noexcept {
        return !Error.empty();
    }

    // False with OutError set when any read failed or the object holds a key nothing read.
    [[nodiscard]] bool Finish(std::string& OutError);

private:
    [[nodiscard]] const nlohmann::json* Take(std::string_view Key);

    const nlohmann::json& Object;
    std::string Path;
    std::vector<std::string> ReadKeys;
    std::string Error;
};

}  // namespace plana::core
