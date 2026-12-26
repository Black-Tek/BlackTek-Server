/**
 * BlackTek Server Engine
 * https://github.com/Black-Tek/BlackTek-Server
 *
 * ============================================================================
 * COPYRIGHT & ATTRIBUTION NOTICE
 * ============================================================================
 *
 * Upstream Copyright:
 *   Copyright (C) The Forgotten Server Authors
 *   Governed by the GNU General Public License v2.0 (GPL-2.0)
 *
 * Modifications & BlackTek Core Additions:
 *   Copyright (C) 2024-2026 BlackTek (Author: Codinablack)
 *
 * ============================================================================
 * DUAL LICENSING & TRANSITION NOTICE
 * ============================================================================
 *
 * This file contains original code from The Forgotten Server alongside substantial
 * modifications and new architecture by BlackTek.
 *
 * To facilitate the project's long-term goal of transitioning the codebase to a
 * fully permissive MIT License:
 *
 * 1. All original TFS source lines remain governed by GPL-2.0.
 * 2. All contributions, modifications, and new additions authored by BlackTek
 *    are dual-licensed under both the MIT License and GPL-2.0.
 * 3. Downstream users distributing this combined codebase must comply with
 *    the GPL-2.0 requirements as long as original upstream TFS code remains.
 *
 * Once an individual module or file has been completely refactored or rewritten
 * such that no original TFS code remains, the file will be relicensed solely
 * under the MIT License.
 *
 * See licensing/original codebase/GNU-GPL (GPL-2.0) and licensing/License (MIT)
 * in the project root for the full texts.
 */

#include "monsters.h"

#include "otpch.h"

#include "combat.h"
#include "condition.h"
#include "configmanager.h"
#include "console.h"
#include "game.h"
#include "items.h"
#include "monster.h"
#include "script.h"
#include "spells.h"

#include <algorithm>
#include <ranges>

extern Game g_game;
extern Spells* g_spells;
extern Monsters g_monsters;
extern ConfigManager g_config;
extern Scripts* g_scripts;

gtl::flat_hash_map<std::string, SkillRegistry> monster_skills;

bool Monsters::addMonsterSkill(std::string monster_name, std::string_view skill_name, const std::shared_ptr<CustomSkill>& skill)
{
	auto& skillMap = monster_skills[monster_name];
	return skillMap.try_emplace(skill_name, skill).second;
}

std::optional<std::shared_ptr<CustomSkill>> Monsters::getMonsterSkill(std::string_view skill_name, std::string monster_name)
{
	if (auto it = monster_skills.find(monster_name); it != monster_skills.end())
	{
		const auto& skills = it->second;
		if (auto skillIt = skills.find(skill_name); skillIt != skills.end())
		{
			return skillIt->second;
		}
	}
	return std::nullopt;
}

SkillRegistry Monsters::getRegisteredSkills(std::string monster_name)
{
	if (auto it = monster_skills.find(monster_name); it != monster_skills.end())
	{
		return it->second;
	}
	return SkillRegistry();
}

bool MonsterType::loadCallback(LuaScriptInterface* scriptInterface)
{
	int32_t id = scriptInterface->getEvent();
	if (id == -1)
	{
		std::cout << "[Warning - MonsterType::loadCallback] Event not found. " << std::endl;
		return false;
	}

	info.scriptInterface = scriptInterface;
	if (info.eventType == MONSTERS_EVENT_APPEAR)
	{
		info.creatureAppearEvent = id;
	}
	else if (info.eventType == MONSTERS_EVENT_DISAPPEAR)
	{
		info.creatureDisappearEvent = id;
	}
	else if (info.eventType == MONSTERS_EVENT_MOVE)
	{
		info.creatureMoveEvent = id;
	}
	else if (info.eventType == MONSTERS_EVENT_SAY)
	{
		info.creatureSayEvent = id;
	}
	return true;
}

