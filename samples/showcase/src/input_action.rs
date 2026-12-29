use plana_world::InputActions;

/// What the player can do besides walking and using things; the keys are in input_bindings.
#[derive(Clone, Copy, Debug, PartialEq, InputActions)]
pub enum InputAction {
    BuildPart,
    InteractAlternate,
    Menu,
    NextItem,
    NextPage,
    PreviousItem,
    PreviousPage,
    StartOver,
    TakeHit,
    Throw,
}
