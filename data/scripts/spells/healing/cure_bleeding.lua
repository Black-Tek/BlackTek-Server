local combat = Combat(HealingCombats.CureBleeding)

local spell = Spell(SPELL_INSTANT)

function spell.onCastSpell(creature, variant)
	creature:removeCondition(CONDITION_BLEEDING)
	return combat:execute(creature, variant)
end

spell:group("healing")
spell:id(144)
spell:name("Cure Bleeding")
spell:words("exana kor")
spell:level(45)
spell:mana(30)
spell:isAggressive(false)
spell:isSelfTarget(true)
spell:cooldown(6000)
spell:groupCooldown(1000)
spell:vocation("druid;true", "knight;true", "elder druid;true", "elite knight;true")
spell:register()
