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

#include "otpch.h"

#include "creature.h"
#include "game.h"
#include "player.h"
#include "monster.h"
#include "npc.h"
#include "configmanager.h"
#include "scheduler.h"
#include "events.h"
#include "party.h"
#include "metrics.h"

double Creature::speedA = 857.36;
double Creature::speedB = 261.29;
double Creature::speedC = -4795.01;

extern Game g_game;
extern ConfigManager g_config;
extern CreatureEvents* g_creatureEvents;
extern Events* g_events;

Creature::Creature()
{
	onIdleStatus();
}

Creature::~Creature()
{
	for (auto& summon : summons) {
		summon->setAttackedCreature(nullptr);
		summon->removeMaster();
	}

	conditions.clear();
}

PlayerPtr Creature::getPlayer()
{
	return creature_subtype == CreatureSubType::Player
		? static_shared_this<Player>()
		: nullptr;
}

PlayerConstPtr Creature::getPlayer() const
{
	return creature_subtype == CreatureSubType::Player
		? static_shared_this<const Player>()
		: nullptr;
}

MonsterPtr Creature::getMonster()
{
	return creature_subtype == CreatureSubType::Monster
		? static_shared_this<Monster>()
		: nullptr;
}

MonsterConstPtr Creature::getMonster() const
{
	return creature_subtype == CreatureSubType::Monster
		? static_shared_this<const Monster>()
		: nullptr;
}

NpcPtr Creature::getNpc()
{
	return creature_subtype == CreatureSubType::Npc
		? static_shared_this<Npc>()
		: nullptr;
}

NpcConstPtr Creature::getNpc() const
{
	return creature_subtype == CreatureSubType::Npc
		? static_shared_this<const Npc>()
		: nullptr;
}

void Creature::setCurrentTile(const TilePtr& newTile)
{
	tile = newTile;
	if (newTile)
	{
		position = newTile->getPosition();
	}
}

bool Creature::canSee(const Position& myPos, const Position& pos, int32_t viewRangeX, int32_t viewRangeY)
{
	if (myPos.z <= 7) {
		// we are on ground level or above (7 -> 0)
		// view is from 7 -> 0
		if (pos.z > 7) {
			return false;
		}
	} else if (myPos.z >= 8) {
		// we are underground (8 -> 15)
		// we can't see floors above 8
		if (pos.z < 8) {
			return false;
		}

		// view is +/- 2 from the floor we stand on
		if (Position::getDistanceZ(myPos, pos) > 2) {
			return false;
		}
	}

	const int_fast32_t offsetz = myPos.getZ() - pos.getZ();
	return (pos.getX() >= myPos.getX() - viewRangeX + offsetz) && (pos.getX() <= myPos.getX() + viewRangeX + offsetz)
		&& (pos.getY() >= myPos.getY() - viewRangeY + offsetz) && (pos.getY() <= myPos.getY() + viewRangeY + offsetz);
}

bool Creature::canSee(const Position& pos) const
{
	return canSee(getPosition(), pos, Map::maxViewportX, Map::maxViewportY);
}

bool Creature::canSeeCreature(const CreatureConstPtr& creature) const
{
	if (!canSeeGhostMode(creature) && creature->isInGhostMode()) {
		return false;
	}

	if (!canSeeInvisibility() && creature->isInvisible()) {
		return false;
	}

	return true;
}

void Creature::setSkull(Skulls_t newSkull)
{
	Skulls_t oldSkull = skull;
	skull = newSkull;
	g_game.updateCreatureSkull(std::static_pointer_cast<Creature>(shared_from_this()));

	if (oldSkull != newSkull)
	{
		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(getCreature(), newSkull == SKULL_NONE ? Zones::SpawnTrigger::LoseSkull : Zones::SpawnTrigger::GainSkull);
	}
}

int64_t Creature::getTimeSinceLastMove() const
{
	if (lastStep) {
		return OTSYS_TIME() - lastStep;
	}
	return std::numeric_limits<int64_t>::max();
}

int32_t Creature::getWalkDelay(Direction dir) const
{
	if (lastStep == 0) {
		return 0;
	}

	int64_t ct = OTSYS_TIME();
	int64_t stepDuration = getStepDuration(dir);
	return stepDuration - (ct - lastStep);
}

int32_t Creature::getWalkDelay() const
{
	//Used for auto-walking
	if (lastStep == 0) {
		return 0;
	}

	int64_t ct = OTSYS_TIME();
	int64_t stepDuration = getStepDuration() * lastStepCost;
	return stepDuration - (ct - lastStep);
}

void Creature::advanceDefenseCharges(const uint32_t interval) noexcept
{
	blockTicks += interval;
	const uint32_t charge_interval = get_defense_charge_interval();

	if (charge_interval > 0 and blockTicks >= charge_interval)
	{
		const uint32_t charges_gained = blockTicks / charge_interval;
		blockTicks %= charge_interval;

		const uint32_t defense_cap = get_defense_charges_cap();
		defense_charges = std::min<uint32_t>(defense_charges + charges_gained, defense_cap);

		const uint32_t armor_cap = get_armor_charges_cap();
		armor_charges = std::min<uint32_t>(armor_charges + charges_gained, armor_cap);
	}
}

void Creature::onThink(uint32_t interval)
{
	const auto& my_master = getMaster();

	if (const auto& followTarget = getFollowCreature()) 
	{
		walkUpdateTicks += interval;
		if (forceUpdateFollowPath or walkUpdateTicks >= 2000) 
		{
			walkUpdateTicks = 0;
			forceUpdateFollowPath = false;
			isUpdatingPath = true;
		}
		if (followTarget and my_master != followTarget and not canSeeCreature(followTarget)) 
		{
			onCreatureDisappear(followTarget, false);
		}
	}

	if (const auto& attackTarget = getAttackedCreature()) 
	{
		if (attackTarget and my_master != attackTarget and not canSeeCreature(attackTarget)) 
		{
			onCreatureDisappear(attackTarget, false);
		}
	}

	advanceDefenseCharges(interval);

	if (isUpdatingPath) 
	{
		isUpdatingPath = false;
		goToFollowCreature();
	}
}

void Creature::onAttacking(uint32_t interval)
{
    const auto& target = getAttackedCreature();
	if (not target) 
	{
		return;
	}

	onAttacked();
	target->onAttacked();

	const auto& selfMonster = getMonster();
	const bool sightClear = selfMonster
		? selfMonster->hasSightTo(getPosition(), target->getPosition())
		: g_game.isSightClear(getPosition(), target->getPosition(), true);

	if (sightClear)
	{
		doAttacking(interval);
	}
}

void Creature::onIdleStatus()
{
	if (getHealth() > 0) {
		damageMap.clear();
		lastHitCreatureId = 0;
	}
}

