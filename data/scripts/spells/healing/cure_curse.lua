local combat = Combat(HealingCombats.CureCurse)

local spell = Spell(SPELL_INSTANT)

function spell.onCastSpell(creature, variant)
	creature:removeCondition(CONDITION_CURSED)
	return combat:execute(creature, variant)
end

spell:group("healing")
spell:id(147)
spell:name("Cure Curse")
spell:words("exana mort")
spell:level(80)
spell:mana(40)
spell:isAggressive(false)
spell:isSelfTarget(true)
spell:cooldown(6000)
spell:groupCooldown(1000)
spell:vocation("paladin;true", "royal paladin;true")
spell:register()
