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

#include "monster.h"

#include "otpch.h"

#include "configmanager.h"
#include "console.h"
#include "creaturecontainer.h"
#include "events.h"
#include "game.h"
#include "iologindata.h"
#include "items.h"
#include "player.h"
#include "spells.h"
#include "zones.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <ranges>

extern Game g_game;
extern Monsters g_monsters;
extern Spells* g_spells;
extern Events* g_events;
extern ConfigManager g_config;

int32_t Monster::despawnRange;
int32_t Monster::despawnRadius;

uint32_t Monster::monsterAutoID = 0x40000000;

namespace BlackTek::MonsterAi
{
	namespace
	{
		enum class DirectionSlot : uint8_t
		{
			First,
			Second,
			Third,
			Fourth,
			Fifth
		};

		using FleeList = std::array<Direction, 5>;
		using ChargeList = std::array<Direction, 3>;
		using EscapeList = std::array<Direction, 3>;

		constexpr std::array<FleeList, 8> FleeMap = { { { DIRECTION_SOUTH, DIRECTION_WEST, DIRECTION_EAST, DIRECTION_SOUTHWEST, DIRECTION_SOUTHEAST },
			{ DIRECTION_WEST, DIRECTION_NORTH, DIRECTION_SOUTH, DIRECTION_NORTHWEST, DIRECTION_SOUTHWEST },
			{ DIRECTION_NORTH, DIRECTION_WEST, DIRECTION_EAST, DIRECTION_NORTHWEST, DIRECTION_NORTHEAST },
			{ DIRECTION_EAST, DIRECTION_NORTH, DIRECTION_SOUTH, DIRECTION_NORTHEAST, DIRECTION_SOUTHEAST },
			{ DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_NORTHEAST, DIRECTION_NORTHWEST, DIRECTION_SOUTHEAST },
			{ DIRECTION_NORTH, DIRECTION_WEST, DIRECTION_NORTHWEST, DIRECTION_SOUTHWEST, DIRECTION_NORTHEAST },
			{ DIRECTION_SOUTH, DIRECTION_EAST, DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST, DIRECTION_NORTHEAST },
			{ DIRECTION_SOUTH, DIRECTION_WEST, DIRECTION_SOUTHWEST, DIRECTION_NORTHWEST, DIRECTION_SOUTHEAST } } };

		constexpr std::array<ChargeList, 8> ChaseMap = { { { DIRECTION_NORTH, DIRECTION_WEST, DIRECTION_EAST },
			{ DIRECTION_EAST, DIRECTION_NORTH, DIRECTION_SOUTH },
			{ DIRECTION_SOUTH, DIRECTION_WEST, DIRECTION_EAST },
			{ DIRECTION_WEST, DIRECTION_NORTH, DIRECTION_SOUTH },
			{ DIRECTION_SOUTH, DIRECTION_WEST, DIRECTION_SOUTHWEST },
			{ DIRECTION_SOUTH, DIRECTION_EAST, DIRECTION_SOUTHEAST },
			{ DIRECTION_NORTH, DIRECTION_WEST, DIRECTION_NORTHWEST },
			{ DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_NORTHEAST } } };

		constexpr std::array<EscapeList, 8> EscapeMap = { { { DIRECTION_NORTH, DIRECTION_NORTHWEST, DIRECTION_NORTHEAST },
			{ DIRECTION_EAST, DIRECTION_NORTHEAST, DIRECTION_SOUTHEAST },
			{ DIRECTION_SOUTH, DIRECTION_SOUTHWEST, DIRECTION_SOUTHEAST },
			{ DIRECTION_WEST, DIRECTION_NORTHWEST, DIRECTION_SOUTHWEST },
			{ DIRECTION_SOUTHWEST, DIRECTION_WEST, DIRECTION_SOUTH },
			{ DIRECTION_SOUTHEAST, DIRECTION_EAST, DIRECTION_SOUTH },
			{ DIRECTION_NORTHWEST, DIRECTION_WEST, DIRECTION_NORTH },
			{ DIRECTION_NORTHEAST, DIRECTION_EAST, DIRECTION_NORTH } } };

		[[nodiscard]] constexpr Direction GetTargetDirection(const int_fast32_t xOffset, const int_fast32_t yOffset) noexcept
		{
			const int_fast32_t xNorm = (xOffset > 0) - (xOffset < 0);
			const int_fast32_t yNorm = (yOffset > 0) - (yOffset < 0);

			constexpr Direction Lookup[3][3] = {
				{ DIRECTION_SOUTHEAST, DIRECTION_SOUTH, DIRECTION_SOUTHWEST },
				{ DIRECTION_EAST, DIRECTION_NONE, DIRECTION_WEST },
				{ DIRECTION_NORTHEAST, DIRECTION_NORTH, DIRECTION_NORTHWEST }
			};

			return Lookup[yNorm + 1][xNorm + 1];
		}

		[[nodiscard]] uint32_t ChebyshevDistance(const Position& a, const Position& b) noexcept
		{
			return static_cast<uint32_t>(std::max<int32_t>(Position::getDistanceX(a, b), Position::getDistanceY(a, b)));
		}

		[[nodiscard]] uint8_t ClampVisionRange(const uint8_t range) noexcept
		{
			constexpr uint8_t MaxRange = static_cast<uint8_t>(std::min<int32_t>(Map::maxViewportX, Map::maxViewportY));
			return std::min<uint8_t>(range, MaxRange);
		}

		[[nodiscard]] uint32_t MeasureFocus(const MonsterType::Focus::Type type, const Monster& self, const Creature& candidate, const DamageLedger& ledger) noexcept
		{
			using Type = MonsterType::Focus::Type;

			switch (type)
			{
				case Type::None:
					return 0;

				case Type::Health:
				{
					const int32_t maxHealth = candidate.getMaxHealth();

					if (maxHealth <= 0)
						return 0;

					const int64_t hp = std::max<int64_t>(0, candidate.getHealth());
					return static_cast<uint32_t>((hp * 1000) / maxHealth);
				}

				case Type::Mana:
				{
					if (const auto player = candidate.getPlayer())
						return static_cast<uint32_t>(std::max<int32_t>(0, player->getMana()));

					return 0;
				}

				case Type::Speed:
					return static_cast<uint32_t>(std::max<int32_t>(0, candidate.getSpeed()));

				case Type::Damage:
					return static_cast<uint32_t>(std::max<int32_t>(0, ledger.TotalBy(candidate.getID())));

				case Type::Distance:
					return ChebyshevDistance(self.getPosition(), candidate.getPosition());
			}

			return 0;
		}

		[[nodiscard]] MonsterType::Focus BuildFocus(const MonsterType::PriorityProfile& profile, const Monster& self, const Creature& candidate, const DamageLedger& ledger) noexcept
		{
			return MonsterType::Focus
			{
				.priority		= MeasureFocus(profile.primary, self, candidate, ledger),
				.tiebreak		= MeasureFocus(profile.secondary, self, candidate, ledger),
				.creature_id	= candidate.getID()
			};
		}

		[[nodiscard]] bool Precedes(const MonsterType::PriorityProfile& profile, const MonsterType::Focus& a, const MonsterType::Focus& b) noexcept
		{
			using Comparison = MonsterType::Focus::Comparison;

			if (a.priority != b.priority)
				return profile.primary_order == Comparison::Greater ? (a.priority > b.priority) : (a.priority < b.priority);

			if (profile.secondary != MonsterType::Focus::Type::None and a.tiebreak != b.tiebreak)
				return profile.secondary_order == Comparison::Greater ? (a.tiebreak > b.tiebreak) : (a.tiebreak < b.tiebreak);

			return a.creature_id < b.creature_id;
		}

		[[nodiscard]] bool IsPositionInSpawnZone(const int spawnZoneId, const Position& pos)
		{
			if (spawnZoneId == 0)
				return false;

			const auto zones = Zones::ZoneManager::GetZonesByPosition(pos);
			return std::ranges::find(zones, spawnZoneId) != zones.end();
		}

		[[nodiscard]] uint32_t DistanceToTerritory(const Monster& monster, const Position& pos)
		{
			const int spawnZoneId = monster.getSpawn();

			if (spawnZoneId != 0)
			{
				if (IsPositionInSpawnZone(spawnZoneId, pos))
					return 0;

				if (const Zones::Zone* zone = Zones::ZoneManager::GetZone(spawnZoneId))
				{
					if (zone->range_end)
					{
						const auto [minX, maxX] = std::minmax(zone->startpos.x, zone->range_end->x);
						const auto [minY, maxY] = std::minmax(zone->startpos.y, zone->range_end->y);
						const auto [minZ, maxZ] = std::minmax(zone->startpos.z, zone->range_end->z);

						if (pos.z < minZ or pos.z > maxZ)
							return std::numeric_limits<uint32_t>::max();

						const int32_t dx = pos.x < minX ? static_cast<int32_t>(minX - pos.x) : (pos.x > maxX ? static_cast<int32_t>(pos.x - maxX) : 0);
						const int32_t dy = pos.y < minY ? static_cast<int32_t>(minY - pos.y) : (pos.y > maxY ? static_cast<int32_t>(pos.y - maxY) : 0);
						return static_cast<uint32_t>(std::max(dx, dy));
					}

					if (not zone->positions.empty())
					{
						uint32_t best = std::numeric_limits<uint32_t>::max();

						for (const Position& tilePos : zone->positions)
						{
							if (tilePos.z == pos.z)
								best = std::min(best, ChebyshevDistance(pos, tilePos));
						}

						return best;
					}
				}
			}

			const Position& home = monster.getMasterPos();

			if (pos.z != home.z)
				return std::numeric_limits<uint32_t>::max();

			return ChebyshevDistance(pos, home);
		}

		[[nodiscard]] bool IsMonsterFriendType(const MonsterType::Behavior& behavior, const std::string& selfRegisteredName, const Monster& candidate) noexcept
		{
			if (candidate.isSummon())
				return false;

			const std::string& candidateName = candidate.getRegisteredName();

			if (behavior.friends.empty())
				return candidateName == selfRegisteredName;

			if (candidateName == selfRegisteredName)
				return true;

			return std::ranges::find(behavior.friends, candidateName) != behavior.friends.end();
		}

		[[nodiscard]] bool AreMutualHivePackmates(
			const Monster& a,
			const MonsterType::Behavior& aBehavior,
			const std::string& aName,
			const Monster& b,
			const MonsterType::Behavior& bBehavior,
			const std::string& bName) noexcept
		{
			if (a.isSummon() or b.isSummon())
				return false;

			if (aBehavior.temperament != MonsterType::Temperament::Hive or bBehavior.temperament != MonsterType::Temperament::Hive)
				return false;

			return IsMonsterFriendType(aBehavior, aName, b) and IsMonsterFriendType(bBehavior, bName, a);
		}

		void RestoreLivingAppearance(Monster& monster, const bool hiddenHealth)
		{
			const auto outfitCondition = static_cast<ConditionOutfit*>(monster.getCondition(CONDITION_OUTFIT));
			const Outfit_t restoredOutfit = outfitCondition ? outfitCondition->getOutfit() : monster.getDefaultOutfit();

			g_game.internalCreatureChangeOutfit(monster.getCreature(), restoredOutfit);
			monster.setHiddenHealth(hiddenHealth);
			g_game.addCreatureHealth(monster.getCreature());
		}

		struct HiveElection
		{
			bool		is_alpha = false;
			uint32_t	alpha_id = 0;
		};

		[[nodiscard]] HiveElection ResolveHiveAlpha(const Registry& registry, const Monster& self, const Registry::Brain& selfBrain, const uint32_t currentAlphaId)
		{
			if (self.isSummon() or not selfBrain.data or selfBrain.data->behavior.temperament != MonsterType::Temperament::Hive)
				return {};

			// Explicit Lua or MonsterType Flag::IsAlpha: user can designate as many Alphas as desired.
			if (self.hasFlag(Monster::Flag::IsAlpha))
				return { .is_alpha = true, .alpha_id = 0 };

			struct Candidate
			{
				uint32_t			id = 0;
				int32_t				max_health = 0;
				uint64_t			roll = 0;
				uint32_t			distance = 0;
				std::string_view	registered_name;
				bool				explicit_alpha = false;
			};

			const Position& myPos = self.getPosition();
			const auto& selfBehavior = selfBrain.data->behavior;
			const std::string& selfName = selfBrain.data->registered_name;

			std::vector<Candidate> pack;
			gtl::flat_hash_set<uint32_t> seenIds;

			const auto addPackMember = [&](const Monster& member, const Registry::Brain& memberBrain)
			{
				const uint32_t memberId = member.getID();

				if (not seenIds.insert(memberId).second)
					return;

				pack.push_back(Candidate{
					.id					= memberId,
					.max_health			= member.getMaxHealth(),
					.roll				= memberBrain.alpha_roll,
					.distance			= ChebyshevDistance(myPos, member.getPosition()),
					.registered_name	= memberBrain.data->registered_name,
					.explicit_alpha		= member.hasFlag(Monster::Flag::IsAlpha) });
			};

			addPackMember(self, selfBrain);

			const auto tryAddCandidate = [&](const MonsterPtr& candidate)
			{
				if (not candidate or candidate.get() == &self or candidate->isRemoved() or candidate->getHealth() <= 0)
					return;

				if (candidate->getPosition().z != myPos.z)
					return;

				const Registry::Brain* candBrain = registry.Find(candidate->getID());

				if (not candBrain or not candBrain->alive or not candBrain->data)
					return;

				if (AreMutualHivePackmates(self, selfBehavior, selfName, *candidate, candBrain->data->behavior, candBrain->data->registered_name))
					addPackMember(*candidate, *candBrain);
			};

			auto spectators = g_game.map.fetchSpectators(myPos);

			for (const auto& creature : spectators)
			{
				if (const auto otherMonster = creature->getMonster())
					tryAddCandidate(otherMonster);
			}

			uint32_t zoneMasterId = 0;

			if (const int spawnZoneId = self.getSpawn(); spawnZoneId != 0)
			{
				if (const Zones::Zone* zone = Zones::ZoneManager::GetZone(spawnZoneId))
				{
					zoneMasterId = zone->master_creature_id;

					for (const auto& [creatureId, spawnEntry] : zone->active_creatures)
					{
						if (const auto other = g_game.getMonsterByID(creatureId))
							tryAddCandidate(other);
					}
				}
			}

			// Rule 1: Follow nearest explicit Alpha (Flag::IsAlpha) if any exist in the pack.
			const Candidate* bestExplicit = nullptr;

			for (const auto& member : pack)
			{
				if (not member.explicit_alpha)
					continue;

				if (not bestExplicit or member.distance < bestExplicit->distance or (member.distance == bestExplicit->distance and member.id == currentAlphaId) or (member.distance == bestExplicit->distance and bestExplicit->id != currentAlphaId and member.id < bestExplicit->id))
				{
					bestExplicit = &member;
				}
			}

			if (bestExplicit)
				return { .is_alpha = false, .alpha_id = bestExplicit->id };

			if (not g_config.GetBoolean(ConfigManager::DEFAULT_ALPHA_SYSTEM))
				return {};

			// Zone master acts as explicit Alpha when no Lua/MonsterType explicit Alpha exists.
			if (zoneMasterId != 0 and seenIds.contains(zoneMasterId))
			{
				const bool selfIsWinner = zoneMasterId == self.getID();
				return { .is_alpha = selfIsWinner, .alpha_id = selfIsWinner ? 0 : zoneMasterId };
			}

			// Solo Hive monster without explicit Alpha falls back to independent behavior.
			if (pack.size() <= 1)
				return {};

			// Rule 2: Mixed-species Hive pack — if a single monster type has count == 1 alongside
			// another type with count > 1 (e.g. 1 Dragon Lord + N Dragons), that singleton is Alpha.
			gtl::flat_hash_map<std::string_view, uint32_t> typeCounts;

			for (const auto& member : pack)
				++typeCounts[member.registered_name];

			std::vector<const Candidate*> pool;

			if (typeCounts.size() > 1)
			{
				const bool hasMultiType = std::ranges::any_of(typeCounts, [](const auto& kv) { return kv.second > 1; });

				if (hasMultiType)
				{
					for (const auto& member : pack)
					{
						if (typeCounts[member.registered_name] == 1)
							pool.push_back(&member);
					}
				}
			}

			if (pool.size() == 1)
			{
				const uint32_t winnerId = pool[0]->id;
				const bool selfIsWinner = winnerId == self.getID();
				return { .is_alpha = selfIsWinner, .alpha_id = selfIsWinner ? 0 : winnerId };
			}

			if (pool.empty())
			{
				pool.reserve(pack.size());

				for (const auto& member : pack)
					pool.push_back(&member);
			}

			// Rule 3 & 4: Highest max HP, tiebreak by per-monster random alpha_roll (unanimous across pack),
			// then lowest creature ID.
			const Candidate* winner = pool[0];

			for (std::size_t i = 1; i < pool.size(); ++i)
			{
				const Candidate* cand = pool[i];

				if (cand->max_health != winner->max_health)
				{
					if (cand->max_health > winner->max_health)
						winner = cand;
				}
				else if (cand->roll != winner->roll)
				{
					if (cand->roll > winner->roll)
						winner = cand;
				}
				else if (cand->id < winner->id)
				{
					winner = cand;
				}
			}

			const bool selfIsWinner = winner->id == self.getID();
			return { .is_alpha = selfIsWinner, .alpha_id = selfIsWinner ? 0 : winner->id };
		}

		[[nodiscard]] PlayerConstPtr ResolveOwningPlayer(const CreatureConstPtr& creature) noexcept
		{
			if (not creature)
				return nullptr;

			if (const auto player = creature->getPlayer())
				return player;

			if (const auto master = creature->getMaster())
				return master->getPlayer();

			return nullptr;
		}

		[[nodiscard]] bool IsAllyOfPlayer(const CreatureConstPtr& candidate, const PlayerConstPtr& ownerPlayer) noexcept
		{
			if (not candidate or not ownerPlayer)
				return false;

			const auto candPlayer = ResolveOwningPlayer(candidate);

			if (not candPlayer)
				return false;

			if (candPlayer == ownerPlayer)
				return true;

			if (ownerPlayer->isPartner(candPlayer))
				return true;

			const auto ownerGuild = ownerPlayer->getGuild();
			return ownerGuild and ownerGuild == candPlayer->getGuild();
		}

		struct DepthGuard
		{
			uint32_t& depth;

			explicit DepthGuard(uint32_t& value) noexcept : depth(value) { ++depth; }
			~DepthGuard() noexcept { --depth; }

			DepthGuard(const DepthGuard&) = delete;
			DepthGuard& operator=(const DepthGuard&) = delete;
		};

		// Zero-allocation awaiters backed directly by Registry::Brain parkables.
		struct WaitTreeAwaiter
		{
			Registry&			registry;
			Registry::Brain&	brain;
			uint32_t			timeout_ms = 0;

			[[nodiscard]] bool await_ready() const noexcept
			{
				return not brain.alive or not brain.events.empty() or not brain.challenge_inbox.empty();
			}

			void await_suspend(const std::coroutine_handle<> handle) const
			{
				registry.ParkTree(brain, handle, timeout_ms);
			}

			void await_resume() const noexcept {}
		};

		struct WaitPathAwaiter
		{
			Registry&			registry;
			Registry::Brain&	brain;
			bool				attacking = true;
			uint32_t			fallback_ms = 250;

			[[nodiscard]] bool await_ready() const noexcept { return not brain.alive; }

			void await_suspend(const std::coroutine_handle<> handle) const
			{
				registry.ParkTreeForPath(brain, handle, attacking, fallback_ms);
			}

			void await_resume() const noexcept {}
		};

		struct WaitSlotSleepAwaiter
		{
			Registry&			registry;
			Registry::Brain&	brain;
			std::size_t			slot_index = 0;
			uint32_t			ms = 0;

			[[nodiscard]] bool await_ready() const noexcept { return not brain.alive; }

			void await_suspend(const std::coroutine_handle<> handle) const
			{
				registry.ParkSlot(brain, slot_index, handle, ms);
			}

			void await_resume() const noexcept {}
		};

		struct WaitSlotRangeAwaiter
		{
			Registry&			registry;
			Registry::Brain&	brain;
			std::size_t			slot_index = 0;

			[[nodiscard]] bool await_ready() const noexcept { return not brain.alive; }

			void await_suspend(const std::coroutine_handle<> handle) const
			{
				registry.ParkSlotForRange(brain, slot_index, handle);
			}

			void await_resume() const noexcept {}
		};
	}

	struct ScopedCombatValues
	{
		Monster& monster;

		ScopedCombatValues(Monster& target, const int32_t minVal, const int32_t maxVal) noexcept
			: monster(target)
		{
			monster.setCombatValues(minVal, maxVal);
		}

		~ScopedCombatValues() noexcept
		{
			monster.clearCombatValues();
		}

		ScopedCombatValues(const ScopedCombatValues&) = delete;
		ScopedCombatValues& operator=(const ScopedCombatValues&) = delete;
	};

