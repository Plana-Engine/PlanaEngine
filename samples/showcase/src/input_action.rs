use plana_input::{InputActions, InputAxes};

/// What the player can do by a button; the keys are in input_bindings.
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

/// The sticks and the mouse.
#[derive(Clone, Copy, Debug, PartialEq, InputAxes)]
pub enum InputAxis {
    Look,
    Move,
}
