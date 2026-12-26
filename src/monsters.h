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

#ifndef FS_MONSTERS_H
#define FS_MONSTERS_H

#include "otpch.h"

#include "creature.h"

#include <algorithm>
#include <bitset>
#include <optional>
#include <variant>

const uint32_t MAX_LOOTCHANCE = 100000;

extern	gtl::flat_hash_map<std::string, SkillRegistry> monster_skills;

struct LootBlock {
	uint16_t id;
	uint16_t countmin;
	uint16_t countmax;
	uint32_t chance;

	//optional
	int32_t subType;
	int32_t actionId;
	std::string text;
	bool unique;

	std::vector<LootBlock> childLoot;
	LootBlock() {
		id = 0;
		countmin = 1;
		countmax = 1;
		chance = 0;

		subType = -1;
		actionId = -1;
		unique = false;
	}
};

class Loot {
	public:
		Loot() = default;

		// non-copyable
		Loot(const Loot&) = delete;
		Loot& operator=(const Loot&) = delete;

		LootBlock lootBlock;
};

struct summonBlock_t {
	std::string			name;
	uint32_t			chance;
	uint32_t			speed;
	uint32_t			max;
	MagicEffectClasses	effect = CONST_ME_TELEPORT;
	MagicEffectClasses	masterEffect = CONST_ME_NONE;
	bool				force = false;
	bool				summonable = true;
};

class CombatSpell;
class InstantSpell;

struct voiceBlock_t {
	std::string text;
	bool yellText;
};

class MonsterType
{
	public:
		struct DamageCondition
		{
			ConditionType_t	type = CONDITION_NONE;
			int32_t			minimum = 0;
			int32_t			maximum = 0;
			int32_t			start = 0;
			uint32_t		tick_interval = 2000;
		};

		struct SpeedCondition
		{
			int32_t minimum = 0;
			int32_t maximum = 0;
			int32_t duration = 0;
		};

		struct OutfitCondition
		{
			Outfit_t	outfit = {};
			int32_t		duration = 0;
			std::string	monster_name;
		};

		struct DrunkCondition
		{
			int32_t	duration = 0;
			uint8_t	level = 25;
		};

		struct InvisibleCondition
		{
			int32_t duration = 0;
		};

		struct ConditionRef
		{
			enum class Kind : uint8_t
			{
				None,
				Damage,
				Speed,
				Outfit,
				Drunk,
				Invisible
			};

			Kind		kind = Kind::None;
			uint16_t	index = 0;

			[[nodiscard]] bool IsSet() const noexcept { return kind != Kind::None; }
		};

		using ConditionData = std::variant<std::monostate, DamageCondition, SpeedCondition, OutfitCondition, DrunkCondition, InvisibleCondition>;

		struct ConditionTable
		{
			std::vector<DamageCondition>		damage;
			std::vector<SpeedCondition>			speed;
			std::vector<OutfitCondition>		outfit;
			std::vector<DrunkCondition>			drunk;
			std::vector<InvisibleCondition>		invisible;

			ConditionRef Add(const DamageCondition& condition)		{ damage.push_back(condition);		return { ConditionRef::Kind::Damage,	static_cast<uint16_t>(damage.size() - 1) }; }
			ConditionRef Add(const SpeedCondition& condition)		{ speed.push_back(condition);		return { ConditionRef::Kind::Speed,		static_cast<uint16_t>(speed.size() - 1) }; }
			ConditionRef Add(const OutfitCondition& condition)		{ outfit.push_back(condition);		return { ConditionRef::Kind::Outfit,	static_cast<uint16_t>(outfit.size() - 1) }; }
			ConditionRef Add(const DrunkCondition& condition)		{ drunk.push_back(condition);		return { ConditionRef::Kind::Drunk,		static_cast<uint16_t>(drunk.size() - 1) }; }
			ConditionRef Add(const InvisibleCondition& condition)	{ invisible.push_back(condition);	return { ConditionRef::Kind::Invisible,	static_cast<uint16_t>(invisible.size() - 1) }; }