	uint64_t MakeMonsterSeed(const void* salt) noexcept
	{
		static std::atomic<uint64_t> seedCounter{ 0x9E3779B97F4A7C15ULL };

		uint64_t z = seedCounter.fetch_add(0x9E3779B97F4A7C15ULL, std::memory_order_relaxed);
		z ^= static_cast<uint64_t>(OTSYS_TIME()) * 0xBF58476D1CE4E5B9ULL;
		z ^= static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(salt));
		z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
		z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
		z ^= z >> 31;
		return z != 0 ? z : 0x9E3779B97F4A7C15ULL;
	}

	// -------------------------------------------------------------------------
	// DamageLedger
	// -------------------------------------------------------------------------

	void DamageLedger::Record(const uint32_t attackerId, const int32_t damage, const int64_t now)
	{
		if (damage <= 0 or attackerId == 0)
			return;

		auto& block = entries[attackerId];
		block.ticks = now;
		block.total += damage;
		last_hit_id = attackerId;
	}

	void DamageLedger::Clear() noexcept
	{
		entries.clear();
		last_hit_id = 0;
	}

	int32_t DamageLedger::TotalBy(const uint32_t attackerId) const noexcept
	{
		const auto it = entries.find(attackerId);
		return it != entries.end() ? it->second.total : 0;
	}

	// -------------------------------------------------------------------------
	// Challengers
	// -------------------------------------------------------------------------

	void Challengers::Accept(const uint32_t creatureId, const int64_t issuedAt, const uint32_t durationMs) noexcept
	{
		if (creatureId == 0 or durationMs == 0)
			return;

		const int64_t expiresAt = issuedAt + static_cast<int64_t>(durationMs);
		const auto it = std::ranges::find_if(entries, [creatureId](const Entry& entry) { return entry.creature_id == creatureId; });

		if (it != entries.end())
		{
			it->issued_at = issuedAt;
			it->expires_at = std::max(it->expires_at, expiresAt);
		}
		else
		{
			entries.push_back(Entry{ .creature_id = creatureId, .issued_at = issuedAt, .expires_at = expiresAt });
		}

		std::ranges::sort(entries, [](const Entry& a, const Entry& b)
		{
			if (a.issued_at != b.issued_at)
				return a.issued_at > b.issued_at;

			return a.expires_at > b.expires_at;
		});

		if (entries.size() > MaxEntries)
			entries.resize(MaxEntries);
	}

	void Challengers::Prune(const int64_t now) noexcept
	{
		std::erase_if(entries, [now](const Entry& entry)
		{ return entry.expires_at <= now; });
	}

	void Challengers::Remove(const uint32_t creatureId) noexcept
	{
		std::erase_if(entries, [creatureId](const Entry& entry)
		{ return entry.creature_id == creatureId; });
	}

	uint32_t Challengers::Current(const int64_t now) noexcept
	{
		Prune(now);
		return entries.empty() ? 0 : entries.front().creature_id;
	}

	bool Challengers::HasActive(const int64_t now) noexcept
	{
		Prune(now);
		return not entries.empty();
	}

	int64_t Challengers::NextExpiry(const int64_t now) noexcept
	{
		Prune(now);
		return entries.empty() ? 0 : entries.front().expires_at;
	}

	// -------------------------------------------------------------------------
	// BehaviourView
	// -------------------------------------------------------------------------

	bool BehaviourView::HasTarget(const uint32_t creatureId) const noexcept
	{
		if (creatureId == 0)
			return false;

		if (target_id == creatureId)
			return true;

		return targets and targets->contains(MonsterType::Focus{ .creature_id = creatureId });
	}

	bool BehaviourView::HasFriend(const uint32_t creatureId) const noexcept
	{
		if (creatureId == 0)
			return false;

		return friends and friends->contains(MonsterType::Focus{ .creature_id = creatureId });
	}

	// -------------------------------------------------------------------------
	// PathBudget
	// -------------------------------------------------------------------------

	void PathBudget::Configure(
		const uint32_t minGrants,
		const uint32_t maxGrants,
		const int64_t tickBudgetUs,
		const uint32_t maxAttackingBurst,
		const uint32_t distantRecalcTolerance) noexcept
	{
		min_grants_per_tick = std::max<uint32_t>(1u, minGrants);
		max_grants_per_tick = std::max<uint32_t>(min_grants_per_tick, maxGrants);
		tick_budget_us = std::max<int64_t>(100, tickBudgetUs);
		max_attacking_burst = std::max<uint32_t>(1u, maxAttackingBurst);
		distant_recalc_tolerance = std::clamp<uint32_t>(distantRecalcTolerance, 1u, 4u);
	}

	bool PathBudget::WithinBudget() const noexcept
	{
		if (granted_this_tick < min_grants_per_tick)
			return true;

		if (granted_this_tick >= max_grants_per_tick)
			return false;

		const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - tick_start).count() + extra_spent_us;
		return elapsedUs < tick_budget_us;
	}

	void PathBudget::ChargeTime(const int64_t microseconds) noexcept
	{
		extra_spent_us += std::max<int64_t>(0, microseconds);
	}

	bool PathBudget::TryAcquire(const bool attacking) noexcept
	{
		if (not WithinBudget())
			return false;

		if (not attacking and not attacking_queue.empty())
			return false;

		++granted_this_tick;
		return true;
	}

	void PathBudget::Enqueue(const uint32_t monsterId, const uint64_t generation, const bool attacking)
	{
		const auto [it, inserted] = queued_generations.try_emplace(monsterId, generation);

		if (not inserted)
		{
			it->second = generation;
			return;
		}

		if (attacking)
			attacking_queue.push_back(Waiter{ .monster_id = monsterId, .generation = generation });

		else
			other_queue.push_back(Waiter{ .monster_id = monsterId, .generation = generation });
	}

	void PathBudget::Drain(Registry& registry)
	{
		tick_start = Clock::now();
		granted_this_tick = 0;
		attacking_streak = 0;
		extra_spent_us = 0;

		while (WithinBudget() and (not attacking_queue.empty() or not other_queue.empty()))
		{
			const bool takeOther = attacking_queue.empty() or (not other_queue.empty() and attacking_streak >= max_attacking_burst);
			auto& queue = takeOther ? other_queue : attacking_queue;

			const Waiter waiter = queue.front();
			queue.pop_front();

			const auto genIt = queued_generations.find(waiter.monster_id);
			const uint64_t latestGeneration = genIt != queued_generations.end() ? genIt->second : waiter.generation;
			queued_generations.erase(waiter.monster_id);

			const Registry::Brain* brain = registry.Find(waiter.monster_id);

			if (not brain or not brain->alive or not brain->waiting_path or brain->path_wait_gen != latestGeneration)
				continue;

			++granted_this_tick;
			attacking_streak = takeOther ? 0 : (attacking_streak + 1);
			registry.WakePathGranted(waiter.monster_id, latestGeneration);
		}
	}

	void PathBudget::Reset() noexcept
	{
		attacking_queue.clear();
		other_queue.clear();
		queued_generations.clear();
		granted_this_tick = 0;
		attacking_streak = 0;
		extra_spent_us = 0;
	}

	// -------------------------------------------------------------------------
	// Registry::Brain
	// -------------------------------------------------------------------------

	std::size_t Registry::Brain::AddSlot(const SlotRole role, const uint8_t range)
	{
		auto& slot = slots.emplace_back();
		slot.role = role;
		slot.range = range;
		return slots.size() - 1;
	}

	void Registry::Brain::AttachSlot(const std::size_t index, BlackTek::Common::SlotTask task) noexcept
	{
		Slot& slot = slots[index];
		slot.task = std::move(task);
		slot.park.handle = slot.task.RawHandle();
		slot.park.generation = 1;
		slot.park.parked = true;
		slot.park.queued = false;
		slot.state = Slot::State::Frozen;
	}

	void Registry::Brain::UpdateRoles(Registry& registry, const uint32_t targetId, const bool engaged, const bool activeAmbient, const bool activeSummon)
	{
		const bool targetChanged = active_target_id != targetId;
		active_target_id = targetId;

		const std::array<bool, 4> desired =
		{
			engaged and targetId != 0, // Offense
			engaged,	 // Defense
			activeAmbient,	   // Ambient
			activeSummon	 // Summon
		};

		for (uint8_t r = 0; r < role_open.size(); ++r)
		{
			const bool openNow = desired[r];

			if (role_open[r] == openNow)
				continue;

			role_open[r] = openNow;

			for (std::size_t i = 0; i < slots.size(); ++i)
			{
				if (BaseCast(slots[i].role) != r)
					continue;

				if (openNow)
				{
					if (slots[i].state == Slot::State::Frozen or slots[i].state == Slot::State::WaitingRange)
						registry.ScheduleSlot(*this, i);
				}
				else
				{
					if (slots[i].state == Slot::State::Sleeping or slots[i].state == Slot::State::WaitingRange)
						registry.FreezeSlot(*this, i);
				}
			}
		}

		if (targetChanged and desired[BaseCast(SlotRole::Offense)])
			WakeRangeWaiters(registry);
	}

	void Registry::Brain::WakeRangeWaiters(Registry& registry)
	{
		if (not alive)
			return;

		for (std::size_t i = 0; i < slots.size(); ++i)
		{
			Slot& slot = slots[i];

			if (slot.state == Slot::State::WaitingRange and role_open[BaseCast(slot.role)])
				registry.WakeSlot(*this, i);
		}
	}

	void Registry::Brain::InvalidateAll() noexcept
	{
		alive = false;
		waiting_path = false;
		++path_wait_gen;
		++tree_slot.generation;
		tree_slot.parked = false;
		tree_slot.queued = false;

		for (Slot& slot : slots)
		{
			++slot.park.generation;
			slot.park.parked = false;
			slot.park.queued = false;
		}
	}

	// -------------------------------------------------------------------------
	// Registry
	// -------------------------------------------------------------------------

	void Registry::Start(const MonsterPtr& monster)
	{
		if (not monster)
			return;

		const uint32_t monsterId = monster->getID();

		if (monsterId == 0)
			return;

		if (brains.contains(monsterId))
			Retire(monsterId);

		auto brain = std::make_unique<Brain>();
		brain->id = monsterId;
		brain->owner = monster;
		brain->data = monster->getMonsterType()->BrainSnapshot();
		brain->alpha_roll = monster->getRng().Next();
		brain->tree_task = RunBrain(*brain);
		brain->tree_slot.handle = brain->tree_task.RawHandle();
		brain->tree_slot.generation = 1;
		brain->tree_slot.parked = true;
		brain->tree_slot.queued = false;

		Brain& ref = *brain;
		brains.emplace(monsterId, std::move(brain));

		if (ref.data and ref.data->behavior.temperament == MonsterType::Temperament::Hive)
			NotifyHivePack(*monster, Trigger::Allegiance, monsterId);

		// Start suspended: first resume happens on the next MonsterAi::Tick(), never inside placeCreature.
		EnqueueTreeWake(ref);
	}

	void Registry::Restart(const MonsterPtr& monster)
	{
		if (not monster)
			return;

		const uint32_t monsterId = monster->getID();
		const Brain* previous = Find(monsterId);

		if (not previous)
		{
			Start(monster);
			return;
		}

		const DamageLedger ledger = previous->damage_ledger;
		const uint32_t explicitTargetId = previous->explicit_target_id;
		const bool wasPlayingDead = previous->view.playing_dead;

		Start(monster);

		if (Brain* current = Find(monsterId))
		{
			current->damage_ledger = ledger;
			current->explicit_target_id = explicitTargetId;
		}

		if (wasPlayingDead and not monster->isRemoved() and monster->getHealth() > 0)
			RestoreLivingAppearance(*monster, monster->getMonsterType()->info.hiddenHealth);
	}

	void Registry::Retire(const uint32_t monsterId)
	{
		const auto it = brains.find(monsterId);

		if (it == brains.end())
			return;

		auto brain = std::move(it->second);
		brains.erase(it);

		const bool wasHive = brain->data and brain->data->behavior.temperament == MonsterType::Temperament::Hive;
		const MonsterPtr owner = wasHive ? brain->owner.lock() : nullptr;

		brain->InvalidateAll();
		graveyard.push_back(std::move(brain));

		if (owner)
			NotifyHivePack(*owner, Trigger::Allegiance, monsterId);

		if (depth == 0)
			DrainGraveyard();
	}

	void Registry::Notify(const uint32_t monsterId, const Trigger trigger, const uint32_t sourceId, const Position& pos)
	{
		Brain* brain = Find(monsterId);

		if (not brain or not brain->alive)
			return;

		// Coalesce repeated movement and appear notifications to bound burst overhead
		// and prevent high-frequency proximity traffic from evicting combat triggers.
		if (trigger == Trigger::TargetMoved or trigger == Trigger::Moved)
		{
			const auto existing = std::ranges::find_if(brain->events, [trigger, sourceId](const EventCmd& cmd)
			{
				return cmd.trigger == trigger and cmd.source_id == sourceId;
			});

			if (existing != brain->events.end())
			{
				existing->pos = pos;
				EnqueueTreeWake(*brain);
				return;
			}
		}
		else if (trigger == Trigger::Appear)
		{
			if (sourceId != 0 and std::ranges::find(brain->pending_appear_ids, sourceId) == brain->pending_appear_ids.end())
			{
				constexpr std::size_t MaxPendingAppearIds = 16;

				if (brain->pending_appear_ids.size() >= MaxPendingAppearIds)
					brain->pending_appear_ids.erase(brain->pending_appear_ids.begin());

				brain->pending_appear_ids.push_back(sourceId);
			}

			const auto existing = std::ranges::find_if(brain->events, [](const EventCmd& cmd)
			{
				return cmd.trigger == Trigger::Appear;
			});

			if (existing != brain->events.end())
			{
				existing->source_id = sourceId;
				existing->pos = pos;
				EnqueueTreeWake(*brain);
				return;
			}
		}

		constexpr std::size_t MaxEvents = 32;

		if (brain->events.size() >= MaxEvents)
			brain->events.erase(brain->events.begin());

		brain->events.push_back(EventCmd{ .trigger = trigger, .source_id = sourceId, .pos = pos });
		EnqueueTreeWake(*brain);
	}

	void Registry::NotifyChallenge(const uint32_t monsterId, const uint32_t challengerId, const uint32_t durationMs)
	{
		Brain* brain = Find(monsterId);

		if (not brain or not brain->alive)
			return;

		if (brain->challenge_inbox.size() >= Challengers::MaxEntries)
			brain->challenge_inbox.erase(brain->challenge_inbox.begin());

		brain->challenge_inbox.push_back(ChallengeCmd{
			.challenger_id	= challengerId,
			.issued_at		= OTSYS_TIME(),
			.duration_ms	= durationMs });

		Notify(monsterId, Trigger::Challenge, challengerId);
	}

	void Registry::NotifySpectators(const Position& pos, const Trigger trigger, const uint32_t sourceId)
	{
		SpectatorVec spectators;
		g_game.map.getSpectators(spectators, pos, false, false);

		for (const auto& creature : spectators.monsters())
		{
			if (creature->getID() != sourceId)
				Notify(creature->getID(), trigger, sourceId, pos);
		}
	}

	void Registry::NotifyRevealed(const CreaturePtr& creature)
	{
		if (not creature or creature->isRemoved())
			return;

		const Position& pos = creature->getPosition();
		const uint32_t creatureId = creature->getID();
		SpectatorVec spectators;
		g_game.map.getSpectators(spectators, pos, false, false);

		const auto newlyNoticed = [&](const CreaturePtr& spectator)
		{
			const auto monster = spectator->getMonster();

			if (not monster or monster->getID() == creatureId or monster->canSeeInvisibility())
				return false;

			const BehaviourView* view = View(monster->getID());
			return view and not view->HasTarget(creatureId) and monster->canSee(pos, monster->getMonsterType()->info.vision.vision_range) and monster->isOpponent(creature);
		};

		for (const auto& spectator : spectators.monsters() | std::views::filter(newlyNoticed))
			Notify(spectator->getID(), Trigger::Appear, creatureId, pos);
	}

	void Registry::NotifyFriends(const Monster& distressed, const uint32_t attackerId)
	{
		if (attackerId == 0)
			return;

		const Position& pos = distressed.getPosition();
		SpectatorVec spectators;
		g_game.map.getSpectators(spectators, pos, false, false);

		for (const auto& creature : spectators.monsters())
		{
			const uint32_t friendId = creature->getID();

			if (friendId == distressed.getID())
				continue;

			const Brain* friendBrain = Find(friendId);

			if (not friendBrain or not friendBrain->alive or not friendBrain->data or not friendBrain->data->is_hostile)
				continue;

			const auto friendMonster = creature->getMonster();

			if (not friendMonster or not friendMonster->hasFlag(Monster::Flag::RespondsToAllyDistress))
				continue;

			const auto& behavior = friendBrain->data->behavior;
			const bool isMySummon = distressed.isSummon() and distressed.getMaster() and distressed.getMaster()->getID() == friendId;
			const bool isFriendType = IsMonsterFriendType(behavior, friendBrain->data->registered_name, distressed);

			if (isMySummon or isFriendType)
				Notify(friendId, Trigger::AllyDistress, attackerId, pos);
		}
	}

	void Registry::NotifyHivePack(const Monster& alpha, const Trigger trigger, const uint32_t sourceId)
	{
		const Brain* selfBrain = Find(alpha.getID());
		const MonsterType* mType = alpha.getMonsterType();

		if (not mType)
			return;

		const auto& selfBehavior = selfBrain and selfBrain->data ? selfBrain->data->behavior : mType->info.behavior;
		const std::string& selfName = selfBrain and selfBrain->data ? selfBrain->data->registered_name : alpha.getRegisteredName();
		const Position& pos = alpha.getPosition();

		gtl::flat_hash_set<uint32_t> notified;

		const auto tryNotify = [&](const MonsterPtr& candidate)
		{
			if (not candidate or candidate->getID() == alpha.getID())
				return;

			const uint32_t candId = candidate->getID();

			if (not notified.insert(candId).second)
				return;

			const Brain* candBrain = Find(candId);

			if (not candBrain or not candBrain->alive or not candBrain->data)
				return;

			if (AreMutualHivePackmates(alpha, selfBehavior, selfName, *candidate, candBrain->data->behavior, candBrain->data->registered_name))
				Notify(candId, trigger, sourceId, pos);
		};

		SpectatorVec spectators;
		g_game.map.getSpectators(spectators, pos, false, false);

		for (const auto& creature : spectators.monsters())
			tryNotify(creature->getMonster());

		if (const int spawnZoneId = alpha.getSpawn(); spawnZoneId != 0)
		{
			if (const Zones::Zone* zone = Zones::ZoneManager::GetZone(spawnZoneId))
			{
				for (const auto& [creatureId, spawnEntry] : zone->active_creatures)
					tryNotify(g_game.getMonsterByID(creatureId));
			}
		}
	}

	void Registry::NotifyTargetMoved(const uint32_t monsterId, const uint32_t targetId, const Position& newPos)
	{
		Brain* brain = Find(monsterId);

		if (not brain or not brain->alive)
			return;

		if (brain->active_target_id == targetId)
			brain->WakeRangeWaiters(*this);

		Notify(monsterId, Trigger::TargetMoved, targetId, newPos);
	}

	void Registry::NotifySelfMoved(const uint32_t monsterId)
	{
		Brain* brain = Find(monsterId);

		if (not brain or not brain->alive)
			return;

		brain->WakeRangeWaiters(*this);
	}

	void Registry::WakePathGranted(const uint32_t monsterId, const uint64_t generation)
	{
		Brain* brain = Find(monsterId);

		if (not brain or not brain->alive or not brain->waiting_path or brain->path_wait_gen != generation)
			return;

		brain->waiting_path = false;
		Notify(monsterId, Trigger::PathGranted);
	}

	void Registry::ParkTree(Brain& brain, const std::coroutine_handle<> handle, const uint32_t timeoutMs)
	{
		if (not brain.alive)
			return;

		brain.tree_slot.handle = handle;
		brain.tree_slot.parked = true;
		brain.tree_slot.queued = false;
		const uint64_t token = ++brain.tree_slot.generation;

		if (not brain.events.empty() or not brain.challenge_inbox.empty())
		{
			EnqueueTreeWake(brain);
			return;
		}

		if (timeoutMs > 0)
		{
			wakes.push(WakeEntry{
				.when		= Clock::now() + std::chrono::milliseconds(timeoutMs),
				.brain_id	= brain.id,
				.slot_index	= -1,
				.generation	= token });
		}
	}

	void Registry::ParkTreeForPath(Brain& brain, const std::coroutine_handle<> handle, const bool attacking, const uint32_t fallbackMs)
	{
		if (not brain.alive)
			return;

		brain.waiting_path = true;
		const uint64_t waitGen = ++brain.path_wait_gen;
		g_path_budget.Enqueue(brain.id, waitGen, attacking);

		ParkTree(brain, handle, fallbackMs);
	}

	void Registry::ParkSlot(Brain& brain, const std::size_t slotIndex, const std::coroutine_handle<> handle, const uint32_t ms)
	{
		if (not brain.alive or slotIndex >= brain.slots.size())
			return;

		Slot& slot = brain.slots[slotIndex];
		slot.park.handle = handle;
		slot.park.parked = true;
		slot.park.queued = false;
		slot.remaining_ms = ms;

		if (brain.role_open[BaseCast(slot.role)])
			ScheduleSlot(brain, slotIndex);

		else
			slot.state = Slot::State::Frozen;
	}

	void Registry::ParkSlotForRange(Brain& brain, const std::size_t slotIndex, const std::coroutine_handle<> handle)
	{
		if (not brain.alive or slotIndex >= brain.slots.size())
			return;

		Slot& slot = brain.slots[slotIndex];
		slot.park.handle = handle;
		slot.park.parked = true;
		slot.park.queued = false;
		++slot.park.generation;
		slot.remaining_ms = 0;

		if (brain.role_open[BaseCast(slot.role)])
			slot.state = Slot::State::WaitingRange;

		else
			slot.state = Slot::State::Frozen;
	}

	void Registry::ScheduleSlot(Brain& brain, const std::size_t slotIndex)
	{
		if (not brain.alive or slotIndex >= brain.slots.size())
			return;

		Slot& slot = brain.slots[slotIndex];

		if (not slot.park.parked)
			return;

		const uint64_t token = ++slot.park.generation;
		slot.park.queued = false;

		if (slot.state == Slot::State::Frozen and slot.remaining_ms > 0)
		{
			const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - slot.frozen_at).count();
			slot.remaining_ms = static_cast<uint32_t>(std::max<int64_t>(static_cast<int64_t>(slot.remaining_ms) - elapsed, 0));
		}

		if (slot.remaining_ms == 0)
		{
			slot.state = Slot::State::Sleeping;
			EnqueueSlotWake(brain, slotIndex);
			return;
		}

		slot.state = Slot::State::Sleeping;
		slot.wake_time = Clock::now() + std::chrono::milliseconds(slot.remaining_ms);

		wakes.push(WakeEntry{
			.when		= slot.wake_time,
			.brain_id	= brain.id,
			.slot_index	= static_cast<int32_t>(slotIndex),
			.generation	= token });
	}

	void Registry::FreezeSlot(Brain& brain, const std::size_t slotIndex)
	{
		if (slotIndex >= brain.slots.size())
			return;

		Slot& slot = brain.slots[slotIndex];

		if (slot.state == Slot::State::Sleeping)
		{
			const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(slot.wake_time - Clock::now()).count();
			slot.remaining_ms = static_cast<uint32_t>(std::max<int64_t>(left, 0));
		}
		else
		{
			slot.remaining_ms = 0;
		}

		slot.frozen_at = Clock::now();
		++slot.park.generation;
		slot.park.queued = false;
		slot.state = Slot::State::Frozen;
	}

	void Registry::WakeSlot(Brain& brain, const std::size_t slotIndex)
	{
		if (not brain.alive or slotIndex >= brain.slots.size())
			return;

		Slot& slot = brain.slots[slotIndex];

		if (not slot.park.parked)
			return;

		++slot.park.generation;
		slot.park.queued = false;
		slot.state = Slot::State::Sleeping;
		EnqueueSlotWake(brain, slotIndex);
	}

	void Registry::EnqueueTreeWake(Brain& brain)
	{
		if (not brain.alive or not brain.tree_slot.parked or brain.tree_slot.queued)
			return;

		brain.tree_slot.queued = true;
		ready.push_back(ReadyItem{
			.brain_id	= brain.id,
			.slot_index	= -1,
			.generation	= brain.tree_slot.generation });
	}

	void Registry::EnqueueSlotWake(Brain& brain, const std::size_t slotIndex)
	{
		if (not brain.alive or slotIndex >= brain.slots.size())
			return;

		Slot& slot = brain.slots[slotIndex];

		if (not slot.park.parked or slot.park.queued)
			return;

		slot.park.queued = true;
		ready.push_back(ReadyItem{
			.brain_id	= brain.id,
			.slot_index	= static_cast<int32_t>(slotIndex),
			.generation	= slot.park.generation });
	}

	void Registry::Resume(const ReadyItem& item)
	{
		Brain* brain = Find(item.brain_id);

		if (not brain or not brain->alive)
			return;

		Parkable* park = nullptr;

		if (item.slot_index < 0)
		{
			park = &brain->tree_slot;
		}
		else
		{
			const auto idx = static_cast<std::size_t>(item.slot_index);

			if (idx >= brain->slots.size())
				return;

			park = &brain->slots[idx].park;
		}

		if (not park->parked or park->generation != item.generation or not park->handle)
			return;

		// Hold strong MonsterPtr only for the duration of this active resume step.
		const MonsterPtr monster = brain->owner.lock();

		if (not monster or monster->isRemoved() or monster->getHealth() <= 0)
		{
			Retire(item.brain_id);
			return;
		}

		park->parked = false;
		park->queued = false;
		++park->generation;

		if (item.slot_index >= 0)
			brain->slots[static_cast<std::size_t>(item.slot_index)].state = Slot::State::Running;

		const std::coroutine_handle<> handle = park->handle;

		{
			const DepthGuard guard{ depth };
			handle.resume();
		}

		// Re-lookup: the resume itself could have retired this brain (e.g. reflect kill).
		Brain* afterBrain = Find(item.brain_id);

		if (not afterBrain or not afterBrain->alive)
			return;

		if (item.slot_index < 0)
		{
			if (afterBrain->tree_task.Done())
			{
				if (const auto ex = afterBrain->tree_task.TakeException())
				{
					try
					{
						std::rethrow_exception(ex);
					}
					catch (const std::exception& err)
					{
						BlackTek::Console::Error("MonsterAi::Registry::Resume: unhandled tree exception for monster {}: {}", item.brain_id, err.what());
					}
					catch (...)
					{
						BlackTek::Console::Error("MonsterAi::Registry::Resume: unknown tree exception for monster {}", item.brain_id);
					}
				}

				Retire(item.brain_id);
			}
		}
		else
		{
			const auto idx = static_cast<std::size_t>(item.slot_index);

			if (idx < afterBrain->slots.size() and afterBrain->slots[idx].task.Done())
			{
				if (const auto ex = afterBrain->slots[idx].task.TakeException())
				{
					try
					{
						std::rethrow_exception(ex);
					}
					catch (const std::exception& err)
					{
						BlackTek::Console::Error("MonsterAi::Registry::Resume: unhandled slot exception for monster {}: {}", item.brain_id, err.what());
					}
					catch (...)
					{
						BlackTek::Console::Error("MonsterAi::Registry::Resume: unknown slot exception for monster {}", item.brain_id);
					}
				}
			}
		}
	}

	void Registry::DrainGraveyard() noexcept
	{
		if (graveyard.empty())
			return;

		auto condemned = std::exchange(graveyard, {});
		condemned.clear();
	}

	void Registry::Tick()
	{
		g_path_budget.Drain(*this);

		const auto now = Clock::now();

		while (not wakes.empty() and wakes.top().when <= now)
		{
			const WakeEntry entry = wakes.top();
			wakes.pop();

			Brain* brain = Find(entry.brain_id);

			if (not brain or not brain->alive)
				continue;

			if (entry.slot_index < 0)
			{
				if (brain->tree_slot.parked and brain->tree_slot.generation == entry.generation)
					EnqueueTreeWake(*brain);
			}
			else
			{
				const auto idx = static_cast<std::size_t>(entry.slot_index);

				if (idx < brain->slots.size() and brain->slots[idx].park.parked and brain->slots[idx].park.generation == entry.generation)
					EnqueueSlotWake(*brain, idx);
			}
		}

		while (not ready.empty())
		{
			const ReadyItem item = ready.front();
			ready.pop_front();
			Resume(item);
		}

		if (depth == 0)
			DrainGraveyard();
	}

	void Registry::Shutdown() noexcept
	{
		for (auto& [id, brain] : brains)
		{
			if (brain)
			{
				brain->InvalidateAll();
				graveyard.push_back(std::move(brain));
			}
		}

		brains.clear();
		wakes = {};
		ready.clear();
		g_path_budget.Reset();
		DrainGraveyard();
	}

	Registry::Brain* Registry::Find(const uint32_t monsterId) noexcept
	{
		const auto it = brains.find(monsterId);
		return it != brains.end() ? it->second.get() : nullptr;
	}

	const Registry::Brain* Registry::Find(const uint32_t monsterId) const noexcept
	{
		const auto it = brains.find(monsterId);
		return it != brains.end() ? it->second.get() : nullptr;
	}

	const BehaviourView* Registry::View(const uint32_t monsterId) const noexcept
	{
		const Brain* brain = Find(monsterId);
		return (brain and brain->alive) ? &brain->view : nullptr;
	}

	DamageLedger* Registry::Ledger(const uint32_t monsterId) noexcept
	{
		Brain* brain = Find(monsterId);
		return (brain and brain->alive) ? &brain->damage_ledger : nullptr;
	}

	const DamageLedger* Registry::Ledger(const uint32_t monsterId) const noexcept
	{
		const Brain* brain = Find(monsterId);
		return (brain and brain->alive) ? &brain->damage_ledger : nullptr;
	}

	void Tick()
	{
		g_registry.Tick();
	}

	// -------------------------------------------------------------------------
	// Pooled Slot Coroutines
	// -------------------------------------------------------------------------

	namespace
	{
		template <typename UseFn>
		BlackTek::Common::SlotTask MakeCombatSlot(
			Registry::Brain& brain,
			const std::size_t slotIndex,
			const uint32_t intervalMs,
			const uint8_t chance,
			const uint8_t range,
			const SlotRole role,
			const bool isMelee,
			const bool needsDirection,
			UseFn use,
			const uint8_t radius = 0)
		{
			constexpr uint32_t MinimumPeriodMs = 50;
			const uint32_t period = std::max(intervalMs, MinimumPeriodMs);

			{
				uint32_t jitter = 100;

				if (const auto monster = brain.owner.lock())
					jitter = monster->getRng().Range(50, 200);

				co_await WaitSlotSleepAwaiter{ g_registry, brain, slotIndex, jitter };
			}

			while (brain.alive)
			{
				bool inRangeOrUsable = false;

				{
					const auto monster = brain.owner.lock();

					if (not monster or monster->isRemoved() or monster->getHealth() <= 0)
						co_return;

					if (role != SlotRole::Offense or monster->isHostile() or monster->isSummon() or brain.view.has_challenger or (brain.view.target_id != 0 and monster->hasFlag(Monster::Flag::KillsToSurvive)))
					{
						const CreaturePtr target = role == SlotRole::Offense ? g_game.getCreatureByID(brain.active_target_id) : monster->getCreature();

						if (target and not target->isRemoved() and target->getHealth() > 0)
						{
							bool usable = true;

							if (role == SlotRole::Offense)
							{
								usable = monster->canTarget(target);

								if (usable)
								{
									const Position& from = monster->getPosition();
									const Position& to = target->getPosition();
									const uint32_t distance = ChebyshevDistance(from, to);
									const uint32_t effectiveLimit = range != 0 ? range : radius;
									usable = (effectiveLimit == 0 or distance <= effectiveLimit) and (distance <= 1 or monster->hasSightTo(from, to));
								}
							}

							if (usable)
							{
								inRangeOrUsable = true;

								if (monster->getRng().RollPercent(chance))
								{
									if (needsDirection and role == SlotRole::Offense)
										monster->updateLookDirectionTo(target->getPosition());

									use(*monster, target);
								}
							}
						}
					}

					if (not inRangeOrUsable and isMelee)
					{
						// Out of melee range: reset lastMeleeAttack so the monster gets its extra swing on re-entry.
						if (const auto m = brain.owner.lock())
							use(*m, nullptr);
					}
				}

				if (not brain.alive)
					co_return;

				if (not inRangeOrUsable)
				{
					// Event-driven wake: park until target or self moves, or target changes.
					co_await WaitSlotRangeAwaiter{ g_registry, brain, slotIndex };
				}
				else
				{
					co_await WaitSlotSleepAwaiter{ g_registry, brain, slotIndex, period };
				}
			}
		}

		BlackTek::Common::SlotTask MakeSummonSlot(Registry::Brain& brain, const std::size_t slotIndex, const summonBlock_t summon)
		{
			constexpr uint32_t MinimumPeriodMs = 200;
			const uint32_t period = std::max(summon.speed, MinimumPeriodMs);
			const std::string lowerSummonName = asLowerCaseString(summon.name);

			{
				uint32_t jitter = 200;

				if (const auto monster = brain.owner.lock())
					jitter = monster->getRng().Range(100, std::min<uint32_t>(period, 500));

				co_await WaitSlotSleepAwaiter{ g_registry, brain, slotIndex, jitter };
			}

			while (brain.alive)
			{
				{
					const auto monster = brain.owner.lock();

					if (not monster or monster->isRemoved() or monster->getHealth() <= 0)
						co_return;

					const uint32_t maxSummons = brain.data->max_summons;

					if (not monster->isSummon() and maxSummons > 0 and monster->getSummonCount() < maxSummons and not Zones::ZoneManager::HasWorldFlag(monster->getTile(), Zones::ZoneFlag::NoSummons))
					{
						bool underPerNameCap = true;

						if (summon.max > 0)
						{
							uint32_t sameNameCount = 0;

							for (const auto& existing : monster->getSummons())
							{
								if (existing and existing->getRegisteredName() == lowerSummonName)
									++sameNameCount;
							}

							underPerNameCap = sameNameCount < summon.max;
						}

						if (underPerNameCap and monster->getRng().RollPercent(summon.chance))
						{
							if (MonsterPtr created = g_game.MakeMonster(summon.name))
							{
								created->setDropLoot(false);
								created->discardPopulatedLoot();

								if (g_game.placeCreature(created, monster->getPosition(), false, summon.force, summon.effect))
								{
									created->setSkillLoss(false);
									created->setMaster(monster);

									if (summon.masterEffect != CONST_ME_NONE)
										g_game.addMagicEffect(monster->getPosition(), summon.masterEffect);
								}
							}
						}
					}
				}

				if (not brain.alive)
					co_return;

				co_await WaitSlotSleepAwaiter{ g_registry, brain, slotIndex, period };
			}
		}

		BlackTek::Common::SlotTask MakeYellSlot(Registry::Brain& brain, const std::size_t slotIndex)
		{
			const uint32_t period = std::max<uint32_t>(brain.data->yell_speed_ticks, 1000);

			{
				uint32_t jitter = 500;

				if (const auto monster = brain.owner.lock())
					jitter = monster->getRng().Range(250, std::min<uint32_t>(period, 2000));

				co_await WaitSlotSleepAwaiter{ g_registry, brain, slotIndex, jitter };
			}

			while (brain.alive)
			{
				{
					const auto monster = brain.owner.lock();

					if (not monster or monster->isRemoved() or monster->getHealth() <= 0)
						co_return;

					const auto& voices = brain.data->voices;

					if (not voices.empty() and monster->getRng().RollPercent(brain.data->yell_chance))
					{
						const uint32_t idx = monster->getRng().Range(static_cast<uint32_t>(voices.size()));
						const voiceBlock_t& vb = voices[idx];
						g_game.internalCreatureSay(monster, vb.yellText ? TALKTYPE_MONSTER_YELL : TALKTYPE_MONSTER_SAY, vb.text, false);
					}
				}

				if (not brain.alive)
					co_return;

				co_await WaitSlotSleepAwaiter{ g_registry, brain, slotIndex, period };
			}
		}
	}

	void Registry::LaunchSlots(Brain& brain)
	{
		const auto& data = *brain.data;
		const auto ownerMonster = brain.owner.lock();
		const bool allowRanged = ownerMonster ? ownerMonster->hasFlag(Monster::Flag::UsesRangedAttacks) : UsesRangedAttacks(data.behavior.think_level);
		const bool hasMelee = not data.melee_attacks.empty();

		auto summonableEntries = data.summons | std::views::filter([](const summonBlock_t& summon) { return summon.summonable; });
		const std::size_t summonSlots = static_cast<std::size_t>(std::ranges::distance(summonableEntries));

		const std::size_t yellSlots = (data.yell_speed_ticks > 0 and not data.voices.empty()) ? 1 : 0;

		brain.slots.reserve(
			data.melee_attacks.size() + (allowRanged ? data.ranged_attacks.size() : 0) + data.attack_abilities.size() + data.defense_abilities.size() + data.attack_fields.size() + data.defense_fields.size() + data.attack_spells.size() + data.defense_spells.size() + summonSlots + yellSlots);

		for (const auto& item : data.melee_attacks)
		{
			const std::size_t idx = brain.AddSlot(SlotRole::Offense, 1);
			brain.AttachSlot(idx, MakeCombatSlot(brain, idx, item.entry.interval, item.entry.data.chance, 1, SlotRole::Offense, true, false, [minVal = item.entry.data.minimum, maxVal = item.entry.data.maximum, spell = item.spell](Monster& monster, const CreaturePtr& target) -> bool
			{
				if (not target)
				{
					monster.lastMeleeAttack = 0;
					return false;
				}

				const ScopedCombatValues guard{ monster, minVal, maxVal };
				spell->castSpell(monster.getCreature(), target);
				monster.lastMeleeAttack = OTSYS_TIME();
				return true;
			}));
		}

		if (allowRanged)
		{
			for (const auto& item : data.ranged_attacks)
			{
				const std::size_t idx = brain.AddSlot(SlotRole::Offense, item.entry.data.range);
				brain.AttachSlot(idx, MakeCombatSlot(brain, idx, item.entry.interval, item.entry.data.chance, item.entry.data.range, SlotRole::Offense, false, false, [hasMelee, minVal = item.entry.data.minimum, maxVal = item.entry.data.maximum, spell = item.spell](Monster& monster, const CreaturePtr& target) -> bool
				{
					if (not target)
						return false;

					if (hasMelee and Position::areInRange<1, 1>(monster.getPosition(), target->getPosition()))
						return false;

					const ScopedCombatValues guard{ monster, minVal, maxVal };
					spell->castSpell(monster.getCreature(), target);
					return true;
				}));
			}
		}

		for (const auto& item : data.attack_abilities)
		{
			const uint8_t effectiveRange = item.entry.data.range > 0 ? item.entry.data.range : item.entry.data.length;

			if (allowRanged or effectiveRange <= 1)
			{
				const bool needsDir = item.entry.data.length > 0 and not item.entry.data.needs_target;
				const std::size_t idx = brain.AddSlot(SlotRole::Offense, effectiveRange);
				brain.AttachSlot(idx, MakeCombatSlot(brain, idx, item.entry.interval, item.entry.data.chance, effectiveRange, SlotRole::Offense, false, needsDir, [minVal = item.entry.data.minimum, maxVal = item.entry.data.maximum, spell = item.spell](Monster& monster, const CreaturePtr& target) -> bool
				{
					if (not target)
						return false;

					const ScopedCombatValues guard{ monster, minVal, maxVal };
					spell->castSpell(monster.getCreature(), target);
					return true;
				}, item.entry.data.radius));
			}
		}

		for (const auto& item : data.defense_abilities)
		{
			const std::size_t idx = brain.AddSlot(SlotRole::Defense, 0);
			brain.AttachSlot(idx, MakeCombatSlot(brain, idx, item.entry.interval, item.entry.data.chance, 0, SlotRole::Defense, false, false, [minVal = item.entry.data.minimum, maxVal = item.entry.data.maximum, spell = item.spell](Monster& monster, const CreaturePtr& target) -> bool
			{
				if (not target)
					return false;

				const ScopedCombatValues guard{ monster, minVal, maxVal };
				spell->castSpell(monster.getCreature(), target);
				return true;
			}));
		}

		for (const auto& item : data.attack_fields)
		{
			const uint8_t effectiveRange = item.entry.data.range > 0 ? item.entry.data.range : item.entry.data.length;

			if (allowRanged or effectiveRange <= 1)
			{
				const bool needsDir = item.entry.data.length > 0 and not item.entry.data.needs_target;
				const std::size_t idx = brain.AddSlot(SlotRole::Offense, effectiveRange);
				brain.AttachSlot(idx, MakeCombatSlot(brain, idx, item.entry.interval, item.entry.data.chance, effectiveRange, SlotRole::Offense, false, needsDir, [spell = item.spell](Monster& monster, const CreaturePtr& target) -> bool
				{
					if (not target)
						return false;

					const ScopedCombatValues guard{ monster, 0, 0 };
					spell->castSpell(monster.getCreature(), target);
					return true;
				}, item.entry.data.radius));
			}
		}

		for (const auto& item : data.defense_fields)
		{
			const std::size_t idx = brain.AddSlot(SlotRole::Defense, 0);
			brain.AttachSlot(idx, MakeCombatSlot(brain, idx, item.entry.interval, item.entry.data.chance, 0, SlotRole::Defense, false, false, [spell = item.spell](Monster& monster, const CreaturePtr& target) -> bool
			{
				if (not target)
					return false;

				const ScopedCombatValues guard{ monster, 0, 0 };
				spell->castSpell(monster.getCreature(), target);
				return true;
			}));
		}

		for (const auto& item : data.attack_spells)
		{
			if (allowRanged or item.data.range <= 1)
			{
				const std::size_t idx = brain.AddSlot(SlotRole::Offense, item.data.range);
				brain.AttachSlot(idx, MakeCombatSlot(brain, idx, item.interval, item.data.chance, item.data.range, SlotRole::Offense, false, item.data.needs_direction, [minVal = item.data.minimum, maxVal = item.data.maximum, instantName = item.data.instant_name, callback = item.data.callback](Monster& monster, const CreaturePtr& target) -> bool
				{
					if (not target)
						return false;

					const ScopedCombatValues guard{ monster, minVal, maxVal };

					if (not instantName.empty())
					{
						if (InstantSpell* instant = g_spells->getInstantSpellByName(instantName))
							return instant->castSpell(monster.getCreature(), target);

						return false;
					}

					if (callback)
						return callback->castSpell(monster.getCreature(), target);

					return false;
				}));
			}
		}

		for (const auto& item : data.defense_spells)
		{
			const std::size_t idx = brain.AddSlot(SlotRole::Defense, 0);
			brain.AttachSlot(idx, MakeCombatSlot(brain, idx, item.interval, item.data.chance, 0, SlotRole::Defense, false, false, [minVal = item.data.minimum, maxVal = item.data.maximum, instantName = item.data.instant_name, callback = item.data.callback](Monster& monster, const CreaturePtr& target) -> bool
			{
				if (not target)
					return false;

				const ScopedCombatValues guard{ monster, minVal, maxVal };

				if (not instantName.empty())
				{
					if (InstantSpell* instant = g_spells->getInstantSpellByName(instantName))
						return instant->castSpell(monster.getCreature(), target);

					return false;
				}

				if (callback)
					return callback->castSpell(monster.getCreature(), target);

				return false;
			}));
		}

		for (const auto& summon : summonableEntries)
		{
			const std::size_t idx = brain.AddSlot(SlotRole::Summon, 0);
			brain.AttachSlot(idx, MakeSummonSlot(brain, idx, summon));
		}

		if (yellSlots > 0)
		{
			const std::size_t idx = brain.AddSlot(SlotRole::Ambient, 0);
			brain.AttachSlot(idx, MakeYellSlot(brain, idx));
		}
	}

	// -------------------------------------------------------------------------
	// Decision Tree (Main Pooled Brain Coroutine)
	// -------------------------------------------------------------------------

	BlackTek::Common::BrainTask Registry::RunBrain(Brain& brain)
	{
		using Temperament = MonsterType::Temperament;
		using ThinkLevel = MonsterType::ThinkLevel;
		using Focus = MonsterType::Focus;

		const MonsterType::BrainDataPtr data = brain.data;
		const ThinkLevel thinkLevel = data->behavior.think_level;
		const Temperament temperament = data->behavior.temperament;
		const MonsterType::SearchGroup searchType = data->vision.search_type;
		const uint8_t visionRange = ClampVisionRange(data->vision.vision_range);
		const uint8_t aggroRange = ClampVisionRange(data->vision.aggro_range);
		const uint8_t pursuitRange = ClampVisionRange(data->vision.pursuit_range);
		const uint8_t pathRange = data->vision.path_range;
		const uint8_t searchRange = data->vision.search_range;
		const uint8_t territoryRange = data->vision.territory_range;

		static constexpr MonsterType::PriorityProfile DronePriority
		{
			.primary			= Focus::Type::Distance,
			.primary_order		= Focus::Comparison::Lesser,
			.secondary			= Focus::Type::None,
			.secondary_order	= Focus::Comparison::Lesser
		};

		const MonsterType::PriorityProfile& activePriorityDefault = data->behavior.target_priority;

		const auto ActivePriority = [&](const Monster& monster) noexcept -> const MonsterType::PriorityProfile&
		{
			return monster.hasFlag(Monster::Flag::UsesTargetPriority) ? activePriorityDefault : DronePriority;
		};

		Targets targets;
		Friends friends;
		Challengers challengers;
		gtl::flat_hash_set<uint32_t> provokedIds;

		Focus myTarget;
		Focus myFriend;

		std::vector<Direction> pathDirections;
		Position pathGoal;
		Position pathExpected;
		Position lastKnownPosition;
		Position lastEvadePosition;
		uint8_t searchStepsRemaining = 0;

		// Initial state is Searching so newly spawned monsters immediately scan nearby creatures on first Tick.
		ThinkState state = ThinkState::Searching;
		ThinkState previousState = ThinkState::Searching;

		int64_t lastVitalsMs = OTSYS_TIME();
		int64_t lastTargetChangeMs = lastVitalsMs;
		int64_t walkToSpawnRetryAfterMs = 0;
		uint32_t pendingRetaliationId = 0;
		uint32_t lastBroadcastAlphaTargetId = 0;
		uint32_t borderDroppedTargetId = 0;
		int64_t borderDropExpiresMs = 0;
		uint8_t transitionsThisResume = 0;
		bool pathBudgetGranted = false;
		bool passiveProvoked = false;
		bool corneredRetaliation = false;
		bool fledFromLowHealth = false;
		bool wasChallenged = false;
		bool playingDead = false;
		bool prePlayDeadHiddenHealth = false;
		bool vitalsDormant = false;

		brain.view.targets = &targets;
		brain.view.friends = &friends;

		LaunchSlots(brain);

		const auto SyncView = [&](const uint32_t currentTargetId, const bool isFleeState, const bool hasChallenge) noexcept
		{
			brain.view.target_id = currentTargetId;
			brain.view.state = state;
			brain.view.fleeing = isFleeState;
			brain.view.has_challenger = hasChallenge;
			brain.view.playing_dead = playingDead;
		};

		const auto ExitPlayDead = [&](Monster& monster)
		{
			if (not playingDead)
				return;

			playingDead = false;
			brain.view.playing_dead = false;

			if (not monster.isRemoved() and monster.getHealth() > 0)
				RestoreLivingAppearance(monster, prePlayDeadHiddenHealth);
		};

		const auto EnterPlayDead = [&](Monster& monster)
		{
			if (playingDead)
				return;

			prePlayDeadHiddenHealth = monster.isHealthHidden();

			Outfit_t corpseOutfit{};
			corpseOutfit.lookTypeEx = monster.getLookCorpse();

			if (corpseOutfit.lookTypeEx != 0)
				g_game.internalCreatureChangeOutfit(monster.getCreature(), corpseOutfit);

			monster.setHiddenHealth(true);
			g_game.addCreatureHealth(monster.getCreature());

			playingDead = true;
			pathDirections.clear();
			monster.ignoreFieldDamage = false;
			monster.applyResolvedTarget(nullptr);
			SyncView(0, true, false);
			brain.UpdateRoles(g_registry, 0, false, false, false);
		};

		const auto FleesAtCurrentHealth = [&](const Monster& monster) noexcept -> bool
		{
			return not monster.isSummon() and monster.hasFlag(Monster::Flag::FleeOnLowHealth) and monster.getHealth() <= data->run_away_health;
		};

		const auto EnterFleeState = [&](const Monster& monster) noexcept
		{
			fledFromLowHealth = FleesAtCurrentHealth(monster);
			state = monster.hasFlag(Monster::Flag::EvadesThreats) ? ThinkState::Evading : ThinkState::Fleeing;
		};

		const auto IsFollowableAlpha = [&](const Monster& monster, const uint32_t alphaId)
		{
			const BehaviourView* alphaView = g_registry.View(alphaId);

			if (alphaId == monster.getID() or not alphaView or not alphaView->is_alpha)
				return false;

			const auto alphaMonster = g_game.getMonsterByID(alphaId);

			return alphaMonster and not alphaMonster->isRemoved() and alphaMonster->getHealth() > 0 and alphaMonster->getPosition().z == monster.getPosition().z and ChebyshevDistance(monster.getPosition(), alphaMonster->getPosition()) <= visionRange;
		};

		const auto RefreshHiveAlpha = [&](const Monster& monster, const bool force)
		{
			if (temperament != Temperament::Hive)
			{
				brain.view.is_alpha = monster.hasFlag(Monster::Flag::IsAlpha);
				brain.view.alpha_id = 0;
				return;
			}

			if (not force and not brain.view.is_alpha and brain.view.alpha_id != 0 and IsFollowableAlpha(monster, brain.view.alpha_id))
				return;

			HiveElection election = ResolveHiveAlpha(g_registry, monster, brain, brain.view.alpha_id);

			if (not election.is_alpha and election.alpha_id != 0)
			{
				if (const BehaviourView* chosenView = g_registry.View(election.alpha_id); chosenView and not chosenView->is_alpha and chosenView->alpha_id != 0)
					election.alpha_id = IsFollowableAlpha(monster, chosenView->alpha_id) ? chosenView->alpha_id : 0;
			}

			brain.view.is_alpha = election.is_alpha;
			brain.view.alpha_id = election.alpha_id;
		};

		const auto BuildEvadeThreats = [&](const Monster& monster, std::vector<ThreatWeight>& outThreats, CreaturePtr& outPrimary)
		{
			outThreats.clear();
			outPrimary.reset();

			const Position& myPos = monster.getPosition();

			// Identify top damage dealer and their owning player (if any).
			uint32_t topDamagerId = 0;
			int32_t topDamage = 0;

			for (const auto& [attackerId, block] : brain.damage_ledger.Entries())
			{
				if (block.total > topDamage)
				{
					topDamage = block.total;
					topDamagerId = attackerId;
				}
			}

			PlayerConstPtr topDamagerPlayer;

			if (topDamagerId != 0)
				topDamagerPlayer = ResolveOwningPlayer(g_game.getCreatureByID(topDamagerId));

			gtl::flat_hash_set<uint32_t> seenIds;
			int32_t bestWeight = -1;
			uint32_t bestDist = std::numeric_limits<uint32_t>::max();

			const auto considerThreat = [&](const CreaturePtr& creature)
			{
				if (not creature or creature.get() == &monster or creature->isRemoved() or creature->getHealth() <= 0)
					return;

				if (creature->getPosition().z != myPos.z)
					return;

				const uint32_t cid = creature->getID();

				if (not seenIds.insert(cid).second)
					return;

				const int32_t dealt = brain.damage_ledger.TotalBy(cid);
				const bool isTopDamager = topDamagerId != 0 and cid == topDamagerId;
				const bool isAlly = topDamagerPlayer and IsAllyOfPlayer(creature, topDamagerPlayer);
				const bool isDamager = dealt > 0 or provokedIds.contains(cid);
				const bool isPlayerOrOpponent = creature->getPlayer() != nullptr or monster.isOpponent(creature);

				if (not isTopDamager and not isAlly and not isDamager and not isPlayerOrOpponent)
					return;

				if (not monster.canSee(creature))
					return;

				int32_t weight = 25;

				if (isTopDamager)
					weight = 100 + std::clamp<int32_t>(dealt / 10, 0, 100);

				else if (isAlly and isDamager)
					weight = 75 + std::clamp<int32_t>(dealt / 15, 0, 20);

				else if (isDamager)
					weight = 60 + std::clamp<int32_t>(dealt / 15, 0, 20);

				else if (isAlly)
					weight = 55;

				const uint32_t dist = ChebyshevDistance(myPos, creature->getPosition());

				outThreats.push_back(ThreatWeight{
					.pos	= creature->getPosition(),
					.weight	= weight,
					.id		= cid });

				if (weight > bestWeight or (weight == bestWeight and dist < bestDist))
				{
					bestWeight = weight;
					bestDist = dist;
					outPrimary = creature;
				}
			};

			auto spectators = g_game.map.fetchSpectators(myPos);

			for (const auto& candidate : spectators)
				considerThreat(candidate);

			for (const auto& [attackerId, block] : brain.damage_ledger.Entries())
				considerThreat(g_game.getCreatureByID(attackerId));

			for (const uint32_t attackerId : provokedIds)
				considerThreat(g_game.getCreatureByID(attackerId));
		};

		const auto EnterIdle = [&](Monster& monster)
		{
			ExitPlayDead(monster);
			targets.clear();
			friends.clear();
			challengers.Clear();
			provokedIds.clear();
			myTarget = Focus{};
			myFriend = Focus{};
			pathDirections.clear();
			lastKnownPosition = Position{};
			lastEvadePosition = Position{};
			searchStepsRemaining = 0;
			passiveProvoked = false;
			corneredRetaliation = false;
			wasChallenged = false;
			pendingRetaliationId = 0;
			lastBroadcastAlphaTargetId = 0;
			monster.targetProximityDistance = -1;
			monster.walkingToSpawn = false;
			monster.ignoreFieldDamage = false;
			brain.walk_to_spawn_intent = false;
			monster.applyResolvedTarget(nullptr);
			SyncView(0, false, false);
			brain.UpdateRoles(g_registry, 0, false, false, false);

			const auto spawnOverlay = Zones::ZoneManager::GetSpawns(monster.getTile());

			if (spawnOverlay)
				spawnOverlay->Trigger(monster.getCreature(), Zones::SpawnTrigger::Idle);

			if (monster.getSpawn() != 0)
				Zones::ZoneManager::TriggerZoneById(monster.getSpawn(), monster.getCreature(), Zones::SpawnTrigger::Idle, spawnOverlay);
		};

		const auto IsProvokedBy = [&](const uint32_t creatureId) noexcept -> bool
		{
			return brain.damage_ledger.TotalBy(creatureId) > 0 or provokedIds.contains(creatureId);
		};

		const auto ShouldWalkToSpawn = [&](const Monster& monster, const int64_t now) -> bool
		{
			if (monster.isSummon() or monster.getSpawn() == 0 or now < walkToSpawnRetryAfterMs)
				return false;

			const int32_t walkToSpawnRadius = g_config.GetNumber(ConfigManager::DEFAULT_WALKTOSPAWNRADIUS);

			if (walkToSpawnRadius <= 0)
				return false;

			const Position& myPos = monster.getPosition();
			const Position& spawnPos = monster.getMasterPos();
			return myPos.z == spawnPos.z and static_cast<int32_t>(ChebyshevDistance(myPos, spawnPos)) > walkToSpawnRadius;
		};

		const auto CanEngageByTemperament = [&](const Monster& monster, const CreatureConstPtr& candidate, const bool isRetaliation, const bool isChallenged) -> bool
		{
			if (monster.isSummon())
				return true;

			if (isChallenged)
				return true;

			if (corneredRetaliation and monster.hasFlag(Monster::Flag::KillsToSurvive))
				return true;

			if (not monster.isHostile())
				return false;

			if (monster.hasFlag(Monster::Flag::IsHomeBound) and DistanceToTerritory(monster, monster.getPosition()) > territoryRange)
				return false;

			switch (temperament)
			{
				case Temperament::Hostile:
					return ChebyshevDistance(monster.getPosition(), candidate->getPosition()) <= visionRange;

				case Temperament::Territorial:
				{
					const Position& candidatePos = candidate->getPosition();

					if (isRetaliation or IsProvokedBy(candidate->getID()))
						return true;

					if (monster.getSpawn() != 0 and IsPositionInSpawnZone(monster.getSpawn(), candidatePos))
						return true;

					return ChebyshevDistance(monster.getPosition(), candidatePos) <= aggroRange;
				}

				case Temperament::Defensive:
				case Temperament::Protective:
					return isRetaliation or IsProvokedBy(candidate->getID());

				case Temperament::Hive:
				{
					if (brain.view.is_alpha)
						return ChebyshevDistance(monster.getPosition(), candidate->getPosition()) <= visionRange;

					if (brain.view.alpha_id == 0)
						return ChebyshevDistance(monster.getPosition(), candidate->getPosition()) <= visionRange;

					if (const BehaviourView* alphaView = g_registry.View(brain.view.alpha_id); alphaView and alphaView->target_id == candidate->getID())
						return true;

					return isRetaliation or IsProvokedBy(candidate->getID());
				}

				case Temperament::Passive:
					return false;

				case Temperament::Skittish:
					return corneredRetaliation and monster.hasFlag(Monster::Flag::FightsWhenCornered);
			}

			return true;
		};

		const auto ShouldDropTargetByHomeBound = [&](const Monster& monster, const CreatureConstPtr&, const bool isChallenged) -> bool
		{
			if (isChallenged or monster.isSummon() or not monster.hasFlag(Monster::Flag::IsHomeBound))
				return false;

			return DistanceToTerritory(monster, monster.getPosition()) > territoryRange;
		};

		const auto ValidCombatTarget = [&](const Monster& monster, const CreaturePtr& candidate, const bool isChallenged, const int64_t now) -> bool
		{
			if (not candidate or candidate.get() == &monster or not monster.canTarget(candidate))
				return false;

			if (ChebyshevDistance(monster.getPosition(), candidate->getPosition()) > pursuitRange)
				return false;

			if (ShouldDropTargetByHomeBound(monster, candidate, isChallenged))
				return false;

			if (isChallenged or monster.isSummon() or not monster.hasFlag(Monster::Flag::IsHomeBound))
				return true;

			const uint32_t candidateDistance = DistanceToTerritory(monster, candidate->getPosition());

			if (candidateDistance <= territoryRange or monster.canUseAttack(monster.getPosition(), candidate))
				return true;

			const uint32_t reach = monster.hasFlag(Monster::Flag::UsesRangedAttacks) ? std::max<uint32_t>({ 1u, data->attack_range, data->spell_range }) : 1u;

			if (candidateDistance > territoryRange + reach)
				return false;

			if (candidate->getID() == borderDroppedTargetId and now < borderDropExpiresMs)
			{
				borderDropExpiresMs = now + 5000;
				return false;
			}

			return true;
		};

		const auto ResolveExplicitTarget = [&](const Monster& monster, const bool isChallenged, const int64_t now) -> CreaturePtr
		{
			if (brain.explicit_target_id == 0)
				return nullptr;

			const CreaturePtr candidate = g_game.getCreatureByID(brain.explicit_target_id);
			const bool usable = monster.isSummon()
				? candidate and candidate.get() != &monster and monster.canTarget(candidate)
				: ValidCombatTarget(monster, candidate, isChallenged, now);

			if (usable)
				return candidate;

			brain.explicit_target_id = 0;
			return nullptr;
		};

		const auto RunVitals = [&](Monster& monster, const int64_t now) -> bool
		{
			const int64_t elapsed = now - lastVitalsMs;

			if (elapsed < 1000)
				return true;

			lastVitalsMs = now;
			const auto stepMs = static_cast<uint32_t>(std::min<int64_t>(elapsed, 10000));

			if (not std::exchange(vitalsDormant, false))
				monster.executeConditions(stepMs);

			if (monster.isRemoved() or monster.getHealth() <= 0)
				return false;

			monster.advanceDefenseCharges(stepMs);

			if (not monster.isSummon() and not monster.isInSpawnRange(monster.getPosition()))
			{
				g_game.addMagicEffect(monster.getPosition(), CONST_ME_POFF);

				if (g_config.GetBoolean(ConfigManager::REMOVE_ON_DESPAWN))
				{
					g_game.removeCreature(monster.getCreature(), false);
					return false;
				}

				g_game.internalTeleport(monster.getCreature(), monster.getMasterPos());
				myTarget = Focus{};
				targets.clear();
				challengers.Clear();
				provokedIds.clear();
				pathDirections.clear();
				monster.ignoreFieldDamage = false;
				state = ThinkState::Idle;
				return true;
			}

			if (state == ThinkState::Pursuing and monster.getAttackedCreature())
				monster.updateLookDirection();

			if ((state == ThinkState::Pursuing or state == ThinkState::Fleeing or state == ThinkState::Evading) and brain.active_target_id != 0)
				brain.WakeRangeWaiters(g_registry);

			return true;
		};

		const auto RequestPath = [&](Monster& monster, const CreaturePtr& target, const Position& destination, const bool attacking, bool& outNeedPathWait) -> bool
		{
			if (not monster.hasFlag(Monster::Flag::UsesPathfinding))
				return false;

			if (pathBudgetGranted)
			{
				pathBudgetGranted = false;
			}
			else if (not g_path_budget.TryAcquire(attacking))
			{
				outNeedPathWait = true;
				return false;
			}

			FindPathParams fpp;
			monster.getPathSearchParams(target, fpp);

			if (not target and monster.isWalkingToSpawn())
			{
				fpp.maxTargetDist = 1;
				fpp.fullPathSearch = true;
				fpp.clearSight = false;
				const int32_t homeDist = static_cast<int32_t>(ChebyshevDistance(monster.getPosition(), destination)) + 8;
				const int32_t lowerBound = static_cast<int32_t>(pathRange);
				const int32_t upperBound = std::max<int32_t>({ lowerBound, Monster::despawnRadius, 50 });
				fpp.maxSearchDist = std::clamp<int32_t>(homeDist, lowerBound, upperBound);
			}
			else if (pathRange > 0)
			{
				fpp.maxSearchDist = std::min<int32_t>(fpp.maxSearchDist, pathRange);
			}

			monster.ignoreFieldDamage = false;
			pathDirections.clear();
			const auto searchStart = PathBudget::Clock::now();
			bool found = monster.getPathTo(destination, pathDirections, fpp);

			if (not found and target and monster.hasFlag(Monster::Flag::ForcesThroughFields))
			{
				const bool highSelfHp = static_cast<int64_t>(monster.getHealth()) * 100 >= static_cast<int64_t>(monster.getMaxHealth()) * 80;
				const bool lowTargetHp = static_cast<int64_t>(target->getHealth()) * 100 <= static_cast<int64_t>(target->getMaxHealth()) * 30;

				if (highSelfHp or lowTargetHp)
				{
					monster.ignoreFieldDamage = true;
					found = monster.getPathTo(destination, pathDirections, fpp);

					if (not found)
						monster.ignoreFieldDamage = false;
				}
			}

			g_path_budget.ChargeTime(std::chrono::duration_cast<std::chrono::microseconds>(PathBudget::Clock::now() - searchStart).count());

			if (not found)
				return false;

			pathGoal = destination;
			pathExpected = monster.getPosition();
			return true;
		};

		const auto TakeStep = [&](Monster& monster, const Direction step) -> bool
		{
			Direction actualStep = step;

			if (monster.hasCondition(CONDITION_DRUNK))
			{
				const uint16_t rand = uniform_random(0, 399);

				if (rand / 4 <= monster.getDrunkenness())
				{
					actualStep = static_cast<Direction>(rand % 4);
					g_game.internalCreatureSay(monster.getCreature(), TALKTYPE_MONSTER_SAY, "Hicks!", false);
				}
			}

			monster.pushObstaclesBeforeStep(actualStep);

			const Position before = monster.getPosition();
			const bool accepted = g_game.internalMoveCreature(monster.getCreature(), actualStep, FLAG_IGNOREFIELDDAMAGE) == RETURNVALUE_NOERROR;
			const bool moved = accepted and monster.getPosition() != before;

			if (not moved)
			{
				pathDirections.clear();
				monster.ignoreFieldDamage = false;
				return false;
			}

			if (not pathDirections.empty() and pathDirections.back() == actualStep)
			{
				pathDirections.pop_back();
				pathExpected = monster.getPosition();

				if (pathDirections.empty())
					monster.ignoreFieldDamage = false;
			}

			g_registry.NotifySelfMoved(monster.getID());
			return true;
		};

		const auto ChooseChaseStep = [&](Monster& monster, const CreaturePtr& target, const Position& destination, const bool attacking, bool& outNeedPathWait) -> std::optional<Direction>
		{
			const Position& myPos = monster.getPosition();

			if (not pathDirections.empty())
			{
				const uint32_t moveTolerance = (ChebyshevDistance(myPos, destination) > PathBudget::DistantRecalcThreshold)
					? g_path_budget.DistantRecalcTolerance()
					: 1u;
				const bool goalMoved = Position::getDistanceX(destination, pathGoal) > static_cast<int32_t>(moveTolerance) or Position::getDistanceY(destination, pathGoal) > static_cast<int32_t>(moveTolerance);

				if (myPos != pathExpected or goalMoved or not monster.canWalkTo(myPos, pathDirections.back()))
				{
					pathDirections.clear();
					monster.ignoreFieldDamage = false;
				}
				else
				{
					return pathDirections.back();
				}
			}

			Direction direction = DIRECTION_NONE;

			if (monster.getChaseStep(destination, direction))
				return direction;

			if (direction & DIRECTION_DIAGONAL_MASK)
			{
				Direction first = DIRECTION_NORTH;
				Direction second = DIRECTION_NORTH;

				if (direction == DIRECTION_SOUTHWEST)
				{
					first = DIRECTION_SOUTH;
					second = DIRECTION_WEST;
				}
				else if (direction == DIRECTION_SOUTHEAST)
				{
					first = DIRECTION_SOUTH;
					second = DIRECTION_EAST;
				}
				else if (direction == DIRECTION_NORTHWEST)
				{
					first = DIRECTION_NORTH;
					second = DIRECTION_WEST;
				}
				else
				{
					first = DIRECTION_NORTH;
					second = DIRECTION_EAST;
				}

				if (monster.getRng().RollBit())
					std::swap(first, second);

				if (monster.canWalkTo(myPos, first))
					return first;

				if (monster.canWalkTo(myPos, second))
					return second;
			}

			if (Position::areInRange<1, 1>(myPos, destination))
				return std::nullopt;

			if (RequestPath(monster, target, destination, attacking, outNeedPathWait))
				return pathDirections.empty() ? std::nullopt : std::optional<Direction>{ pathDirections.back() };

			return std::nullopt;
		};

		while (brain.alive)
		{
			uint32_t waitTimeoutMs = 0;
			bool needPathWait = false;
			bool pathWaitAttacking = true;
			bool forceIndefinitePark = false;

			{
				const MonsterPtr monster = brain.owner.lock();

				if (not monster or monster->isRemoved() or monster->getHealth() <= 0)
					co_return;

				const int64_t now = OTSYS_TIME();

				// Drain challenge inbox first.
				if (not brain.challenge_inbox.empty())
				{
					auto cmds = std::exchange(brain.challenge_inbox, {});

					for (const auto& cmd : cmds)
						challengers.Accept(cmd.challenger_id, cmd.issued_at, cmd.duration_ms);
				}

				// Drain queued events.
				bool gotAppear = false;
				bool gotAttacked = false;
				bool gotHit = false;
				bool gotAllyDistress = false;
				bool gotAllegiance = false;
				bool gotTargetMoved = false;
				bool gotActivate = false;
				uint32_t eventAttackerId = 0;
				uint32_t eventSourceId = 0;

				if (not brain.events.empty())
				{
					auto events = std::exchange(brain.events, {});

					for (const auto& ev : events)
					{
						switch (ev.trigger)
						{
							case Trigger::Appear:
								gotAppear = true;
								if (ev.source_id != 0)
									eventSourceId = ev.source_id;
								break;

							case Trigger::Disappear:
								challengers.Remove(ev.source_id);
								targets.erase(Focus{ .creature_id = ev.source_id });
								friends.erase(Focus{ .creature_id = ev.source_id });

								if (myTarget.creature_id == ev.source_id)
									myTarget = Focus{};

								if (myFriend.creature_id == ev.source_id)
									myFriend = Focus{};

								if (pendingRetaliationId == ev.source_id)
									pendingRetaliationId = 0;

								if (brain.follow_intent_id == ev.source_id)
									brain.follow_intent_id = 0;
								break;

							case Trigger::Attacked:
								gotAttacked = true;
								if (ev.source_id != 0)
								{
									gotHit = true;
									eventAttackerId = ev.source_id;
									pendingRetaliationId = ev.source_id;
									provokedIds.insert(ev.source_id);
								}
								if (temperament == Temperament::Passive)
									passiveProvoked = true;
								break;

							case Trigger::AllyDistress:
								gotAllyDistress = true;
								if (ev.source_id != 0)
								{
									eventAttackerId = ev.source_id;
									pendingRetaliationId = ev.source_id;
									provokedIds.insert(ev.source_id);
								}
								break;

							case Trigger::Allegiance:
								gotAllegiance = true;
								break;

							case Trigger::WalkToSpawn:
								brain.walk_to_spawn_intent = true;
								walkToSpawnRetryAfterMs = 0;
								break;

							case Trigger::PathGranted:
								pathBudgetGranted = true;
								break;

							case Trigger::TargetMoved:
								gotTargetMoved = true;
								break;

							case Trigger::Activate:
								gotActivate = true;
								break;

							case Trigger::Challenge:
							case Trigger::Moved:
							case Trigger::FollowIntent:
							case Trigger::Idle:
							case Trigger::MasterTarget:
							case Trigger::ConditionAdded:
							case Trigger::None:
								break;
						}
					}
				}

				const std::vector<uint32_t> newcomerIds = std::exchange(brain.pending_appear_ids, {});

				if (not RunVitals(*monster, now))
					co_return;

				if (std::exchange(brain.force_idle, false))
					state = ThinkState::Idle;

				const bool canFight = monster->isSummon() or monster->isHostile();
				const bool isPlayerSummon = monster->isSummon() and monster->getMaster() and monster->getMaster()->getPlayer();

				if (gotAllegiance and monster->isSummon())
				{
					ExitPlayDead(*monster);
					challengers.Clear();
					wasChallenged = false;
					targets.clear();
					myTarget = Focus{};
					provokedIds.clear();
					pendingRetaliationId = 0;
					brain.damage_ledger.Clear();
					corneredRetaliation = false;
					passiveProvoked = false;
					lastKnownPosition = Position{};
					searchStepsRemaining = 0;
					brain.walk_to_spawn_intent = false;
					monster->walkingToSpawn = false;
					pathDirections.clear();
					monster->ignoreFieldDamage = false;

					if (isPlayerSummon)
					{
						brain.explicit_target_id = 0;
						brain.follow_intent_id = 0;
						brain.view.alpha_id = 0;
						brain.view.is_alpha = false;
						monster->applyResolvedTarget(nullptr);
					}
					else if (const auto master = monster->getMaster(); master and brain.explicit_target_id == master->getID())
					{
						brain.explicit_target_id = 0;
					}

					if (state == ThinkState::Fleeing or state == ThinkState::Evading or state == ThinkState::Navigating or state == ThinkState::Wandering)
						state = ThinkState::Searching;
				}

				if (isPlayerSummon)
				{
					provokedIds.clear();
					pendingRetaliationId = 0;
				}

				const bool hasActiveChallenge = challengers.HasActive(now);
				const MonsterType::PriorityProfile& activePriority = ActivePriority(*monster);

				if (temperament == Temperament::Hive and (gotAllegiance or state == ThinkState::Searching or (not brain.view.is_alpha and brain.view.alpha_id == 0)))
					RefreshHiveAlpha(*monster, gotAllegiance);

				// Playing dead handling: runs ahead of state dispatch while disguised as own corpse.
				// PlaysDeadNeverBreaks is the sole override that suppresses even Challenge breaks.
				bool skipStateDispatch = false;

				if (playingDead)
				{
					const bool neverBreaks = monster->hasFlag(Monster::Flag::PlaysDeadNeverBreaks);

					if (neverBreaks)
					{
						SyncView(0, true, false);
						brain.UpdateRoles(g_registry, 0, false, false, false);
						waitTimeoutMs = monster->getConditions().empty() ? 0 : 1000;
						skipStateDispatch = true;
						forceIndefinitePark = true;
					}
					else if (hasActiveChallenge)
					{
						ExitPlayDead(*monster);
						state = ThinkState::Pursuing;
					}
					else if (gotHit and monster->hasFlag(Monster::Flag::PlaysDeadBreakOnDamage))
					{
						ExitPlayDead(*monster);

						if (monster->hasFlag(Monster::Flag::KillsToSurvive))
						{
							corneredRetaliation = true;
							state = ThinkState::Pursuing;
						}
						else
						{
							EnterFleeState(*monster);
						}
					}
					else
					{
						bool breakForEscape = false;

						if (monster->hasFlag(Monster::Flag::PlaysDeadBreakOnEscape) and monster->getStepSpeed() > 0)
						{
							std::vector<ThreatWeight> checkThreats;
							CreaturePtr checkPrimary;
							BuildEvadeThreats(*monster, checkThreats, checkPrimary);

							if (checkPrimary)
							{
								Direction escapeDir = DIRECTION_NONE;

								if (monster->hasFlag(Monster::Flag::EvadesThreats))
									breakForEscape = monster->chooseEvadeStep(lastEvadePosition, checkThreats, checkPrimary->getID(), escapeDir);

								else
								{
									monster->fleeFromTarget(checkPrimary->getPosition(), escapeDir);
									breakForEscape = escapeDir != DIRECTION_NONE;
								}
							}
						}

						if (breakForEscape)
						{
							ExitPlayDead(*monster);
							EnterFleeState(*monster);
						}
						else
						{
							// Check if any visible opponent remains in vision range.
							const Position& myPos = monster->getPosition();
							auto spectators = g_game.map.fetchSpectators(myPos);
							bool anyThreatVisible = false;

							for (const auto& cand : spectators)
							{
								if (cand.get() != monster.get() and monster->canSee(cand) and ChebyshevDistance(myPos, cand->getPosition()) <= visionRange and (cand->getPlayer() or monster->isOpponent(cand)))
								{
									anyThreatVisible = true;
									break;
								}
							}

							if (not anyThreatVisible)
							{
								ExitPlayDead(*monster);
								passiveProvoked = false;
								corneredRetaliation = false;
								state = ThinkState::Searching;
							}
							else
							{
								SyncView(0, true, false);
								brain.UpdateRoles(g_registry, 0, false, false, false);
								waitTimeoutMs = 500;
								skipStateDispatch = true;
							}
						}
					}
				}

				const auto HandleCornered = [&](Monster& selfMonster, const CreaturePtr& threat)
				{
					if (selfMonster.hasFlag(Monster::Flag::KillsToSurvive) and threat and selfMonster.canTarget(threat))
					{
						corneredRetaliation = true;
						myTarget = BuildFocus(activePriority, selfMonster, *threat, brain.damage_ledger);
						state = ThinkState::Pursuing;
						return;
					}

					if (selfMonster.hasFlag(Monster::Flag::PlaysDead) and selfMonster.getLookCorpse() != 0 and (temperament == Temperament::Passive or temperament == Temperament::Skittish or data->behavior.flag_overrides.HasOverride(Monster::Flag::PlaysDead)))
					{
						EnterPlayDead(selfMonster);
						waitTimeoutMs = 500;
						return;
					}

					if (temperament == Temperament::Skittish and canFight and selfMonster.hasFlag(Monster::Flag::FightsWhenCornered) and threat and selfMonster.canTarget(threat))
					{
						corneredRetaliation = true;
						myTarget = BuildFocus(activePriority, selfMonster, *threat, brain.damage_ledger);
						state = ThinkState::Pursuing;
						return;
					}

					waitTimeoutMs = 500;
				};

				if (not skipStateDispatch and state == ThinkState::Idle and walkToSpawnRetryAfterMs != 0 and now >= walkToSpawnRetryAfterMs)
				{
					walkToSpawnRetryAfterMs = 0;
					const bool homeBoundAway = monster->hasFlag(Monster::Flag::IsHomeBound) and not monster->isSummon() and DistanceToTerritory(*monster, monster->getPosition()) > territoryRange;

					if (monster->getStepSpeed() > 0 and (homeBoundAway or ShouldWalkToSpawn(*monster, now)))
						brain.walk_to_spawn_intent = true;
				}

				// React to triggers that wake Idle.
				if (not skipStateDispatch and state == ThinkState::Idle)
				{
					if (hasActiveChallenge or gotAttacked or gotAllyDistress or gotAppear or gotAllegiance or gotActivate or brain.explicit_target_id != 0 or brain.walk_to_spawn_intent or brain.follow_intent_id != 0 or monster->isSummon())
					{
						if (const uint32_t wakeAttacker = eventAttackerId != 0 ? eventAttackerId : pendingRetaliationId; canFight and not isPlayerSummon and (gotAttacked or gotAllyDistress) and wakeAttacker != 0)
						{
							if (const auto attacker = g_game.getCreatureByID(wakeAttacker); attacker and ValidCombatTarget(*monster, attacker, hasActiveChallenge, now) and CanEngageByTemperament(*monster, attacker, true, hasActiveChallenge))
							{
								targets.push_back(BuildFocus(activePriority, *monster, *attacker, brain.damage_ledger));
								myTarget = BuildFocus(activePriority, *monster, *attacker, brain.damage_ledger);
							}
						}

						state = brain.walk_to_spawn_intent ? ThinkState::Navigating : ThinkState::Searching;
					}
					else
					{
						SyncView(0, false, false);
						brain.UpdateRoles(g_registry, 0, false, false, false);

						// Truly zero timers when Idle with no conditions; 1s vitals only while a condition is ticking down.
						waitTimeoutMs = monster->getConditions().empty() ? 0 : 1000;
					}
				}

				if (not skipStateDispatch and state == ThinkState::Searching)
				{
					const Position& myPos = monster->getPosition();
					auto spectators = g_game.map.fetchSpectators(myPos);

					if (temperament == Temperament::Hive)
						RefreshHiveAlpha(*monster, false);

					const bool scanTargets = searchType == MonsterType::SearchGroup::None or searchType == MonsterType::SearchGroup::Target;
					const bool scanFriends = searchType == MonsterType::SearchGroup::None or searchType == MonsterType::SearchGroup::Friend;
					const bool scanAttackers = searchType == MonsterType::SearchGroup::None or searchType == MonsterType::SearchGroup::Attacker;

					targets.clear();
					friends.clear();

					// Check Hive alpha target if this monster follows an alpha.
					if (canFight and not monster->isSummon() and temperament == Temperament::Hive and not brain.view.is_alpha)
					{
						if (const uint32_t alphaId = brain.view.AlphaOf(); alphaId != 0)
						{
							if (const BehaviourView* alphaView = g_registry.View(alphaId); alphaView and alphaView->target_id != 0)
							{
								if (const auto alphaTarget = g_game.getCreatureByID(alphaView->target_id); alphaTarget and ValidCombatTarget(*monster, alphaTarget, hasActiveChallenge, now))
									targets.push_back(BuildFocus(activePriority, *monster, *alphaTarget, brain.damage_ledger));
							}
						}
					}

					// Summon assist: adopt master's attacked creature when valid.
					if (monster->isSummon())
					{
						if (const auto master = monster->getMaster())
						{
							if (const auto masterTarget = master->getAttackedCreature(); masterTarget and masterTarget.get() != monster.get() and ValidCombatTarget(*monster, masterTarget, hasActiveChallenge, now))
								targets.push_back(BuildFocus(activePriority, *monster, *masterTarget, brain.damage_ledger));
						}
					}

					// Consume persisted attacker/ally-distress retaliation target (survives Wandering -> Searching).
					const uint32_t retaliateId = std::exchange(pendingRetaliationId, 0);
					const uint32_t directAttackerId = eventAttackerId != 0 ? eventAttackerId : retaliateId;

					if (canFight and not isPlayerSummon and directAttackerId != 0 and temperament != Temperament::Passive)
					{
						if (const auto attacker = g_game.getCreatureByID(directAttackerId);
							attacker and ValidCombatTarget(*monster, attacker, hasActiveChallenge, now) and CanEngageByTemperament(*monster, attacker, true, hasActiveChallenge))
						{
							targets.push_back(BuildFocus(activePriority, *monster, *attacker, brain.damage_ledger));
						}
					}

					bool sawOpponent = false;
					uint32_t nearestThreatId = 0;
					uint32_t nearestThreatDist = std::numeric_limits<uint32_t>::max();

					const auto VisibleInRange = [&](const CreaturePtr& candidate)
					{
						return candidate.get() != monster.get() and monster->canSee(candidate) and ChebyshevDistance(myPos, candidate->getPosition()) <= visionRange;
					};

					for (const auto& candidate : spectators | std::views::filter(VisibleInRange))
					{
						const uint32_t dist = ChebyshevDistance(myPos, candidate->getPosition());

						if (monster->isOpponent(candidate) and monster->canTarget(candidate))
						{
							sawOpponent = true;

							if (dist < nearestThreatDist)
							{
								nearestThreatDist = dist;
								nearestThreatId = candidate->getID();
							}

							if (canFight and not isPlayerSummon and scanTargets and ValidCombatTarget(*monster, candidate, hasActiveChallenge, now) and CanEngageByTemperament(*monster, candidate, false, hasActiveChallenge))
								targets.push_back(BuildFocus(activePriority, *monster, *candidate, brain.damage_ledger));
						}
						else if (scanFriends and monster->isFriend(candidate))
						{
							friends.push_back(Focus{
								.priority		= static_cast<uint32_t>(std::max<int32_t>(0, candidate->getHealth())),
								.tiebreak		= dist,
								.creature_id	= candidate->getID() });
						}
					}

					// Also include damage-ledger and provoked attackers (AllyDistress / 0-dmg blocked hits) in sight.
					if (canFight and not isPlayerSummon and scanAttackers and temperament != Temperament::Passive and temperament != Temperament::Skittish)
					{
						auto nonSelfLedgerEntries = brain.damage_ledger.Entries() | std::views::filter([&](const auto& entry) { return entry.first != monster->getID(); });

						for (const auto& [attackerId, block] : nonSelfLedgerEntries)
						{
							if (const auto attacker = g_game.getCreatureByID(attackerId);
								attacker and ValidCombatTarget(*monster, attacker, hasActiveChallenge, now) and CanEngageByTemperament(*monster, attacker, true, hasActiveChallenge))
							{
								targets.push_back(BuildFocus(activePriority, *monster, *attacker, brain.damage_ledger));
							}
						}

						for (auto it = provokedIds.begin(); it != provokedIds.end();)
						{
							const auto attacker = g_game.getCreatureByID(*it);

							if (not attacker or attacker->isRemoved() or attacker->getHealth() <= 0)
							{
								it = provokedIds.erase(it);
							}
							else
							{
								if (ValidCombatTarget(*monster, attacker, hasActiveChallenge, now) and CanEngageByTemperament(*monster, attacker, true, hasActiveChallenge))
									targets.push_back(BuildFocus(activePriority, *monster, *attacker, brain.damage_ledger));

								++it;
							}
						}
					}

					targets.sort([&](const Focus& a, const Focus& b)
					{ return Precedes(activePriority, a, b); });

					friends.sort();

					if (const auto explicitTarget = ResolveExplicitTarget(*monster, hasActiveChallenge, now))
					{
						myTarget = BuildFocus(activePriority, *monster, *explicitTarget, brain.damage_ledger);
						targets.erase(Focus{ .creature_id = explicitTarget->getID() });
					}
					else if (not targets.empty())
					{
						myTarget = targets[0];
						targets.erase(targets.cbegin());
					}
					else
					{
						myTarget = Focus{};
					}

					myFriend = friends.empty() ? Focus{} : friends[0];

					const bool skittishFlee = not monster->isSummon() and temperament == Temperament::Skittish and (sawOpponent or directAttackerId != 0) and not hasActiveChallenge and not corneredRetaliation;
					const bool passiveFlee = not monster->isSummon() and temperament == Temperament::Passive and passiveProvoked and not hasActiveChallenge;
					uint32_t ledgerThreatId = 0;

					for (const auto& [attackerId, block] : brain.damage_ledger.Entries())
					{
						if (const auto attacker = g_game.getCreatureByID(attackerId);
							attacker and attacker.get() != monster.get() and not attacker->isRemoved() and attacker->getHealth() > 0 and attacker->getPosition().z == myPos.z and monster->canSee(attacker))
						{
							ledgerThreatId = attackerId;

							if (attackerId == brain.damage_ledger.LastHitId())
								break;
						}
					}

					const bool lowHpFlee = FleesAtCurrentHealth(*monster) and not hasActiveChallenge and (myTarget or sawOpponent or directAttackerId != 0 or ledgerThreatId != 0);
					const bool homeBoundOutOfRange = monster->hasFlag(Monster::Flag::IsHomeBound) and not monster->isSummon() and DistanceToTerritory(*monster, myPos) > territoryRange;

					bool shouldFollowAlpha = false;

					if (temperament == Temperament::Hive and not brain.view.is_alpha and brain.view.alpha_id != 0)
					{
						if (const auto alphaMonster = g_game.getMonsterByID(brain.view.alpha_id);
							alphaMonster and not alphaMonster->isRemoved() and alphaMonster->getHealth() > 0 and alphaMonster->getPosition().z == myPos.z and ChebyshevDistance(myPos, alphaMonster->getPosition()) > 3)
						{
							shouldFollowAlpha = true;
						}
					}

					if (skittishFlee or passiveFlee or lowHpFlee)
					{
						if (not myTarget and directAttackerId != 0)
							myTarget = Focus{ .creature_id = directAttackerId };

						if (not myTarget and nearestThreatId != 0)
							myTarget = Focus{ .priority = nearestThreatDist, .creature_id = nearestThreatId };

						if (not myTarget and ledgerThreatId != 0)
							myTarget = Focus{ .creature_id = ledgerThreatId };

						EnterFleeState(*monster);
					}
					else if (hasActiveChallenge or myTarget or brain.follow_intent_id != 0 or monster->isSummon() or shouldFollowAlpha)
					{
						state = ThinkState::Pursuing;
					}
					else if (homeBoundOutOfRange and now >= walkToSpawnRetryAfterMs)
					{
						brain.walk_to_spawn_intent = true;
						state = ThinkState::Navigating;
					}
					else if (sawOpponent)
					{
						// Opponents are nearby (e.g. invisible/PZ/outside territorial aggro or peaceful): wander instead of freezing.
						state = ThinkState::Wandering;
					}
					else if (brain.walk_to_spawn_intent or ShouldWalkToSpawn(*monster, now))
					{
						brain.walk_to_spawn_intent = true;
						state = ThinkState::Navigating;
					}
					else
					{
						state = ThinkState::Idle;
					}
				}

				if (not skipStateDispatch and state == ThinkState::Fleeing)
				{
					monster->ignoreFieldDamage = false;
					const uint32_t challengerId = challengers.Current(now);

					if (monster->isSummon())
					{
						corneredRetaliation = false;
						passiveProvoked = false;
						state = ThinkState::Searching;
					}
					else if (challengerId != 0)
					{
						state = ThinkState::Pursuing;
					}
					else if (fledFromLowHealth and not FleesAtCurrentHealth(*monster))
					{
						corneredRetaliation = false;
						state = ThinkState::Searching;
					}
					else
					{
						CreaturePtr threat = myTarget ? g_game.getCreatureByID(myTarget.creature_id) : nullptr;

						if (not threat or not monster->canSee(threat))
						{
							threat = nullptr;
							myTarget = Focus{};

							if (const auto lastId = brain.damage_ledger.LastHitId(); lastId != 0 and lastId != monster->getID())
							{
								if (const auto lastAttacker = g_game.getCreatureByID(lastId); lastAttacker and monster->canSee(lastAttacker))
								{
									threat = lastAttacker;
									myTarget = Focus{ .creature_id = lastId };
								}
							}
						}

						if (not threat)
						{
							passiveProvoked = false;
							corneredRetaliation = false;
							state = ThinkState::Searching;
						}
						else
						{
							const bool allowOffenseWhileFleeing = canFight and temperament != Temperament::Passive and temperament != Temperament::Skittish and monster->canTarget(threat);
							const bool underAttack = passiveProvoked or gotHit or not brain.damage_ledger.Empty() or not provokedIds.empty();
							const CreaturePtr nextAttacked = allowOffenseWhileFleeing ? threat : nullptr;
							SyncView(threat->getID(), true, false);

							if (monster->getAttackedCreature() != nextAttacked)
								monster->applyResolvedTarget(nextAttacked);

							brain.UpdateRoles(g_registry, allowOffenseWhileFleeing ? threat->getID() : 0, true, true, underAttack);

							if (monster->getStepSpeed() > 0)
							{
								Direction fleeDir = DIRECTION_NONE;
								monster->fleeFromTarget(threat->getPosition(), fleeDir);

								if (fleeDir != DIRECTION_NONE)
								{
									corneredRetaliation = false;
									const int32_t walkDelay = monster->getWalkDelay();

									if (walkDelay > 0)
									{
										waitTimeoutMs = static_cast<uint32_t>(walkDelay);
									}
									else
									{
										TakeStep(*monster, fleeDir);
										const int32_t nextDelay = monster->getWalkDelay();
										waitTimeoutMs = nextDelay > 0 ? static_cast<uint32_t>(nextDelay) : 250;
									}
								}
								else
								{
									HandleCornered(*monster, threat);
								}
							}
							else
							{
								waitTimeoutMs = 1000;
							}
						}
					}
				}

				if (not skipStateDispatch and state == ThinkState::Evading)
				{
					monster->ignoreFieldDamage = false;
					const uint32_t challengerId = challengers.Current(now);

					if (monster->isSummon())
					{
						corneredRetaliation = false;
						passiveProvoked = false;
						lastEvadePosition = Position{};
						state = ThinkState::Searching;
					}
					else if (challengerId != 0)
					{
						state = ThinkState::Pursuing;
					}
					else if (fledFromLowHealth and not FleesAtCurrentHealth(*monster))
					{
						corneredRetaliation = false;
						lastEvadePosition = Position{};
						state = ThinkState::Searching;
					}
					else
					{
						std::vector<ThreatWeight> evadeThreats;
						CreaturePtr primaryThreat;
						BuildEvadeThreats(*monster, evadeThreats, primaryThreat);

						if (not primaryThreat)
						{
							passiveProvoked = false;
							corneredRetaliation = false;
							lastEvadePosition = Position{};
							state = ThinkState::Searching;
						}
						else
						{
							myTarget = Focus{ .creature_id = primaryThreat->getID() };
							const bool allowOffenseWhileFleeing = canFight and temperament != Temperament::Passive and temperament != Temperament::Skittish and monster->canTarget(primaryThreat);
							const bool underAttack = passiveProvoked or gotHit or not brain.damage_ledger.Empty() or not provokedIds.empty();
							const CreaturePtr nextAttacked = allowOffenseWhileFleeing ? primaryThreat : nullptr;
							SyncView(primaryThreat->getID(), true, false);

							if (monster->getAttackedCreature() != nextAttacked)
								monster->applyResolvedTarget(nextAttacked);
							brain.UpdateRoles(g_registry, allowOffenseWhileFleeing ? primaryThreat->getID() : 0, true, true, underAttack);

							if (monster->getStepSpeed() > 0)
							{
								Direction evadeDir = DIRECTION_NONE;

								if (monster->chooseEvadeStep(lastEvadePosition, evadeThreats, primaryThreat->getID(), evadeDir))
								{
									corneredRetaliation = false;
									const int32_t walkDelay = monster->getWalkDelay();

									if (walkDelay > 0)
									{
										waitTimeoutMs = static_cast<uint32_t>(walkDelay);
									}
									else
									{
										const Position prevPos = monster->getPosition();

										if (TakeStep(*monster, evadeDir))
											lastEvadePosition = prevPos;

										const int32_t nextDelay = monster->getWalkDelay();
										waitTimeoutMs = nextDelay > 0 ? static_cast<uint32_t>(nextDelay) : 250;
									}
								}
								else
								{
									HandleCornered(*monster, primaryThreat);
								}
							}
							else
							{
								waitTimeoutMs = 1000;
							}
						}
					}
				}

				if (not skipStateDispatch and state == ThinkState::Pursuing)
				{
					const Position& myPos = monster->getPosition();

					// Re-check flee conditions (suppressed while challenged).
					const uint32_t challengerId = challengers.Current(now);
					const bool challenged = challengerId != 0;
					const bool challengeEnded = wasChallenged and not challenged;
					wasChallenged = challenged;

					if (challengeEnded)
					{
						// Challenge just ended: drop challenge target state and re-evaluate under normal rules.
						myTarget = Focus{};
						targets.clear();
						monster->ignoreFieldDamage = false;
						monster->applyResolvedTarget(nullptr);
						SyncView(0, false, false);
						state = ThinkState::Searching;
					}
					else if (not challenged and not corneredRetaliation and FleesAtCurrentHealth(*monster))
					{
						monster->ignoreFieldDamage = false;
						EnterFleeState(*monster);
						waitTimeoutMs = 50;
					}
					else
					{
						// Incorporate newly appeared or attacking creatures.
						if (canFight and not isPlayerSummon)
						{
							for (const uint32_t newcomerId : newcomerIds)
							{
								if (const auto newcomer = g_game.getCreatureByID(newcomerId);
									newcomer and monster->isOpponent(newcomer) and ValidCombatTarget(*monster, newcomer, challenged, now) and CanEngageByTemperament(*monster, newcomer, false, challenged))
								{
									targets.push_back(BuildFocus(activePriority, *monster, *newcomer, brain.damage_ledger));
								}
							}
						}

						if (canFight and not isPlayerSummon and (gotAttacked or gotAllyDistress) and eventAttackerId != 0)
						{
							if (const auto attacker = g_game.getCreatureByID(eventAttackerId);
								attacker and ValidCombatTarget(*monster, attacker, challenged, now) and CanEngageByTemperament(*monster, attacker, true, challenged))
							{
								const Focus f = BuildFocus(activePriority, *monster, *attacker, brain.damage_ledger);
								targets.push_back(f);

								if (not myTarget)
									myTarget = f;
							}
						}

						// Periodic changeTarget re-evaluation: pick strictly by target priority.
						const bool forceRetarget = std::exchange(brain.force_retarget, false);
						const bool retargetDue = data->change_target_speed > 0 and data->change_target_chance > 0 and (now - lastTargetChangeMs) >= static_cast<int64_t>(data->change_target_speed);

						if (canFight and not isPlayerSummon and not challenged and (forceRetarget or retargetDue))
						{
							lastTargetChangeMs = now;

							if (forceRetarget or monster->getRng().RollPercent(static_cast<uint32_t>(data->change_target_chance)))
							{
								auto spectators = g_game.map.fetchSpectators(myPos);
								Targets refreshed;

								for (const auto& candidate : spectators)
								{
									if (candidate.get() != monster.get() and monster->isOpponent(candidate) and ValidCombatTarget(*monster, candidate, false, now) and CanEngageByTemperament(*monster, candidate, false, false))
									{
										refreshed.push_back(BuildFocus(activePriority, *monster, *candidate, brain.damage_ledger));
									}
								}

								if (not refreshed.empty())
								{
									refreshed.sort([&](const Focus& a, const Focus& b) { return Precedes(activePriority, a, b); });

									myTarget = refreshed[0];
									refreshed.erase(refreshed.cbegin());
									targets = std::move(refreshed);
								}
							}
						}

						// Resolve active combat target: Challenger > Summon Master target > myTarget > targets queue.
						CreaturePtr combatTarget;
						CreaturePtr moveGoalCreature;

						if (challenged)
						{
							if (const auto ch = g_game.getCreatureByID(challengerId); ch and ValidCombatTarget(*monster, ch, true, now))
								combatTarget = ch;

							else
								challengers.Remove(challengerId);
						}

						if (not combatTarget and monster->isSummon())
						{
							if (const auto master = monster->getMaster())
							{
								const Position& masterPosNow = master->getPosition();
								monster->isMasterInRange = masterPosNow.z == myPos.z and ChebyshevDistance(myPos, masterPosNow) <= visionRange;

								if (const auto masterTarget = master->getAttackedCreature(); masterTarget and masterTarget.get() != monster.get() and monster->canTarget(masterTarget))
									combatTarget = masterTarget;
							}
							else
							{
								monster->isMasterInRange = false;
							}
						}

						if (not combatTarget)
							combatTarget = ResolveExplicitTarget(*monster, challenged, now);

						if (not combatTarget and canFight and not monster->isSummon() and temperament == Temperament::Hive and not brain.view.is_alpha and brain.view.alpha_id != 0)
						{
							if (const BehaviourView* alphaView = g_registry.View(brain.view.alpha_id); alphaView and alphaView->target_id != 0)
							{
								if (const auto alphaTarget = g_game.getCreatureByID(alphaView->target_id); alphaTarget and ValidCombatTarget(*monster, alphaTarget, false, now))
									combatTarget = alphaTarget;
							}
						}

						if ((canFight or (corneredRetaliation and monster->hasFlag(Monster::Flag::KillsToSurvive))) and not isPlayerSummon and not combatTarget)
						{
							if (myTarget)
							{
								if (const auto cand = g_game.getCreatureByID(myTarget.creature_id); cand and ValidCombatTarget(*monster, cand, false, now) and CanEngageByTemperament(*monster, cand, false, false))
									combatTarget = cand;

								else
									myTarget = Focus{};
							}

							while (not combatTarget and not targets.empty())
							{
								const auto next = targets.pop();

								if (not next)
									break;

								if (const auto cand = g_game.getCreatureByID(next->creature_id); cand and ValidCombatTarget(*monster, cand, false, now) and CanEngageByTemperament(*monster, cand, false, false))
								{
									myTarget = *next;
									combatTarget = cand;
								}
							}
						}

						// Cornered Skittish escape discovery (skipped if KillsToSurvive is forcing fight-to-the-death):
						// - Normal intellect: checks for an escape route only when hit again.
						// - Above normal (Advanced/Hyper / NoticesEscapeOnMove): discovers escape on target move OR being hit.
						bool brokeCorneredToFlee = false;

						if (combatTarget and temperament == Temperament::Skittish and corneredRetaliation and not challenged and not monster->hasFlag(Monster::Flag::KillsToSurvive))
						{
							const bool shouldCheckEscape = gotHit or (gotTargetMoved and monster->hasFlag(Monster::Flag::NoticesEscapeOnMove));

							if (shouldCheckEscape)
							{
								Direction escapeDir = DIRECTION_NONE;
								bool canEscape = false;

								if (monster->hasFlag(Monster::Flag::EvadesThreats))
								{
									std::vector<ThreatWeight> escapeThreats;
									CreaturePtr escapePrimary;
									BuildEvadeThreats(*monster, escapeThreats, escapePrimary);
									canEscape = escapePrimary and monster->chooseEvadeStep(lastEvadePosition, escapeThreats, escapePrimary->getID(), escapeDir);
								}
								else
								{
									monster->fleeFromTarget(combatTarget->getPosition(), escapeDir);
									canEscape = escapeDir != DIRECTION_NONE;
								}

								if (canEscape)
								{
									corneredRetaliation = false;
									monster->ignoreFieldDamage = false;
									pathDirections.clear();
									EnterFleeState(*monster);
									waitTimeoutMs = 50;
									brokeCorneredToFlee = true;
								}
							}
						}

						if (not brokeCorneredToFlee)
						{
							if (combatTarget)
							{
								moveGoalCreature = combatTarget;
								lastKnownPosition = combatTarget->getPosition();
								searchStepsRemaining = searchRange;

								const uint32_t dist = ChebyshevDistance(myPos, lastKnownPosition);
								monster->targetProximityDistance = static_cast<int32_t>(dist);

								if (monster->getAttackedCreature() != combatTarget)
									monster->applyResolvedTarget(combatTarget);

								SyncView(combatTarget->getID(), false, challenged);
								brain.UpdateRoles(g_registry, combatTarget->getID(), true, true, true);

								// Hive Alpha broadcasts its combat target to the pack whenever it acquires/switches target.
								if (temperament == Temperament::Hive and brain.view.is_alpha and lastBroadcastAlphaTargetId != combatTarget->getID())
								{
									lastBroadcastAlphaTargetId = combatTarget->getID();
									g_registry.NotifyHivePack(*monster, Trigger::AllyDistress, combatTarget->getID());
								}
							}
							else
							{
								corneredRetaliation = false;
								monster->ignoreFieldDamage = false;
								monster->targetProximityDistance = -1;
								lastBroadcastAlphaTargetId = 0;

								if (isPlayerSummon)
								{
									lastKnownPosition = Position{};
									searchStepsRemaining = 0;
								}

								if (monster->getAttackedCreature())
									monster->applyResolvedTarget(nullptr);

								// Check external follow intent, summon master, or Hive Alpha following.
								if (brain.follow_intent_id != 0)
								{
									if (const auto followed = g_game.getCreatureByID(brain.follow_intent_id); followed and monster->canSee(followed))
										moveGoalCreature = followed;

									else
										brain.follow_intent_id = 0;
								}
								else if (monster->isSummon())
								{
									if (const auto master = monster->getMaster(); master and master->getPosition().z == myPos.z)
										moveGoalCreature = master;
								}
								else if (temperament == Temperament::Hive and not brain.view.is_alpha and brain.view.alpha_id != 0)
								{
									if (const auto alphaMonster = g_game.getMonsterByID(brain.view.alpha_id);
										alphaMonster and not alphaMonster->isRemoved() and alphaMonster->getHealth() > 0 and alphaMonster->getPosition().z == myPos.z)
									{
										if (ChebyshevDistance(myPos, alphaMonster->getPosition()) > 2)
											moveGoalCreature = alphaMonster;
									}
									else
									{
										RefreshHiveAlpha(*monster, false);
									}
								}

								SyncView(0, false, false);
								brain.UpdateRoles(g_registry, 0, true, true, false);
							}

							if (moveGoalCreature)
							{
								const Position& goalPos = moveGoalCreature->getPosition();
								const bool isFollowingMaster = monster->isSummon() and moveGoalCreature == monster->getMaster();
								const bool isFollowingAlpha = not combatTarget and temperament == Temperament::Hive and brain.view.alpha_id != 0 and moveGoalCreature->getID() == brain.view.alpha_id;
								const int32_t desiredDistance = isFollowingMaster
									? std::max<int32_t>(1, g_config.GetNumber(ConfigManager::SUMMON_PROXIMITY))
									: (isFollowingAlpha ? 2 : std::max<int32_t>(1, data->target_distance));
								const int32_t currentDistance = static_cast<int32_t>(ChebyshevDistance(myPos, goalPos));

								if (goalPos.z != myPos.z)
								{
									state = ThinkState::Wandering;
									waitTimeoutMs = 250;
								}
								else if (monster->getStepSpeed() > 0)
								{
									std::optional<Direction> nextStep;

									if (combatTarget and desiredDistance > 1)
									{
										Direction distDir = DIRECTION_NONE;

										if (monster->followTargetFromDistance(goalPos, distDir))
										{
											if (distDir != DIRECTION_NONE)
											{
												nextStep = distDir;
											}
											else if (data->static_attack_chance < 100 and not monster->getRng().RollPercent(data->static_attack_chance))
											{
												Direction danceDir = DIRECTION_NONE;

												if (monster->getDanceStep(myPos, combatTarget, danceDir, true, true))
													nextStep = danceDir;
											}
										}
										else
										{
											nextStep = ChooseChaseStep(*monster, moveGoalCreature, goalPos, true, needPathWait);
										}
									}
									else if (currentDistance <= desiredDistance)
									{
										// Already in desired range: optionally take a dance step if fighting.
										if (combatTarget and data->static_attack_chance < 100 and not monster->getRng().RollPercent(data->static_attack_chance))
										{
											Direction danceDir = DIRECTION_NONE;

											if (monster->getDanceStep(myPos, combatTarget, danceDir, true, false))
												nextStep = danceDir;
										}
									}
									else
									{
										nextStep = ChooseChaseStep(*monster, moveGoalCreature, goalPos, combatTarget != nullptr, needPathWait);
									}

									// Home-bound leash (Territorial or IsHomeBound flag): do not step beyond territory_range while pursuing.
									bool droppedAtTerritoryBorder = false;

									if (monster->hasFlag(Monster::Flag::IsHomeBound) and not challenged and not monster->isSummon() and combatTarget and nextStep)
									{
										const Position nextPos = getNextPosition(*nextStep, myPos);

										if (DistanceToTerritory(*monster, nextPos) > territoryRange)
										{
											nextStep.reset();
											pathDirections.clear();
											monster->ignoreFieldDamage = false;

											if (not monster->canUseAttack(myPos, combatTarget))
											{
												borderDroppedTargetId = combatTarget->getID();
												borderDropExpiresMs = now + 5000;
												myTarget = Focus{};
												targets.clear();
												monster->applyResolvedTarget(nullptr);
												brain.walk_to_spawn_intent = true;
												state = ThinkState::Navigating;
												droppedAtTerritoryBorder = true;
											}
										}
									}

									if (droppedAtTerritoryBorder)
									{
										waitTimeoutMs = 50;
									}
									else if (needPathWait)
									{
										pathWaitAttacking = combatTarget != nullptr;
									}
									else if (nextStep)
									{
										const int32_t walkDelay = monster->getWalkDelay();

										if (walkDelay > 0)
										{
											waitTimeoutMs = static_cast<uint32_t>(walkDelay);
										}
										else
										{
											TakeStep(*monster, *nextStep);
											const int32_t afterDelay = monster->getWalkDelay();
											waitTimeoutMs = afterDelay > 0 ? static_cast<uint32_t>(afterDelay) : 200;
										}
									}
									else
									{
										// Stationary in range (or boxed in): event-driven wait! Wake on movement/triggers,
										// capped only by vitals (1000ms), challenge expiry, or change-target interval.
										uint32_t deadline = 1000;

										if (challenged)
										{
											const int64_t expiry = challengers.NextExpiry(now);

											if (expiry > now)
												deadline = std::min<uint32_t>(deadline, static_cast<uint32_t>(std::min<int64_t>(expiry - now, 1000)));
										}

										waitTimeoutMs = std::max<uint32_t>(deadline, 100);
									}
								}
								else
								{
									waitTimeoutMs = 1000;
								}
							}
							else if (canFight and not isPlayerSummon and monster->hasFlag(Monster::Flag::RemembersLostTarget) and lastKnownPosition != Position{} and lastKnownPosition.z == myPos.z)
							{
								// Post-loss search sweep: walk to last known position, then up to search_range steps in facing direction.
								if (Position::areInRange<1, 1>(myPos, lastKnownPosition))
								{
									if (searchStepsRemaining > 0 and monster->getStepSpeed() > 0)
									{
										const Direction facing = monster->getDirection();
										Direction sweepStep = DIRECTION_NONE;

										if (monster->canWalkTo(myPos, facing))
											sweepStep = facing;

										else
											monster->getWanderStep(sweepStep);

										if (sweepStep != DIRECTION_NONE)
										{
											const int32_t walkDelay = monster->getWalkDelay();

											if (walkDelay > 0)
											{
												waitTimeoutMs = static_cast<uint32_t>(walkDelay);
											}
											else
											{
												--searchStepsRemaining;
												TakeStep(*monster, sweepStep);
												lastKnownPosition = monster->getPosition();
												waitTimeoutMs = std::max<uint32_t>(200, static_cast<uint32_t>(std::max<int32_t>(0, monster->getWalkDelay())));
											}
										}
										else
										{
											lastKnownPosition = Position{};
											searchStepsRemaining = 0;
											state = ThinkState::Searching;
										}
									}
									else
									{
										lastKnownPosition = Position{};
										state = ThinkState::Searching;
									}
								}
								else if (monster->getStepSpeed() > 0)
								{
									const auto step = ChooseChaseStep(*monster, nullptr, lastKnownPosition, false, needPathWait);

									if (needPathWait)
									{
										pathWaitAttacking = false;
									}
									else if (step)
									{
										const int32_t walkDelay = monster->getWalkDelay();

										if (walkDelay > 0)
										{
											waitTimeoutMs = static_cast<uint32_t>(walkDelay);
										}
										else
										{
											TakeStep(*monster, *step);
											waitTimeoutMs = std::max<uint32_t>(200, static_cast<uint32_t>(std::max<int32_t>(0, monster->getWalkDelay())));
										}
									}
									else
									{
										lastKnownPosition = Position{};
										state = ThinkState::Searching;
									}
								}
								else
								{
									lastKnownPosition = Position{};
									state = ThinkState::Searching;
								}
							}
							else if (monster->isSummon() and monster->getMaster())
							{
								// Master is on another floor or temporarily out of sight: keep polling lightly until master returns.
								waitTimeoutMs = 1000;
							}
							else
							{
								state = monster->isSummon() ? ThinkState::Idle : ThinkState::Searching;
							}
						}
					}
				}

				if (not skipStateDispatch and state == ThinkState::Wandering)
				{
					monster->ignoreFieldDamage = false;
					SyncView(0, false, false);
					monster->applyResolvedTarget(nullptr);
					brain.UpdateRoles(g_registry, 0, true, true, false);

					if (hasActiveChallenge or gotAttacked or gotAllyDistress or gotAppear or gotAllegiance)
					{
						state = ThinkState::Searching;
					}
					else if (brain.walk_to_spawn_intent or ShouldWalkToSpawn(*monster, now))
					{
						brain.walk_to_spawn_intent = true;
						state = ThinkState::Navigating;
					}
					else
					{
						// Check if any player/opponent is still around; if nobody is in sight, return to Idle!
						auto spectators = g_game.map.fetchSpectators(monster->getPosition());
						bool anyPlayerOrOpponent = false;

						for (const auto& c : spectators)
						{
							if (c.get() != monster.get() and monster->canSee(c))
							{
								const auto player = c->getPlayer();

								if ((player and not player->hasFlag(PlayerFlag_IgnoredByMonsters)) or monster->isOpponent(c))
								{
									anyPlayerOrOpponent = true;
									break;
								}
							}
						}

						if (not anyPlayerOrOpponent)
						{
							state = ThinkState::Idle;
						}
						else if (monster->getStepSpeed() > 0)
						{
							const int32_t walkDelay = monster->getWalkDelay();

							if (walkDelay > 0)
							{
								waitTimeoutMs = static_cast<uint32_t>(walkDelay);
							}
							else
							{
								if (Direction wanderDir = DIRECTION_NONE; monster->getWanderStep(wanderDir))
									TakeStep(*monster, wanderDir);

								waitTimeoutMs = monster->getRng().Range(EVENT_CREATURE_THINK_INTERVAL, EVENT_CREATURE_THINK_INTERVAL * 2);
							}
						}
						else
						{
							waitTimeoutMs = EVENT_CREATURE_THINK_INTERVAL;
						}
					}
				}

				if (not skipStateDispatch and state == ThinkState::Navigating)
				{
					monster->ignoreFieldDamage = false;
					SyncView(0, false, false);
					monster->applyResolvedTarget(nullptr);
					brain.UpdateRoles(g_registry, 0, true, true, false);

					const bool homeBoundReturn = monster->hasFlag(Monster::Flag::IsHomeBound) and not monster->isSummon();

					if (monster->isSummon() or hasActiveChallenge or gotAttacked or gotAllyDistress)
					{
						brain.walk_to_spawn_intent = false;
						monster->walkingToSpawn = false;
						state = ThinkState::Searching;
					}
					else if (not brain.walk_to_spawn_intent or (monster->getSpawn() == 0 and not homeBoundReturn))
					{
						monster->walkingToSpawn = false;
						state = ThinkState::Searching;
					}
					else
					{
						monster->walkingToSpawn = true;
						const Position& myPos = monster->getPosition();
						const Position& spawnPos = monster->getMasterPos();
						const bool homeBoundArrived = homeBoundReturn and DistanceToTerritory(*monster, myPos) <= territoryRange;

						if (myPos.z != spawnPos.z)
						{
							brain.walk_to_spawn_intent = false;
							monster->walkingToSpawn = false;
							pathDirections.clear();
							walkToSpawnRetryAfterMs = now + 5000;
							state = ThinkState::Searching;
						}
						else if (homeBoundArrived or ChebyshevDistance(myPos, spawnPos) <= 1)
						{
							brain.walk_to_spawn_intent = false;
							monster->walkingToSpawn = false;
							pathDirections.clear();
							state = ThinkState::Searching;
						}
						else if (monster->getStepSpeed() > 0)
						{
							const auto step = ChooseChaseStep(*monster, nullptr, spawnPos, false, needPathWait);

							if (needPathWait)
							{
								pathWaitAttacking = false;
							}
							else if (step)
							{
								const int32_t walkDelay = monster->getWalkDelay();

								if (walkDelay > 0)
								{
									waitTimeoutMs = static_cast<uint32_t>(walkDelay);
								}
								else
								{
									TakeStep(*monster, *step);
									waitTimeoutMs = std::max<uint32_t>(200, static_cast<uint32_t>(std::max<int32_t>(0, monster->getWalkDelay())));
								}
							}
							else
							{
								brain.walk_to_spawn_intent = false;
								monster->walkingToSpawn = false;
								walkToSpawnRetryAfterMs = now + 5000;
								state = ThinkState::Searching;
							}
						}
						else
						{
							brain.walk_to_spawn_intent = false;
							monster->walkingToSpawn = false;
							walkToSpawnRetryAfterMs = now + 5000;
							state = ThinkState::Idle;
						}
					}
				}

				if (state == ThinkState::Dead)
					co_return;

				// Immediate Active -> Idle transition cleanup before parking, so we never leak active roles
				// into Idle or wipe a waking challenge/damage/walk-to-spawn command on the next resume.
				if (state == ThinkState::Idle)
				{
					if (previousState != ThinkState::Idle)
						EnterIdle(*monster);

					const bool hasDamagingOwnedCondition = std::ranges::any_of(monster->getConditions(), [](const ConditionHandle& condition)
					{
						if (not condition)
							return false;

						const int32_t owner = condition->getParam(CONDITION_PARAM_OWNER);
						return owner != 0 and owner != std::numeric_limits<int32_t>::max();
					});

					if (not hasDamagingOwnedCondition)
						brain.damage_ledger.Clear();

					waitTimeoutMs = monster->getConditions().empty() ? 0 : 1000;

					if (walkToSpawnRetryAfterMs > now)
					{
						const auto retryTimeoutMs = static_cast<uint32_t>(walkToSpawnRetryAfterMs - now);
						waitTimeoutMs = waitTimeoutMs == 0 ? retryTimeoutMs : std::min(waitTimeoutMs, retryTimeoutMs);
					}
				}

				vitalsDormant = (state == ThinkState::Idle or forceIndefinitePark) and monster->getConditions().empty();
				previousState = state;
			}

			if (not brain.alive)
				co_return;

			if (needPathWait)
			{
				transitionsThisResume = 0;
				co_await WaitPathAwaiter{ g_registry, brain, pathWaitAttacking, 250 };
			}
			else if (forceIndefinitePark or state == ThinkState::Idle or waitTimeoutMs > 0)
			{
				transitionsThisResume = 0;
				co_await WaitTreeAwaiter{ g_registry, brain, waitTimeoutMs };
			}
			else if (++transitionsThisResume >= 2)
			{
				// Hard invariant: never spin more than 2 synchronous state transitions in one tick.
				transitionsThisResume = 0;
				co_await WaitTreeAwaiter{ g_registry, brain, 100 };
			}
		}
	}
}

