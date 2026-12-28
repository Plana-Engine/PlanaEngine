# Games in Luau

The rules of a game can be Luau scripts instead of Rust: `content/scripts/*.luau` define components, resources and systems, and run in the engine's own scheduler with its physics, navigation, sound, UI, saves and replays.
Nothing is compiled: change a file and start the game again.
[games/luau_sample](../games/luau_sample) is a whole small game to copy from.

```bash
plana=target/debug/plana
$plana --new-game games/<name> --luau --display-name "My Game"   # a floor, a player who walks, one script, one test
$plana --game <name> --check-scripts     # compares every name, field and value with its type; under 1 s
$plana --game <name> --test [PART]       # the check, then the tests whose name contains PART, or all
$plana --game <name> --mcp               # play and inspect it as an agent; --rpc for single requests, --help for the rest
```

`--check-scripts` writes `scratch/luau/plana.d.luau`: **everything a script can use, with its fields and descriptions**.
Search it instead of the Rust sources: `grep -n -A20 "export type CharacterMoveInputFields" scratch/luau/plana.d.luau`.

## Files

- `content/scripts/*.luau`: all are loaded at the start, in the order of their names; the folder has no subfolders.
  A script gives others what it defines with `return { Lamp = Lamp }`, and they take it with `require("./lamps")`.
- `content/tuning/<name>.json`: other values for the `plana.tuning` of that name, such as `lamp_rules`: `{ "SchemaVersion": 1, "Values": { "BurnSec": 12 } }`.
- `content/scenes`, `prefabs`, `ui`, `localization`, `playtests`: as in every game. Prefabs hold the components of scripts by their name: `"Lamp": { "BurnsForSec": 3 }`.
- `tests/*.luau`: `test(name, function(play) ... end)` and `check(condition, message)`; each test plays the game from its start.
  Three more tests run by themselves: all JSON files are right, a replay is the same at every frame rate, and the order of the systems is clear.
- Every file starts with `--!strict`.

## Data

```lua
local Lamp = plana.component("Lamp", { BurnsForSec = 0, Owner = plana.entity_field() })  -- on entities
local Round = plana.resource("Round", { LampsLit = 0 }, "Reset")                          -- one for the game
local LampRules = plana.tuning("lamp_rules", { BurnSec = plana.field(20, { at_least = 1 }) }) -- balance, only read
local LampLit = plana.message("LampLit", { Lamp = plana.entity_field() })                 -- something happened
```

- The default value gives a field its type. Fields are PascalCase with their unit, as in the JSON files.
- **Everything that a later tick needs is in a component or resource**, never in a `local` of the script or an upvalue: saves, rewind and replays know only those.
- A `Vec3` is a `vector` (`vector.create(x, y, z)`, `vector.magnitude`), a rotation a `vector` of degrees (pitch, yaw, roll), a place in the world a `WorldPosition` (`plana.position(x, y, z)`): `a - b` is a `vector`, `a + vector` a place, `a:distance_to(b)` meters.
- A link to an entity is an `Entity` or nil; `query:get(entity)` gives nil once it is gone.
- Lists and tables read from a field are read-only copies: build a new one and assign it.

## Systems

```lua
local burn_down = plana.system("burn_down", "Gameplay"):only_in("Playing"):before("end_round")
local time = burn_down:time()
local lamps = burn_down:query(plana.write(Lamp), plana.Transform)
burn_down:run(function()
	for entity, lamp, place in lamps:each() do
		lamp.BurnsForSec = math.max(0, lamp.BurnsForSec - time.DeltaSec)
	end
end)
```

- A system asks for all that it uses **before** `run` and uses it only in its own function; by that the engine knows what it reads and writes, and runs it after the systems of its stage that write what it reads.
  Where two systems write the same or each reads what the other writes, say `:after("name")` or `:before("name")`; the start of the game names what is unclear.
- Stages of a tick: `Input` (input and AI into what characters should do), `PrePhysics`, `Physics`, `PostPhysics`, `Gameplay` (the rules), `Animation`.
- `plana.write(C)` for a component that the system changes, `plana.optional(C)` for one that may be missing, `query:with(C)` and `query:without(C)` for one that only filters.
- `system:commands()` spawns, despawns, adds and removes at the end of the stage. `system:sender(plana.TeleportRequest)` asks an engine module for something. `system:messages(plana.SensorEnteredMessage)` reads what happened.
- Time comes from `system:time()`, chance from `system:random()`, so that a replay is the same; Luau's own clock and `math.random` are not there.
- Never let a result depend on the order of `pairs` over a table with entities as keys; queries always go in the same order.
- An error in a system is logged with its file and line, that run of the system ends there and the game goes on. A test fails on it.

## Game flow

- `plana.states({ "Playing", "Won" })`; the first one starts by itself in a scene that has an entity with `GameStart`. Change it with `system:sender(plana.GameStateChangeRequest)` and `send({ Next = "Won" })`.
- `plana.on_enter(name, state)` and `plana.on_exit(name, state)` give a system that runs once at the change. `:only_in(state)` keeps a system out of the others.
- `plana.screen("Won", "game://ui/won.ui.json")` shows a screen in a state; it shows fields of resources with `UiBind` (`"From": "Round.LampsLit"`).
- `plana.on_player_joined(name)` with `player_spawns()` gives players their characters; `plana.player_character_input()` lets them walk.
- To start a scene anew, send `plana.SceneLoadRequest`; resources with `"Reset"` start anew with it.

## Not possible from Luau yet

Interaction rules (`Interactable` offers), what other machines of a multiplayer game see, and packages of a game with scripts.