void Creature::onWalk()
{
	if (getWalkDelay() <= 0) {
		Direction dir;
		uint32_t flags = FLAG_IGNOREFIELDDAMAGE;
		if (getNextStep(dir, flags)) {
			ReturnValue ret = g_game.internalMoveCreature(getCreature(), dir, flags);
			if (ret != RETURNVALUE_NOERROR) {
				if (auto player = getPlayer()) {
					player->sendCancelMessage(ret);
					player->sendCancelWalk();
				}

				forceUpdateFollowPath = true;
			}
		} else {
			stopEventWalk();

			if (listWalkDir.empty()) {
				onWalkComplete();
			}
		}
	}

	if (cancelNextWalk) {
		listWalkDir.clear();
		onWalkAborted();
		cancelNextWalk = false;
	}

	if (eventWalk != 0) {
		eventWalk = 0;
		addEventWalk(true);
	}
}

void Creature::onWalk(Direction& dir)
{
	if (!hasCondition(CONDITION_DRUNK)) {
		return;
	}

	uint16_t rand = uniform_random(0, 399);
	if (rand / 4 > getDrunkenness()) {
		return;
	}

	dir = static_cast<Direction>(rand % 4);
	g_game.internalCreatureSay(getCreature(), TALKTYPE_MONSTER_SAY, "Hicks!", false);
}

bool Creature::getNextStep(Direction& dir, uint32_t&)
{
	if (listWalkDir.empty()) {
		return false;
	}

	dir = listWalkDir.back();
	listWalkDir.pop_back();
	onWalk(dir);
	return true;
}

void Creature::startAutoWalk()
{
	auto player = getPlayer();
	if (player && player->isMovementBlocked()) {
		player->sendCancelWalk();
		return;
	}

	addEventWalk(listWalkDir.size() == 1);
}

void Creature::startAutoWalk(Direction direction)
{
	auto player = getPlayer();
	if (player && player->isMovementBlocked()) {
		player->sendCancelWalk();
		return;
	}

	listWalkDir.clear();
	listWalkDir.push_back(direction);
	addEventWalk(true);
}

void Creature::startAutoWalk(const std::vector<Direction>& listDir)
{
	auto player = getPlayer();
	if (player && player->isMovementBlocked()) {
		player->sendCancelWalk();
		return;
	}

	listWalkDir = listDir;
	addEventWalk(listWalkDir.size() == 1);
}

void Creature::addEventWalk(bool firstStep)
{
	cancelNextWalk = false;

	if (getStepSpeed() <= 0) {
		return;
	}

	if (eventWalk != 0) {
		return;
	}

	int64_t ticks = getEventStepTicks(firstStep);
	if (ticks <= 0) {
		return;
	}

	// Take first step right away, but still queue the next
	if (ticks == 1) {
		g_game.checkCreatureWalk(getID());
	}

	eventWalk = g_scheduler.addEvent(createSchedulerTask(ticks, [id = getID()]() { g_game.checkCreatureWalk(id); }));
}

void Creature::stopEventWalk()
{
	if (eventWalk != 0) {
		g_scheduler.stopEvent(eventWalk);
		eventWalk = 0;
	}
}

void Creature::onAddTileItem(TilePtr, const Position&)
{
}

void Creature::onCreatureAppear(const CreaturePtr& creature, bool isLogin)
{
	if (creature == shared_from_this())
	{
		if (isLogin)
		{
			setLastPosition(getPosition());
		}
	}
}

void Creature::onRemoveCreature(const CreaturePtr& creature, bool)
{
	onCreatureDisappear(creature, true);
}

void Creature::onCreatureDisappear(const CreatureConstPtr& creature, bool isLogout)
{
	if (getAttackedCreature() == creature) {
		setAttackedCreature(nullptr);
		onAttackedCreatureDisappear(isLogout);
	}

	if (getFollowCreature() == creature) {
		setFollowCreature(nullptr);
		onFollowCreatureDisappear(isLogout);
	}
}

void Creature::onChangeZone(ZoneType_t zone)
{
	if (getAttackedCreature() && zone == ZONE_PROTECTION) {
		onCreatureDisappear(getAttackedCreature(), false);
	}
}

void Creature::onAttackedCreatureChangeZone(ZoneType_t zone)
{
	if (zone == ZONE_PROTECTION) {
		if (auto target = getAttackedCreature()) {
			onCreatureDisappear(target, false);
		}
	}
}

void Creature::onCreatureMove(const CreaturePtr& creature, const TilePtr& newTile, const Position& newPos, const TilePtr& oldTile, const Position& oldPos, bool teleport)
{
	const CreaturePtr& self = getCreature();
	const bool isSelf = (creature == self);

	const int32_t dx = newPos.x - oldPos.x;
	const int32_t dy = newPos.y - oldPos.y;
	const int32_t dz = newPos.z - oldPos.z;

	if (not isSelf)
	{
		// determine direction stepped
		// use that to determine the tiles
		// which just entered into viewport
		// and then send onCreatureAppear to the 
		// creatures on the new tiles
		// Should do this all in the overrides
		// as monsters would not need to notify
		// other monsters of appearing outside of their view range
		// and monsters and npc's don't need to really notify each other
	}

	if (isSelf)
	{
		lastStep = OTSYS_TIME();
		lastStepCost = 1;

		if (not teleport)
		{
			if (dz != 0)
			{
				lastStepCost = 2;
			}
			else if ((dx >= 1 or dx <= -1) and (dy >= 1 or dy <= -1))
			{
				lastStepCost = 3;
			}
		}
		else
		{
			stopEventWalk();
		}

		if (not summons.empty())
		{
			std::vector<CreaturePtr> despawnList;

			for (const auto& summon : summons)
			{
				const Position& pos = summon->getPosition();

				if ((pos.z > newPos.z ? pos.z - newPos.z : newPos.z - pos.z) > 2 or (std::max<int32_t>(pos.x > newPos.x ? pos.x - newPos.x : newPos.x - pos.x, pos.y > newPos.y ? pos.y - newPos.y : newPos.y - pos.y) > 30))
					despawnList.push_back(summon);
			}

			for (const CreaturePtr& despawnCreature : despawnList)
				g_game.removeCreature(despawnCreature, true);
		}

		if (Zones::ZoneManager::GetZoneType(newPos) != Zones::ZoneManager::GetZoneType(oldPos))
			onChangeZone(getZone());

		auto oldSpawnOverlay = Zones::ZoneManager::GetSpawns(oldPos);
		auto newSpawnOverlay = Zones::ZoneManager::GetSpawns(newPos);

		if (oldSpawnOverlay or newSpawnOverlay)
		{
			Zones::ZoneOverlay::TriggerTransition(self, oldSpawnOverlay, newSpawnOverlay);
		}
	}

	if (const auto& target = getFollowCreature())
	{
		if (creature == target or isSelf)
		{
			if (hasFollowPath)
			{
				if (creature == target and listWalkDir.empty())
				{
					const Position& targetPos = target->getPosition();
					const uint64_t now = OTSYS_TIME();
					const bool floorElapsed = (now - lastChaseRepath) >= CHASE_REPATH_FLOOR_MS;

					const bool targetBarelyMoved = lastChaseRepath != 0
						and targetPos.z == lastChaseTargetPos.z
						and Position::getDistanceX(targetPos, lastChaseTargetPos) <= 1
						and Position::getDistanceY(targetPos, lastChaseTargetPos) <= 1;

					if (floorElapsed and not targetBarelyMoved)
					{
						isUpdatingPath = false;
						goToFollowCreature();
					}
					else
					{
						isUpdatingPath = true;
					}
				}
				else
				{
					isUpdatingPath = true;
				}
			}

			if (dz != 0 or not canSee(target->getPosition()))
			{
				onCreatureDisappear(target, false);
			}
		}
	}

	if (const auto& target = getAttackedCreature())
	{
		if (creature == target or isSelf)
		{
			if (dz != 0 or not canSee(target->getPosition()))
			{
				onCreatureDisappear(target, false);
			}
			else
			{
				if (hasExtraSwing())
				{
					g_game.checkCreatureAttack(getID());
				}
				if (Zones::ZoneManager::GetZoneType(newPos) != Zones::ZoneManager::GetZoneType(oldPos))
				{
					onAttackedCreatureChangeZone(target->getZone());
				}
			}
		}
	}
}