// =============================================================================
// Monster Implementation
// =============================================================================

MonsterPtr Monster::createMonster(const std::string& name)
{
	return g_game.MakeMonster(name);
}

Monster::Monster(MonsterType* mType)
	: nameDescription(mType->nameDescription)
	, mType(mType)
	, rng(BlackTek::MonsterAi::MakeMonsterSeed(this))
{
	defaultOutfit = mType->info.outfit;
	currentOutfit = mType->info.outfit;
	skull = mType->info.skull;
	health = mType->info.health;
	healthMax = mType->info.healthMax;
	baseSpeed = mType->info.baseSpeed;
	internalLight = mType->info.light;
	hiddenHealth = mType->info.hiddenHealth;
	creature_subtype = CreatureSubType::Monster;
	thinkLevel = mType->info.behavior.think_level;
	initBehaviorFlags();

	// Register creature events
	for (const std::string& scriptName : mType->info.scripts)
	{
		if (not registerCreatureEvent(scriptName))
			BlackTek::Console::Warn("Monster::Monster: unknown event name '{}'", scriptName);
	}

	if (not g_config.GetBoolean(ConfigManager::LAZY_MONSTER_LOOT))
		populateLoot();
}

void Monster::initBehaviorFlags() noexcept
{
	using BlackTek::MonsterAi::BaseCast;

	const auto& behavior = mType->info.behavior;
	const ThinkLevel level = behavior.think_level;
	const Temperament temp = behavior.temperament;

	self_config.reset();
	self_config.set(BaseCast(Flag::Default), behavior.flag_overrides.Empty());
	self_config.set(BaseCast(Flag::IsHomeBound), temp == Temperament::Territorial);
	self_config.set(BaseCast(Flag::FleeOnLowHealth), mType->info.runAwayHealth > 0);
	self_config.set(BaseCast(Flag::PlaysDead), (temp == Temperament::Passive or temp == Temperament::Skittish) and level >= ThinkLevel::Hyper);
	self_config.set(BaseCast(Flag::StepsDiagonally), BlackTek::MonsterAi::CanStepDiagonally(level));
	self_config.set(BaseCast(Flag::AvoidsFieldHazards), BlackTek::MonsterAi::AvoidsFieldHazards(level));
	self_config.set(BaseCast(Flag::UsesPathfinding), BlackTek::MonsterAi::UsesPathfinding(level));
	self_config.set(BaseCast(Flag::UsesRangedAttacks), BlackTek::MonsterAi::UsesRangedAttacks(level));
	self_config.set(BaseCast(Flag::RemembersLostTarget), BlackTek::MonsterAi::RemembersLostTarget(level));
	self_config.set(BaseCast(Flag::FightsWhenCornered), BlackTek::MonsterAi::FightsWhenCornered(level));
	self_config.set(BaseCast(Flag::NoticesEscapeOnMove), BlackTek::MonsterAi::NoticesEscapeOnTargetMove(level));
	self_config.set(BaseCast(Flag::ForcesThroughFields), BlackTek::MonsterAi::CanForceThroughFields(level));
	self_config.set(BaseCast(Flag::RespondsToAllyDistress), temp == Temperament::Protective or temp == Temperament::Hive or (temp == Temperament::Hostile and BlackTek::MonsterAi::RespondsToAllyDistress(level)));
	self_config.set(BaseCast(Flag::UsesTargetPriority), BlackTek::MonsterAi::CanUseTargetPriority(level));
	self_config.set(BaseCast(Flag::EvadesThreats), level >= ThinkLevel::Normal);

	behavior.flag_overrides.ApplyTo(self_config);
}

