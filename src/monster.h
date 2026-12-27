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

#ifndef FS_MONSTER_H
#define FS_MONSTER_H

#include "otpch.h"

#include "coroutines.h"
#include "itemcontainer.h"
#include "map.h"
#include "monsters.h"
#include "sortable_vector.h"
#include "tile.h"

#include <array>
#include <bitset>
#include <chrono>
#include <cstdint>
#include <deque>
#include <gtl/phmap.hpp>
#include <memory>
#include <optional>
#include <queue>
#include <utility>
#include <vector>

class Creature;
class Game;
class Monster;

namespace BlackTek::MonsterAi
{
	struct PositionOffset
	{
		int32_t x = 0;
		int32_t y = 0;
	};

	struct ThreatWeight
	{
		Position	pos{};
		int32_t		weight = 0;
		uint32_t	id = 0;
	};

	[[nodiscard]] inline Position operator+(const Position& pos, const PositionOffset& offset) noexcept
	{
		return Position(static_cast<uint16_t>(pos.x + offset.x), static_cast<uint16_t>(pos.y + offset.y), pos.z);
	}

	template <typename T>
	[[nodiscard]] constexpr auto BaseCast(const T value) noexcept
	{
		return std::to_underlying(value);
	}

	// ThinkLevel capability predicates — replace scattered level >= checks.
	[[nodiscard]] constexpr bool CanStepDiagonally(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Advanced;
	}
	[[nodiscard]] constexpr bool AvoidsFieldHazards(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Normal;
	}
	[[nodiscard]] constexpr bool UsesPathfinding(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Normal;
	}
	[[nodiscard]] constexpr bool UsesRangedAttacks(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Normal;
	}
	[[nodiscard]] constexpr bool RemembersLostTarget(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Advanced;
	}
	[[nodiscard]] constexpr bool FightsWhenCornered(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Normal;
	}
	[[nodiscard]] constexpr bool NoticesEscapeOnTargetMove(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Advanced;
	}
	[[nodiscard]] constexpr bool CanForceThroughFields(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Hyper;
	}
	[[nodiscard]] constexpr bool RespondsToAllyDistress(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Advanced;
	}
	[[nodiscard]] constexpr bool CanUseTargetPriority(const MonsterType::ThinkLevel level) noexcept
	{
		return level >= MonsterType::ThinkLevel::Normal;
	}

	class XorShift64
	{
		public:
			explicit constexpr XorShift64(const uint64_t seed) noexcept
				: state(seed != 0 ? seed : 0x9E3779B97F4A7C15ULL) {}

			[[nodiscard]] uint64_t Next() noexcept
			{
				uint64_t x = state;
				x ^= x << 13;
				x ^= x >> 7;
				x ^= x << 17;
				state = x;
				return x;
			}

			// Unbiased [0, bound) via 64-bit multiply-high (no modulo bias).
			[[nodiscard]] uint32_t Range(const uint32_t bound) noexcept
			{
				if (bound <= 1)
					return 0;

				const uint64_t x = Next() >> 32;
				return static_cast<uint32_t>((x * static_cast<uint64_t>(bound)) >> 32);
			}

			// Inclusive [minVal, maxVal].
			[[nodiscard]] uint32_t Range(const uint32_t minVal, const uint32_t maxVal) noexcept
			{
				if (maxVal <= minVal)
					return minVal;

				return minVal + Range(maxVal - minVal + 1);
			}

			[[nodiscard]] bool RollPercent(const uint32_t chance) noexcept
			{
				if (chance == 0)
					return false;

				if (chance >= 100)
					return true;

				return Range(100) < chance;
			}

			[[nodiscard]] bool RollBit() noexcept
			{
				return (Next() & 1ULL) != 0;
			}

		private:
			uint64_t state;
	};

	[[nodiscard]] uint64_t MakeMonsterSeed(const void* salt) noexcept;

	enum class ThinkState : uint8_t
	{
		Idle,
		Searching,
		Wandering,
		Fleeing,
		Pursuing,
		Navigating,
		Evading,
		Dead
	};

	enum class Trigger : uint8_t
	{
		None,
		Idle,
		Activate,
		Appear,
		Disappear,
		Attacked,
		Challenge,
		Allegiance,
		AllyDistress,
		Moved,
		TargetMoved,
		WalkToSpawn,
		FollowIntent,
		PathGranted,
		MasterTarget,
		ConditionAdded
	};