CreatureVector Creature::getKillers() const
{
	CreatureVector killers;
	const int64_t timeNow = OTSYS_TIME();
	const uint32_t inFightTicks = g_config.GetNumber(ConfigManager::PZ_LOCKED);
	for (const auto& it : getDamageMap())
	{
		auto attacker = g_game.getCreatureByID(it.first);
		if (attacker && attacker != shared_from_this() && timeNow - it.second.ticks <= inFightTicks) {
			killers.push_back(attacker);
		}
	}
	return killers;
}

size_t Creature::getKillerCount() const
{
	const int64_t timeNow = OTSYS_TIME();
	const uint32_t inFightTicks = g_config.GetNumber(ConfigManager::PZ_LOCKED);
	size_t count = 0;
	for (const auto& it : getDamageMap())
	{
		auto attacker = g_game.getCreatureByID(it.first);
		if (attacker && attacker != shared_from_this() && timeNow - it.second.ticks <= inFightTicks) {
			++count;
		}
	}
	return count;
}

void Creature::onDeath()
{
	bool lastHitUnjustified = false;
	bool mostDamageUnjustified = false;
	CreaturePtr lastHitCreature = g_game.getCreatureByID(getLastHitCreatureId());
	CreaturePtr lastHitCreatureMaster;
	if (lastHitCreature) {
		lastHitUnjustified = lastHitCreature->onKilledCreature(getCreature());
		lastHitCreatureMaster = lastHitCreature->getMaster();
	} else {
		lastHitCreatureMaster = nullptr;
	}

	CreaturePtr mostDamageCreature = nullptr;

	const int64_t timeNow = OTSYS_TIME();
	const uint32_t inFightTicks = g_config.GetNumber(ConfigManager::PZ_LOCKED);
	int32_t mostDamage = 0;
	std::map<CreaturePtr, uint64_t> experienceMap;
	const auto& victimPlayer = getPlayer();
	std::vector<PlayerPtr> attackingPlayers;
	for (const auto& it : getDamageMap())
	{
		if (auto attacker = g_game.getCreatureByID(it.first)) {
			CountBlock_t cb = it.second;
			if ((cb.total > mostDamage && (timeNow - cb.ticks <= inFightTicks))) {
				mostDamage = cb.total;
				mostDamageCreature = attacker;
			}

			if (attacker != shared_from_this()) {
				uint64_t gainExp = getGainedExperience(attacker);
				if (const auto& attackerPlayer = attacker->getPlayer())
				{
					if (victimPlayer)
						attackingPlayers.push_back(attackerPlayer);

					if (const auto& party = attackerPlayer->getParty())
					{
						if (party->getLeader() and party->isSharedExperienceActive() and party->isSharedExperienceEnabled())
						{
							attacker = party->getLeader();
						}
					}
				}
				else if (const auto master = attacker->getMaster(); victimPlayer and master)
				{
					if (const auto& masterPlayer = master->getPlayer())
						attackingPlayers.push_back(masterPlayer);
				}

				auto tmpIt = experienceMap.find(attacker);
				if (tmpIt == experienceMap.end()) {
					experienceMap[attacker] = gainExp;
				} else {
					tmpIt->second += gainExp;
				}
			}
		}
	}

	for (const auto& it : experienceMap) {
		it.first->onGainExperience(it.second, getCreature());
	}

	if (mostDamageCreature) {
		if (mostDamageCreature != lastHitCreature && mostDamageCreature != lastHitCreatureMaster) {
			auto mostDamageCreatureMaster = mostDamageCreature->getMaster();
			if (lastHitCreature != mostDamageCreatureMaster && (lastHitCreatureMaster == nullptr || mostDamageCreatureMaster != lastHitCreatureMaster)) {
				mostDamageUnjustified = mostDamageCreature->onKilledCreature(getCreature(), false);
			}
		}
	}

	// Both kill callbacks need the attack history to classify the death.
	for (const auto& attacker : attackingPlayers)
		attacker->removeAttacked(victimPlayer);

	bool droppedCorpse = dropCorpse(lastHitCreature, mostDamageCreature, lastHitUnjustified, mostDamageUnjustified);

	auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition());
	if (spawnOverlay)
		spawnOverlay->Trigger(getCreature(), Zones::SpawnTrigger::Death);

	if (const auto monster = getMonster())
		Zones::ZoneManager::TriggerZoneById(monster->getSpawn(), getCreature(), Zones::SpawnTrigger::Death, spawnOverlay);

	death(lastHitCreature);

	if (getMaster()) {
		setMaster(nullptr);
	}

	if (droppedCorpse) {
		g_game.removeCreature(getCreature(), false);
	}
}

bool Creature::dropCorpse(const CreaturePtr& lastHitCreature, const CreaturePtr& mostDamageCreature, bool lastHitUnjustified, bool mostDamageUnjustified)
{
	if (!lootDrop && getMonster()) {
		if (getMaster()) {
			//scripting event - onDeath
			const CreatureEventList& deathEvents = getCreatureEvents(CREATURE_EVENT_DEATH);
			for (CreatureEvent* deathEvent : deathEvents) {
				deathEvent->executeOnDeath(getCreature(), nullptr, lastHitCreature, mostDamageCreature, lastHitUnjustified, mostDamageUnjustified);
			}
		}

		g_game.addMagicEffect(getPosition(), CONST_ME_POFF);
	} else {
		ItemPtr splash;
		switch (getRace()) {
			case RACE_VENOM:
				splash = Item::CreateItem(ITEM_FULLSPLASH, FLUID_SLIME);
				break;

			case RACE_BLOOD:
				splash = Item::CreateItem(ITEM_FULLSPLASH, FLUID_BLOOD);
				break;

			default:
				splash = nullptr;
				break;
		}

		TilePtr tile = getTile();
		if (splash) {
			g_game.internalAddItem({ .tile = tile }, splash, INDEX_ANYWHERE, FLAG_NOLIMIT);
			g_game.startDecay(splash);
		}

		ItemPtr corpse;
		switch (creature_subtype)
		{
			case CreatureSubType::Player:
				corpse = static_shared_this<Player>()->getCorpse(lastHitCreature, mostDamageCreature);
				break;
			case CreatureSubType::Monster:
				corpse = static_shared_this<Monster>()->getCorpse(lastHitCreature, mostDamageCreature);
				break;
			default:
				corpse = getCorpse(lastHitCreature, mostDamageCreature);
				break;
		}
		if (corpse) {
			g_game.internalAddItem({ .tile = tile }, corpse, INDEX_ANYWHERE, FLAG_NOLIMIT);
			g_game.startDecay(corpse);
		}

		//scripting event - onDeath
		for (CreatureEvent* deathEvent : getCreatureEvents(CREATURE_EVENT_DEATH)) {
			deathEvent->executeOnDeath(getCreature(), corpse, lastHitCreature, mostDamageCreature, lastHitUnjustified, mostDamageUnjustified);
		}

		if (corpse and creature_subtype == CreatureSubType::Monster)
		{
			static_shared_this<Monster>()->dropLoot(corpse->getContainer(), lastHitCreature);
		}
	}

	return true;
}

