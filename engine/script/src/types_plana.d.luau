
export type Stage = "Input" | "PrePhysics" | "Physics" | "PostPhysics" | "Gameplay" | "Animation"
export type FieldOptions = { doc: string?, at_least: number?, at_most: number?, transient: boolean? }
declare plana: {
	--- A component of the game, with the default of every field. Scenes and prefabs can hold it.
	component: <T>(name: string, defaults: T) -> Component<T>,
	--- One value for the whole game: "Reset" starts anew with every scene load, "Keep" stays.
	resource: <T>(name: string, defaults: T, on_scene_load: "Reset" | "Keep") -> Resource<T>,
	--- Balance values, named in snake_case; a file game://tuning/<name>.json can change them without touching the script.
	tuning: <T>(name: string, defaults: T) -> Tuning<T>,
	--- Something that happened, for every system that asks for it.
	message: <T>(name: string, defaults: T) -> Message<T>,
	--- A default with a description or limits. `transient`: not saved.
	field: <T>(default: T, options: FieldOptions) -> T,
	--- Fields that start as nil.
	entity_field: (options: FieldOptions?) -> Entity?,
	text_field: (options: FieldOptions?) -> string?,
	number_field: (options: FieldOptions?) -> number?,

	write: <T>(component: Component<T>) -> Component<T>,
	optional: <T>(component: Component<T>) -> Component<T?>,

	--- The game starts in the first one. Send plana.GameStateChangeRequest to change it.
	states: (names: { string }) -> (),
	pauses: (names: { string }) -> (),
	--- The UI screen that shows in a state.
	screen: (state: string, path: string) -> (),
	ui_action: (name: string) -> (),
	interaction_action: (name: string) -> (),

	system: (name: string, stage: Stage) -> System,
	--- Runs once when the state begins, also the first one at the start of the game.
	on_enter: (name: string, state: string) -> System,
	on_exit: (name: string, state: string) -> System,
	on_player_joined: (name: string) -> System,
	--- The engine's system that moves the characters of players by their input, named "player_character_input".
	player_character_input: () -> System,

	position: (x: number, y: number, z: number) -> WorldPosition,
	--- The direction that a rotation (degrees: pitch, yaw, roll) looks in; -Z without one.
	forward_of: (rotation: vector) -> vector,
	--- The rotation that looks in a direction.
	rotation_toward: (direction: vector) -> vector,