			ConditionRef Add(const ConditionData& data)
			{
				return std::visit([this](const auto& condition) -> ConditionRef
				{
					if constexpr (std::is_same_v<std::decay_t<decltype(condition)>, std::monostate>)
						return {};

					else
						return Add(condition);
				}, data);
			}
		};

		enum class ThinkLevel : uint8_t
		{
			Drone,
			Normal,
			Advanced,
			Hyper
		};

		enum class Temperament : uint8_t
		{
			Passive,		// runs when attacked
			Hostile,		// actively attacks upon sight
			Skittish,		// flees upon sight
			Territorial,	// only attacks when you get too close
			Defensive,		// only attacks when attacked
			Protective,		// only attacks when one of it's kind, it's summon, or its listed types are attacked
			Hive			// same as a pack, there is one in charge and the rest enact the will of the alpha
		};

		enum class SearchGroup : uint8_t
		{
			None,
			Target,
			Attacker,
			Friend
		};

		struct Vision
		{
			SearchGroup search_type = SearchGroup::None;

			// todo: create a toml config entry for each of these and fallback to it.
			// also, when we make our constexpr config, lets make it possible to disable
			// these being called from that toml config, and build a constexpr struct there
			// holding these values instead, we can do this with most our conigurations
			uint8_t vision_range = 11;			// this is the primary vision range, monsters cannot know you exist until you have entered this range
			uint8_t aggro_range = 11;			// this range determines when they decide to engage in attack ONLY for territorial
			uint8_t pursuit_range = 11;			// also a "vision" range like aggro or vision, but for how far it can see while locked on a target
			uint8_t path_range = 11;			// this serves the purpose of determining how far a monster will look for a path to a goal/target
			uint8_t search_range = 3;			// this is how far a monster is able to continue past a "lost target's" last location to try to reaquire it
			uint8_t territory_range = 5;	 // max tile distance a Territorial monster itself may be from its designated territory to pursue/attack
		};

		struct Focus
		{
			enum class Type : uint8_t
			{
				None,
				Health,
				Mana,
				Speed,
				Damage,
				Distance
			};

			enum class Comparison : uint8_t
			{
				Greater,
				Lesser
			};

			uint32_t priority = 0;
			uint32_t tiebreak = 0;
			uint32_t creature_id = 0;

			[[nodiscard]] bool operator==(const Focus& other) const noexcept { return creature_id == other.creature_id; }

			[[nodiscard]] auto operator<=>(const Focus& other) const noexcept
			{
				if (const auto cmp = priority <=> other.priority; cmp != 0)
					return cmp;

				if (const auto cmp = tiebreak <=> other.tiebreak; cmp != 0)
					return cmp;

				return creature_id <=> other.creature_id;
			}

			explicit operator bool() const noexcept { return creature_id != 0; }
		};

		struct PriorityProfile
		{
			Focus::Type			primary = Focus::Type::Distance;
			Focus::Comparison	primary_order = Focus::Comparison::Lesser;
			Focus::Type			secondary = Focus::Type::None;
			Focus::Comparison	secondary_order = Focus::Comparison::Lesser;
		};

		enum class Flag : uint8_t
		{
			Default = 0,
			LineOfSightCached = 1,
			IsHomeBound = 2,
			FleeOnLowHealth = 3,
			KillsToSurvive = 4,
			PlaysDead = 5,
			HasSummon = 6,
			Summoned = 7,
			HasSpawn = 8,
			WalksThroughFields = 9,
			StepsDiagonally = 10,
			AvoidsFieldHazards = 11,
			UsesPathfinding = 12,
			UsesRangedAttacks = 13,
			RemembersLostTarget = 14,
			FightsWhenCornered = 15,
			NoticesEscapeOnMove = 16,
			ForcesThroughFields = 17,
			RespondsToAllyDistress = 18,
			UsesTargetPriority = 19,
			EvadesThreats = 20,
			IsAlpha = 21,
			PlaysDeadBreakOnDamage = 22,
			PlaysDeadBreakOnEscape = 23,
			PlaysDeadNeverBreaks = 24
		};

		struct FlagOverrides
		{
			std::bitset<32> mask;
			std::bitset<32> values;