void MonsterType::loadLoot(LootBlock lootBlock)
{
	if (lootBlock.childLoot.empty())
	{
		auto it = std::find_if(info.lootItems.begin(), info.lootItems.end(),
			[&lootBlock](const LootBlock& block) { return block.id == lootBlock.id; });

		if (it == info.lootItems.end())
		{
			info.lootItems.push_back(std::move(lootBlock));
		}
	}
	else
	{
		info.lootItems.push_back(std::move(lootBlock));
	}
}

void MonsterType::Reset(const std::string& typeName)
{
	brain_snapshot.reset();
	info = MonsterInfo{};
	name = typeName;
	nameDescription = "a " + typeName;
	registeredName = asLowerCaseString(typeName);
}

namespace
{
	void AttachArea(const BlackTek::CombatHandle& combat, const uint8_t radius, const uint8_t length, const uint8_t spread)
	{
		if (radius == 0 and length == 0)
			return;

		auto area = std::make_unique<BlackTek::AreaCombat>();

		if (radius > 0)
			area->setupArea(radius);

		else
			area->setupArea(length, spread);

		combat->setArea(std::move(area));
	}

	void AttachCondition(const BlackTek::CombatHandle& combat, const MonsterType::ConditionRef reference, const MonsterType::ConditionTable& conditions, const bool aggressive)
	{
		using Kind = MonsterType::ConditionRef::Kind;

		switch (reference.kind)
		{
			case Kind::None:
				return;

			case Kind::Damage:
			{
				const auto& data = conditions.damage[reference.index];

				ConditionHandle condition = Condition::createCondition(CONDITIONID_COMBAT, data.type, -1, 0, false, 0, aggressive);

				if (not condition)
					return;

				condition->setParam(CONDITION_PARAM_TICKS, -1);
				condition->setParam(CONDITION_PARAM_MINVALUE, data.minimum);
				condition->setParam(CONDITION_PARAM_MAXVALUE, data.maximum);
				condition->setParam(CONDITION_PARAM_STARTVALUE, data.start);
				condition->setParam(CONDITION_PARAM_TICKINTERVAL, static_cast<int32_t>(data.tick_interval));
				condition->setParam(CONDITION_PARAM_FORCEUPDATE, 1);
				combat->AddCondition(std::move(condition));
				return;
			}

			case Kind::Speed:
			{
				const auto& data = conditions.speed[reference.index];
				const ConditionType_t type = (data.minimum + data.maximum) < 0 ? CONDITION_PARALYZE : CONDITION_HASTE;

				ConditionHandle condition = Condition::createCondition(CONDITIONID_COMBAT, type, data.duration, 0, false, 0, aggressive);

				if (not condition)
					return;

				static_cast<ConditionSpeed*>(condition.Get())->setFormulaVars(static_cast<float>(data.minimum) / 1000.0f, 0.0f, static_cast<float>(data.maximum) / 1000.0f, 0.0f);
				combat->AddCondition(std::move(condition));
				return;
			}

			case Kind::Outfit:
			{
				const auto& data = conditions.outfit[reference.index];
				Outfit_t resolvedOutfit = data.outfit;

				if (not data.monster_name.empty())
				{
					const MonsterType* sourceType = g_monsters.getMonsterType(data.monster_name);

					if (not sourceType)
					{
						BlackTek::Console::Warn("Monsters::AttachCondition: outfit ability references unknown monster '{}', outfit condition not attached", data.monster_name);
						return;
					}

					resolvedOutfit = sourceType->info.outfit;
				}

				if (resolvedOutfit.lookType == 0 and resolvedOutfit.lookTypeEx == 0)
				{
					BlackTek::Console::Warn("Monsters::AttachCondition: outfit ability has no outfit to apply, outfit condition not attached");
					return;
				}

				ConditionHandle condition = Condition::createCondition(CONDITIONID_COMBAT, CONDITION_OUTFIT, data.duration, 0, false, 0, aggressive);

				if (not condition)
					return;

				static_cast<ConditionOutfit*>(condition.Get())->setOutfit(resolvedOutfit);
				combat->AddCondition(std::move(condition));
				return;
			}

			case Kind::Drunk:
			{
				const auto& data = conditions.drunk[reference.index];

				if (ConditionHandle condition = Condition::createCondition(CONDITIONID_COMBAT, CONDITION_DRUNK, data.duration, data.level, false, 0, aggressive))
					combat->AddCondition(std::move(condition));

				return;
			}

			case Kind::Invisible:
			{
				const auto& data = conditions.invisible[reference.index];

				if (ConditionHandle condition = Condition::createCondition(CONDITIONID_COMBAT, CONDITION_INVISIBLE, data.duration, 0, false, 0, aggressive))
					combat->AddCondition(std::move(condition));

				return;
			}
		}
	}