	enum class SlotRole : uint8_t
	{
		Offense = 0,
		Defense = 1,
		Ambient = 2,
		Summon = 3
	};

	struct FocusHash
	{
		[[nodiscard]] std::size_t operator()(const MonsterType::Focus& target) const noexcept
		{
			return std::hash<uint32_t>{}(target.creature_id);
		}
	};

	struct FocusEqual
	{
		[[nodiscard]] bool operator()(const MonsterType::Focus& a, const MonsterType::Focus& b) const noexcept
		{
			return a.creature_id == b.creature_id;
		}
	};

	using Targets = BlackTek::Containers::SortableVector<MonsterType::Focus, FocusHash, FocusEqual>;
	using Attackers = BlackTek::Containers::SortableVector<MonsterType::Focus, FocusHash, FocusEqual>;
	using Friends = BlackTek::Containers::SortableVector<MonsterType::Focus, FocusHash, FocusEqual>;

	class DamageLedger
	{
		public:
			void Record(uint32_t attackerId, int32_t damage, int64_t now);
			void Clear() noexcept;

			[[nodiscard]] int32_t TotalBy(uint32_t attackerId) const noexcept;
			[[nodiscard]] const Creature::CountMap&	Entries() const noexcept	{ return entries; }
			[[nodiscard]] uint32_t					LastHitId() const noexcept	{ return last_hit_id; }
			[[nodiscard]] bool						Empty() const noexcept		{ return entries.empty(); }

		private:
			Creature::CountMap	entries;
			uint32_t			last_hit_id = 0;
	};

	class Challengers
	{
		public:
			static constexpr std::size_t MaxEntries = 8;

			struct Entry
			{
				uint32_t	creature_id = 0;
				int64_t		issued_at = 0;
				int64_t		expires_at = 0;
			};

			void Accept(uint32_t creatureId, int64_t issuedAt, uint32_t durationMs) noexcept;
			void Prune(int64_t now) noexcept;
			void Remove(uint32_t creatureId) noexcept;
			void Clear() noexcept { entries.clear(); }

			[[nodiscard]] uint32_t	Current(int64_t now) noexcept;
			[[nodiscard]] bool		HasActive(int64_t now) noexcept;
			[[nodiscard]] int64_t	NextExpiry(int64_t now) noexcept;
			[[nodiscard]] bool Empty() const noexcept { return entries.empty(); }

		private:
			std::vector<Entry> entries;
	};

	struct BehaviourView
	{
		uint32_t		target_id = 0;
		const Targets*	targets = nullptr;
		const Friends*	friends = nullptr;
		uint32_t		alpha_id = 0;
		ThinkState		state = ThinkState::Idle;
		bool			fleeing = false;
		bool			has_challenger = false;
		bool			is_alpha = false;
		bool			playing_dead = false;

		[[nodiscard]] bool HasTarget(uint32_t creatureId) const noexcept;
		[[nodiscard]] bool HasFriend(uint32_t creatureId) const noexcept;
		[[nodiscard]] bool		IsAlpha() const noexcept		{ return is_alpha; }
		[[nodiscard]] uint32_t	AlphaOf() const noexcept		{ return alpha_id; }
		[[nodiscard]] bool		IsPlayingDead() const noexcept	{ return playing_dead; }
	};

	struct ScopedCombatValues;

	class Registry;

	class PathBudget
	{
		public:
			using Clock = std::chrono::steady_clock;

			static constexpr uint32_t	DefaultMinGrantsPerTick			= 8;
			static constexpr uint32_t	DefaultMaxGrantsPerTick			= 64;
			static constexpr int64_t	DefaultTickBudgetUs				= 1500;
			static constexpr uint32_t	DefaultMaxAttackingBurst		= 4;
			static constexpr uint32_t	DefaultDistantRecalcTolerance	= 2;
			static constexpr uint32_t	DistantRecalcThreshold			= 4;

			void Configure(uint32_t minGrants, uint32_t maxGrants, int64_t tickBudgetUs, uint32_t maxAttackingBurst, uint32_t distantRecalcTolerance) noexcept;