bool Creature::hasBeenAttacked(uint32_t attackerId)
{
	const auto& dmgMap = getDamageMap();
	auto it = dmgMap.find(attackerId);
	if (it == dmgMap.end())
	{
		return false;
	}
	return (OTSYS_TIME() - it->second.ticks) <= g_config.GetNumber(ConfigManager::PZ_LOCKED);
}

ItemPtr Creature::getCorpse(const CreaturePtr&, const CreaturePtr&)
{
	return Item::CreateItem(getLookCorpse());
}

void Creature::changeHealth(int32_t healthChange, bool sendHealthChange/* = true*/, std::optional<std::span<const CreaturePtr>> spectators/* = std::nullopt*/)
{
	int32_t oldHealth = health;

	if (healthChange > 0)
	{
		health += std::min<int32_t>(healthChange, getMaxHealth() - health);
	}
	else
	{
		health = std::max<int32_t>(0, health + healthChange);
	}

	if (health <= 0 and Zones::ZoneManager::HasWorldFlag(getPosition(), Zones::ZoneFlag::NoDeath))
		health = 1;

	if (sendHealthChange and oldHealth != health)
	{
		CreatureConstPtr c_creature = this->getCreature();

		if (spectators)
			g_game.addCreatureHealth(c_creature, *spectators);
		else
			g_game.addCreatureHealth(c_creature);
	}

	if (oldHealth != health)
	{
		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(getCreature(), Zones::SpawnTrigger::HealthChange);
	}

	if (health <= 0)
		g_game.executeDeath(id);
}

void Creature::gainHealth(const CreaturePtr& healer, int32_t healthGain, std::optional<std::span<const CreaturePtr>> spectators/* = std::nullopt*/)
{
	changeHealth(healthGain, true, spectators);

	if (healer)
	{
		healer->onTargetCreatureGainHealth(std::static_pointer_cast<Creature>(shared_from_this()), healthGain);
	}
}

void Creature::drainHealth(const CreaturePtr& attacker, int32_t damage)
{
	if (attacker) 
		attacker->onAttackedCreatureDrainHealth(std::static_pointer_cast<Creature>(shared_from_this()), damage);
	else
		lastHitCreatureId = 0;

	changeHealth(-damage, false);
}

BlockType_t Creature::blockHit(const CreaturePtr& attacker, CombatType_t combatType, int32_t& damage,
                               bool checkDefense /* = false */, bool checkArmor /* = false */, bool /* field = false */, bool /* ignoreResistances = false */)
{
	BlockType_t blockType = BLOCK_NONE;

	if (isImmune(combatType)) {
		damage = 0;
		blockType = BLOCK_IMMUNITY;
	} else if (checkDefense || checkArmor) {
		const auto defense_base = static_cast<float>(g_config.GetNumber(ConfigManager::DEFAULT_DEFENSE_CHARGE_COST));
		const auto armor_base   = static_cast<float>(g_config.GetNumber(ConfigManager::DEFAULT_ARMOR_CHARGE_COST));
		const uint32_t defense_cost = static_cast<uint32_t>(std::round(defense_base * get_defense_charge_cost_multiplier()));
		const uint32_t armor_cost   = static_cast<uint32_t>(std::round(armor_base   * get_armor_charge_cost_multiplier()));
		bool hasDefense = false;

		if (checkDefense && canUseDefense && (defense_cost == 0 || defense_charges >= defense_cost)) {
			if (defense_cost > 0)
				defense_charges -= defense_cost;
			hasDefense = true;
			int32_t defense = getDefense();
			damage -= uniform_random(defense / 2, defense);
			if (damage <= 0) {
				damage = 0;
				blockType = BLOCK_DEFENSE;
				checkArmor = false;
			}
		}

		if (checkArmor && (armor_cost == 0 || armor_charges >= armor_cost)) {
			if (armor_cost > 0)
				armor_charges -= armor_cost;
			int32_t armor = getArmor();
			if (armor > 3) {
				damage -= uniform_random(armor / 2, armor - (armor % 2 + 1));
			} else if (armor > 0) {
				--damage;
			}

			if (damage <= 0) {
				damage = 0;
				blockType = BLOCK_ARMOR;
			}
		}

		if (hasDefense && blockType != BLOCK_NONE) {
			onBlockHit();
		}
	}
	
	if (damage <= 0) {
		damage = 0;
		blockType = BLOCK_ARMOR;
	}

	if (attacker and combatType != COMBAT_HEALING) {
		attacker->onAttackedCreature(getCreature());
		attacker->onAttackedCreatureBlockHit(blockType);
		if (attacker->getMaster() and attacker->getMaster()->getPlayer()) {
			auto masterPlayer = attacker->getMaster()->getPlayer();
			masterPlayer->onAttackedCreature(getCreature());
		}
	}

	onAttacked();
	return blockType;
}

bool Creature::setAttackedCreature(const CreaturePtr& creature)
{
	if (creature)
	{
		const Position& creaturePos = creature->getPosition();

		if (creaturePos.z != getPosition().z or not canSee(creaturePos))
		{
			attackedCreature.reset();
			return false;
		}

		attackedCreature = creature;
		onAttackedCreature(creature);
		if (const auto& currentTarget = getAttackedCreature())
		{
			currentTarget->onAttacked();
		}

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(getCreature(), Zones::SpawnTrigger::EnterBattle);
	} 
	else 
	{
		bool wasInBattle = static_cast<bool>(attackedCreature.lock());
		attackedCreature.reset();

		if (wasInBattle)
		{
			if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
				spawnOverlay->Trigger(getCreature(), Zones::SpawnTrigger::LeaveBattle);
		}
	}

	for (auto& summon : summons)
		summon->setAttackedCreature(creature);

	return true;
}

void Creature::getPathSearchParams(const CreatureConstPtr&, FindPathParams& fpp) const
{
	fpp.fullPathSearch = !hasFollowPath;
	fpp.clearSight = true;
	fpp.maxSearchDist = 12;
	fpp.minTargetDist = 1;
	fpp.maxTargetDist = 1;
}

