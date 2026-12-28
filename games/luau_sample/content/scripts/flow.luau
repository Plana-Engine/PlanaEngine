--!strict
--- The states of the game and its round: all lamps must burn at the same time.

plana.states({ "Playing", "Lit" })
plana.screen("Playing", "game://ui/playing.ui.json")
plana.screen("Lit", "game://ui/lit.ui.json")

local Round = plana.resource("Round", { LampsLit = 0, LampCount = 0 }, "Reset")
local LampRules = plana.tuning("lamp_rules", {
	BurnSec = plana.field(20, { doc = "How long a lamp burns", at_least = 1 }),
	ReachM = plana.field(1.5, { doc = "How near the player must be to light a lamp", at_least = 0.5 }),
})

local end_round = plana.system("end_round", "Gameplay"):only_in("Playing")
local round = end_round:read(Round)
local state = end_round:sender(plana.GameStateChangeRequest)
end_round:run(function()
	if round.LampCount > 0 and round.LampsLit == round.LampCount then
		state:send({ Next = "Lit" })
	end
end)

return { Round = Round, LampRules = LampRules }