			[[nodiscard]] bool	TryAcquire(bool attacking) noexcept;
			void				Enqueue(uint32_t monsterId, uint64_t generation, bool attacking);
			void				Drain(Registry& registry);
			void				Reset() noexcept;
			void				ChargeTime(int64_t microseconds) noexcept;

			[[nodiscard]] uint32_t DistantRecalcTolerance() const noexcept { return distant_recalc_tolerance; }

		private:
			struct Waiter
			{
				uint32_t	monster_id = 0;
				uint64_t	generation = 0;
			};

			[[nodiscard]] bool WithinBudget() const noexcept;

			std::deque<Waiter>	attacking_queue;
			std::deque<Waiter>	other_queue;
			gtl::flat_hash_map<uint32_t, uint64_t> queued_generations;
			Clock::time_point	tick_start = Clock::now();
			uint32_t			granted_this_tick = 0;
			uint32_t			attacking_streak = 0;
			int64_t				extra_spent_us = 0;
			uint32_t			min_grants_per_tick = DefaultMinGrantsPerTick;
			uint32_t			max_grants_per_tick = DefaultMaxGrantsPerTick;
			int64_t				tick_budget_us = DefaultTickBudgetUs;
			uint32_t			max_attacking_burst = DefaultMaxAttackingBurst;
			uint32_t			distant_recalc_tolerance = DefaultDistantRecalcTolerance;
	};

	class Registry
	{
		public:
			using Clock = std::chrono::steady_clock;

			struct Parkable
			{
				std::coroutine_handle<>	handle;
				uint64_t				generation = 0;
				bool					parked = false;
				bool					queued = false;
			};

			struct EventCmd
			{
				Trigger		trigger = Trigger::None;
				uint32_t	source_id = 0;
				Position	pos{};
			};

			struct ChallengeCmd
			{
				uint32_t	challenger_id = 0;
				int64_t		issued_at = 0;
				uint32_t	duration_ms = 8000;
			};

			struct Slot
			{
				enum class State : uint8_t
				{
					Running,
					Sleeping,
					Frozen,
					WaitingRange
				};

				BlackTek::Common::SlotTask	task;
				Parkable					park;
				Clock::time_point			wake_time{};
				Clock::time_point			frozen_at{};
				uint32_t					remaining_ms = 0;
				SlotRole					role = SlotRole::Offense;
				uint8_t						range = 0;
				State						state = State::Running;
			};

			struct Brain
			{
				uint32_t					id = 0;
				std::weak_ptr<Monster>		owner;
				MonsterType::BrainDataPtr	data;
				BlackTek::Common::BrainTask	tree_task;
				Parkable					tree_slot;
				std::vector<Slot>			slots;
				std::array<bool, 4>			role_open{};
				uint32_t					active_target_id = 0;
				uint32_t					follow_intent_id = 0;
				uint32_t					explicit_target_id = 0;
				uint64_t					path_wait_gen = 0;
				uint64_t					alpha_roll = 0;
				bool						alive = true;
				bool						waiting_path = false;
				bool						walk_to_spawn_intent = false;
				bool						force_idle = false;
				bool						force_retarget = false;
				std::vector<EventCmd>		events;
				std::vector<ChallengeCmd>	challenge_inbox;
				std::vector<uint32_t>		pending_appear_ids;
				DamageLedger				damage_ledger;
				BehaviourView				view;

				[[nodiscard]] std::size_t	AddSlot(SlotRole role, uint8_t range);
				void						AttachSlot(std::size_t index, BlackTek::Common::SlotTask task) noexcept;
				void						UpdateRoles(Registry& registry, uint32_t targetId, bool engaged, bool activeAmbient, bool activeSummon);
				void						WakeRangeWaiters(Registry& registry);
				void						InvalidateAll() noexcept;
			};

