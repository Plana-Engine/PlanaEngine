--!strict
--- The player lights lamps with `interact`; each goes out again after a while.

local flow = require("./flow")

local Lamp = plana.component("Lamp", { BurnsForSec = plana.field(0, { doc = "Seconds left; 0 is out", at_least = 0 }) })
local LampLit = plana.message("LampLit", { Lamp = plana.entity_field(), Player = plana.entity_field() })

local light_lamps = plana.system("light_lamps", "Gameplay"):only_in("Playing")
do
	local rules = light_lamps:read(flow.LampRules)
	local lamps = light_lamps:query(plana.write(Lamp), plana.Transform)
	local places = light_lamps:query(plana.Transform)
	local lit = light_lamps:message_writer(LampLit)
	local input, players, physics = light_lamps:input(), light_lamps:players(), light_lamps:physics()

	light_lamps:run(function()
		for _, player in players:list() do
			local character = players:controlled_by(player)
			local standing = places:get(character)
			if not character or not standing or not input:pressed(player, "interact") then
				continue
			end
			-- The position of a character is at its feet, from where the floor would be in the way.
			local chest = standing.Position + vector.create(0, 1, 0)
			for entity, lamp, place in lamps:each() do
				local is_near = place.Position:distance_to(standing.Position) <= rules.ReachM
				if is_near and not physics:raycast_between(chest, place.Position, { character, entity }) then
					lamp.BurnsForSec = rules.BurnSec
					lit:write({ Lamp = entity, Player = player })
				end
			end
		end
	end)
end

local burn_down = plana.system("burn_down", "Gameplay"):only_in("Playing"):after("light_lamps"):before("end_round")
do
	local time = burn_down:time()
	local lamps = burn_down:query(plana.write(Lamp))
	local round = burn_down:write(flow.Round)

	burn_down:run(function()
		local burning = 0
		for _, lamp in lamps:each() do
			lamp.BurnsForSec = math.max(0, lamp.BurnsForSec - time.DeltaSec)
			if lamp.BurnsForSec > 0 then
				burning += 1
			end
		end
		round.LampsLit = burning
		round.LampCount = lamps:count()
	end)
end

--- Each lamp comes from a prefab at the start of the round and goes with the state.
local place_lamps = plana.on_enter("place_lamps", "Playing")
do
	local commands = place_lamps:commands()

	place_lamps:run(function()
		for index, x in { -1.5, 0, 1.5 } do
			local lamp = commands:spawn_prefab("game://prefabs/lamp.prefab.json", {
				Name = `Lamp{index}`,
				Position = plana.position(x, 0.5, -3),
			})
			commands:insert(lamp, plana.DespawnOnExit, { State = "Playing" })
		end
	end)
end

return { Lamp = Lamp, LampLit = LampLit }
