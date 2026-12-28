--!strict
local flow = require("../content/scripts/flow")
local lamps = require("../content/scripts/lamps")

test("a lamp near the player burns for the time of the rules", function(play)
	play:ticks(1)
	local lamp = assert(play:find("Lamp2"), "the round places the lamps")
	play:teleport(play:character(), plana.position(0, 0, -2))
	play:ticks(2)
	play:hold(1, { Keys = { "KeyE" } })
	check(play:resource(flow.Round).LampsLit == 1, `{play:resource(flow.Round).LampsLit} lamps burn`)

	play:set(lamp, lamps.Lamp, { BurnsForSec = 0.05 })
	play:ticks(5)
	check(play:resource(flow.Round).LampsLit == 0, "it is out again")
	check(play:state() == "Playing")
end)

test("the game is over when all lamps burn", function(play)
	play:ticks(1)
	for index = 1, 3 do
		play:set(assert(play:find(`Lamp{index}`)), lamps.Lamp, { BurnsForSec = 5 })
	end
	play:ticks(3)
	check(play:state() == "Lit", `the state is {play:state()}`)
	check(play:count(lamps.Lamp) == 0, "the lamps go with the state")
	check(play:screens()[1] == "game://ui/lit.ui.json")
end)