	[[nodiscard]] MonsterType::CombatSpellPtr BuildAutoAttackSpell(const MonsterType::AutoAttack& attack, const MonsterType::ConditionTable& conditions, const bool melee)
	{
		const auto combat = BlackTek::g_combat_registry.Create();
		const auto spell = std::make_shared<CombatSpell>(combat, true, false);

		combat->SetConfig(BlackTek::Combat::Config::Aggressive);
		combat->SetDamageType(static_cast<uint16_t>(BlackTek::Combat::DamageType::Physical));

		if (melee)
		{
			combat->SetConfig(BlackTek::Combat::Config::BlockedByArmor);
			combat->SetConfig(BlackTek::Combat::Config::BlockedByDefense);
		}
		else
		{
			combat->SetDamageType(static_cast<uint16_t>(attack.damage_type));
		}

		if (attack.impact_effect != CONST_ME_NONE)
			combat->SetImpactEffect(static_cast<uint8_t>(attack.impact_effect));

		if (attack.shoot_effect != CONST_ANI_NONE)
			combat->SetDistanceEffect(static_cast<uint8_t>(attack.shoot_effect));

		AttachCondition(combat, attack.condition, conditions, true);
		return spell;
	}

	[[nodiscard]] MonsterType::CombatSpellPtr BuildAbilitySpell(const MonsterType::Ability& ability, const MonsterType::ConditionTable& conditions, const bool defensive)
	{
		const auto combat = BlackTek::g_combat_registry.Create();

		const bool needsDirection = ability.length > 0 and not ability.needs_target;
		const auto spell = std::make_shared<CombatSpell>(combat, ability.needs_target, needsDirection);

		const bool healing = ability.damage_type == COMBAT_HEALING;
		const bool damaging = ability.damage_type != COMBAT_UNDEFINEDDAMAGE;

		combat->SetDamageType(static_cast<uint16_t>(damaging ? ability.damage_type : COMBAT_NONE));

		if (not defensive and not healing)
			combat->SetConfig(BlackTek::Combat::Config::Aggressive);

		if (healing)
			combat->SetConfig(BlackTek::Combat::Config::HealthTarget);

		if (not damaging)
			combat->SetConfig(BlackTek::Combat::Config::IsUtility);

		if (ability.is_melee)
		{
			combat->SetConfig(BlackTek::Combat::Config::BlockedByArmor);
			combat->SetConfig(BlackTek::Combat::Config::BlockedByDefense);
		}

		if (ability.impact_effect != CONST_ME_NONE)
			combat->SetImpactEffect(static_cast<uint8_t>(ability.impact_effect));

		if (ability.shoot_effect != CONST_ANI_NONE)
			combat->SetDistanceEffect(static_cast<uint8_t>(ability.shoot_effect));

		AttachArea(combat, ability.radius, ability.length, ability.spread);
		AttachCondition(combat, ability.condition, conditions, not defensive);
		return spell;
	}

