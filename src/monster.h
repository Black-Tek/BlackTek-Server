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

#include "map.h"
#include "monsters.h"
#include "tile.h"

#include <bitset>
#include <gtl/phmap.hpp>

class Creature;
class Game;

using CreatureHashSet = gtl::flat_hash_set<CreaturePtr>;
using CreatureList = std::vector<CreatureWeakPtr>;

enum TargetSearchType_t {
	TARGETSEARCH_DEFAULT,
	TARGETSEARCH_RANDOM,
	TARGETSEARCH_ATTACKRANGE,
	TARGETSEARCH_NEAREST,
};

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

		ItemPtr getCorpse(const CreaturePtr& lastHitCreature, const CreaturePtr& mostDamageCreature);

		const std::string&	getName() const override;
		const std::string&	getNameDescription() const override;
		const std::string&	getRegisteredName() const override	{ return mType->registeredName; };
		std::string			getDescription(int32_t) override	{ return nameDescription + '.'; }

		CreatureType_t		getType(CreaturePtr caller = nullptr) const override;
		BlockType_t			blockHit(const CreaturePtr& attacker, CombatType_t combatType, int32_t& damage, bool checkDefense = false, bool checkArmor = false, bool field = false, bool ignoreResistances = false) override;
		RaceType_t			getRace() const override			{ return mType->info.race; }

		int32_t				getWalkCache(const Position& pos) const;
		int32_t				getArmor() const override			{ return mType->info.armor; }
		int32_t				getDefense() const override			{ return mType->info.defense; }

		uint32_t get_defense_charge_interval()	const noexcept override;
		uint32_t get_defense_charges_cap()		const noexcept override;
		uint32_t get_armor_charges_cap()		const noexcept override;
		uint32_t getManaCost() const							{ return mType->info.manaCost; }


		float get_defense_charge_cost_multiplier() const noexcept override;
		float get_armor_charge_cost_multiplier() const noexcept override;

		const Position& getMasterPos() const { return masterPos; }

		const CreatureList&		getTargetList() const		{ return targetList; }
		const CreatureHashSet&	getFriendList() const		{ return friendList; }
		CreatureHashSet&		getFriendList()				{ return friendList; }

		[[nodiscard]] bool canPushItems() const;
		[[nodiscard]] bool canSee(const Position& pos) const override;
		[[nodiscard]] bool canWalkOnFieldType(CombatType_t combatType) const;
		[[nodiscard]] bool walkToSpawn();
		[[nodiscard]] bool getNextStep(Direction& direction, uint32_t& flags) override;
		[[nodiscard]] bool challengeCreature(const CreaturePtr& creature, bool force = false) override;
		[[nodiscard]] bool getCombatValues(int32_t& min, int32_t& max) override;
		[[nodiscard]] bool searchTarget(TargetSearchType_t searchType = TARGETSEARCH_DEFAULT);
		[[nodiscard]] bool selectTarget(const CreaturePtr& creature);
		[[nodiscard]] bool canTarget(const CreatureConstPtr& creature) const;
		[[nodiscard]] bool followTargetFromDistance(const Position& targetPos, Direction& direction) noexcept;

		[[nodiscard]] bool isBoss(bool countReward = true) const	{ return mType->info.isBoss or ( countReward and mType->info.isRewardBoss); }
		[[nodiscard]] bool isPushable() const				{ return mType->info.pushable and baseSpeed != 0; }
		[[nodiscard]] bool isAttackable() const override			{ return mType->info.isAttackable; }
		[[nodiscard]] bool canPushCreatures() const					{ return mType->info.canPushCreatures; }
		[[nodiscard]] bool isHostile() const						{ return mType->info.isHostile; }
		[[nodiscard]] bool isRewardBoss() const						{ return mType->info.isRewardBoss; }
		[[nodiscard]] bool canSeeInvisibility() const override		{ return isImmune(CONDITION_INVISIBLE); }
		[[nodiscard]] bool isWalkingToSpawn() const					{ return walkingToSpawn; }
		[[nodiscard]] bool hasExtraSwing() override					{ return lastMeleeAttack == 0; }
		[[nodiscard]] bool isFleeing() const						{ return not isSummon() and getHealth() <= mType->info.runAwayHealth and challengeFocusDuration <= 0; }
		[[nodiscard]] bool isTargetNearby() const					{ return targetProximityDistance >= 0 and targetProximityDistance <= 1; }
		[[nodiscard]] bool isIgnoringFieldDamage() const			{ return ignoreFieldDamage; }
		[[nodiscard]] bool hasSightTo(const Position& fromPos, const Position& toPos);

		void addList() override;
		void removeList() override;
		void setName(const std::string& name);

		void onAttackedCreatureDisappear(bool isLogout) override;
		void onCreatureAppear(const CreaturePtr& creature, bool isLogin, const std::optional<std::span<const CreaturePtr>> spectators = std::nullopt);
		void onRemoveCreature(const CreaturePtr& creature, bool isLogout);
		void onCreatureMove(const CreaturePtr& creature, const TilePtr& newTile, const Position& newPos, const TilePtr& oldTile, const Position& oldPos, bool teleport, const std::optional<std::span<const CreaturePtr>> spectators = std::nullopt);
		void onCreatureSay(const CreaturePtr& creature, SpeakClasses type, const std::string& text) override;

		void drainHealth(const CreaturePtr& attacker, int32_t damage) override;
		void changeHealth(int32_t healthChange, bool sendHealthChange = true, std::optional<std::span<const CreaturePtr>> spectators = std::nullopt) override;

		void onWalk() override;
		void onWalkComplete() override;
		void onFollowCreatureComplete(const CreatureConstPtr& creature) override;
		void dropLoot(const ContainerPtr& corpse, const CreaturePtr& lastHitCreature);

		void onThink(uint32_t interval) override;
		void setNormalCreatureLight() override;
		void doAttacking(uint32_t interval) override;
		void fleeFromTarget(const Position& targetPos, Direction& direction) noexcept;
		void setIdle(bool idle);

		void setID() override										{ if (id == 0) id = monsterAutoID++; }
		void setNameDescription(const std::string& nameDescription) { this->nameDescription = nameDescription; };

		void				setMasterPos(Position pos)	{ masterPos = pos; }
		void				setSpawn(int zoneId)		{ this->spawnZoneId = zoneId; }
		[[nodiscard]] int	getSpawn() const noexcept	{ return spawnZoneId; }

	private:

		static constexpr int32_t mapWalkWidth = Map::maxViewportX * 2 + 1;
		static constexpr int32_t mapWalkHeight = Map::maxViewportY * 2 + 1;
		static constexpr int32_t maxWalkCacheWidth = (mapWalkWidth - 1) / 2;
		static constexpr int32_t maxWalkCacheHeight = (mapWalkHeight - 1) / 2;

		static bool	pushItem(const ItemPtr& item);
		static void	pushItems(const TilePtr& tile);
		static bool	pushCreature(const CreaturePtr& creature);
		static void	pushCreatures(const TilePtr& tile);

		std::string name;
		std::string nameDescription;

		MonsterType* mType;
		int spawnZoneId = 0;

		uint64_t getLostExperience() const override { return skillLoss ? mType->info.experience : 0; }

		int64_t lastMeleeAttack = 0;
		int64_t losCacheTime = 0;

		int32_t minCombatValue = 0;
		int32_t maxCombatValue = 0;
		int32_t targetChangeCooldown = 0;
		int32_t challengeFocusDuration = 0;
		int32_t targetProximityDistance = -1;

		uint32_t attackTicks = 0;
		uint32_t targetTicks = 0;
		uint32_t targetChangeTicks = 0;
		uint32_t defenseTicks = 0;
		uint32_t yellTicks = 0;

		uint32_t getDamageImmunities() const override		{ return mType->info.damageImmunities; }
		uint32_t getConditionImmunities() const override	{ return mType->info.conditionImmunities; }

		uint16_t getLookCorpse() const override				{ return mType->info.lookcorpse; }

		Position losCacheFromPos;
		Position losCacheToPos;
		Position masterPos;

		CreatureHashSet friendList;
		CreatureList targetList;
		gtl::flat_hash_set<CreaturePtr> targetSet;
		std::bitset<mapWalkHeight * mapWalkWidth> localMapCache;

		bool losCacheResult = false;
		bool ignoreFieldDamage = false;
		bool isIdle = true;
		bool isMapLoaded = false;
		bool isMasterInRange = false;
		bool randomStepping = false;
		bool walkingToSpawn = false;

		bool canUseAttack(const Position& pos, const CreatureConstPtr& target) const;
		bool canUseSpell(const Position& pos, const Position& targetPos, const spellBlock_t& sb, uint32_t interval, bool& inRange, bool& resetTicks) const;

		bool getRandomStep(const Position& creaturePos, Direction& direction);
		bool getDanceStep(const Position& creaturePos, Direction& direction, bool keepAttack = true, bool keepDistance = true);
		bool isInSpawnRange(const Position& pos) const;
		bool canWalkTo(Position pos, Direction direction);

		bool isFriend(const CreatureConstPtr& creature) const;
		bool isOpponent(const CreatureConstPtr& creature) const;

		bool getIdleStatus() const	{ return isIdle; }
		bool useCacheMap() const	{ return not randomStepping; }

		void onCreatureEnter(const CreaturePtr& creature);
		void onCreatureLeave(const CreaturePtr& creature);
		void onCreatureFound(const CreaturePtr& creature, bool pushFront = false);
		void updateLookDirection();

		void addFriend(const CreaturePtr& creature);
		void removeFriend(const CreaturePtr& creature);
		void addTarget(const CreaturePtr& creature, bool pushFront = false);
		void removeTarget(const CreaturePtr& creature);
		void updateTargetList(const std::optional<std::span<const CreaturePtr>> spectators = std::nullopt);
		void pruneTargetAndFriendLists();
		void clearTargetList();
		void clearFriendList();

		void death(const CreaturePtr& lastHitCreature) override;
		void updateIdleStatus();
		void onAddCondition(ConditionType_t type) override;
		void onEndCondition(ConditionType_t type) override;

		void updateMapCache();
		void updateTileCache(TilePtr tile, int32_t dx, int32_t dy);
		void updateTileCache(const TilePtr& tile, int32_t dx, int32_t dy, const MonsterPtr& self);
		void updateTileCache(TilePtr tile, const Position& pos);
		void findCreaturesOnTile(const TilePtr& tile);

		void onThinkTarget(uint32_t interval);
		void onThinkYell(uint32_t interval);
		void onThinkDefense(uint32_t interval);
		void getPathSearchParams(const CreatureConstPtr& creature, FindPathParams& fpp) const override;

		friend class LuaScriptInterface;
};

#endif
