registerMonsterType = {}
setmetatable(
	registerMonsterType,
	{
		__call = function(self, mtype, mask)
			for _, parse in pairs(self) do
				parse(mtype, mask)
			end
		end
	}
)

MonsterType.register = function(self, mask)
	return registerMonsterType(self, mask)
end

registerMonsterType.name = function(mtype, mask)
	if mask.name then
		mtype:name(mask.name)
	end
end

registerMonsterType.description = function(mtype, mask)
	if mask.description then
		mtype:nameDescription(mask.description)
	end
end

registerMonsterType.experience = function(mtype, mask)
	if mask.experience then
		mtype:experience(mask.experience)
	end
end

registerMonsterType.skull = function(mtype, mask)
	if mask.skull then
		mtype:skull(mask.skull)
	end
end

registerMonsterType.outfit = function(mtype, mask)
	if mask.outfit then
		mtype:outfit(mask.outfit)
	end
end

registerMonsterType.maxHealth = function(mtype, mask)
	if mask.maxHealth then
		mtype:maxHealth(mask.maxHealth)
	elseif mask.health then
		-- If only health is set, use it as max
		mtype:maxHealth(mask.health)
	end
end

registerMonsterType.health = function(mtype, mask)
	if mask.health then
		mtype:health(mask.health)
	end
end

registerMonsterType.runHealth = function(mtype, mask)
	if mask.runHealth then
		mtype:runHealth(mask.runHealth)
	end
end

registerMonsterType.maxSummons = function(mtype, mask)
	if mask.maxSummons then
		mtype:maxSummons(mask.maxSummons)
	end
end

registerMonsterType.race = function(mtype, mask)
	if mask.race then
		mtype:race(mask.race)
	end
end

registerMonsterType.manaCost = function(mtype, mask)
	if mask.manaCost then
		mtype:manaCost(mask.manaCost)
	end
end

registerMonsterType.speed = function(mtype, mask)
	if mask.speed then
		mtype:baseSpeed(mask.speed)
	end
end

registerMonsterType.corpse = function(mtype, mask)
	if mask.corpse then
		mtype:corpseId(mask.corpse)
	end
end

registerMonsterType.flags = function(mtype, mask)
	if not mask.flags then
		return
	end

	local flags = mask.flags

	if flags.summonable ~= nil then
		mtype:isSummonable(flags.summonable)
	end
	if flags.attackable ~= nil then
		mtype:isAttackable(flags.attackable)
	end
	if flags.hostile ~= nil then
		mtype:isHostile(flags.hostile)
	end
	if flags.challengeable ~= nil then
		mtype:isChallengeable(flags.challengeable)
	end
	if flags.convinceable ~= nil then
		mtype:isConvinceable(flags.convinceable)
	end
	if flags.ignoreSpawnBlock ~= nil then
		mtype:isIgnoringSpawnBlock(flags.ignoreSpawnBlock)
	end
	if flags.illusionable ~= nil then
		mtype:isIllusionable(flags.illusionable)
	end
	if flags.pushable ~= nil then
		mtype:isPushable(flags.pushable)
	end
	if flags.canPushItems ~= nil then
		mtype:canPushItems(flags.canPushItems)
	end
	if flags.canPushCreatures ~= nil then
		mtype:canPushCreatures(flags.canPushCreatures)
		-- Monsters that push creatures shouldn't be pushable
		if flags.canPushCreatures and flags.pushable == nil then
			mtype:isPushable(false)
		end
	end
	if flags.healthHidden ~= nil then
		mtype:isHealthHidden(flags.healthHidden)
	end
	if flags.boss ~= nil then
		mtype:isBoss(flags.boss)
	end

	if flags.canWalkOnEnergy ~= nil then
		mtype:canWalkOnEnergy(flags.canWalkOnEnergy)
	end
	if flags.canWalkOnFire ~= nil then
		mtype:canWalkOnFire(flags.canWalkOnFire)
	end
	if flags.canWalkOnPoison ~= nil then
		mtype:canWalkOnPoison(flags.canWalkOnPoison)
	end
end

registerMonsterType.targetDistance = function(mtype, mask)
	if mask.targetDistance then
		mtype:targetDistance(mask.targetDistance)
	end