	[[nodiscard]] MonsterType::CombatSpellPtr BuildFieldSpell(const MonsterType::FieldCast& field, const bool defensive)
	{
		const auto combat = BlackTek::g_combat_registry.Create();

		const bool needsDirection = field.length > 0 and not field.needs_target;
		const auto spell = std::make_shared<CombatSpell>(combat, field.needs_target, needsDirection);

		combat->SetItemId(field.item_id);

		if (not defensive)
			combat->SetConfig(BlackTek::Combat::Config::Aggressive);

		if (field.impact_effect != CONST_ME_NONE)
			combat->SetImpactEffect(static_cast<uint8_t>(field.impact_effect));

		if (field.shoot_effect != CONST_ANI_NONE)
			combat->SetDistanceEffect(static_cast<uint8_t>(field.shoot_effect));

		AttachArea(combat, field.radius, field.length, field.spread);

		if (field.radius == 0 and field.length == 0 and field.needs_target)
		{
			auto area = std::make_unique<BlackTek::AreaCombat>();
			area->setupArea(0);
			combat->setArea(std::move(area));
		}

		return spell;
	}
}

MonsterType::BrainDataPtr MonsterType::BrainSnapshot()
{
	if (brain_snapshot)
		return brain_snapshot;

	auto data = std::make_shared<BrainData>();
	data->vision = info.vision;
	data->behavior = info.behavior;
	data->registered_name = registeredName.empty() ? asLowerCaseString(name) : registeredName;
	data->summons = info.summons;
	data->voices = info.voiceVector;
	data->max_summons = info.maxSummons;
	data->yell_chance = info.yellChance;
	data->yell_speed_ticks = info.yellSpeedTicks;
	data->change_target_speed = info.changeTargetSpeed;
	data->change_target_chance = info.changeTargetChance;
	data->static_attack_chance = info.staticAttackChance;
	data->target_distance = info.targetDistance;
	data->run_away_health = info.runAwayHealth;
	data->attack_range = info.arsenal.attack_range;
	data->spell_range = info.arsenal.spell_range;
	data->is_hostile = info.isHostile;
	data->is_challengeable = info.isChallengeable;

	const auto& arsenal = info.arsenal;

	data->melee_attacks.reserve(arsenal.melee_attacks.size());
	for (const auto& entry : arsenal.melee_attacks)
		data->melee_attacks.push_back({ entry, BuildAutoAttackSpell(entry.data, arsenal.conditions, true) });

	data->ranged_attacks.reserve(arsenal.ranged_attacks.size());
	for (const auto& entry : arsenal.ranged_attacks)
		data->ranged_attacks.push_back({ entry, BuildAutoAttackSpell(entry.data, arsenal.conditions, false) });

	data->attack_abilities.reserve(arsenal.attack_abilities.size());
	for (const auto& entry : arsenal.attack_abilities)
		data->attack_abilities.push_back({ entry, BuildAbilitySpell(entry.data, arsenal.conditions, false) });

	data->defense_abilities.reserve(arsenal.defense_abilities.size());
	for (const auto& entry : arsenal.defense_abilities)
		data->defense_abilities.push_back({ entry, BuildAbilitySpell(entry.data, arsenal.conditions, true) });

	data->attack_fields.reserve(arsenal.attack_fields.size());
	for (const auto& entry : arsenal.attack_fields)
		data->attack_fields.push_back({ entry, BuildFieldSpell(entry.data, false) });

	data->defense_fields.reserve(arsenal.defense_fields.size());
	for (const auto& entry : arsenal.defense_fields)
		data->defense_fields.push_back({ entry, BuildFieldSpell(entry.data, true) });

	data->attack_spells = arsenal.attack_spells;
	data->defense_spells = arsenal.defense_spells;

	brain_snapshot = std::move(data);
	return brain_snapshot;
}

void Monsters::BeginReload() noexcept
{
	if (reload_in_progress)
		return;

	++reload_epoch;

	if (not monsters.empty())
		retired_generations.push_back(std::make_unique<std::map<std::string, MonsterType>>(std::move(monsters)));

	monsters.clear();
	reload_in_progress = true;
}