			void Start(const MonsterPtr& monster);
			void Restart(const MonsterPtr& monster);
			void Retire(uint32_t monsterId);
			void Notify(uint32_t monsterId, Trigger trigger, uint32_t sourceId = 0, const Position& pos = {});
			void NotifyChallenge(uint32_t monsterId, uint32_t challengerId, uint32_t durationMs);
			void NotifySpectators(const Position& pos, Trigger trigger, uint32_t sourceId);
			void NotifyRevealed(const CreaturePtr& creature);
			void NotifyFriends(const Monster& distressed, uint32_t attackerId);
			void NotifyHivePack(const Monster& alpha, Trigger trigger, uint32_t sourceId = 0);
			void NotifyTargetMoved(uint32_t monsterId, uint32_t targetId, const Position& newPos);
			void NotifySelfMoved(uint32_t monsterId);
			void WakePathGranted(uint32_t monsterId, uint64_t generation);
			void Tick();
			void Shutdown() noexcept;

			[[nodiscard]] Brain*				Find(uint32_t monsterId) noexcept;
			[[nodiscard]] const Brain*			Find(uint32_t monsterId) const noexcept;
			[[nodiscard]] const BehaviourView*	View(uint32_t monsterId) const noexcept;
			[[nodiscard]] DamageLedger*			Ledger(uint32_t monsterId) noexcept;
			[[nodiscard]] const DamageLedger*	Ledger(uint32_t monsterId) const noexcept;
			[[nodiscard]] std::size_t Count() const noexcept { return brains.size(); }

			// Internal parking / scheduling hooks used by awaiters and Brain::UpdateRoles.
			void ParkTree(Brain& brain, std::coroutine_handle<> handle, uint32_t timeoutMs);
			void ParkTreeForPath(Brain& brain, std::coroutine_handle<> handle, bool attacking, uint32_t fallbackMs);
			void ParkSlot(Brain& brain, std::size_t slotIndex, std::coroutine_handle<> handle, uint32_t ms);
			void ParkSlotForRange(Brain& brain, std::size_t slotIndex, std::coroutine_handle<> handle);
			void ScheduleSlot(Brain& brain, std::size_t slotIndex);
			void FreezeSlot(Brain& brain, std::size_t slotIndex);
			void WakeSlot(Brain& brain, std::size_t slotIndex);

		private:
			struct WakeEntry
			{
				Clock::time_point	when{};
				uint32_t			brain_id = 0;
				int32_t				slot_index = -1;
				uint64_t			generation = 0;

				[[nodiscard]] bool operator>(const WakeEntry& other) const noexcept { return when > other.when; }
			};

			struct ReadyItem
			{
				uint32_t	brain_id = 0;
				int32_t		slot_index = -1;
				uint64_t	generation = 0;
			};

			void EnqueueTreeWake(Brain& brain);
			void EnqueueSlotWake(Brain& brain, std::size_t slotIndex);
			void Resume(const ReadyItem& item);
			void DrainGraveyard() noexcept;

			static BlackTek::Common::BrainTask	RunBrain(Brain& brain);
			static void							LaunchSlots(Brain& brain);

			gtl::flat_hash_map<uint32_t, std::unique_ptr<Brain>>					brains;
			std::priority_queue<WakeEntry, std::vector<WakeEntry>, std::greater<>>	wakes;
			std::deque<ReadyItem>													ready;
			std::vector<std::unique_ptr<Brain>>										graveyard;
			uint32_t																depth = 0;
	};

	inline PathBudget	g_path_budget;
	inline Registry		g_registry;

	void Tick();
}

class Monster final : public Creature
{
	public:
		explicit Monster(MonsterType* mType);
		~Monster() override;

		// non-copyable
		Monster(const Monster&) = delete;
		Monster& operator=(const Monster&) = delete;

		// static
		static int32_t despawnRange;
		static int32_t despawnRadius;
		static uint32_t monsterAutoID;
		static MonsterPtr createMonster(const std::string& name);

		using ThinkState = BlackTek::MonsterAi::ThinkState;
		using Trigger = BlackTek::MonsterAi::Trigger;
		using ThinkLevel = MonsterType::ThinkLevel;
		using Temperament = MonsterType::Temperament;
		using Behavior = MonsterType::Behavior;
		using SearchGroup = MonsterType::SearchGroup;
		using Vision = MonsterType::Vision;
		using Focus = MonsterType::Focus;
		using PriorityProfile = MonsterType::PriorityProfile;
		using Targets = BlackTek::MonsterAi::Targets;
		using Attackers = BlackTek::MonsterAi::Attackers;
		using Friends = BlackTek::MonsterAi::Friends;

		using Flag = MonsterType::Flag;