end

registerMonsterType.staticAttackChance = function(mtype, mask)
	if mask.staticAttackChance then
		mtype:staticAttackChance(mask.staticAttackChance)
	end
end

registerMonsterType.light = function(mtype, mask)
	if mask.light then
		mtype:light(mask.light.color or 0, mask.light.level or 0)
	end
end

registerMonsterType.changeTarget = function(mtype, mask)
	if not mask.changeTarget then
		return
	end

	if mask.changeTarget.chance then
		mtype:changeTargetChance(mask.changeTarget.chance)
	end
	if mask.changeTarget.interval then
		mtype:changeTargetSpeed(mask.changeTarget.interval)
	end
end

registerMonsterType.voices = function(mtype, mask)
	if type(mask.voices) ~= "table" then
		return
	end

	local interval = mask.voices.interval
	local chance = mask.voices.chance

	for k, v in pairs(mask.voices) do
		if type(v) == "table" then
			mtype:addVoice(v.text, interval, chance, v.yell)
		end
	end
end

registerMonsterType.summons = function(mtype, mask)
	if type(mask.summons) ~= "table" then
		return
	end

	for _, v in pairs(mask.summons) do
		mtype:addSummon(
			v.name,
			v.interval,
			v.chance,
			v.max or 0,
			v.effect or CONST_ME_TELEPORT,
			v.masterEffect or CONST_ME_NONE,
			v.summonable
		)
	end
end

registerMonsterType.thinkLevel = function(mtype, mask)
	if mask.thinkLevel ~= nil then
		mtype:thinkLevel(mask.thinkLevel)
	end
end

registerMonsterType.temperament = function(mtype, mask)
	if mask.temperament ~= nil then
		mtype:temperament(mask.temperament)
	end
end

registerMonsterType.vision = function(mtype, mask)
	if mask.vision ~= nil then
		mtype:vision(mask.vision)
	end
end

registerMonsterType.territoryRange = function(mtype, mask)
	if mask.territoryRange ~= nil then
		mtype:territoryRange(mask.territoryRange)
	end
end

registerMonsterType.searchType = function(mtype, mask)
	if mask.searchType ~= nil then
		mtype:searchType(mask.searchType)
	end
end

registerMonsterType.friends = function(mtype, mask)
	if type(mask.friends) == "table" then
		mtype:friends(mask.friends)
	end
end

registerMonsterType.targetPriority = function(mtype, mask)
	if type(mask.targetPriority) == "table" then
		mtype:targetPriority(mask.targetPriority)
	end
end

registerMonsterType.behaviorFlags = function(mtype, mask)
	if type(mask.behaviorFlags) == "table" then
		mtype:behaviorFlags(mask.behaviorFlags)
	end
end

registerMonsterType.isAlpha = function(mtype, mask)
	if mask.isAlpha ~= nil then
		mtype:isAlpha(mask.isAlpha)
	end
end

registerMonsterType.events = function(mtype, mask)
	if type(mask.events) ~= "table" then
		return
	end

	for _, v in pairs(mask.events) do
		mtype:registerEvent(v)
	end
end

registerMonsterType.loot = function(mtype, mask)
	if type(mask.loot) ~= "table" then
		return
	end

	local lootError = false

	for _, loot in pairs(mask.loot) do
		local parent = Loot()

		if not parent:setId(loot.id) then
			lootError = true
		end

		if loot.chance then
			parent:setChance(loot.chance)
		end
		if loot.maxCount then
			parent:setMaxCount(loot.maxCount)
		end
		if loot.aid or loot.actionId then
			parent:setActionId(loot.aid or loot.actionId)
		end

		local charges = loot.charges or ItemType(loot.id):getCharges()
		if loot.subType or loot.charges then
			parent:setSubType(loot.subType or charges)
		else
			parent:setSubType(charges)
		end

		if loot.text or loot.description then
			parent:setDescription(loot.text or loot.description)
		end

		if loot.child then
			for _, children in pairs(loot.child) do
				local child = Loot()

				if not child:setId(children.id) then
					lootError = true
				end

				if children.chance then
					child:setChance(children.chance)
				end
				if children.maxCount then
					child:setMaxCount(children.maxCount)
				end
				if children.aid or children.actionId then
					child:setActionId(children.aid or children.actionId)
				end

				local charges = children.charges or ItemType(children.id):getCharges()
				if children.subType or children.charges then
					child:setSubType(children.subType or charges)
				else
					child:setSubType(charges)
				end

				if children.text or children.description then
					child:setDescription(children.text or children.description)
				end

				parent:addChildLoot(child)
			end
		end

		mtype:addLoot(parent)
	end

	if lootError then
		print('[Warning] Monster "' .. mtype:name() .. '" has invalid loot IDs')
	end