void Monsters::ReleaseSnapshots() noexcept
{
	for (auto& [key, mType] : monsters)
		mType.ReleaseBrainSnapshot();

	for (auto& generation : retired_generations)
	{
		if (not generation)
			continue;

		for (auto& [key, mType] : *generation)
			mType.ReleaseBrainSnapshot();
	}
}

MonsterType* Monsters::getMonsterType(const std::string& name, bool loadFromFile /*= true */)
{
	std::string lowerCaseName = asLowerCaseString(name);

	auto it = monsters.find(lowerCaseName);
	if (it == monsters.end())
	{
		return nullptr;
	}
	return &it->second;
}

void Monsters::ReconcileLivingMonsters()
{
	for (const auto& generation : retired_generations)
	{
		for (auto& type : *generation | std::views::values)
		{
			type.DisableScriptCallbacks();
			type.ReleaseBrainSnapshot();
		}
	}

	std::vector<MonsterPtr> livingMonsters;
	livingMonsters.reserve(g_game.getMonsters().size());

	for (const auto& monster : g_game.getMonsters() | std::views::values)
		livingMonsters.push_back(monster);

	for (const auto& monster : livingMonsters)
	{
		if (const auto it = monsters.find(monster->getRegisteredName()); it != monsters.end() and &it->second != monster->getMonsterType())
		{
			monster->setMonsterType(&it->second);
			BlackTek::MonsterAi::g_registry.Restart(monster);
		}
	}
}

void Monsters::ValidateSpellReferences()
{
	gtl::flat_hash_set<std::string> warnedSpells;

	const auto warnIfMissing = [&](const std::string& monsterName, const auto& spellList)
	{
		auto missingSpells = spellList | std::views::filter([](const auto& scheduled) { return not scheduled.data.instant_name.empty() and not g_spells->getInstantSpellByName(scheduled.data.instant_name); });

		for (const auto& scheduled : missingSpells)
		{
			if (warnedSpells.insert(scheduled.data.instant_name).second)
				BlackTek::Console::Warn("Monsters::ValidateSpellReferences: instant spell '{}' referenced by monster '{}' is not registered", scheduled.data.instant_name, monsterName);
		}
	};

	for (const auto& [key, type] : monsters)
	{
		warnIfMissing(type.name, type.info.arsenal.attack_spells);
		warnIfMissing(type.name, type.info.arsenal.defense_spells);
	}
}

bool Monsters::reload()
{
	loaded = false;
	BeginReload();
	const bool result = g_scripts->loadScripts("monster", false, true);

	if (monsters.empty() and not retired_generations.empty())
	{
		BlackTek::Console::Error("Monsters::reload: reload produced an empty monster registry, restoring the previous generation.");
		monsters = std::move(*retired_generations.back());
		retired_generations.pop_back();

		for (auto& type : monsters | std::views::values)
			type.DisableScriptCallbacks();
	}

	ReconcileLivingMonsters();
	ValidateSpellReferences();
	reload_in_progress = false;
	loaded = result;
	return result;
}

static RaceType_t parseRaceType(std::string_view str)
{
	if (str == "venom")  return RACE_VENOM;
	if (str == "blood")  return RACE_BLOOD;
	if (str == "undead") return RACE_UNDEAD;
	if (str == "fire")   return RACE_FIRE;
	if (str == "energy") return RACE_ENERGY;
	return RACE_BLOOD;
}

CombatType_t BlackTek::MonsterLoad::ParseCombatType(const std::string_view str) noexcept
{
	if (str == "physical")                    return COMBAT_PHYSICALDAMAGE;
	if (str == "energy")                      return COMBAT_ENERGYDAMAGE;
	if (str == "fire")                        return COMBAT_FIREDAMAGE;
	if (str == "earth" or str == "poison")    return COMBAT_EARTHDAMAGE;
	if (str == "drown")                       return COMBAT_DROWNDAMAGE;
	if (str == "ice")                         return COMBAT_ICEDAMAGE;
	if (str == "holy")                        return COMBAT_HOLYDAMAGE;
	if (str == "death")                       return COMBAT_DEATHDAMAGE;
	if (str == "lifedrain")                   return COMBAT_LIFEDRAIN;
	if (str == "manadrain")                   return COMBAT_MANADRAIN;
	if (str == "healing")                     return COMBAT_HEALING;
	return COMBAT_UNDEFINEDDAMAGE;
}