		using DamageCondition		= MonsterType::DamageCondition;
		using SpeedCondition		= MonsterType::SpeedCondition;
		using OutfitCondition		= MonsterType::OutfitCondition;
		using DrunkCondition		= MonsterType::DrunkCondition;
		using InvisibleCondition	= MonsterType::InvisibleCondition;
		using ConditionTable		= MonsterType::ConditionTable;
		using ConditionRef			= MonsterType::ConditionRef;
		using CombatSpellPtr		= MonsterType::CombatSpellPtr;
		using Ability				= MonsterType::Ability;
		using FieldCast				= MonsterType::FieldCast;
		using AutoAttack			= MonsterType::AutoAttack;
		using SpellCast				= MonsterType::SpellCast;
		using Arsenal				= MonsterType::Arsenal;

		template <typename T>
		using Scheduled				= MonsterType::Scheduled<T>;

		ItemPtr getCorpse(const CreaturePtr& lastHitCreature, const CreaturePtr& mostDamageCreature);

		const std::string&	getName() const override;
		const std::string&	getNameDescription() const override;
		const std::string&	getRegisteredName() const override	{ return mType->registeredName; }
		std::string			getDescription(int32_t) override	{ return nameDescription + '.'; }

		CreatureType_t		getType(CreaturePtr caller = nullptr) const override;
		BlockType_t			blockHit(const CreaturePtr& attacker, CombatType_t combatType, int32_t& damage, bool checkDefense = false, bool checkArmor = false, bool field = false, bool ignoreResistances = false) override;
		RaceType_t			getRace() const override			{ return mType->info.race; }

		int32_t				getWalkCache(const Position& pos) const;
		int32_t				getArmor() const override			{ return mType->info.armor; }
		int32_t				getDefense() const override			{ return mType->info.defense; }

		uint32_t get_defense_charge_interval() const noexcept override;
		uint32_t get_defense_charges_cap() const noexcept override;
		uint32_t get_armor_charges_cap() const noexcept override;
		uint32_t getManaCost() const { return mType->info.manaCost; }

		float get_defense_charge_cost_multiplier() const noexcept override;
		float get_armor_charge_cost_multiplier() const noexcept override;

		const Position&	getMasterPos() const noexcept	{ return masterPos; }
		MonsterType*	getMonsterType() const noexcept	{ return mType; }
		void setMonsterType(MonsterType* newType) noexcept;

		[[nodiscard]] const CountMap&	getDamageMap() const noexcept override;
		[[nodiscard]] uint32_t			getLastHitCreatureId() const noexcept override;
		void							addDamagePoints(const CreaturePtr& attacker, int32_t damagePoints) override;

		[[nodiscard]] bool canPushItems() const;
		[[nodiscard]] bool canSee(const Position& pos) const override;
		[[nodiscard]] bool canSee(const CreaturePtr& creature) const;
		[[nodiscard]] bool canSee(const Position& pos, uint8_t range) const noexcept;
		[[nodiscard]] bool canWalkOnFieldType(CombatType_t combatType) const;
		[[nodiscard]] bool walkToSpawn();
		[[nodiscard]] bool getCombatValues(int32_t& min, int32_t& max) override;
		[[nodiscard]] bool canTarget(const CreatureConstPtr& creature) const;
		[[nodiscard]] bool followTargetFromDistance(const Position& targetPos, Direction& direction) noexcept;
		[[nodiscard]] bool getDanceStep(const Position& creaturePos, const CreatureConstPtr& target, Direction& direction, bool keepAttack = true, bool keepDistance = true);
		[[nodiscard]] bool challengeCreature(const CreaturePtr& creature, bool force = false, uint32_t durationMs = 8000) override;

