#pragma once

// The Third Person Sample's course as an agent reads it with world_query (TestThirdPersonSample.cpp,
// TestAgentGameplay.cpp): the enabled runners with their results and the enabled goals.

#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "TestWorldQuery.h"
#include "plana/core/Json.h"

namespace plana::test {

// WorldQuery runs world_query with the given params and returns its result. Runners: name, player_controlled,
// position, movement_state and grounded (null without a CharacterControllerRuntime), finished, finished_sim_tick (null
// until finished), finished_goal (a name).
[[nodiscard]] inline core::Json ReadCourseState(const std::function<core::Json(const core::Json&)>& WorldQuery) {
    using core::Json;
    const WorldQueryNames Names(WorldQuery({{"include_components", false}})["entities"]);
    std::vector<std::string> Controlled;
    const Json PlayerEntities = WorldQuery({{"with_components", {"Player"}}})["entities"];
    for (const Json& Player : PlayerEntities.Elements()) {
        if (const std::string* Uuid = Player["components"]["Player"]["controlled"].AsString()) {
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
        const bool Finished = Runner["finished"].AsBool().value_or(false);
        Runners.PushBack({
            {"name", Entity["name"]},
            {"player_controlled", std::ranges::contains(Controlled, *Entity["uuid"].AsString())},
            {"position", Entity["components"]["Transform"]["position"]},
            {"movement_state", Movement["state"]},
            {"grounded", Movement["is_grounded"]},
            {"finished", Finished},
            {"finished_sim_tick", Finished ? Runner["finished_sim_tick"] : Json()},
            {"finished_goal", Names.NameOf(Runner["finished_goal"])},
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