end

registerMonsterType.elements = function(mtype, mask)
	if type(mask.elements) ~= "table" then
		return
	end

	for _, element in pairs(mask.elements) do
		if element.type and element.percent then
			mtype:addElement(element.type, element.percent)
		end
	end
end

registerMonsterType.immunities = function(mtype, mask)
	if type(mask.immunities) ~= "table" then
		return
	end

	for _, immunity in pairs(mask.immunities) do
		if immunity.type then
			if immunity.combat then
				mtype:combatImmunities(immunity.type)
			end
			if immunity.condition then
				mtype:conditionImmunities(immunity.type)
			end
		end
	end
end

local COMBAT_ABILITY_NAMES =
{
	physical = true, energy = true, fire = true, earth = true, poison = true,
	drown = true, ice = true, holy = true, death = true, lifedrain = true,
	manadrain = true, healing = true, combat = true, condition = true
}

local CONDITION_ABILITY_NAMES =
{
	poisoncondition   = CONDITION_POISON,
	earthcondition    = CONDITION_POISON,
	firecondition     = CONDITION_FIRE,
	energycondition   = CONDITION_ENERGY,
	bleedcondition    = CONDITION_BLEEDING,
	drowncondition    = CONDITION_DROWN,
	cursecondition    = CONDITION_CURSED,
	cursedcondition   = CONDITION_CURSED,
	dazzledcondition  = CONDITION_DAZZLED,
	freezecondition   = CONDITION_FREEZING,
	freezingcondition = CONDITION_FREEZING
}

local FIELD_ABILITY_NAMES =
{
	firefield = "fire", poisonfield = "poison", energyfield = "energy"
}

local function AbilityTableToCondition(ability)
	local condition = ability.condition

	if type(condition) == "table" and condition.type then
		return MonsterCondition.damage(
			condition.type,
			condition.minDamage or 0,
			condition.maxDamage or 0,
			condition.startDamage or 0,
			condition.interval or 2000
		)
	end

	local name = ability.name

	if CONDITION_ABILITY_NAMES[name] then
		return MonsterCondition.damage(
			CONDITION_ABILITY_NAMES[name],
			ability.minDamage or 0,
			ability.maxDamage or 0,
			ability.startDamage or 0,
			ability.tick or ability.conditionInterval or 2000
		)
	end

	if name == "speed" or name == "paralyze" or name == "haste" then
		local speed = ability.speed
		local minimum = 0
		local maximum = 0

		if type(speed) == "number" then
			minimum = speed
			maximum = speed
		elseif type(speed) == "table" then
			minimum = speed.min or 0
			maximum = speed.max or 0
		end

		return MonsterCondition.speed(minimum, maximum, ability.duration or 10000)
	end

	if name == "outfit" then
		return MonsterCondition.outfit(ability.outfit or ability.monster or ability.item, ability.duration or 10000)
	end

	if name == "drunk" then
		return MonsterCondition.drunk(ability.duration or 10000, ability.drunkenness or 25)
	end

	if name == "invisible" then
		return MonsterCondition.invisible(ability.duration or 10000)
	end

	return nil
end