		[[nodiscard]] bool isBoss(const bool countReward = true) const	{ return mType->info.isBoss or (countReward and mType->info.isRewardBoss); }
		[[nodiscard]] bool isPushable() const							{ return mType->info.pushable and baseSpeed != 0; }
		[[nodiscard]] bool isAttackable() const override				{ return mType->info.isAttackable; }
		[[nodiscard]] bool canPushCreatures() const						{ return mType->info.canPushCreatures; }
		[[nodiscard]] bool isHostile() const							{ return mType->info.isHostile; }
		[[nodiscard]] bool isRewardBoss() const							{ return mType->info.isRewardBoss; }
		[[nodiscard]] bool canSeeInvisibility() const override			{ return isImmune(CONDITION_INVISIBLE); }
		[[nodiscard]] bool isWalkingToSpawn() const						{ return walkingToSpawn; }
		[[nodiscard]] bool hasExtraSwing() override						{ return lastMeleeAttack == 0; }
		[[nodiscard]] bool isFleeing() const;
		[[nodiscard]] bool			isTargetNearby() const noexcept			{ return targetProximityDistance >= 0 and targetProximityDistance <= 1; }
		[[nodiscard]] bool			isIgnoringFieldDamage() const noexcept	{ return ignoreFieldDamage; }
		[[nodiscard]] ThinkLevel	getThinkLevel() const noexcept			{ return thinkLevel; }
		[[nodiscard]] bool			hasFlag(Flag flag) const noexcept		{ return self_config.test(BlackTek::MonsterAi::BaseCast(flag)); }
		[[nodiscard]] bool		isAlpha() const noexcept;
		[[nodiscard]] uint32_t	getAlphaId() const noexcept;
		[[nodiscard]] bool		isPlayingDead() const noexcept;
		void					setFlag(Flag flag, bool enabled) noexcept;
		void					setAlpha(bool enabled);

		bool									setAttackedCreature(const CreaturePtr& creature) override;
		void									applyResolvedTarget(const CreaturePtr& creature);
		void									onMasterTargetChanged(const CreaturePtr& creature);
		[[nodiscard]] bool						isIdle() const noexcept;
		void									setIdle(bool idle) noexcept;
		bool									selectTarget(const CreaturePtr& creature);
		bool									removeTarget(const CreaturePtr& creature);
		void									searchTarget() noexcept;
		[[nodiscard]] std::vector<CreaturePtr>	getTargetList() const;
		[[nodiscard]] std::size_t				getTargetCount() const noexcept;
		[[nodiscard]] std::vector<CreaturePtr>	getFriendList() const;
		[[nodiscard]] std::size_t				getFriendCount() const noexcept;
		[[nodiscard]] bool						hasSightTo(const Position& fromPos, const Position& toPos);
		[[nodiscard]] bool						isInSpawnRange(const Position& pos) const;
		[[nodiscard]] bool						isFriend(const CreatureConstPtr& creature) const;
		[[nodiscard]] bool						isOpponent(const CreatureConstPtr& creature) const;
		[[nodiscard]] bool						canUseAttack(const Position& pos, const CreatureConstPtr& target) const;

		[[nodiscard]] BlackTek::MonsterAi::XorShift64& getRng() noexcept { return rng; }

		void addList() override;
		void removeList() override;
		void setName(const std::string& name);

		void onAttackedCreatureDisappear(bool isLogout) override;
		void onAttacked() override;
		void onAddCondition(ConditionType_t type) override;
		void onPlacedCreature() override;
		void onCreatureAppear(const CreaturePtr& creature, bool isLogin, std::optional<std::span<const CreaturePtr>> spectators = std::nullopt);
		void onRemoveCreature(const CreaturePtr& creature, bool isLogout);
		void onCreatureMove(const CreaturePtr& creature, const TilePtr& newTile, const Position& newPos, const TilePtr& oldTile, const Position& oldPos, bool teleport, std::optional<std::span<const CreaturePtr>> spectators = std::nullopt);
		void onCreatureSay(const CreaturePtr& creature, SpeakClasses type, const std::string& text) override;

		void drainHealth(const CreaturePtr& attacker, int32_t damage) override;
		void changeHealth(int32_t healthChange, bool sendHealthChange = true, std::optional<std::span<const CreaturePtr>> spectators = std::nullopt) override;

		void onWalk() override;
		void onWalkComplete() override;
		void dropLoot(const ContainerPtr& corpse, const CreaturePtr& lastHitCreature);
		void ensureLootPopulated();
		void discardPopulatedLoot() noexcept;

		void setNormalCreatureLight() override;
		void fleeFromTarget(const Position& targetPos, Direction& direction) noexcept;
		void updateLookDirection();
		void updateLookDirectionTo(const Position& targetPos);