void Monster::setMonsterType(MonsterType* newType) noexcept
{
	if (not newType)
		return;

	const bool hadSummon = hasFlag(Flag::HasSummon);
	const bool wasSummoned = hasFlag(Flag::Summoned);
	const bool hadSpawn = hasFlag(Flag::HasSpawn);

	mType = newType;
	thinkLevel = mType->info.behavior.think_level;
	initBehaviorFlags();

	self_config.set(BlackTek::MonsterAi::BaseCast(Flag::HasSummon), hadSummon);
	self_config.set(BlackTek::MonsterAi::BaseCast(Flag::Summoned), wasSummoned);
	self_config.set(BlackTek::MonsterAi::BaseCast(Flag::HasSpawn), hadSpawn);
}

void Monster::setFlag(const Flag flag, const bool enabled) noexcept
{
	self_config.set(BlackTek::MonsterAi::BaseCast(flag), enabled);

	if (flag != Flag::Default and flag != Flag::LineOfSightCached and flag != Flag::HasSummon and flag != Flag::Summoned and flag != Flag::HasSpawn)
		self_config.set(BlackTek::MonsterAi::BaseCast(Flag::Default), false);
}

void Monster::setAlpha(const bool enabled)
{
	setFlag(Flag::IsAlpha, enabled);

	if (id != 0)
	{
		BlackTek::MonsterAi::g_registry.Notify(id, Trigger::Allegiance, id);
		BlackTek::MonsterAi::g_registry.NotifyHivePack(*this, Trigger::Allegiance, id);
	}
}