void Creature::goToFollowCreature()
{
	if (getMonster())
		return;

	if (auto target = getFollowCreature()) {
		lastChaseRepath = OTSYS_TIME();
		lastChaseTargetPos = target->getPosition();

		FindPathParams fpp;
		getPathSearchParams(target, fpp);

		auto monster = getMonster();
		auto& targetPos = target->getPosition();
		if (monster && !monster->getMaster() && (monster->isFleeing() || fpp.maxTargetDist > 1)) {
			Direction dir = DIRECTION_NONE;

			if (monster->isFleeing()) {
				monster->fleeFromTarget(targetPos, dir);
			} else { // maxTargetDist > 1
				if (not monster->followTargetFromDistance(targetPos, dir)) {
					// if we can't get anything then let the A* calculate
					listWalkDir.clear();
					if (getPathTo(targetPos, listWalkDir, fpp)) {
						hasFollowPath = true;
						startAutoWalk();
					} else {
						hasFollowPath = false;
					}
					return;
				}
			}

			if (dir != DIRECTION_NONE) {
				listWalkDir.clear();
				listWalkDir.push_back(dir);

				hasFollowPath = true;
				startAutoWalk();
			}
		} else {
			listWalkDir.clear();
			if (getPathTo(targetPos, listWalkDir, fpp)) {
				hasFollowPath = true;
				startAutoWalk();
			} else {
				hasFollowPath = false;
			}
		}
	}

	onFollowCreatureComplete(getFollowCreature());
}

bool Creature::setFollowCreature(const CreaturePtr& creature)
{
	if (creature) {
		if (getFollowCreature() == creature) {
			return true;
		}

		const Position& creaturePos = creature->getPosition();
		if (creaturePos.z != getPosition().z || !canSee(creaturePos)) {
			followCreature.reset();
			return false;
		}

		if (!listWalkDir.empty()) {
			listWalkDir.clear();
			onWalkAborted();
		}

		hasFollowPath = false;
		forceUpdateFollowPath = false;
		followCreature = creature;
		if (const auto monster = getMonster())
		{
			isUpdatingPath = false;
			monster->setFollowIntent(creature->getID());
		}
		else
		{
			isUpdatingPath = true;
		}
	} else {
		isUpdatingPath = false;
		followCreature.reset();
		if (const auto monster = getMonster())
			monster->setFollowIntent(0);
	}

	onFollowCreature(creature);
	return true;
}

double Creature::getDamageRatio(const CreaturePtr& attacker) const
{
	uint32_t totalDamage = 0;
	uint32_t attackerDamage = 0;

	for (const auto& it : getDamageMap())
	{
		const CountBlock_t& cb = it.second;
		totalDamage += cb.total;
		if (it.first == attacker->getID()) {
			attackerDamage += cb.total;
		}
	}

	if (totalDamage == 0) {
		return 0;
	}

	return (static_cast<double>(attackerDamage) / totalDamage);
}

uint64_t Creature::getGainedExperience(const CreaturePtr& attacker) const
{
	return std::floor(getDamageRatio(attacker) * getLostExperience());
}

void Creature::addDamagePoints(const CreaturePtr& attacker, int32_t damagePoints)
{
	if (damagePoints <= 0) {
		return;
	}

	uint32_t attackerId = attacker->id;

	auto& cb = damageMap[attackerId];
	cb.ticks = OTSYS_TIME();
	cb.total += damagePoints;

	lastHitCreatureId = attackerId;
}

void Creature::onAddCondition(ConditionType_t type)
{
	if (type == CONDITION_PARALYZE && hasCondition(CONDITION_HASTE)) {
		removeCondition(CONDITION_HASTE);
	} else if (type == CONDITION_HASTE && hasCondition(CONDITION_PARALYZE)) {
		removeCondition(CONDITION_PARALYZE);
	}
}

void Creature::onAddCombatCondition(ConditionType_t)
{
	//
}

void Creature::onEndCondition(ConditionType_t)
{
	//
}

void Creature::onTickCondition(ConditionType_t type, bool& bRemove)
{
	const auto currentTile = getTile();
	if (not currentTile)
	{
		return;
	}

	const auto field = currentTile->getFieldItem();
	if (!field) {
		return;
	}

	switch (type) {
		case CONDITION_FIRE:
			bRemove = (field->getCombatType() != COMBAT_FIREDAMAGE);
			break;
		case CONDITION_ENERGY:
			bRemove = (field->getCombatType() != COMBAT_ENERGYDAMAGE);
			break;
		case CONDITION_POISON:
			bRemove = (field->getCombatType() != COMBAT_EARTHDAMAGE);
			break;
		case CONDITION_FREEZING:
			bRemove = (field->getCombatType() != COMBAT_ICEDAMAGE);
			break;
		case CONDITION_DAZZLED:
			bRemove = (field->getCombatType() != COMBAT_HOLYDAMAGE);
			break;
		case CONDITION_CURSED:
			bRemove = (field->getCombatType() != COMBAT_DEATHDAMAGE);
			break;
		case CONDITION_DROWN:
			bRemove = (field->getCombatType() != COMBAT_DROWNDAMAGE);
			break;
		case CONDITION_BLEEDING:
			bRemove = (field->getCombatType() != COMBAT_PHYSICALDAMAGE);
			break;
		default:
			break;
	}
}

// like what the hell is the point in this? Was this being set up to create events later???
// either, do exactly that, or remove this unnecessary layer...
void Creature::onCombatRemoveCondition(Condition* condition)
{
	removeCondition(condition);
}

void Creature::onAttacked()
{
	//
}

void Creature::onAttackedCreatureDrainHealth(const CreaturePtr& target, int32_t points)
{
	target->addDamagePoints(std::static_pointer_cast<Creature>(shared_from_this()), points);
}

bool Creature::onKilledCreature(const CreaturePtr& target, bool lastHit)
{
	const auto master = getMaster();
	const bool unjustified = master and master->onKilledCreature(target, lastHit);

	if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
		spawnOverlay->Trigger(getCreature(), Zones::SpawnTrigger::Kill);

	const CreatureEventList& killEvents = getCreatureEvents(CREATURE_EVENT_KILL);

	for (CreatureEvent* killEvent : killEvents)
		killEvent->executeOnKill(std::static_pointer_cast<Creature>(shared_from_this()), target);

	return unjustified;
}

void Creature::onGainExperience(uint64_t gainExp, const CreaturePtr& target)
{
	if (gainExp == 0 || !getMaster()) {
		return;
	}

	gainExp /= 2;
	getMaster()->onGainExperience(gainExp, target);

	SpectatorVec spectators;
	g_game.map.getSpectators(spectators, position, false, true);
	if (spectators.empty()) {
		return;
	}

	TextMessage message(MESSAGE_EXPERIENCE_OTHERS, ucfirst(getNameDescription()) + " gained " + std::to_string(gainExp) + (gainExp != 1 ? " experience points." : " experience point."));
	message.position = position;
	message.primary.color = TEXTCOLOR_WHITE_EXP;
	message.primary.value = gainExp;

	for (const auto& spectator : spectators.players())
	{
		std::static_pointer_cast<Player>(spectator)->sendTextMessage(message);
	}
}

