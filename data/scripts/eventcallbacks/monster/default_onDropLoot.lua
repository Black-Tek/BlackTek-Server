local ec = EventCallback

ec.onDropLoot = function(self, corpse)
	if configManager.getNumber(configKeys.RATE_LOOT) == 0 then
		return
	end

	local player = Player(corpse:getCorpseOwner())
	local mType = self:getType()
	if not player or player:getStamina() > 840 then
		-- Base loot items are pre-rolled on the monster using its xorshift64 PRNG
		-- and transferred into `corpse` before this callback runs. Custom callbacks
		-- can still inspect, modify, or add items to `corpse` here.
		if player then
			local text = ("Loot of %s: %s"):format(mType:getNameDescription(), corpse:getContentDescription())
			local party = player:getParty()
			if party then
				party:broadcastPartyLoot(text)
			else
				player:sendTextMessage(MESSAGE_LOOT, text)
			end
		end
	else
		-- Clear pre-populated loot when the killer has low stamina.
		for i = corpse:getSize() - 1, 0, -1 do
			local item = corpse:getItem(i)
			if item then
				item:remove()
			end
		end

		local text = ("Loot of %s: nothing (due to low stamina)"):format(mType:getNameDescription())
		local party = player:getParty()
		if party then
			party:broadcastPartyLoot(text)
		else
			player:sendTextMessage(MESSAGE_LOOT, text)
		end
	end
end

ec:register()