bool Monster::isAlpha() const noexcept
{
	if (const auto* view = BlackTek::MonsterAi::g_registry.View(getID()))
		return view->IsAlpha();

	return hasFlag(Flag::IsAlpha);
}

uint32_t Monster::getAlphaId() const noexcept
{
	if (const auto* view = BlackTek::MonsterAi::g_registry.View(getID()))
		return view->AlphaOf();

	return 0;
}

bool Monster::isPlayingDead() const noexcept
{
	if (const auto* view = BlackTek::MonsterAi::g_registry.View(getID()))
		return view->IsPlayingDead();

	return false;
}

bool Monster::setAttackedCreature(const CreaturePtr& creature)
{
	const bool result = Creature::setAttackedCreature(creature);

	if (auto* brain = BlackTek::MonsterAi::g_registry.Find(getID()))
	{
		brain->explicit_target_id = result and creature ? creature->getID() : 0;
		BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::MasterTarget, brain->explicit_target_id);
	}

	return result;
}

void Monster::applyResolvedTarget(const CreaturePtr& creature)
{
	Creature::setAttackedCreature(creature);
}

void Monster::onMasterTargetChanged(const CreaturePtr& creature)
{
	const CreaturePtr resolved = (creature and creature.get() != this) ? creature : nullptr;
	applyResolvedTarget(resolved);

	if (auto* brain = BlackTek::MonsterAi::g_registry.Find(getID()))
	{
		brain->explicit_target_id = 0;
		BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::MasterTarget, resolved ? resolved->getID() : 0);
	}
}