			void Set(const Flag flag, const bool enabled) noexcept
			{
				const auto bit = static_cast<std::size_t>(flag);
				mask.set(bit, true);
				values.set(bit, enabled);
			}

			void Clear(const Flag flag) noexcept
			{
				const auto bit = static_cast<std::size_t>(flag);
				mask.set(bit, false);
				values.set(bit, false);
			}

			[[nodiscard]] bool HasOverride(const Flag flag) const noexcept
			{
				return mask.test(static_cast<std::size_t>(flag));
			}

			[[nodiscard]] bool Value(const Flag flag) const noexcept
			{
				return values.test(static_cast<std::size_t>(flag));
			}

			[[nodiscard]] bool Empty() const noexcept
			{
				return mask.none();
			}

			void ApplyTo(std::bitset<32>& target) const noexcept
			{
				target = (target & ~mask) | (values & mask);
			}
		};

		struct Behavior
		{
			Temperament					temperament = Temperament::Hostile;
			ThinkLevel					think_level = ThinkLevel::Normal;
			std::vector<std::string>	friends;
			PriorityProfile				target_priority;
			FlagOverrides				flag_overrides;
		};

		using CombatSpellPtr = std::shared_ptr<CombatSpell>;

		struct Ability // can be defensive or offensive, which is what determines the target
		{
			int32_t			minimum = 0;
			int32_t			maximum = 0;
			ConditionRef	condition;
			CombatType_t	damage_type = COMBAT_UNDEFINEDDAMAGE;

			uint8_t chance = 100;
			uint8_t radius = 0;
			uint8_t length = 0;
			uint8_t spread = 0;
			uint8_t range = 0;

			MagicEffectClasses	impact_effect = CONST_ME_NONE;
			ShootType_t			shoot_effect = CONST_ANI_NONE;
			bool				needs_target = false;
			bool				is_melee = false;
		};

		struct FieldCast// can be defensive or offensive, which is what determines where the field is placed
		{
			uint16_t	item_id = 0;

			uint8_t chance = 100;
			uint8_t radius = 0;
			uint8_t length = 0;
			uint8_t spread = 0;
			uint8_t range = 0;

			MagicEffectClasses	impact_effect = CONST_ME_NONE;
			ShootType_t			shoot_effect = CONST_ANI_NONE;
			bool				needs_target = false;
		};

		struct AutoAttack
		{
			int32_t			minimum = 0;
			int32_t			maximum = 0;
			ConditionRef	condition;
			CombatType_t	damage_type = COMBAT_UNDEFINEDDAMAGE;

			uint8_t				chance = 100;
			uint8_t				range = 0;
			MagicEffectClasses	impact_effect = CONST_ME_NONE;
			ShootType_t			shoot_effect = CONST_ANI_NONE;
		};

		struct SpellCast
		{
			CombatSpellPtr	callback;
			std::string		instant_name;
			std::string		script_name;
			int32_t			minimum = 0;
			int32_t			maximum = 0;

			uint8_t	chance = 100;
			uint8_t	range = 0;
			bool	needs_target = false;
			bool	needs_direction = false;
		};

		template <typename T>
		struct Scheduled
		{
			T			data;
			uint32_t	interval = 2000;
		};

		struct Arsenal
		{
			ConditionTable conditions;

			std::vector<Scheduled<Ability>>		attack_abilities;
			std::vector<Scheduled<Ability>>		defense_abilities;
			std::vector<Scheduled<FieldCast>>	attack_fields;
			std::vector<Scheduled<FieldCast>>	defense_fields;
			std::vector<Scheduled<AutoAttack>>	melee_attacks;
			std::vector<Scheduled<AutoAttack>>	ranged_attacks;
			std::vector<Scheduled<SpellCast>>	attack_spells;
			std::vector<Scheduled<SpellCast>>	defense_spells;

			uint8_t attack_range = 0;
			uint8_t spell_range = 0;

