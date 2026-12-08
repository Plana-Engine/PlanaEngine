#include "plana/world/GameResource.h"

#include "plana/world/World.h"

namespace plana::world {

core::Json World::SerializeGameResources(core::FieldFlags RequiredFlag) const {
    core::Json Result = core::Json::MakeObject();
    for (const GameResourceSlot& Slot : GameResources) {
        Result[Slot.Descriptor->Name] = Slot.Descriptor->SerializeToJson(Slot.Find(*this), RequiredFlag);
    }
    return Result;
}

}  // namespace plana::world
