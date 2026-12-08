#include "plana/gameplay/PlayerCharacterInput.h"

#include "plana/physics/PhysicsRequests.h"
#include "plana/platform/InputActionMap.h"

namespace plana::gameplay {

void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World) {
    const platform::ResolvedInputActions& Input = World.Input();
    World.Each<physics::CharacterControllerComponent>([&](world::EntityId Entity,
                                                          physics::CharacterControllerComponent& Character) {
        if (!Character.Enabled || !Character.PlayerControlled) {
            return;
        }
        Character.MoveInput = Input.MoveVector;
        Character.SprintHeld = Input.IsActionDown("sprint");
        Character.CrouchHeld = Input.IsActionDown("crouch");
        Character.JumpHeld = Input.IsActionDown("jump");
        if (Input.WasActionPressed("jump")) {
            World.SendRequest(physics::CharacterJumpRequest{.Target = World.MakeRef(Entity)});
        }
    });
}

}  // namespace plana::gameplay