bool Creature::setMaster(const CreaturePtr& newMaster)
{
	if (not newMaster and not getMaster())
		return false;

	if (newMaster)
	{
		if (Zones::ZoneManager::HasWorldFlag(getPosition(), Zones::ZoneFlag::NoSummons))
			return false;

		newMaster->summons.insert(std::static_pointer_cast<Creature>(shared_from_this()));

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(getCreature(), Zones::SpawnTrigger::Summon);
	}

	CreaturePtr oldMaster = getMaster();
	master = newMaster;

	if (oldMaster)
	{
		oldMaster->summons.erase(this->getCreature());

		if (const auto oldMasterMonster = oldMaster->getMonster())
			oldMasterMonster->setFlag(Monster::Flag::HasSummon, not oldMaster->summons.empty());
	}

	if (newMaster)
	{
		if (const auto newMasterMonster = newMaster->getMonster())
			newMasterMonster->setFlag(Monster::Flag::HasSummon, not newMaster->summons.empty());
	}

	BlackTek::MonsterAi::g_registry.NotifySpectators(getPosition(), BlackTek::MonsterAi::Trigger::Allegiance, getID());

	if (const auto selfMonster = getMonster())
	{
		selfMonster->setFlag(Monster::Flag::Summoned, newMaster != nullptr);
		BlackTek::MonsterAi::g_registry.Notify(getID(), BlackTek::MonsterAi::Trigger::Allegiance, newMaster ? newMaster->getID() : 0);
	}

	return true;
}

bool Creature::addCondition(ConditionHandle condition, bool force/* = false*/)
{
	if (!condition)
		return false;

	if (!force && condition->getType() == CONDITION_HASTE && hasCondition(CONDITION_PARALYZE)) {
		int64_t walkDelay = getWalkDelay();
		if (walkDelay > 0) {
			auto delayed = condition->clone();
			g_scheduler.addEvent(createSchedulerTask(walkDelay, [id = getID(), cond = std::move(delayed)]() mutable {
				if (auto creature = g_game.getCreatureByID(id))
					creature->addCondition(std::move(cond));
			}));
			return false;
		}
	}

	const auto self = std::static_pointer_cast<Creature>(shared_from_this());

	if (Condition* prevCond = getCondition(condition->getType(), condition->getId(), condition->getSubId()))
	{
		prevCond->addCondition(self, condition.Get());
		return true;
	}

	const auto condType = condition->getType();
	if (condition->startCondition(self))
	{
		conditions.push_back(std::move(condition));
		onAddCondition(condType);

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(self, Zones::SpawnTrigger::GainCondition);

		return true;
	}

	return false;
}

bool Creature::addCombatCondition(ConditionHandle condition)
{
	const ConditionType_t type = condition ? condition->getType() : CONDITION_NONE;

	if (!addCondition(std::move(condition)))
		return false;

	onAddCombatCondition(type);
	return true;
}

namespace BlackTek
{
	void EmitConditionEnd(const CreaturePtr& target, ConditionType_t type, Metrics::ConditionRecordType recordType) noexcept
	{
		if constexpr (not Metrics::ENABLED or not Metrics::CAPTURE_CONDITIONS)
			return;

		const auto conditionType = static_cast<uint32_t>(type);
		const auto source = Metrics::LookupConditionSource(target->getID(), conditionType);
		if (not source)
			return;

		Metrics::ConditionRecord record{};
		record.timestamp_ms = static_cast<uint64_t>(OTSYS_TIME());
		record.instance_guid = source->instance_guid;
		record.applier_id = source->applier_id;
		record.target_id = target->getID();
		record.source_combat_id = source->source_combat_id;
		record.record_type = std::to_underlying(recordType);
		record.condition_type = conditionType;
		record.combat_type = source->combat_type;
		record.situation = source->situation;
		record.applier_vocation = source->applier_vocation;
		record.target_vocation = source->target_vocation;
		record.running_total = source->running_total;
		Metrics::RecordCondition(record);

		Metrics::ClearConditionSource(target->getID(), conditionType);
	}
}

void Creature::removeCondition(ConditionType_t type, bool force/* = false*/)
{
	const auto self = std::static_pointer_cast<Creature>(shared_from_this());

	// Snapshot the matching handles before firing any end-condition callbacks below:
	// those callbacks can reach back in and remove the next condition in the live
	// list, which would dangle a cached list iterator (matches executeConditions).
	std::vector<ConditionHandle> matching;
	for (const auto& handle : conditions)
		if (handle->getType() == type)
			matching.push_back(handle);

	for (const ConditionHandle& handle : matching)
	{
		if (handle->isRemoved())
			continue;

		if (!force && type == CONDITION_PARALYZE) {
			int64_t walkDelay = getWalkDelay();
			if (walkDelay > 0) {
				g_scheduler.addEvent(createSchedulerTask(walkDelay, [=, id = getID()]() { g_game.forceRemoveCondition(id, type); }));
				return;
			}
		}

		Condition* condition = handle.Get();
		auto it = std::ranges::find_if(conditions, [condition](const ConditionHandle& h) { return h.Get() == condition; });

		if (it == conditions.end())
			continue;

		ConditionHandle cond = std::move(*it);
		cond->markRemoved();
		conditions.erase(it);
		cond->endCondition(self);
		onEndCondition(type);

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(self, Zones::SpawnTrigger::LoseCondition);

		BlackTek::EmitConditionEnd(self, type, BlackTek::Metrics::ConditionRecordType::Cancelled);
	}
}

void Creature::removeCondition(ConditionType_t type, ConditionId_t conditionId, bool force/* = false*/)
{
	const auto self = std::static_pointer_cast<Creature>(shared_from_this());

	// See removeCondition(ConditionType_t, bool) above for why this snapshots first.
	std::vector<ConditionHandle> matching;
	for (const auto& handle : conditions)
		if (handle->getType() == type and handle->getId() == conditionId)
			matching.push_back(handle);

	for (const ConditionHandle& handle : matching)
	{
		if (handle->isRemoved())
			continue;

		if (!force && type == CONDITION_PARALYZE) {
			int64_t walkDelay = getWalkDelay();
			if (walkDelay > 0) {
				g_scheduler.addEvent(createSchedulerTask(walkDelay, [=, id = getID()]() { g_game.forceRemoveCondition(id, type); }));
				return;
			}
		}

		Condition* condition = handle.Get();
		auto it = std::ranges::find_if(conditions, [condition](const ConditionHandle& h) { return h.Get() == condition; });

		if (it == conditions.end())
			continue;

		ConditionHandle cond = std::move(*it);
		cond->markRemoved();
		conditions.erase(it);
		cond->endCondition(self);
		onEndCondition(type);

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(self, Zones::SpawnTrigger::LoseCondition);

		BlackTek::EmitConditionEnd(self, type, BlackTek::Metrics::ConditionRecordType::Cancelled);
	}
}

