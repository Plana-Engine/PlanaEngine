#include "plana/world/SystemScheduler.h"

#include <algorithm>

#include "plana/world/SystemSchedulerImpl.h"

namespace plana::world {

SystemAccess SystemAccess::With(const SystemAccess& Other) const {
    SystemAccess Result = *this;
    for (const std::string& Name : Other.NameList) {
        Result.Add(Name);
    }
    for (const std::string& Name : Other.MessageList) {
        AddUnique(Result.MessageList, Name);
    }
    return Result;
}

bool SystemAccess::Contains(std::string_view Name) const noexcept {
    return std::ranges::find(NameList, Name) != NameList.end();
}

void SystemAccess::Add(std::string_view Name) {
    AddUnique(NameList, Name);
}

void SystemAccess::AddUnique(std::vector<std::string>& List, std::string_view Name) {
    if (std::ranges::find(List, Name) == List.end()) {
        List.emplace_back(Name);
    }
}

// The game World's scheduler; another World's stage enum is instantiated next to it
// (plana/world/SystemSchedulerImpl.h).
template class BasicSystemScheduler<SystemStage>;

}  // namespace plana::world