bool Monster::isIdle() const noexcept
{
	if (const auto* view = BlackTek::MonsterAi::g_registry.View(getID()))
		return view->state == ThinkState::Idle;

	return true;
}

void Monster::setIdle(const bool idle) noexcept
{
	auto* brain = BlackTek::MonsterAi::g_registry.Find(getID());

	if (not brain)
		return;

	brain->force_idle = idle;

	if (idle)
		brain->explicit_target_id = 0;

	BlackTek::MonsterAi::g_registry.Notify(getID(), idle ? Trigger::Idle : Trigger::Activate);
}

bool Monster::selectTarget(const CreaturePtr& creature)
{
	if (not creature or creature.get() == this or not canTarget(creature))
		return false;

	return setAttackedCreature(creature);
}

bool Monster::removeTarget(const CreaturePtr& creature)
{
	if (not creature)
		return false;

	auto* brain = BlackTek::MonsterAi::g_registry.Find(getID());

	if (not brain)
		return false;

	const uint32_t targetId = creature->getID();
	const bool wasExplicit = brain->explicit_target_id == targetId;
	const bool wasTracked = brain->view.HasTarget(targetId) or getAttackedCreature() == creature;

	if (not wasExplicit and not wasTracked)
		return false;

	if (wasExplicit)
		brain->explicit_target_id = 0;

	if (getAttackedCreature() == creature)
		applyResolvedTarget(nullptr);

	BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Disappear, targetId);
	return true;
}

void Monster::searchTarget() noexcept
{
	auto* brain = BlackTek::MonsterAi::g_registry.Find(getID());

	if (not brain)
		return;

	brain->explicit_target_id = 0;
	brain->force_retarget = true;
	BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Activate);
}

std::vector<CreaturePtr> Monster::getTargetList() const
{
	std::vector<CreaturePtr> result;
	const auto* view = BlackTek::MonsterAi::g_registry.View(getID());

	if (not view or not view->targets)
		return result;

	result.reserve(view->targets->size() + 1);

	if (const auto current = g_game.getCreatureByID(view->target_id))
		result.push_back(current);

	for (const auto& focus : *view->targets)
	{
		if (const auto creature = g_game.getCreatureByID(focus.creature_id); creature and focus.creature_id != view->target_id)
			result.push_back(creature);
	}

	return result;
}

std::size_t Monster::getTargetCount() const noexcept
{
	return getTargetList().size();
}

std::vector<CreaturePtr> Monster::getFriendList() const
{
	std::vector<CreaturePtr> result;
	const auto* view = BlackTek::MonsterAi::g_registry.View(getID());

	if (not view or not view->friends)
		return result;

	result.reserve(view->friends->size());

	for (const auto& focus : *view->friends)
	{
		if (const auto creature = g_game.getCreatureByID(focus.creature_id))
			result.push_back(creature);
	}

	return result;
}

std::size_t Monster::getFriendCount() const noexcept
{
	const auto* view = BlackTek::MonsterAi::g_registry.View(getID());
	return view and view->friends ? view->friends->size() : 0;
}

Monster::~Monster() = default;

void Monster::addList()
{
	const auto self = getMonster();
	g_game.addMonster(self);
	BlackTek::MonsterAi::g_registry.Start(self);
}

void Monster::removeList()
{
	BlackTek::MonsterAi::g_registry.Retire(getID());
	g_game.removeMonster(getMonster());
}

const std::string& Monster::getName() const
{
	if (name.empty())
		return mType->name;

	return name;
}

void Monster::setName(const std::string& newName)
{
	if (getName() == newName)
		return;

	name = newName;

	const CreatureConstPtr constMe = getCreature();
	g_game.notifySpectators(constMe);
}

const std::string& Monster::getNameDescription() const
{
	if (nameDescription.empty())
		return mType->nameDescription;

	return nameDescription;
}

const Creature::CountMap& Monster::getDamageMap() const noexcept
{
	if (const auto* ledger = BlackTek::MonsterAi::g_registry.Ledger(getID()))
		return ledger->Entries();

	return damageMap;
}

