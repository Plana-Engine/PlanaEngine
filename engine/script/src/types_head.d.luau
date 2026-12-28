--- Written by `plana --game <NAME> --check-scripts`: all that a script in content/scripts/ can use besides Luau's own
--- libraries. Look up a component, request or message as `export type <Name>Fields`.

--- A link to an entity. Keep it in a component; `query:get(entity)` gives nil once the entity is gone.
declare extern type Entity with
	Id: string
	function __eq(self, other: Entity): boolean
end
--- A place in the world. The difference of two is a `vector`; a place plus a `vector` is a place.
declare extern type WorldPosition with
	x: number
	y: number
	z: number
	function __sub(self, other: WorldPosition): vector
	function __add(self, offset: vector): WorldPosition
	function __eq(self, other: WorldPosition): boolean
	function distance_to(self, other: WorldPosition): number
	function horizontal_distance_to(self, other: WorldPosition): number
end

export type Component<T> = { read _component: T }
export type AnyComponent = { read _component: any }
--- A resource or a tuning.
export type Readable<T> = { read _value: T }
export type Resource<T> = { read _value: T, read _resource: true }
export type Tuning<T> = { read _value: T, read _tuning: true }
export type Request<T> = { read _request: T }
export type Message<T> = { read _message: T }