uint16_t BlackTek::MonsterLoad::ResolveFieldItem(const std::string_view name) noexcept
{
	if (name == "fire" or name == "firefield")
		return ITEM_FIREFIELD_PVP_FULL;

	if (name == "poison" or name == "earth" or name == "poisonfield")
		return ITEM_POISONFIELD_PVP;

	if (name == "energy" or name == "energyfield")
		return ITEM_ENERGYFIELD_PVP;

	return 0;
}

std::optional<MonsterType::Flag> BlackTek::MonsterLoad::ParseBehaviorFlag(const std::string_view name) noexcept
{
	using Flag = MonsterType::Flag;

	if (name == "default")
		return Flag::Default;

	if (name == "lineofsightcached" or name == "line_of_sight_cached")
		return Flag::LineOfSightCached;

	if (name == "ishomebound" or name == "is_home_bound" or name == "homebound")
		return Flag::IsHomeBound;

	if (name == "fleeonlowhealth" or name == "flee_on_low_health")
		return Flag::FleeOnLowHealth;

	if (name == "killstosurvive" or name == "kills_to_survive")
		return Flag::KillsToSurvive;

	if (name == "playsdead" or name == "plays_dead")
		return Flag::PlaysDead;

	if (name == "hassummon" or name == "has_summon")
		return Flag::HasSummon;

	if (name == "summoned")
		return Flag::Summoned;

	if (name == "hasspawn" or name == "has_spawn")
		return Flag::HasSpawn;

	if (name == "walksthroughfields" or name == "walks_through_fields")
		return Flag::WalksThroughFields;

	if (name == "stepsdiagonally" or name == "steps_diagonally" or name == "canstepdiagonally")
		return Flag::StepsDiagonally;

	if (name == "avoidsfieldhazards" or name == "avoids_field_hazards" or name == "avoidshazards")
		return Flag::AvoidsFieldHazards;

	if (name == "usespathfinding" or name == "uses_pathfinding")
		return Flag::UsesPathfinding;

	if (name == "usesrangedattacks" or name == "uses_ranged_attacks")
		return Flag::UsesRangedAttacks;

	if (name == "rememberslosttarget" or name == "remembers_lost_target")
		return Flag::RemembersLostTarget;

	if (name == "fightswhencornered" or name == "fights_when_cornered")
		return Flag::FightsWhenCornered;

	if (name == "noticesescapeonmove" or name == "notices_escape_on_move" or name == "noticesescapeontargetmove")
		return Flag::NoticesEscapeOnMove;

	if (name == "forcesthroughfields" or name == "forces_through_fields" or name == "canforcethroughfields")
		return Flag::ForcesThroughFields;

	if (name == "respondstoallydistress" or name == "responds_to_ally_distress")
		return Flag::RespondsToAllyDistress;

	if (name == "usestargetpriority" or name == "uses_target_priority" or name == "canusetargetpriority")
		return Flag::UsesTargetPriority;

	if (name == "evadesthreats" or name == "evades_threats" or name == "evades")
		return Flag::EvadesThreats;

	if (name == "isalpha" or name == "is_alpha" or name == "alpha")
		return Flag::IsAlpha;

	if (name == "playsdeadbreakondamage" or name == "plays_dead_break_on_damage")
		return Flag::PlaysDeadBreakOnDamage;

	if (name == "playsdeadbreakonescape" or name == "plays_dead_break_on_escape")
		return Flag::PlaysDeadBreakOnEscape;

	if (name == "playsdeadneverbreaks" or name == "plays_dead_never_breaks")
		return Flag::PlaysDeadNeverBreaks;

	return std::nullopt;
}

