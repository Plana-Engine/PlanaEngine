--!strict

test("the player starts at the player start and walks", function(play)
	play:ticks(1)
	local character = play:character()
	play:hold(60, { Move = vector.create(0, 1) })
	local place = assert(play:get(character, plana.Transform)).Position
	check(place.z < -0.5 and place.y > -0.1, `the character is at {place}`)
end)
