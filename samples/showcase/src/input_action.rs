use plana_world::InputActions;

/// What the player can do besides moving and looking around; the keys are in input_bindings.
#[derive(Clone, Copy, Debug, PartialEq, InputActions)]
pub enum InputAction {
    BuildPart,
    Crouch,
    Interact,
    InteractAlternate,
    InteractNext,
    Jump,
    Menu,
    NextItem,
    NextPage,
    PreviousItem,
    PreviousPage,
    Sprint,
    StartOver,
    TakeHit,
    Throw,
}