			void RecalculateRanges() noexcept
			{
				attack_range = melee_attacks.empty() ? 0 : 1;
				spell_range = 0;

				for (const auto& attack : ranged_attacks)
					attack_range = std::max(attack_range, attack.data.range);

				for (const auto& ability : attack_abilities)
				{
					const uint8_t reach = ability.data.range > 0 ? ability.data.range : (ability.data.length > 0 ? ability.data.length : ability.data.radius);
					spell_range = std::max(spell_range, reach);
				}

				for (const auto& field : attack_fields)
				{
					const uint8_t reach = field.data.range > 0 ? field.data.range : (field.data.length > 0 ? field.data.length : field.data.radius);
					spell_range = std::max(spell_range, reach);
				}

				for (const auto& spell : attack_spells)
					spell_range = std::max(spell_range, spell.data.range);
			}
		};

		struct PrebuiltAutoAttack
		{
			Scheduled<AutoAttack>	entry;
			CombatSpellPtr			spell;
		};

		struct PrebuiltAbility
		{
			Scheduled<Ability>	entry;
			CombatSpellPtr		spell;
		};

		struct PrebuiltField
		{
			Scheduled<FieldCast>	entry;
			CombatSpellPtr			spell;
		};

		struct BrainData
		{
			Vision								vision;
			Behavior							behavior;
			std::vector<PrebuiltAutoAttack>		melee_attacks;
			std::vector<PrebuiltAutoAttack>		ranged_attacks;
			std::vector<PrebuiltAbility>		attack_abilities;
			std::vector<PrebuiltAbility>		defense_abilities;
			std::vector<PrebuiltField>			attack_fields;
			std::vector<PrebuiltField>			defense_fields;
			std::vector<Scheduled<SpellCast>>	attack_spells;
			std::vector<Scheduled<SpellCast>>	defense_spells;
			std::vector<summonBlock_t>			summons;
			std::vector<voiceBlock_t>			voices;
			std::string							registered_name;
			uint32_t							max_summons = 0;
			uint32_t							yell_chance = 0;
			uint32_t							yell_speed_ticks = 0;
			uint32_t							change_target_speed = 0;
			int32_t								change_target_chance = 0;
			uint32_t							static_attack_chance = 95;
			int32_t								target_distance = 1;
			int32_t								run_away_health = 0;
			uint8_t								attack_range = 0;
			uint8_t								spell_range = 0;
			bool								is_hostile = true;
			bool								is_challengeable = true;
		};

		using BrainDataPtr = std::shared_ptr<const BrainData>;

	private:
	struct MonsterInfo {
		LuaScriptInterface* scriptInterface;

		std::map<CombatType_t, int32_t> elementMap;

		std::vector<voiceBlock_t> voiceVector;

		std::vector<LootBlock> lootItems;
		std::vector<std::string> scripts;
		std::vector<summonBlock_t> summons;

		Arsenal arsenal;
		Behavior behavior;
		Vision vision;

		Skulls_t skull = SKULL_NONE;
		Outfit_t outfit = {};
		RaceType_t race = RACE_BLOOD;

		LightInfo light = {};
		uint16_t lookcorpse = 0;

		uint64_t experience = 0;

		uint32_t manaCost = 0;
		uint32_t yellChance = 0;
		uint32_t yellSpeedTicks = 0;
		uint32_t staticAttackChance = 95;
		uint32_t maxSummons = 0;
		uint32_t changeTargetSpeed = 0;
		uint32_t conditionImmunities = 0;
		uint32_t damageImmunities = 0;
		uint32_t baseSpeed = 200;
		uint32_t defense_charge_interval = 0;
		uint32_t defense_charges_cap = 0;
		uint32_t armor_charges_cap = 0;

		float defense_charge_cost_multiplier = 1.0f;
		float armor_charge_cost_multiplier = 1.0f;

		int32_t creatureAppearEvent = -1;
		int32_t creatureDisappearEvent = -1;
		int32_t creatureMoveEvent = -1;
		int32_t creatureSayEvent = -1;
		int32_t targetDistance = 1;
		int32_t runAwayHealth = 0;
		int32_t health = 100;
		int32_t healthMax = 100;
		int32_t changeTargetChance = 0;
		int32_t defense = 0;
		int32_t armor = 0;