uint32_t Monster::getLastHitCreatureId() const noexcept
{
	if (const auto* ledger = BlackTek::MonsterAi::g_registry.Ledger(getID()))
		return ledger->LastHitId();

	return lastHitCreatureId;
}

void Monster::addDamagePoints(const CreaturePtr& attacker, const int32_t damagePoints)
{
	if (damagePoints <= 0 or not attacker)
		return;

	if (auto* ledger = BlackTek::MonsterAi::g_registry.Ledger(getID()))
	{
		ledger->Record(attacker->getID(), damagePoints, OTSYS_TIME());
		return;
	}

	Creature::addDamagePoints(attacker, damagePoints);
}

bool Monster::canSee(const CreaturePtr& creature) const
{
	const Position& creaturePos = creature->getPosition();
	const bool visible = not creature->isInvisible() or canSeeInvisibility();
	return Creature::canSee(creaturePos) and visible and not creature->isInGhostMode();
}

bool Monster::canSee(const Position& pos) const
{
	const uint8_t effectivePursuitRange = std::max(mType->info.vision.vision_range, mType->info.vision.pursuit_range);
	return canSee(pos, effectivePursuitRange);
}

bool Monster::canSee(const Position& pos, const uint8_t range) const noexcept
{
	const int32_t clamped = std::min<int32_t>(range, std::min<int32_t>(Map::maxViewportX, Map::maxViewportY));
	return Creature::canSee(getPosition(), pos, clamped, clamped);
}

bool Monster::canWalkOnFieldType(const CombatType_t combatType) const
{
	switch (combatType)
	{
		case COMBAT_ENERGYDAMAGE:	return mType->info.canWalkOnEnergy;
		case COMBAT_FIREDAMAGE:		return mType->info.canWalkOnFire;
		case COMBAT_EARTHDAMAGE:	return mType->info.canWalkOnPoison;
		default: return true;
	}
}

bool Monster::isFleeing() const
{
	if (const auto* view = BlackTek::MonsterAi::g_registry.View(getID()))
	{
		if (view->has_challenger)
			return false;

		if (view->fleeing)
			return true;
	}

	return not isSummon() and hasFlag(Flag::FleeOnLowHealth) and getHealth() <= mType->info.runAwayHealth;
}

bool Monster::challengeCreature(const CreaturePtr& creature, const bool force, const uint32_t durationMs)
{
	if (not creature or creature.get() == this or creature->isRemoved() or isRemoved())
		return false;

	if (isSummon())
		return false;

	if (not mType->info.isChallengeable and not force)
		return false;

	BlackTek::MonsterAi::g_registry.NotifyChallenge(getID(), creature->getID(), durationMs);
	return true;
}

void Monster::setFollowIntent(const uint32_t targetId) noexcept
{
	if (auto* brain = BlackTek::MonsterAi::g_registry.Find(getID()))
	{
		brain->follow_intent_id = targetId;

		if (targetId != 0)
			BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::FollowIntent, targetId);
	}
}

void Monster::onAttackedCreatureDisappear(bool)
{
	lastMeleeAttack = 0;
}

void Monster::onAttacked()
{
	Creature::onAttacked();
	BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Attacked);
}

void Monster::onAddCondition(const ConditionType_t type)
{
	Creature::onAddCondition(type);
	BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::ConditionAdded);
}

void Monster::onPlacedCreature()
{
	if (spawnZoneId == 0)
		masterPos = getPosition();
}

void Monster::onCreatureAppear(const CreaturePtr& creature, const bool isLogin, const std::optional<std::span<const CreaturePtr>>)
{
	Creature::onCreatureAppear(creature, isLogin);

	if (creature.get() != this and canSee(creature))
		BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Appear, creature->getID(), creature->getPosition());

	if (mType->info.creatureAppearEvent != -1)
	{
		LuaScriptInterface* scriptInterface = mType->info.scriptInterface;

		if (not scriptInterface->reserveScriptEnv())
		{
			BlackTek::Console::Error("Monster::onCreatureAppear: call stack overflow");
			return;
		}

		ScriptEnvironment* env = scriptInterface->getScriptEnv();
		env->setScriptId(mType->info.creatureAppearEvent, scriptInterface);

		lua_State* L = scriptInterface->getLuaState();
		scriptInterface->pushFunction(mType->info.creatureAppearEvent);

		LuaScriptInterface::pushSharedPtr(L, getMonster());
		LuaScriptInterface::setMetatable(L, -1, "Monster");

		LuaScriptInterface::pushSharedPtr(L, creature);
		LuaScriptInterface::setCreatureMetatable(L, -1, creature);

		scriptInterface->callFunction(2);
	}
}

void Monster::onRemoveCreature(const CreaturePtr& creature, const bool isLogout)
{
	Creature::onRemoveCreature(creature, isLogout);

	if (creature.get() != this)
		BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Disappear, creature->getID());

	if (mType->info.creatureDisappearEvent != -1)
	{
		LuaScriptInterface* scriptInterface = mType->info.scriptInterface;

		if (not scriptInterface->reserveScriptEnv())
		{
			BlackTek::Console::Error("Monster::onCreatureDisappear: call stack overflow");
			return;
		}

		ScriptEnvironment* env = scriptInterface->getScriptEnv();
		env->setScriptId(mType->info.creatureDisappearEvent, scriptInterface);

		lua_State* L = scriptInterface->getLuaState();
		scriptInterface->pushFunction(mType->info.creatureDisappearEvent);

		LuaScriptInterface::pushSharedPtr(L, getMonster());
		LuaScriptInterface::setMetatable(L, -1, "Monster");

		LuaScriptInterface::pushSharedPtr(L, creature);
		LuaScriptInterface::setCreatureMetatable(L, -1, creature);

		scriptInterface->callFunction(2);
	}
}

void Monster::onCreatureMove(const CreaturePtr& creature, const TilePtr& newTile, const Position& newPos, const TilePtr& oldTile, const Position& oldPos, const bool teleport, const std::optional<std::span<const CreaturePtr>>)
{
	Creature::onCreatureMove(creature, newTile, newPos, oldTile, oldPos, teleport);

	if (creature.get() == this)
	{
		BlackTek::MonsterAi::g_registry.NotifySelfMoved(getID());
	}
	else
	{
		const auto* view = BlackTek::MonsterAi::g_registry.View(getID());
		const bool isTrackedTarget = view and view->target_id == creature->getID();
		const bool isMyMaster = isSummon() and getMaster() and getMaster()->getID() == creature->getID();
		const bool isMyAlpha = view and view->AlphaOf() == creature->getID();

		if (isTrackedTarget or isMyMaster)
		{
			const uint8_t trackRange = isTrackedTarget ? mType->info.vision.pursuit_range : mType->info.vision.vision_range;

			if (canSee(newPos, trackRange))
				BlackTek::MonsterAi::g_registry.NotifyTargetMoved(getID(), creature->getID(), newPos);

			else
				BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Disappear, creature->getID());
		}
		else if (isMyAlpha)
		{
			if (canSee(newPos, mType->info.vision.vision_range))
				BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Allegiance, creature->getID(), newPos);

			else
				BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Disappear, creature->getID());
		}
		else if (const uint8_t visionRange = mType->info.vision.vision_range;
			canSee(newPos, visionRange) and canSeeCreature(creature) and isOpponent(creature))
		{
			const bool dormant = not view or view->state == ThinkState::Idle or view->state == ThinkState::Wandering;

			if (dormant or (not canSee(oldPos, visionRange) and not view->HasTarget(creature->getID())))
				BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Appear, creature->getID(), newPos);
		}
	}

	if (mType->info.creatureMoveEvent != -1)
	{
		LuaScriptInterface* scriptInterface = mType->info.scriptInterface;

		if (not scriptInterface->reserveScriptEnv())
		{
			BlackTek::Console::Error("Monster::onCreatureMove: call stack overflow");
			return;
		}

		ScriptEnvironment* env = scriptInterface->getScriptEnv();
		env->setScriptId(mType->info.creatureMoveEvent, scriptInterface);

		lua_State* L = scriptInterface->getLuaState();
		scriptInterface->pushFunction(mType->info.creatureMoveEvent);

		LuaScriptInterface::pushSharedPtr(L, getMonster());
		LuaScriptInterface::setMetatable(L, -1, "Monster");

		LuaScriptInterface::pushSharedPtr(L, creature);
		LuaScriptInterface::setCreatureMetatable(L, -1, creature);

		LuaScriptInterface::pushPosition(L, oldPos);
		LuaScriptInterface::pushPosition(L, newPos);

		scriptInterface->callFunction(4);
	}
}

void Monster::onCreatureSay(const CreaturePtr& creature, const SpeakClasses type, const std::string& text)
{
	Creature::onCreatureSay(creature, type, text);

	if (mType->info.creatureSayEvent != -1)
	{
		LuaScriptInterface* scriptInterface = mType->info.scriptInterface;

		if (not scriptInterface->reserveScriptEnv())
		{
			BlackTek::Console::Error("Monster::onCreatureSay: call stack overflow");
			return;
		}

		ScriptEnvironment* env = scriptInterface->getScriptEnv();
		env->setScriptId(mType->info.creatureSayEvent, scriptInterface);

		lua_State* L = scriptInterface->getLuaState();
		scriptInterface->pushFunction(mType->info.creatureSayEvent);

		LuaScriptInterface::pushSharedPtr(L, getMonster());
		LuaScriptInterface::setMetatable(L, -1, "Monster");

		LuaScriptInterface::pushSharedPtr(L, creature);
		LuaScriptInterface::setCreatureMetatable(L, -1, creature);

		lua_pushinteger(L, type);
		LuaScriptInterface::pushString(L, text);

		scriptInterface->callVoidFunction(4);
	}
}

bool Monster::isFriend(const CreatureConstPtr& creature) const
{
	if (not creature)
		return false;

	if (isSummon() and getMaster() and getMaster()->getPlayer())
	{
		const auto masterPlayer = getMaster()->getPlayer();
		PlayerConstPtr tmpPlayer = nullptr;

		if (creature->getPlayer())
		{
			tmpPlayer = creature->getPlayer();
		}
		else if (const auto creatureMaster = creature->getMaster(); creatureMaster and creatureMaster->getPlayer())
		{
			tmpPlayer = creatureMaster->getPlayer();
		}

		if (tmpPlayer and (tmpPlayer == getMaster() or masterPlayer->isPartner(tmpPlayer)))
			return true;

		return false;
	}

	if (const auto otherMonster = creature->getMonster())
	{
		if (otherMonster->isSummon())
			return otherMonster->getMaster() and otherMonster->getMaster().get() == this;

		const auto& friendNames = mType->info.behavior.friends;

		if (friendNames.empty())
			return otherMonster->getRegisteredName() == getRegisteredName();

		if (otherMonster->getRegisteredName() == getRegisteredName())
			return true;

		return std::ranges::find(friendNames, otherMonster->getRegisteredName()) != friendNames.end();
	}

	return false;
}

bool Monster::isOpponent(const CreatureConstPtr& creature) const
{
	if (not creature)
		return false;

	if (isSummon() and getMaster() and getMaster()->getPlayer())
		return creature != getMaster();

	if (const auto player = creature->getPlayer(); player and not player->hasFlag(PlayerFlag_IgnoredByMonsters))
		return true;

	if (const auto creatureMaster = creature->getMaster(); creatureMaster and creatureMaster->getPlayer())
		return true;

	return false;
}

BlockType_t Monster::blockHit(const CreaturePtr& attacker, const CombatType_t combatType, int32_t& damage, const bool checkDefense, const bool checkArmor, const bool, const bool)
{
	BlockType_t blockType = Creature::blockHit(attacker, combatType, damage, checkDefense, checkArmor);

	if (damage != 0)
	{
		int32_t elementMod = 0;

		if (const auto it = mType->info.elementMap.find(combatType); it != mType->info.elementMap.end())
			elementMod = it->second;

		if (elementMod != 0)
		{
			damage = static_cast<int32_t>(std::round(damage * ((100 - elementMod) / 100.)));

			if (damage <= 0)
			{
				damage = 0;
				blockType = BLOCK_ARMOR;
			}
		}
	}

	// Blocked hits (damage == 0) never reach drainHealth, so notify once here;
	// non-zero hits notify once in drainHealth to avoid duplicate friend spectator scans.
	if (damage == 0 and attacker and attacker.get() != this)
	{
		BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Attacked, attacker->getID(), attacker->getPosition());
		BlackTek::MonsterAi::g_registry.NotifyFriends(*this, attacker->getID());
	}

	return blockType;
}

bool Monster::canTarget(const CreatureConstPtr& creature) const
{
	if (not creature or creature->isRemoved() or not creature->isAttackable() or creature->getZone() == ZONE_PROTECTION or not canSeeCreature(creature))
		return false;

	if (creature->getPosition().z != getPosition().z)
		return false;

	return true;
}

void Monster::onEndCondition(const ConditionType_t type)
{
	if (type == CONDITION_FIRE or type == CONDITION_ENERGY or type == CONDITION_POISON)
		ignoreFieldDamage = false;
}

bool Monster::hasSightTo(const Position& fromPos, const Position& toPos)
{
	const int64_t now = OTSYS_TIME();

	if (hasFlag(Flag::LineOfSightCached) and now == losCacheTime and fromPos == losCacheFromPos and toPos == losCacheToPos)
		return losCacheResult;

	losCacheTime = now;
	losCacheFromPos = fromPos;
	losCacheToPos = toPos;
	losCacheResult = g_game.isSightClear(fromPos, toPos, true);
	self_config.set(BlackTek::MonsterAi::BaseCast(Flag::LineOfSightCached), true);
	return losCacheResult;
}

bool Monster::canUseAttack(const Position& pos, const CreatureConstPtr& target) const
{
	if (not target)
		return false;

	if (not isHostile() and not isSummon())
	{
		const auto* view = BlackTek::MonsterAi::g_registry.View(getID());

		if (not view or (not view->has_challenger and not hasFlag(Flag::KillsToSurvive)))
			return false;
	}

	const Position& targetPos = target->getPosition();
	uint32_t reach = std::max(mType->info.arsenal.attack_range, mType->info.arsenal.spell_range);

	if (reach != 0 and not hasFlag(Flag::UsesRangedAttacks))
		reach = 1;

	const uint32_t distance = std::max<uint32_t>(Position::getDistanceX(pos, targetPos), Position::getDistanceY(pos, targetPos));

	return reach != 0 and distance <= reach and g_game.isSightClear(pos, targetPos, true);
}

bool Monster::walkToSpawn()
{
	if (walkingToSpawn or spawnZoneId == 0)
		return false;

	const int32_t distance = std::max<int32_t>(Position::getDistanceX(position, masterPos), Position::getDistanceY(position, masterPos));

	if (distance == 0)
		return false;

	if (auto* brain = BlackTek::MonsterAi::g_registry.Find(getID()))
	{
		brain->walk_to_spawn_intent = true;
		walkingToSpawn = true;
		BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::WalkToSpawn);
		return true;
	}

	return false;
}

void Monster::onWalk()
{
	Creature::onWalk();
}

void Monster::onWalkComplete()
{
	// Brain-driven walking owns spawn navigation; nothing to re-arm here.
}

std::array<uint8_t, 8> Monster::makeNeighborOrder() noexcept
{
	static constexpr std::array<uint8_t, 4> Strides = { 1, 3, 5, 7 };

	const uint64_t roll = rng.Next();
	const uint8_t start = static_cast<uint8_t>(roll & 7ULL);
	const uint8_t stride = Strides[(roll >> 3) & 3ULL];

	std::array<uint8_t, 8> order{};

	for (uint8_t i = 0; i < 8; ++i)
		order[i] = static_cast<uint8_t>((start + i * stride) & 7);

	return order;
}

bool Monster::getRandomStep(const Position& creaturePos, Direction& direction)
{
	static constexpr std::array<Direction, 4> Cardinals = { DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST };

	const uint32_t start = rng.Range(4);

	for (uint32_t i = 0; i < 4; ++i)
	{
		const Direction dir = Cardinals[(start + i) & 3];

		if (canWalkTo(creaturePos, dir))
		{
			direction = dir;
			return true;
		}
	}

	return false;
}

bool Monster::getWanderStep(Direction& direction)
{
	using BlackTek::MonsterAi::operator+;

	const std::array<uint8_t, 8> order = makeNeighborOrder();
	const bool canTurnCorners = hasFlag(Flag::StepsDiagonally);
	const bool mustAvoidHazards = hasFlag(Flag::AvoidsFieldHazards) and not hasFlag(Flag::WalksThroughFields) and not ignoreFieldDamage;
	const Position& myPos = getPosition();

	const auto isViableStep = [&](const uint8_t index)
	{
		if (is_corner_step[index] and not canTurnCorners)
			return false;

		if (not canWalkTo(myPos, neighbor_direction[index]))
			return false;

		return not (mustAvoidHazards and isHazardousTile(myPos + nearest_neighbor[index]));
	};

	const auto found = std::ranges::find_if(order, isViableStep);

	if (found == order.end())
		return false;

	direction = neighbor_direction[*found];
	return true;
}

bool Monster::getChaseStep(const Position& destination, Direction& direction)
{
	using BlackTek::MonsterAi::operator+;

	const bool canTurnCorners = hasFlag(Flag::StepsDiagonally);
	const bool mustAvoidHazards = hasFlag(Flag::AvoidsFieldHazards) and not hasFlag(Flag::WalksThroughFields) and not ignoreFieldDamage;
	const Position& myPos = getPosition();

	const auto chebyshev = [&](const Position& pos)
	{
		return std::max(Position::getDistanceX(pos, destination), Position::getDistanceY(pos, destination));
	};

	const int32_t currentDistance = chebyshev(myPos);
	direction = BlackTek::MonsterAi::GetTargetDirection(Position::getOffsetX(myPos, destination), Position::getOffsetY(myPos, destination));

	const std::array<uint8_t, 8> order = makeNeighborOrder();

	const auto isViableStep = [&](const uint8_t index)
	{
		if (is_corner_step[index] and not canTurnCorners)
			return false;

		if (not canWalkTo(myPos, neighbor_direction[index]))
			return false;

		return not (mustAvoidHazards and isHazardousTile(myPos + nearest_neighbor[index]));
	};

	int32_t bestDistance = currentDistance;
	int bestIndex = -1;

	for (const uint8_t index : order)
	{
		const int32_t stepDistance = chebyshev(myPos + nearest_neighbor[index]);

		if (stepDistance >= bestDistance)
			continue;

		if (not isViableStep(index))
			continue;

		bestDistance = stepDistance;
		bestIndex = index;
	}

	if (bestIndex < 0)
		return false;

	direction = neighbor_direction[bestIndex];
	return true;
}

bool Monster::chooseEvadeStep(const Position& lastEvadePos, const std::vector<BlackTek::MonsterAi::ThreatWeight>& threats, const uint32_t primaryThreatId, Direction& direction)
{
	using BlackTek::MonsterAi::operator+;

	direction = DIRECTION_NONE;

	if (threats.empty())
		return false;

	const Position& myPos = getPosition();
	const bool canTurnCorners = hasFlag(Flag::StepsDiagonally);
	const bool mustAvoidHazards = hasFlag(Flag::AvoidsFieldHazards) and not hasFlag(Flag::WalksThroughFields) and not ignoreFieldDamage;
	const std::array<uint8_t, 8> order = makeNeighborOrder();

	const auto ScoreAgainstThreats = [&](const Position& candPos) -> int64_t
	{
		int64_t score = 0;

		for (const auto& threat : threats)
		{
			const int32_t dxNow = Position::getDistanceX(myPos, threat.pos);
			const int32_t dyNow = Position::getDistanceY(myPos, threat.pos);
			const int32_t chebNow = std::max(dxNow, dyNow);
			const int32_t manhNow = dxNow + dyNow;

			const int32_t dxCand = Position::getDistanceX(candPos, threat.pos);
			const int32_t dyCand = Position::getDistanceY(candPos, threat.pos);
			const int32_t chebCand = std::max(dxCand, dyCand);
			const int32_t manhCand = dxCand + dyCand;

			score += static_cast<int64_t>(threat.weight) * static_cast<int64_t>(chebCand - chebNow) * 24;
			score += static_cast<int64_t>(threat.weight) * static_cast<int64_t>(manhCand - manhNow) * 16;

			if (chebCand <= 1)
				score -= static_cast<int64_t>(threat.weight) * 30;

			if (threat.id == primaryThreatId and not g_game.isSightClear(candPos, threat.pos, true))
				score += 45;
		}

		return score;
	};

	const int64_t stillScore = ScoreAgainstThreats(myPos);
	int64_t bestScore = std::numeric_limits<int64_t>::min();
	int bestIndex = -1;

	for (const uint8_t index : order)
	{
		if (is_corner_step[index] and not canTurnCorners)
			continue;

		const Direction candDir = neighbor_direction[index];

		if (not canWalkTo(myPos, candDir))
			continue;

		const Position candPos = myPos + nearest_neighbor[index];

		if (mustAvoidHazards and isHazardousTile(candPos))
			continue;

		int64_t score = ScoreAgainstThreats(candPos);

		// Anti-corner mobility bonus: prefer tiles with more open exits.
		int32_t openExits = 0;

		for (uint8_t nextIdx = 0; nextIdx < 8; ++nextIdx)
		{
			if (is_corner_step[nextIdx] and not canTurnCorners)
				continue;

			const Position exitPos = candPos + nearest_neighbor[nextIdx];

			if (exitPos == myPos)
				continue;

			if (canWalkTo(candPos, neighbor_direction[nextIdx]) and not (mustAvoidHazards and isHazardousTile(exitPos)))
				++openExits;
		}

		score += static_cast<int64_t>(openExits) * 8;

		if (candPos == lastEvadePos)
			score -= 12;

		if (score > bestScore)
		{
			bestScore = score;
			bestIndex = index;
		}
	}

	if (bestIndex < 0 or bestScore <= stillScore)
		return false;

	direction = neighbor_direction[bestIndex];
	return true;
}

bool Monster::getDanceStep(const Position& creaturePos, const CreatureConstPtr& target, Direction& direction, const bool keepAttack, const bool keepDistance)
{
	if (not target)
		return false;

	const Position& centerPos = target->getPosition();
	const int_fast32_t offsetX = Position::getOffsetX(creaturePos, centerPos);
	const int_fast32_t offsetY = Position::getOffsetY(creaturePos, centerPos);
	const uint32_t centerDist = static_cast<uint32_t>(std::max(std::abs(offsetX), std::abs(offsetY)));

	struct DirectionData
	{
		Direction	direction;
		int32_t		dx;
		int32_t		dy;
		bool		is_candidate;
	};

	const std::array<DirectionData, 4> datum = { { { DIRECTION_NORTH, 0, -1, not keepDistance or offsetY >= 0 },
		{ DIRECTION_SOUTH, 0, 1, not keepDistance or offsetY <= 0 },
		{ DIRECTION_EAST, 1, 0, not keepDistance or offsetX <= 0 },
		{ DIRECTION_WEST, -1, 0, not keepDistance or offsetX >= 0 } } };

	std::array<Direction, 4> candidates{};
	std::size_t count = 0;
	const bool canAttackNow = keepAttack and canUseAttack(creaturePos, target);

	for (const auto& data : datum)
	{
		if (not data.is_candidate)
			continue;

		const int32_t newOx = static_cast<int32_t>(offsetX) + data.dx;
		const int32_t newOy = static_cast<int32_t>(offsetY) + data.dy;
		const uint32_t maxDist = static_cast<uint32_t>(std::max(std::abs(newOx), std::abs(newOy)));

		if (maxDist != centerDist or not canWalkTo(creaturePos, data.direction))
			continue;

		if (canAttackNow)
		{
			const Position newPos(static_cast<uint16_t>(creaturePos.x + data.dx), static_cast<uint16_t>(creaturePos.y + data.dy), creaturePos.z);

			if (not canUseAttack(newPos, target))
				continue;
		}

		candidates[count++] = data.direction;
	}

	if (count == 0)
		return false;

	direction = candidates[rng.Range(static_cast<uint32_t>(count))];
	return true;
}

