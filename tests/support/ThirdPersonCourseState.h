#pragma once

#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/Json.h"

namespace plana::test {

[[nodiscard]] inline core::Json ReadCourseState(const std::function<core::Json(const core::Json&)>& WorldQuery) {
    using core::Json;
    std::vector<std::string> Controlled;
    const Json PlayerEntities = WorldQuery({{"with_components", {"Player"}}})["entities"];
    for (const Json& Player : PlayerEntities.Elements()) {
        if (const std::string* Uuid = Player["components"]["Player"]["controlled"]["uuid"].AsString()) {
            Controlled.push_back(*Uuid);
        }
    }
    Json Runners = Json::MakeArray();
    const Json RunnerEntities =
        WorldQuery({{"with_components", {"CourseRunner", "CharacterController", "Transform"}}})["entities"];
    for (const Json& Entity : RunnerEntities.Elements()) {
        const Json& Runner = Entity["components"]["CourseRunner"];
        if (!Runner["enabled"].AsBool().value_or(false)) {
            continue;
        }
        const Json& Movement = Entity["components"]["CharacterControllerRuntime"];
        const bool Finished = Runner["finished"] == true;
        Runners.PushBack({
            {"name", Entity["name"]},
            {"player_controlled", std::ranges::contains(Controlled, *Entity["uuid"].AsString())},
            {"position", Entity["components"]["Transform"]["position"]},
            {"movement_state", Movement["state"]},
            {"grounded", Movement["is_grounded"]},
            {"finished", Runner["finished"]},
            {"finished_sim_tick", Finished ? Runner["finished_sim_tick"] : Json()},
            {"finished_goal", Runner["finished_goal"].StringOr("name")},
        });
    }
    Json Goals = Json::MakeArray();
    const Json GoalEntities = WorldQuery({{"with_components", {"CourseGoal"}}})["entities"];
    for (const Json& Entity : GoalEntities.Elements()) {
        if (Entity["components"]["CourseGoal"]["enabled"].AsBool().value_or(false)) {
            Goals.PushBack(Entity["name"]);
        }
    }
    return Json{{"runners", std::move(Runners)}, {"goals", std::move(Goals)}};
}

}  // namespace plana::test