local function AbilityTableToObject(ability, monsterName)
	local name = ability.name

	if not name then
		if ability.script then
			return MonsterSpellCast
			{
				script = ability.script,
				interval = ability.interval,
				chance = ability.chance,
				range = ability.range,
				minimum = ability.minDamage,
				maximum = ability.maxDamage,
				needsTarget = ability.target,
				needsDirection = ability.direction
			}
		end

		return nil
	end

	if name == "melee" then
		local minDamage = ability.minDamage
		local maxDamage = ability.maxDamage

		if (ability.attack ~= nil or ability.skill ~= nil) and minDamage == nil and maxDamage == nil then
			print(('[Warning - registerMonsterType] Deprecated melee attack/skill formula on monster "%s"; use minDamage/maxDamage instead.'):format(monsterName or "unknown"))
			local attack = ability.attack or 0
			local skill = ability.skill or 0
			minDamage = 0
			maxDamage = -math.ceil((skill * (attack * 0.05)) + (attack * 0.5))
		end

		if ability.radius ~= nil or ability.length ~= nil then
			return MonsterAbility
			{
				damageType = "physical",
				melee = true,
				minimum = minDamage,
				maximum = maxDamage,
				interval = ability.interval,
				chance = ability.chance,
				range = ability.range or 1,
				radius = ability.radius,
				length = ability.length,
				spread = ability.spread,
				effect = ability.effect,
				shootEffect = ability.shootEffect,
				needsTarget = ability.target,
				condition = AbilityTableToCondition(ability)
			}
		end

		return MonsterBasicAttack
		{
			minimum = minDamage,
			maximum = maxDamage,
			interval = ability.interval,
			chance = ability.chance,
			effect = ability.effect,
			condition = AbilityTableToCondition(ability)
		}
	end

	if name == "effect" then
		return MonsterAbility
		{
			interval = ability.interval,
			chance = ability.chance,
			range = ability.range,
			radius = ability.radius,
			length = ability.length,
			spread = ability.spread,
			effect = ability.effect,
			shootEffect = ability.shootEffect,
			needsTarget = ability.target
		}
	end

	if FIELD_ABILITY_NAMES[name] then
		local hasArea = ability.radius ~= nil or ability.length ~= nil
		local needsTarget = ability.target
		if needsTarget == nil and not hasArea then
			needsTarget = true
		end

		return MonsterField
		{
			item = FIELD_ABILITY_NAMES[name],
			interval = ability.interval,
			chance = ability.chance,
			range = ability.range,
			radius = ability.radius,
			length = ability.length,
			spread = ability.spread,
			effect = ability.effect,
			shootEffect = ability.shootEffect,
			needsTarget = needsTarget
		}
	end

	local condition = AbilityTableToCondition(ability)

	if COMBAT_ABILITY_NAMES[name] or CONDITION_ABILITY_NAMES[name] or condition then
		local isConditionOnly = CONDITION_ABILITY_NAMES[name] ~= nil
		return MonsterAbility
		{
			damageType = isConditionOnly and nil or (ability.type or (COMBAT_ABILITY_NAMES[name] and name or nil)),
			minimum = isConditionOnly and 0 or ability.minDamage,
			maximum = isConditionOnly and 0 or ability.maxDamage,
			interval = ability.interval,
			chance = ability.chance,
			range = ability.range,
			radius = ability.radius,
			length = ability.length,
			spread = ability.spread,
			effect = ability.effect,
			shootEffect = ability.shootEffect,
			needsTarget = ability.target,
			condition = condition
		}
	end

	return MonsterSpellCast
	{
		spell = name,
		interval = ability.interval,
		chance = ability.chance,
		range = ability.range,
		minimum = ability.minDamage,
		maximum = ability.maxDamage,
		needsTarget = ability.target,
		needsDirection = ability.direction
	}
end

registerMonsterType.attacks = function(mtype, mask)
	if type(mask.attacks) ~= "table" then
		return
	end

	local monsterName = mtype:name()
	for _, attack in pairs(mask.attacks) do
		local object = AbilityTableToObject(attack, monsterName)

		if object then
			mtype:addAttack(object)
		end
	end
end

registerMonsterType.defenses = function(mtype, mask)
	if type(mask.defenses) ~= "table" then
		return
	end

	if mask.defenses.defense then
		mtype:defense(mask.defenses.defense)
	end
	if mask.defenses.armor then
		mtype:armor(mask.defenses.armor)
	end

	local monsterName = mtype:name()
	for _, defense in pairs(mask.defenses) do
		if type(defense) == "table" then
			local object = AbilityTableToObject(defense, monsterName)

			if object then
				mtype:addDefense(object)
			end
		end
	end
end