namespace
{
	void NormalizeInterval(uint32_t& interval, const std::string& monsterName)
	{
		if (interval == 0)
		{
			BlackTek::Console::Warn("Monsters: attack/ability interval is 0 for '{}', clamping to 1000ms", monsterName);
			interval = 1000;
		}
	}
}

bool Monsters::addAbility(MonsterType& type, const MonsterType::Scheduled<MonsterType::Ability>& entry, const MonsterType::ConditionData& condition, const bool defensive)
{
	auto& arsenal = type.info.arsenal;

	auto stored = entry;
	stored.data.condition = arsenal.conditions.Add(condition);
	NormalizeInterval(stored.interval, type.name);

	auto& destination = defensive ? arsenal.defense_abilities : arsenal.attack_abilities;
	destination.push_back(stored);
	arsenal.RecalculateRanges();
	type.InvalidateBrainSnapshot();
	return true;
}

bool Monsters::addField(MonsterType& type, const MonsterType::Scheduled<MonsterType::FieldCast>& entry, const bool defensive)
{
	if (entry.data.item_id == 0)
	{
		BlackTek::Console::Warn("Monsters::addField: field for '{}' has no item id", type.name);
		return false;
	}

	auto& arsenal = type.info.arsenal;

	auto stored = entry;
	NormalizeInterval(stored.interval, type.name);

	auto& destination = defensive ? arsenal.defense_fields : arsenal.attack_fields;
	destination.push_back(stored);
	arsenal.RecalculateRanges();
	type.InvalidateBrainSnapshot();
	return true;
}

bool Monsters::addAutoAttack(MonsterType& type, const MonsterType::Scheduled<MonsterType::AutoAttack>& entry, const MonsterType::ConditionData& condition, const AutoAttackKind kind)
{
	auto& arsenal = type.info.arsenal;

	const bool ranged = kind == AutoAttackKind::Ranged or (kind == AutoAttackKind::Detect and (entry.data.range > 1 or entry.data.shoot_effect != CONST_ANI_NONE));

	auto stored = entry;
	stored.data.condition = arsenal.conditions.Add(condition);
	NormalizeInterval(stored.interval, type.name);

	if (stored.data.damage_type == COMBAT_UNDEFINEDDAMAGE)
		stored.data.damage_type = COMBAT_PHYSICALDAMAGE;

	if (not ranged)
		stored.data.range = 1;

	auto& destination = ranged ? arsenal.ranged_attacks : arsenal.melee_attacks;
	destination.push_back(stored);
	arsenal.RecalculateRanges();
	type.InvalidateBrainSnapshot();
	return true;
}

bool Monsters::addSpell(MonsterType& type, MonsterType::Scheduled<MonsterType::SpellCast> entry, const std::string& instantName, const std::string& scriptName, const bool defensive)
{
	NormalizeInterval(entry.interval, type.name);

	if (not instantName.empty())
	{
		entry.data.instant_name = instantName;
	}
	else if (not scriptName.empty())
	{
		entry.data.script_name = scriptName;
		entry.data.callback = std::make_shared<CombatSpell>(BlackTek::g_combat_registry.Create(), entry.data.needs_target, entry.data.needs_direction);

		if (not entry.data.callback->loadScript(scriptName))
		{
			BlackTek::Console::Warn("Monsters::addSpell: could not load scripted spell '{}' for '{}'", scriptName, type.name);
			return false;
		}
	}
	else
	{
		BlackTek::Console::Warn("Monsters::addSpell: spell for '{}' has no instant spell name or script name", type.name);
		return false;
	}

	auto& arsenal = type.info.arsenal;

	auto& destination = defensive ? arsenal.defense_spells : arsenal.attack_spells;
	destination.push_back(std::move(entry));
	arsenal.RecalculateRanges();
	type.InvalidateBrainSnapshot();
	return true;
}