		bool canPushItems = false;
		bool canPushCreatures = false;
		bool pushable = true;
		bool isAttackable = true;
		bool isBoss = false;
		bool isRewardBoss = false;
		bool isChallengeable = true;
		bool isConvinceable = false;
		bool isHostile = true;
		bool isIgnoringSpawnBlock = false;
		bool isIllusionable = false;
		bool isSummonable = false;
		bool hiddenHealth = false;
		bool canWalkOnEnergy = true;
		bool canWalkOnFire = true;
		bool canWalkOnPoison = true;

		MonstersEvent_t eventType = MONSTERS_EVENT_NONE;
	};

	public:
		MonsterType() = default;

		// non-copyable
		MonsterType(const MonsterType&) = delete;
		MonsterType& operator=(const MonsterType&) = delete;

		bool loadCallback(LuaScriptInterface* scriptInterface);

		std::string name;
		std::string nameDescription;
		std::string registeredName;

		MonsterInfo info;

		uint32_t load_epoch = 0;

		void loadLoot(LootBlock lootBlock);
		void Reset(const std::string& typeName);

		[[nodiscard]] BrainDataPtr BrainSnapshot();
		void InvalidateBrainSnapshot() noexcept	{ brain_snapshot.reset(); }
		void ReleaseBrainSnapshot() noexcept	{ brain_snapshot.reset(); }

		void DisableScriptCallbacks() noexcept
		{
			info.creatureAppearEvent = -1;
			info.creatureDisappearEvent = -1;
			info.creatureMoveEvent = -1;
			info.creatureSayEvent = -1;
		}

	private:
		BrainDataPtr brain_snapshot;
};

namespace BlackTek::MonsterLoad
{
	[[nodiscard]] CombatType_t						ParseCombatType(std::string_view name) noexcept;
	[[nodiscard]] uint16_t							ResolveFieldItem(std::string_view name) noexcept;
	[[nodiscard]] std::optional<MonsterType::Flag>	ParseBehaviorFlag(std::string_view name) noexcept;
}

class Monsters
{
	public:
		Monsters() = default;
		// non-copyable
		Monsters(const Monsters&) = delete;
		Monsters& operator=(const Monsters&) = delete;

		static bool addMonsterSkill(std::string monster_name, std::string_view skill_name, const std::shared_ptr<CustomSkill>& skill);

		static std::optional<std::shared_ptr<CustomSkill>> getMonsterSkill(std::string_view skill_name, std::string monster_name);

		SkillRegistry getRegisteredSkills(std::string monster_name);

		bool isLoaded() const {
			return loaded;
		}
		bool reload();

		void BeginReload() noexcept;
		[[nodiscard]] uint32_t	GetReloadEpoch() const noexcept		{ return reload_epoch; }
		void ReleaseSnapshots() noexcept;
		void ReconcileLivingMonsters();
		void ValidateSpellReferences();

		MonsterType* getMonsterType(const std::string& name, bool loadFromFile = true);

		enum class AutoAttackKind : uint8_t
		{
			Detect,
			Melee,
			Ranged
		};

		bool addAbility(MonsterType& type, const MonsterType::Scheduled<MonsterType::Ability>& entry, const MonsterType::ConditionData& condition, bool defensive);
		bool addField(MonsterType& type, const MonsterType::Scheduled<MonsterType::FieldCast>& entry, bool defensive);
		bool addAutoAttack(MonsterType& type, const MonsterType::Scheduled<MonsterType::AutoAttack>& entry, const MonsterType::ConditionData& condition, AutoAttackKind kind);
		bool addSpell(MonsterType& type, MonsterType::Scheduled<MonsterType::SpellCast> entry, const std::string& instantName, const std::string& scriptName, bool defensive);

		std::unique_ptr<LuaScriptInterface> scriptInterface;
		std::map<std::string, MonsterType> monsters;

		size_t count()
		{
			return monsters.size();
		}

	private:
		bool		loaded = false;
		bool		reload_in_progress = false;
		uint32_t	reload_epoch = 0;
		std::vector<std::unique_ptr<std::map<std::string, MonsterType>>> retired_generations;
};

#endif