		void setID() override
		{
			if (id == 0)
				id = monsterAutoID++;
		}
		void setNameDescription(const std::string& nameDescription) { this->nameDescription = nameDescription; }

		void setMasterPos(Position pos) noexcept { masterPos = pos; }
		void setSpawn(int zoneId) noexcept
		{
			this->spawnZoneId = zoneId;
			self_config.set(BlackTek::MonsterAi::BaseCast(Flag::HasSpawn), zoneId != 0);
		}
		[[nodiscard]] int getSpawn() const noexcept { return spawnZoneId; }

		void setFollowIntent(uint32_t targetId) noexcept;

	private:
		static constexpr std::array<BlackTek::MonsterAi::PositionOffset, 8>	nearest_neighbor	= { { { -1, -1 }, { -1, 0 }, { -1, 1 }, { 0, -1 }, { 0, 1 }, { 1, -1 }, { 1, 0 }, { 1, 1 } } };
		static constexpr std::array<Direction, 8>							neighbor_direction	= { { DIRECTION_NORTHWEST, DIRECTION_WEST, DIRECTION_SOUTHWEST, DIRECTION_NORTH, DIRECTION_SOUTH, DIRECTION_NORTHEAST, DIRECTION_EAST, DIRECTION_SOUTHEAST } };
		static constexpr std::array<bool, 8>								is_corner_step		= { { true, false, true, false, false, true, false, true } };

		std::string name;
		std::string nameDescription;

		MonsterType*					mType = nullptr;
		ContainerPtr					loot_container;
		BlackTek::MonsterAi::XorShift64	rng;

		uint64_t getLostExperience() const override { return skillLoss ? mType->info.experience : 0; }

		int64_t lastMeleeAttack = 0;
		int64_t losCacheTime = 0;

		Position losCacheFromPos;
		Position losCacheToPos;
		Position masterPos;

		int32_t minCombatValue = 0;
		int32_t maxCombatValue = 0;
		int32_t targetProximityDistance = -1;

		int spawnZoneId = 0;
		std::bitset<32> self_config;

		uint32_t getDamageImmunities() const override		{ return mType->info.damageImmunities; }
		uint32_t getConditionImmunities() const override	{ return mType->info.conditionImmunities; }
		uint16_t getLookCorpse() const override				{ return mType->info.lookcorpse; }

		ThinkLevel thinkLevel = ThinkLevel::Normal;

		bool losCacheResult = false;
		bool ignoreFieldDamage = false;
		bool walkingToSpawn = false;
		bool isMasterInRange = false;
		bool loot_populated = false;

		[[nodiscard]] std::array<uint8_t, 8> makeNeighborOrder() noexcept;

		void	initBehaviorFlags() noexcept;
		bool	getRandomStep(const Position& creaturePos, Direction& direction);
		bool	getWanderStep(Direction& direction);
		bool	getChaseStep(const Position& destination, Direction& direction);
		bool	chooseEvadeStep(const Position& lastEvadePos, const std::vector<BlackTek::MonsterAi::ThreatWeight>& threats, uint32_t primaryThreatId, Direction& direction);
		bool	canWalkTo(Position pos, Direction direction);
		bool	isHazardousTile(const Position& pos) const;

		bool	pushItem(const ItemPtr& item);
		void	pushItems(const TilePtr& tile);
		bool	pushCreature(const CreaturePtr& creature);
		void	pushCreatures(const TilePtr& tile);
		void	pushObstaclesBeforeStep(Direction direction);

		void	populateLoot();
		bool	populateLootItem(const ContainerPtr& container, const LootBlock& lootBlock, int32_t lootRate);

		void setCombatValues(int32_t minVal, int32_t maxVal) noexcept
		{
			minCombatValue = minVal;
			maxCombatValue = maxVal;
		}
		void clearCombatValues() noexcept
		{
			minCombatValue = 0;
			maxCombatValue = 0;
		}

		void death(const CreaturePtr& lastHitCreature) override;
		void onEndCondition(ConditionType_t type) override;
		void getPathSearchParams(const CreatureConstPtr& creature, FindPathParams& fpp) const override;

		friend class BlackTek::MonsterAi::Registry;
		friend struct BlackTek::MonsterAi::ScopedCombatValues;
		friend class LuaScriptInterface;
};

#endif
