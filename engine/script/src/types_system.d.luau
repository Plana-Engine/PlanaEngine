
--- What `system:messages(M)` gives.
export type Messages<T> = {
	--- The messages since the last run of the system's stage.
	list: (self: Messages<T>) -> { T },
}
export type MessageWriter<T> = { write: (self: MessageWriter<T>, fields: T) -> () }
export type Sender<T> = { send: (self: Sender<T>, fields: T) -> () }
export type Time = {
	--- Seconds of this tick; 0 while the game is paused.
	read DeltaSec: number,
	read Tick: number,
}
export type SpawnOptions = {
	Position: WorldPosition?,
	--- Degrees: pitch, yaw, roll.
	Rotation: vector?,
	Scale: vector?,
	Name: string?,
	Parent: Entity?,
}
--- They happen at the end of the system's stage, not at once.
export type Commands = {
	--- The entity can be kept in a component at once; its components are there from the next stage on.
	spawn_prefab: (self: Commands, path: string, options: SpawnOptions?) -> Entity,
	despawn: (self: Commands, entity: Entity) -> (),
	--- Adds the component, or replaces it: fields left out have their defaults.
	insert: (self: Commands, entity: Entity, component: AnyComponent, fields: { [string]: any }?) -> (),
	remove: (self: Commands, entity: Entity, component: AnyComponent) -> (),
}
export type RaycastHit = {
	read Entity: Entity,
	read Position: WorldPosition,
	read Normal: vector,
	read DistanceM: number,
}
export type Physics = {
	--- The first collider on the way, or nil. Entities in `ignore` do not count.
	raycast: (
		self: Physics,
		from: WorldPosition,
		direction: vector,
		max_distance_m: number,
		ignore: { Entity }?
	) -> RaycastHit?,
	--- What stands between two places, or nil. Name in `ignore` what stands at the places themselves.
	raycast_between: (self: Physics, from: WorldPosition, to: WorldPosition, ignore: { Entity }?) -> RaycastHit?,
}
export type RandomStream = {
	number: (self: RandomStream, low: number, high: number) -> number,
	integer: (self: RandomStream, low: number, high: number) -> number,
}
--- The same numbers whenever this tick runs again, as replays need.
export type Random = { stream: (self: Random, entity: Entity, salt: number?) -> RandomStream }
--- A player is an entity of its own that controls a character.
export type Players = {
	--- All players, by slot.
	list: (self: Players) -> { Entity },
	--- The character of a player.
	controlled_by: (self: Players, player: Entity) -> Entity?,
	--- The player of a character.
	controlling: (self: Players, character: Entity) -> Entity?,
}
--- Input of a player (`players:list()`), by the actions and axes of tuning/input_bindings.json.
export type Input = {
	--- In this tick only.
	pressed: (self: Input, player: Entity, action: string) -> boolean,
	down: (self: Input, player: Entity, action: string) -> boolean,
	released: (self: Input, player: Entity, action: string) -> boolean,
	axis: (self: Input, player: Entity, axis: string) -> number,
	--- x is right, y is forward.
	move: (self: Input, player: Entity) -> vector,
	look: (self: Input, player: Entity) -> vector,
}
export type PlayerSpawns = {
	--- The players that joined in this tick, for `plana.on_player_joined`.
	joining: (self: PlayerSpawns) -> { Entity },
	--- Gives the player a character at a PlayerStart.
	spawn_at_start: (self: PlayerSpawns, player: Entity, prefab: string) -> (),
}
--- A system asks for all that it uses before `run`, so that the engine knows in which order systems run: after those that
--- write what it reads.
export type System = {
	--- `plana.write(C)` to change a component, `plana.optional(C)` for one that may be missing.
	query: QueryFunction,
	read: <T>(self: System, resource: Readable<T>) -> T,
	write: <T>(self: System, resource: Resource<T>) -> T,
	messages: <T>(self: System, message: Message<T>) -> Messages<T>,
	message_writer: <T>(self: System, message: Message<T>) -> MessageWriter<T>,
	sender: <T>(self: System, request: Request<T>) -> Sender<T>,
	commands: (self: System) -> Commands,
	time: (self: System) -> Time,
	physics: (self: System) -> Physics,
	random: (self: System) -> Random,
	players: (self: System) -> Players,
	input: (self: System) -> Input,
	player_spawns: (self: System) -> PlayerSpawns,
	--- By the name of another system of the game, for an order that the data does not give.
	after: (self: System, name: string) -> System,
	before: (self: System, name: string) -> System,
	--- Runs only in this game state.
	only_in: (self: System, state: string) -> System,
	--- What the system does in every tick.
	run: (self: System, run: () -> ()) -> (),
}

--- What a test in tests/ plays with.
export type Held = {
	--- x is right, y is forward.
	Move: vector?,
	Look: vector?,
	--- As in tuning/input_bindings.json: "KeyE", "Space", "LeftShift".
	Keys: { string }?,
}
export type Play = {
	ticks: (self: Play, count: number) -> (),
	hold: (self: Play, ticks: number, held: Held) -> (),
	find: (self: Play, name: string) -> Entity?,
	--- The character of the first player.
	character: (self: Play) -> Entity,
	--- A copy of the component's fields, or nil.
	get: <T>(self: Play, entity: Entity, component: Component<T>) -> T?,
	set: (self: Play, entity: Entity, component: AnyComponent, fields: { [string]: any }) -> (),
	--- How many entities have the component.
	count: (self: Play, component: AnyComponent) -> number,
	--- A copy of the resource's or tuning's fields.
	resource: <T>(self: Play, resource: Readable<T>) -> T,
	set_resource: <T>(self: Play, resource: Resource<T>, fields: { [string]: any }) -> (),
	send: <T>(self: Play, request: Request<T>, fields: T) -> (),
	teleport: (self: Play, entity: Entity, position: WorldPosition) -> (),
	--- The game state.
	state: (self: Play) -> string?,
	--- The files of the UI screens that are open.
	screens: (self: Play) -> { string },
}
--- Only in tests/: each test plays the game from its start.
declare function test(name: string, body: (play: Play) -> ()): ()
declare function check(condition: any, message: string?): ()

