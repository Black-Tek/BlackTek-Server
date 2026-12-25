local combat = Combat(SupportCombats.CancelInvisibility)

local spell = Spell(SPELL_INSTANT)

function spell.onCastSpell(creature, variant)
	for _, target in ipairs(combat:getTargets(creature, variant)) do
		if target ~= creature then
			target:removeCondition(CONDITION_INVISIBLE)
		end
	end
	return combat:execute(creature, variant)
end

spell:group("support")
spell:id(90)
spell:name("Cancel Invisibility")
spell:words("exana ina")
spell:level(26)
spell:mana(200)
spell:isAggressive(false)
spell:isSelfTarget(true)
spell:cooldown(2000)
spell:groupCooldown(2000)
spell:vocation("paladin;true", "royal paladin;true")
spell:register()