void Monster::fleeFromTarget(const Position& targetPosition, Direction& direction) noexcept
{
	using BlackTek::MonsterAi::BaseCast;
	using BlackTek::MonsterAi::DirectionSlot;
	using BlackTek::MonsterAi::EscapeMap;
	using BlackTek::MonsterAi::FleeMap;

	direction = DIRECTION_NONE;

	const Position& monsterPosition = getPosition();
	const auto offsetX = Position::getOffsetX(monsterPosition, targetPosition);
	const auto offsetY = Position::getOffsetY(monsterPosition, targetPosition);
	const auto targetDirection = BlackTek::MonsterAi::GetTargetDirection(offsetX, offsetY);

	if ((offsetX == 0 and offsetY == 0) or targetDirection == DIRECTION_NONE)
	{
		getRandomStep(monsterPosition, direction);
		return;
	}

	const auto& fleeList = FleeMap[targetDirection];
	const bool diagonal = (offsetX != 0) and (offsetY != 0);
	const uint32_t randomNumber = rng.Range(3);
	const bool chance = randomNumber > 0;

	constexpr auto First = BaseCast(DirectionSlot::First);
	constexpr auto Second = BaseCast(DirectionSlot::Second);
	constexpr auto Third = BaseCast(DirectionSlot::Third);
	constexpr auto Fourth = BaseCast(DirectionSlot::Fourth);
	constexpr auto Fifth = BaseCast(DirectionSlot::Fifth);

	if (not diagonal)
	{
		if (canWalkTo(monsterPosition, fleeList[First]))
		{
			direction = fleeList[First];
			return;
		}

		const auto secondaryFirst = chance ? fleeList[Third] : fleeList[Second];
		const auto secondaryBackup = chance ? fleeList[Second] : fleeList[Third];

		if (canWalkTo(monsterPosition, secondaryFirst))
		{
			direction = secondaryFirst;
			return;
		}

		if (canWalkTo(monsterPosition, secondaryBackup))
		{
			direction = secondaryBackup;
			return;
		}

		const auto tertiaryFirst = chance ? fleeList[Fourth] : fleeList[Fifth];
		const auto tertiaryBackup = chance ? fleeList[Fifth] : fleeList[Fourth];

		if (canWalkTo(monsterPosition, tertiaryFirst))
		{
			direction = tertiaryFirst;
			return;
		}

		if (canWalkTo(monsterPosition, tertiaryBackup))
		{
			direction = tertiaryBackup;
			return;
		}
	}
	else
	{
		const auto primaryFirst = chance ? fleeList[Second] : fleeList[First];
		const auto primaryBackup = chance ? fleeList[First] : fleeList[Second];

		if (canWalkTo(monsterPosition, primaryFirst))
		{
			direction = primaryFirst;
			return;
		}

		if (canWalkTo(monsterPosition, primaryBackup))
		{
			direction = primaryBackup;
			return;
		}

		if (canWalkTo(monsterPosition, fleeList[Third]))
		{
			direction = fleeList[Third];
			return;
		}

		const auto finalFirst = chance ? fleeList[Fourth] : fleeList[Fifth];
		const auto finalLast = chance ? fleeList[Fifth] : fleeList[Fourth];

		if (canWalkTo(monsterPosition, finalFirst))
		{
			direction = finalFirst;
			return;
		}

		if (canWalkTo(monsterPosition, finalLast))
		{
			direction = finalLast;
			return;
		}
	}

	const auto& escapeList = EscapeMap[targetDirection];

	for (uint32_t i = 0; i < 3; ++i)
	{
		const Direction candidate = escapeList[(randomNumber + i) % 3];

		if (canWalkTo(monsterPosition, candidate))
		{
			direction = candidate;
			return;
		}
	}
}

bool Monster::followTargetFromDistance(const Position& targetPosition, Direction& direction) noexcept
{
	direction = DIRECTION_NONE;
	const Position& monsterPosition = getPosition();
	const int32_t distance = std::max<int32_t>(Position::getDistanceX(monsterPosition, targetPosition), Position::getDistanceY(monsterPosition, targetPosition));

	if (distance > mType->info.targetDistance or not hasSightTo(monsterPosition, targetPosition))
		return false;

	if (distance == mType->info.targetDistance)
		return true;

	fleeFromTarget(targetPosition, direction);
	return true;
}

bool Monster::pushItem(const ItemPtr& item)
{
	const Position& centerPos = item->getPosition();
	const std::array<uint8_t, 8> order = makeNeighborOrder();

	for (const uint8_t index : order)
	{
		const auto& offset = nearest_neighbor[index];
		const Position tryPos(static_cast<uint16_t>(centerPos.x + offset.x), static_cast<uint16_t>(centerPos.y + offset.y), centerPos.z);
		const auto tile = g_game.map.getTile(tryPos);

		if (tile and g_game.canThrowObjectTo(centerPos, tryPos, true, true))
		{
			if (g_game.internalMoveItem(item->getLocation(), { .tile = tile }, INDEX_ANYWHERE, item, item->getItemCount(), std::nullopt) == RETURNVALUE_NOERROR)
				return true;
		}
	}

	return false;
}

void Monster::pushItems(const TilePtr& tile)
{
	const auto items = tile->getItemList();

	if (not items)
		return;

	uint32_t moveCount = 0;
	uint32_t removeCount = 0;
	const int32_t downItemSize = static_cast<int32_t>(tile->getDownItemCount());

	for (int32_t i = downItemSize; --i >= 0;)
	{
		const ItemPtr item = items->at(static_cast<std::size_t>(i));

		if (item and item->hasProperty(CONST_PROP_MOVEABLE) and (item->hasProperty(CONST_PROP_BLOCKPATH) or item->hasProperty(CONST_PROP_BLOCKSOLID)))
		{
			if (moveCount < 20 and pushItem(item))
				++moveCount;

			else if (g_game.internalRemoveItem(item) == RETURNVALUE_NOERROR)
				++removeCount;
		}
	}

	if (removeCount > 0)
		g_game.addMagicEffect(tile->getPosition(), CONST_ME_POFF);
}

bool Monster::pushCreature(const CreaturePtr& creature)
{
	static constexpr std::array<Direction, 4> Cardinals = { DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST };
	const uint32_t start = rng.Range(4);

	for (uint32_t i = 0; i < 4; ++i)
	{
		const Direction dir = Cardinals[(start + i) & 3];
		const Position tryPos = Spells::getCasterPosition(creature, dir);
		const auto toTile = g_game.map.getTile(tryPos);

		if (toTile and not toTile->hasFlag(TILESTATE_BLOCKPATH))
		{
			if (g_game.internalMoveCreature(creature, dir) == RETURNVALUE_NOERROR)
				return true;
		}
	}

	return false;
}

void Monster::pushCreatures(const TilePtr& tile)
{
	const auto creatures = tile->getCreatures();

	if (not creatures)
		return;

	uint32_t removeCount = 0;
	MonsterPtr lastPushedMonster;

	for (std::size_t i = 0; i < creatures->size();)
	{
		const auto monster = creatures->getList().at(i)->getMonster();

		if (monster and monster->isPushable() and not (monster->isSummon() and monster->getMaster() and monster->getMaster()->getPlayer()))
		{
			if (monster != lastPushedMonster and pushCreature(monster))
			{
				lastPushedMonster = monster;
				continue;
			}

			monster->changeHealth(-monster->getHealth());
			++removeCount;
		}

		++i;
	}

	if (removeCount > 0)
		g_game.addMagicEffect(tile->getPosition(), CONST_ME_BLOCKHIT);
}

void Monster::pushObstaclesBeforeStep(const Direction direction)
{
	if (not canPushItems() and not (canPushCreatures() and not isSummon()))
		return;

	const Position destPos = Spells::getCasterPosition(getCreature(), direction);
	const auto tile = g_game.map.getTile(destPos);

	if (not tile)
		return;

	if (canPushItems())
		pushItems(tile);

	if (canPushCreatures() and not isSummon())
		pushCreatures(tile);
}

int32_t Monster::getWalkCache(const Position&) const
{
	return 2;
}

bool Monster::canWalkTo(Position pos, const Direction direction)
{
	pos = getNextPosition(direction, pos);

	if (isInSpawnRange(pos))
	{
		if (const auto tile = g_game.map.getTile(pos); tile and tile->canEnter(getMonster(), FLAG_PATHFINDING | FLAG_IGNOREFIELDDAMAGE) == RETURNVALUE_NOERROR)
			return true;
	}

	return false;
}

bool Monster::isHazardousTile(const Position& pos) const
{
	const auto tile = g_game.map.getTile(pos);

	if (not tile)
		return false;

	const auto field = tile->getFieldItem();

	if (not field or field->isBlocking() or field->getDamage() == 0)
		return false;

	const CombatType_t combatType = field->getCombatType();
	return not isImmune(combatType) and not canWalkOnFieldType(combatType);
}

// -----------------------------------------------------------------------------
// Pre-Populated Loot Container (Per-Monster XorShift64)
// -----------------------------------------------------------------------------

bool Monster::populateLootItem(const ContainerPtr& container, const LootBlock& lootBlock, const int32_t lootRate)
{
	if (not container or container->size() >= container->capacity())
		return true;

	const uint32_t randValue = rng.Range(MAX_LOOTCHANCE + 1);
	const uint64_t effectiveChance = static_cast<uint64_t>(lootBlock.chance) * static_cast<uint64_t>(lootRate);

	if (randValue >= effectiveChance)
		return true;

	const ItemType& itemType = Item::items[lootBlock.id];
	uint32_t itemCount = 1;

	if (itemType.stackable)
	{
		const uint32_t minCount = std::max<uint32_t>(1, lootBlock.countmin);
		const uint32_t maxCount = std::max<uint32_t>(minCount, lootBlock.countmax);
		itemCount = rng.Range(minCount, maxCount);
	}

	while (itemCount > 0)
	{
		const uint16_t stackCount = static_cast<uint16_t>(std::min<uint32_t>(100, itemCount));
		uint16_t subType = stackCount;

		if (itemType.isFluidContainer())
			subType = static_cast<uint16_t>(std::max<int32_t>(0, lootBlock.subType));

		const ItemPtr tmpItem = Item::CreateItem(lootBlock.id, subType);

		if (not tmpItem)
			return false;

		if (const auto childContainer = tmpItem->getContainer())
		{
			for (const auto& child : lootBlock.childLoot)
			{
				if (not populateLootItem(childContainer, child, lootRate))
					return false;
			}

			if (not lootBlock.childLoot.empty() and childContainer->empty())
				return true;
		}

		if (lootBlock.subType != -1 and not itemType.isFluidContainer())
			tmpItem->setIntAttr(ITEM_ATTRIBUTE_CHARGES, lootBlock.subType);

		if (lootBlock.actionId != -1)
			tmpItem->setActionId(static_cast<uint16_t>(lootBlock.actionId));

		if (not lootBlock.text.empty())
			tmpItem->setStrAttr(ITEM_ATTRIBUTE_TEXT, lootBlock.text);

		container->addItemSilently(tmpItem);
		itemCount -= stackCount;
	}

	return true;
}

void Monster::populateLoot()
{
	if (loot_populated)
		return;

	loot_populated = true;

	if (not lootDrop or isRewardBoss() or mType->info.lootItems.empty())
		return;

	const int32_t lootRate = g_config.GetNumber(ConfigManager::RATE_LOOT);

	if (lootRate <= 0)
		return;

	const uint16_t cap = static_cast<uint16_t>(std::clamp<std::size_t>(mType->info.lootItems.size() * 2, 16, 128));
	auto holding = std::make_shared<ItemContainer>(cap);

	for (const auto& lootBlock : mType->info.lootItems | std::views::reverse)
		populateLootItem(holding, lootBlock, lootRate);

	if (not holding->empty())
		loot_container = std::move(holding);
}

void Monster::ensureLootPopulated()
{
	if (not loot_populated)
		populateLoot();
}

void Monster::discardPopulatedLoot() noexcept
{
	loot_populated = true;
	loot_container.reset();
}

void Monster::death(const CreaturePtr&)
{
	const auto monsterId = getID();

	// Reward boss contribution distribution
	if (const auto it = g_game.rewardBossTracking.find(monsterId); it != g_game.rewardBossTracking.end())
	{
		if (isRewardBoss())
		{
			auto& bossScoreTable = it->second;
			uint32_t topContributerId = 0;
			int32_t topScore = 0;
			int32_t totalScore = 0;
			const int32_t contributors = static_cast<int32_t>(bossScoreTable.playerScoreTable.size());

			for (const auto& [playerId, score] : bossScoreTable.playerScoreTable)
			{
				const int32_t playerScore = score.damageDone + score.damageTaken + score.healingDone;
				totalScore += playerScore;

				if (playerScore > topScore)
				{
					topScore = playerScore;
					topContributerId = playerId;
				}
			}

			const auto& creatureLoot = mType->info.lootItems;
			const int64_t currentTime = static_cast<int64_t>(time(nullptr));
			const int64_t timeLimit = static_cast<int64_t>(7 * 24 * 60 * 60) + currentTime;

			for (const auto& [playerId, score] : bossScoreTable.playerScoreTable)
			{
				const auto contributionScore =
					(score.damageDone * g_config.GetFloat(ConfigManager::REWARD_RATE_DAMAGE_DONE)) + (score.damageTaken * g_config.GetFloat(ConfigManager::REWARD_RATE_DAMAGE_TAKEN)) + (score.healingDone * g_config.GetFloat(ConfigManager::REWARD_RATE_HEALING_DONE));
				const float expectedScore = contributionScore ? static_cast<float>(totalScore / (contributors * 3.0)) : 0.0f;
				const int32_t lootRate = std::max<int32_t>(static_cast<int32_t>(g_config.GetFloat(ConfigManager::REWARD_BASE_RATE)), 1);

				const auto player = g_game.getPlayerByGUID(playerId);
				const auto rewardContainer = Item::CreateItem(ITEM_REWARD_CONTAINER)->getContainer();
				rewardContainer->getOwner()->setIntAttr(ITEM_ATTRIBUTE_DATE, timeLimit);
				rewardContainer->getOwner()->setIntAttr(ITEM_ATTRIBUTE_REWARDID, getID());

				bool hasLoot = false;
				const bool isTopPlayer = playerId == topContributerId;

				if (contributionScore > 0 and contributionScore >= expectedScore)
				{
					for (const auto& lootBlock : creatureLoot)
					{
						if (not lootBlock.unique or isTopPlayer)
						{
							const uint64_t adjustedChance = static_cast<uint64_t>(lootBlock.chance) * static_cast<uint64_t>(lootRate);
							const uint32_t chance = rng.Range(1, MAX_LOOTCHANCE);
							const uint32_t count = rng.Range(std::max<uint32_t>(1, lootBlock.countmin), std::max<uint32_t>(1, lootBlock.countmax));

							if (chance <= adjustedChance)
							{
								auto lootItem = Item::CreateItem(lootBlock.id, static_cast<uint16_t>(count));

								if (g_game.internalAddItem({ .containerItem = rewardContainer->getOwner() }, lootItem) == RETURNVALUE_NOERROR)
									hasLoot = true;
							}
						}
					}
				}
				else if (player)
				{
					player->sendTextMessage(MESSAGE_LOOT, "You did not receive any loot.");
				}

				if (hasLoot)
				{
					if (player)
					{
						auto rewardChestContainer = player->getRewardChest();
						auto rewardContainerItem = rewardContainer->getOwner();

						if (g_game.internalAddItem({ .containerItem = rewardChestContainer->getOwner() }, rewardContainerItem) == RETURNVALUE_NOERROR)
							player->sendTextMessage(MESSAGE_LOOT, "The following items dropped by " + getName() + " are available in your reward chest: " + rewardContainer->getContentDescription() + ".");
					}
					else
					{
						DBInsert rewardQuery("INSERT INTO `player_rewarditems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`, `augments`, `skills`, `stats`) VALUES ");
						PropWriteStream propWriteStream;

						ItemBlockList itemList;
						itemList.emplace_back(0, rewardContainer->getOwner());

						IOLoginData::addRewardItems(playerId, itemList, rewardQuery, propWriteStream);
					}
				}
			}

			g_game.resetDamageTracking(monsterId);
		}
	}

	applyResolvedTarget(nullptr);

	auto activeSummons = std::exchange(summons, {});

	for (const auto& summon : activeSummons)
		summon->changeHealth(-summon->getHealth());

	summons.clear();
	self_config.set(BlackTek::MonsterAi::BaseCast(Flag::HasSummon), false);
	loot_container.reset();

	BlackTek::MonsterAi::g_registry.Retire(monsterId);
}

ItemPtr Monster::getCorpse(const CreaturePtr& lastHitCreature, const CreaturePtr& mostDamageCreature)
{
	const auto corpse = Creature::getCorpse(lastHitCreature, mostDamageCreature);

	if (corpse and mostDamageCreature)
	{
		if (mostDamageCreature->getPlayer())
		{
			corpse->setCorpseOwner(mostDamageCreature->getID());
		}
		else if (const auto masterPtr = mostDamageCreature->getMaster(); masterPtr and masterPtr->getPlayer())
		{
			corpse->setCorpseOwner(masterPtr->getID());
		}
	}

	return corpse;
}

bool Monster::isInSpawnRange(const Position& pos) const
{
	if (spawnZoneId == 0 or isSummon())
		return true;

	if (Monster::despawnRadius != 0 and not Zones::ZoneManager::IsInZone(masterPos, Monster::despawnRadius, pos))
		return false;

	if (Monster::despawnRange != 0 and Position::getDistanceZ(pos, masterPos) > Monster::despawnRange)
		return false;

	return true;
}

bool Monster::getCombatValues(int32_t& min, int32_t& max)
{
	if (minCombatValue == 0 and maxCombatValue == 0)
		return false;

	min = minCombatValue;
	max = maxCombatValue;
	return true;
}

void Monster::updateLookDirectionTo(const Position& targetPos)
{
	Direction newDir = getDirection();
	const Position& pos = getPosition();
	const int_fast32_t offsetX = Position::getOffsetX(targetPos, pos);
	const int_fast32_t offsetY = Position::getOffsetY(targetPos, pos);
	const int32_t dx = std::abs(offsetX);
	const int32_t dy = std::abs(offsetY);

	if (dx > dy)
		newDir = offsetX < 0 ? DIRECTION_WEST : DIRECTION_EAST;

	else if (dx < dy)
		newDir = offsetY < 0 ? DIRECTION_NORTH : DIRECTION_SOUTH;

	else if (offsetX < 0)
		newDir = DIRECTION_WEST;

	else if (offsetX > 0)
		newDir = DIRECTION_EAST;

	if (newDir != getDirection())
		g_game.internalCreatureTurn(getMonster(), newDir);
}

void Monster::updateLookDirection()
{
	if (const auto target = getAttackedCreature())
		updateLookDirectionTo(target->getPosition());
}

void Monster::dropLoot(const ContainerPtr& corpse, const CreaturePtr&)
{
	if (Zones::ZoneManager::HasWorldFlag(getTile(), Zones::ZoneFlag::NoDrop))
	{
		loot_container.reset();
		return;
	}

	if (isRewardBoss())
	{
		const int64_t currentTime = static_cast<int64_t>(time(nullptr));
		const int64_t timeLimit = static_cast<int64_t>(7 * 24 * 60 * 60) + currentTime;
		const auto rewardContainer = Item::CreateItem(ITEM_REWARD_CONTAINER);

		rewardContainer->setIntAttr(ITEM_ATTRIBUTE_DATE, timeLimit);
		rewardContainer->setIntAttr(ITEM_ATTRIBUTE_REWARDID, getID());

		if (corpse)
			corpse->addItemSilently(rewardContainer);

		loot_container.reset();
		return;
	}

	if (corpse and lootDrop)
	{
		ensureLootPopulated();

		if (loot_container)
		{
			for (const auto& item : loot_container->getItemList())
			{
				if (corpse->size() >= corpse->capacity())
					break;

				corpse->addItemSilently(item);
			}

			loot_container.reset();
		}

		g_events->eventMonsterOnDropLoot(getMonster(), corpse);
	}
	else
	{
		loot_container.reset();
	}
}

void Monster::setNormalCreatureLight()
{
	internalLight = mType->info.light;
}

void Monster::drainHealth(const CreaturePtr& attacker, const int32_t damage)
{
	Creature::drainHealth(attacker, damage);

	if (isInvisible())
		removeCondition(CONDITION_INVISIBLE);

	if (damage > 0)
		ensureLootPopulated();

	// Non-zero hits reach drainHealth (blocked 0-damage hits are notified in blockHit).
	if (damage > 0 and attacker and attacker.get() != this)
	{
		BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Attacked, attacker->getID(), attacker->getPosition());
		BlackTek::MonsterAi::g_registry.NotifyFriends(*this, attacker->getID());
	}
}

void Monster::changeHealth(const int32_t healthChange, const bool sendHealthChange, std::optional<std::span<const CreaturePtr>> spectators)
{
	Creature::changeHealth(healthChange, sendHealthChange, spectators);

	if (healthChange < 0 and getHealth() > 0)
		BlackTek::MonsterAi::g_registry.Notify(getID(), Trigger::Attacked);
}

void Monster::getPathSearchParams(const CreatureConstPtr& creature, FindPathParams& fpp) const
{
	Creature::getPathSearchParams(creature, fpp);

	fpp.minTargetDist = 1;
	fpp.maxTargetDist = mType->info.targetDistance;

	if (isSummon())
	{
		if (getMaster() == creature)
		{
			fpp.maxTargetDist = g_config.GetNumber(ConfigManager::SUMMON_PROXIMITY);
			fpp.fullPathSearch = true;
		}
		else if (mType->info.targetDistance <= 1)
		{
			fpp.fullPathSearch = true;
		}
		else
		{
			fpp.fullPathSearch = not creature or not canUseAttack(getPosition(), creature);
		}
	}
	else if (mType->info.targetDistance <= 1)
	{
		fpp.fullPathSearch = true;
		fpp.clearSight = false;
	}
	else
	{
		fpp.fullPathSearch = not creature or not canUseAttack(getPosition(), creature);
	}
}

bool Monster::canPushItems() const
{
	if (const auto masterMonster = getMaster() ? getMaster()->getMonster() : nullptr)
		return masterMonster->mType->info.canPushItems;

	return mType->info.canPushItems;
}

CreatureType_t Monster::getType(CreaturePtr caller) const
{
	if (isBoss())
		return CREATURETYPE_BOSS;

	if (auto owner = master.lock(); owner and caller)
	{
		if (caller == owner)
			return CREATURETYPE_SUMMON_OWN;

		if (const auto callingPlayer = caller->getPlayer())
		{
			if (const auto ownerPlayer = owner->getPlayer())
			{
				const auto ownerGuild = ownerPlayer->getGuild();
				const auto callerGuild = callingPlayer->getGuild();
				const auto ownerParty = ownerPlayer->getParty();
				const auto callerParty = callingPlayer->getParty();

				if (ownerParty and callerParty and ownerParty == callerParty)
					return CREATURETYPE_SUMMON_PARTY;

				if (ownerGuild and callerGuild and ownerGuild == callerGuild)
					return CREATURETYPE_SUMMON_GUILD;

				return CREATURETYPE_SUMMON_OTHER;
			}

			// Hostile-summon detection via BehaviourView (caller targeted by owner or this summon).
			if (const auto* selfView = BlackTek::MonsterAi::g_registry.View(getID()); selfView and selfView->HasTarget(callingPlayer->getID()))
				return CREATURETYPE_SUMMON_HOSTILE;

			if (owner->is_monster())
			{
				if (const auto* ownerView = BlackTek::MonsterAi::g_registry.View(owner->getID()); ownerView and ownerView->HasTarget(callingPlayer->getID()))
					return CREATURETYPE_SUMMON_HOSTILE;
			}
		}

		if (caller->getMonster() and owner->is_monster())
		{
			if (const auto* callerView = BlackTek::MonsterAi::g_registry.View(caller->getID()); callerView and callerView->HasFriend(owner->getID()))
				return CREATURETYPE_SUMMON_MONSTER_FRIEND;

			return CREATURETYPE_SUMMON_OTHER;
		}

		return CREATURETYPE_SUMMON_OTHER;
	}

	return CREATURETYPE_MONSTER;
}

uint32_t Monster::get_defense_charge_interval() const noexcept
{
	if (mType->info.defense_charge_interval > 0)
		return mType->info.defense_charge_interval;

	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::MONSTER_DEFENSE_CHARGE_INTERVAL));
}

uint32_t Monster::get_defense_charges_cap() const noexcept
{
	if (mType->info.defense_charges_cap > 0)
		return mType->info.defense_charges_cap;

	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::MONSTER_DEFENSE_CHARGES_CAP));
}

uint32_t Monster::get_armor_charges_cap() const noexcept
{
	if (mType->info.armor_charges_cap > 0)
		return mType->info.armor_charges_cap;

	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::MONSTER_ARMOR_CHARGES_CAP));
}

float Monster::get_defense_charge_cost_multiplier() const noexcept
{
	return mType->info.defense_charge_cost_multiplier;
}

float Monster::get_armor_charge_cost_multiplier() const noexcept
{
	return mType->info.armor_charge_cost_multiplier;
}