// this is really just Creature::removeConditionsByType(type)... change later
void Creature::removeCombatCondition(ConditionType_t type)
{
	std::vector<Condition*> removeConditions;
	for (const auto& cond : conditions) {
		if (cond->getType() == type)
			removeConditions.push_back(cond.Get());
	}

	for (Condition* condition : removeConditions) {
		onCombatRemoveCondition(condition);
	}
}

void Creature::removeCondition(const Condition* condition, bool force/* = false*/)
{
	auto it = std::ranges::find_if(conditions, [condition](const ConditionHandle& h) { return h.Get() == condition; });
	if (it == conditions.end())
		return;

	if (!force && condition->getType() == CONDITION_PARALYZE) {
		int64_t walkDelay = getWalkDelay();
		if (walkDelay > 0) {
			g_scheduler.addEvent(createSchedulerTask(walkDelay, [id = getID(), type = condition->getType()]() { g_game.forceRemoveCondition(id, type); }));
			return;
		}
	}

	const auto self = std::static_pointer_cast<Creature>(shared_from_this());
	const auto condType = condition->getType();
	ConditionHandle cond = std::move(*it);
	cond->markRemoved();
	conditions.erase(it);
	cond->endCondition(self);
	onEndCondition(condType);

	if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
		spawnOverlay->Trigger(self, Zones::SpawnTrigger::LoseCondition);

	BlackTek::EmitConditionEnd(self, condType, BlackTek::Metrics::ConditionRecordType::Cancelled);
}

Condition* Creature::getCondition(ConditionType_t type) const
{
	for (const auto& cond : conditions) {
		if (cond->getType() == type)
			return cond.Get();
	}
	return nullptr;
}

Condition* Creature::getCondition(ConditionType_t type, ConditionId_t conditionId, uint32_t subId/* = 0*/) const
{
	for (const auto& cond : conditions) {
		if (cond->getType() == type && cond->getId() == conditionId && cond->getSubId() == subId)
			return cond.Get();
	}
	return nullptr;
}

void Creature::executeConditions(uint32_t interval)
{
	const auto self = std::static_pointer_cast<Creature>(shared_from_this());

	std::vector<ConditionHandle> snapshot;
	snapshot.reserve(conditions.size());
	for (const auto& handle : conditions)
		snapshot.push_back(handle);

	for (const ConditionHandle& handle : snapshot)
	{
		if (handle->isRemoved())
			continue;

		Condition* condition = handle.Get();
		const bool stillActive = condition->executeCondition(self, interval);

		if (stillActive or condition->isRemoved())
			continue;

		auto it = std::ranges::find_if(conditions, [condition](const ConditionHandle& h) { return h.Get() == condition; });

		if (it == conditions.end())
			continue;

		const auto condType = condition->getType();
		ConditionHandle cond = std::move(*it);
		cond->markRemoved();
		conditions.erase(it);
		cond->endCondition(self);
		onEndCondition(condType);
		BlackTek::EmitConditionEnd(self, condType, BlackTek::Metrics::ConditionRecordType::Expiry);
	}
}

bool Creature::hasCondition(ConditionType_t type, uint32_t subId/* = 0*/) const
{
	if (isSuppress(type))
		return false;

	int64_t timeNow = OTSYS_TIME();
	for (const auto& cond : conditions) {
		if (cond->getType() != type || cond->getSubId() != subId)
			continue;
		if (cond->getEndTime() >= timeNow || cond->getTicks() == -1)
			return true;
	}
	return false;
}

bool Creature::isImmune(CombatType_t type) const
{
	return hasBitSet(static_cast<uint32_t>(type), getDamageImmunities());
}

bool Creature::isImmune(ConditionType_t type) const
{
	return hasBitSet(static_cast<uint32_t>(type), getConditionImmunities());
}

bool Creature::isSuppress(ConditionType_t type) const
{
	return hasBitSet(static_cast<uint32_t>(type), getConditionSuppressions());
}

int64_t Creature::getStepDuration(Direction dir) const
{
	int64_t stepDuration = getStepDuration();
	if ((dir & DIRECTION_DIAGONAL_MASK) != 0) {
		stepDuration *= 3;
	}
	return stepDuration;
}

int64_t Creature::getStepDuration() const
{
	if (isRemoved()) {
		return 0;
	}

	uint32_t calculatedStepSpeed;
	uint32_t groundSpeed = 0;

	int32_t stepSpeed = getStepSpeed();
	if (stepSpeed > -Creature::speedB) {
		calculatedStepSpeed = floor((Creature::speedA * log((stepSpeed / 2) + Creature::speedB) + Creature::speedC) + 0.5);
		if (calculatedStepSpeed == 0) {
			calculatedStepSpeed = 1;
		}
	} else {
		calculatedStepSpeed = 1;
	}

	if (const auto currentTile = getTile())
	{
		if (auto ground = currentTile->getGround())
		{
			groundSpeed = Item::items[ground->getID()].speed;
			if (groundSpeed == 0) {
				groundSpeed = 150;
			}
		}
		else
		{
			groundSpeed = 150;
		}
	}
	else
	{
		groundSpeed = 150;
	}

	double duration = std::floor(1000 * groundSpeed / calculatedStepSpeed);
	int64_t stepDuration = std::ceil(duration / 50) * 50;

	const MonsterConstPtr monster = getMonster();
	if (monster && monster->isTargetNearby() && !monster->isFleeing() && !monster->getMaster()) {
		stepDuration *= 2;
	}

	return stepDuration;
}

int64_t Creature::getEventStepTicks(bool onlyDelay) const
{
	int64_t ret = getWalkDelay();
	if (ret <= 0) {
		int64_t stepDuration = getStepDuration();
		if (onlyDelay && stepDuration > 0) {
			ret = 1;
		} else {
			ret = stepDuration * lastStepCost;
		}
	}
	return ret;
}

LightInfo Creature::getCreatureLight() const
{
	return internalLight;
}

void Creature::setCreatureLight(LightInfo lightInfo) {
	internalLight = std::move(lightInfo);
}

void Creature::setNormalCreatureLight()
{
	internalLight = {};
}

// This one is for trying to add new skills on the fly with set levels
// for example, creating npc's or monsters with randomized levels
// negatives are not allowed for this purpose
bool Creature::giveCustomSkill(std::string_view name, uint16_t level)
{
	auto new_skill = std::make_shared<CustomSkill>(FormulaType::EXPONENTIAL);
	new_skill->addLevels(level);
	return c_skills.try_emplace(name, new_skill).second;
}

bool Creature::giveCustomSkill(std::string_view name, std::shared_ptr<CustomSkill> new_skill)
{
	return c_skills.try_emplace(name, new_skill).second;
}

bool Creature::removeCustomSkill(std::string_view name)
{
	return c_skills.erase(name) > 0;
}

std::shared_ptr<CustomSkill> Creature::getCustomSkill(std::string_view name)
{
	auto it = c_skills.find(name);
	if (it != c_skills.end()) {
		return it->second;
	}
	return nullptr;
}

bool Creature::giveCustomStat(uint32_t id, uint32_t max_points, uint32_t current_points)
{
	if (not c_stats.get())
		c_stats = std::make_unique<StatRegistry>();

	auto stat = std::make_shared<StandardStat>(id, current_points, max_points);
	return c_stats.get()->try_emplace(id, stat).second;
}

