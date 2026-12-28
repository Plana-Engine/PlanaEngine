--!strict
--- Gives every player who joins a character, and lets it walk by the player's input.

local spawn_players = plana.on_player_joined("spawn_players")
local spawns = spawn_players:player_spawns()
spawn_players:run(function()
	for _, player in spawns:joining() do
		spawns:spawn_at_start(player, "game://prefabs/player_character.prefab.json")
	end
end)

plana.player_character_input()

return nil