bool Creature::giveCustomStat(uint32_t id, StandardStatPtr stat)
{
	if (not c_stats.get())
		c_stats = std::make_unique<StatRegistry>();

	return c_stats.get()->try_emplace(id, stat).second;
}

bool Creature::removeCustomStat(uint32_t id)
{
	if (auto stats = c_stats.get())
	{
		return stats->erase(id) > 0;
	}
	return false;
}


bool Creature::registerCreatureEvent(const std::string& name)
{
	CreatureEvent* event = g_creatureEvents->getEventByName(name);
	if (!event) {
		return false;
	}

	CreatureEventType_t type = event->getEventType();
	if (hasEventRegistered(type)) {
		for (CreatureEvent* creatureEvent : eventsList) {
			if (creatureEvent == event) {
				return false;
			}
		}
	} else {
		scriptEventsBitField |= static_cast<uint32_t>(1) << type;
	}

	eventsList.push_back(event);
	return true;
}

bool Creature::unregisterCreatureEvent(const std::string& name)
{
	CreatureEvent* event = g_creatureEvents->getEventByName(name);
	if (!event) {
		return false;
	}

	CreatureEventType_t type = event->getEventType();
	if (!hasEventRegistered(type)) {
		return false;
	}

	bool resetTypeBit = true;

	auto it = eventsList.begin(), end = eventsList.end();
	while (it != end) {
		CreatureEvent* curEvent = *it;
		if (curEvent == event) {
			it = eventsList.erase(it);
			continue;
		}

		if (curEvent->getEventType() == type) {
			resetTypeBit = false;
		}
		++it;
	}

	if (resetTypeBit) {
		scriptEventsBitField &= ~(static_cast<uint32_t>(1) << type);
	}
	return true;
}

void Creature::purgeCreatureEvent(CreatureEvent* event)
{
    if (not event)
    {
        return;
    }

    CreatureEventType_t type = event->getEventType();
    if (not hasEventRegistered(type))
    {
        return;
    }

    bool resetTypeBit = true;

    auto it = eventsList.begin(), end = eventsList.end();
    while (it != end)
    {
        CreatureEvent* curEvent = *it;
        if (curEvent == event)
        {
            it = eventsList.erase(it);
            continue;
        }

        if (curEvent->getEventType() == type)
        {
            resetTypeBit = false;
        }
        ++it;
    }

    if (resetTypeBit)
    {
        scriptEventsBitField &= ~(static_cast<uint32_t>(1) << type);
    }
}

CreatureEventList Creature::getCreatureEvents(CreatureEventType_t type) const
{
	CreatureEventList tmpEventList;

	if (!hasEventRegistered(type)) {
		return tmpEventList;
	}

	for (CreatureEvent* creatureEvent : eventsList) {
		if (!creatureEvent->isLoaded()) {
			continue;
		}

		if (creatureEvent->getEventType() == type) {
			tmpEventList.push_back(creatureEvent);
		}
	}

	return tmpEventList;
}

bool FrozenPathingConditionCall::isInRange(const Position& startPos, const Position& testPos,
        const FindPathParams& fpp) const
{
	if (fpp.fullPathSearch) {
		if (testPos.x > targetPos.x + fpp.maxTargetDist) {
			return false;
		}

		if (testPos.x < targetPos.x - fpp.maxTargetDist) {
			return false;
		}

		if (testPos.y > targetPos.y + fpp.maxTargetDist) {
			return false;
		}

		if (testPos.y < targetPos.y - fpp.maxTargetDist) {
			return false;
		}
	} else {
		int_fast32_t dx = Position::getOffsetX(startPos, targetPos);

		int32_t dxMax = (dx >= 0 ? fpp.maxTargetDist : 0);
		if (testPos.x > targetPos.x + dxMax) {
			return false;
		}

		int32_t dxMin = (dx <= 0 ? fpp.maxTargetDist : 0);
		if (testPos.x < targetPos.x - dxMin) {
			return false;
		}

		int_fast32_t dy = Position::getOffsetY(startPos, targetPos);

		int32_t dyMax = (dy >= 0 ? fpp.maxTargetDist : 0);
		if (testPos.y > targetPos.y + dyMax) {
			return false;
		}

		int32_t dyMin = (dy <= 0 ? fpp.maxTargetDist : 0);
		if (testPos.y < targetPos.y - dyMin) {
			return false;
		}
	}
	return true;
}

bool FrozenPathingConditionCall::operator()(const Position& startPos, const Position& testPos,
        const FindPathParams& fpp, int32_t& bestMatchDist) const
{
	if (!isInRange(startPos, testPos, fpp)) {
		return false;
	}

	if (fpp.clearSight && !g_game.isSightClear(testPos, targetPos, true)) {
		return false;
	}

	int32_t testDist = std::max<int32_t>(Position::getDistanceX(targetPos, testPos), Position::getDistanceY(targetPos, testPos));
	if (fpp.maxTargetDist == 1) {
		if (testDist < fpp.minTargetDist || testDist > fpp.maxTargetDist) {
			return false;
		}

		return true;
	} else if (testDist <= fpp.maxTargetDist) {
		if (testDist < fpp.minTargetDist) {
			return false;
		}

		if (testDist == fpp.maxTargetDist) {
			bestMatchDist = 0;
			return true;
		} else if (testDist > bestMatchDist) {
			//not quite what we want, but the best so far
			bestMatchDist = testDist;
			return true;
		}
	}
	return false;
}

bool Creature::isInvisible() const
{
	return std::ranges::find_if(conditions, [] (const ConditionHandle& condition) {
		return condition->getType() == CONDITION_INVISIBLE;
	}) != conditions.end();
}

bool Creature::getPathTo(const Position& targetPos, std::vector<Direction>& dirList, const FindPathParams& fpp)
{
	CreaturePtr t_c = getCreature();
	return g_game.map.getPathMatching(t_c, dirList, FrozenPathingConditionCall(targetPos), fpp);
}

bool Creature::getPathTo(const Position& targetPos, std::vector<Direction>& dirList, int32_t minTargetDist, int32_t maxTargetDist, bool fullPathSearch /*= true*/, bool clearSight /*= true*/, int32_t maxSearchDist /*= 0*/)
{
	FindPathParams fpp;
	fpp.fullPathSearch = fullPathSearch;
	fpp.maxSearchDist = maxSearchDist;
	fpp.clearSight = clearSight;
	fpp.minTargetDist = minTargetDist;
	fpp.maxTargetDist = maxTargetDist;
	return getPathTo(targetPos, dirList, fpp);
}

uint32_t Creature::get_defense_charge_interval() const noexcept
{
	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::MONSTER_DEFENSE_CHARGE_INTERVAL));
}

uint32_t Creature::get_defense_charges_cap() const noexcept
{
	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::MONSTER_DEFENSE_CHARGES_CAP));
}

uint32_t Creature::get_armor_charges_cap() const noexcept
{
	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::MONSTER_ARMOR_CHARGES_CAP));
}

