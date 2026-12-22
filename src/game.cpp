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

#include "pugicast.h"

#include "augments.h"
#include "storewindow.h"
#include "configmanager.h"
#include "console.h"
#include "creature.h"
#include "creatureevent.h"
#include "databasetasks.h"
#include "events.h"
#include "game.h"
#include "creaturecontainer.h"
#include "globalevent.h"
#include "iologindata.h"
#include "iomarket.h"
#include "itemevents.h"
#include "items.h"
#include "monster.h"
#include "scheduler.h"
#include "server.h"
#include "spells.h"
#include "talkaction.h"
#include "script.h"

#include <fmt/format.h>
#include <limits>

extern ConfigManager g_config;
extern ItemEvents* g_itemEvents;
extern Chat* g_chat;
extern TalkActions* g_talkActions;
extern Spells* g_spells;
extern Vocations g_vocations;
extern GlobalEvents* g_globalEvents;
extern CreatureEvents* g_creatureEvents;
extern Events* g_events;
extern Monsters g_monsters;
extern Scripts* g_scripts;

using BlackTek::GameModel;

static bool operator>(const Expirable& a, const Expirable& b)
{
    return a.getExpiration() > b.getExpiration();
}

static bool operator<(const Expirable& a, const Expirable& b) 
{
    return a.getExpiration() < b.getExpiration();
}

namespace
{

std::pmr::pool_options MakePoolOptions(const ObjectPools::PoolParams& p) noexcept
{
    return { p.max_chunks, p.block_size };
}

} // namespace

Game::Game()
	: raw_game_block(ObjectPools::Config::Get().GameBufferSize())
	, game_block(raw_game_block.data(), raw_game_block.size())
	, item_pool(MakePoolOptions(ObjectPools::Config::Get().ItemPool()), &game_block)
	, player_pool(MakePoolOptions(ObjectPools::Config::Get().PlayerPool()), &game_block)
	, monster_pool(MakePoolOptions(ObjectPools::Config::Get().MonsterPool()), &game_block)
	, npc_pool(MakePoolOptions(ObjectPools::Config::Get().NpcPool()), &game_block)
	, creature_pointer_pool(MakePoolOptions(ObjectPools::Config::Get().CreatureNodePool()), &game_block)
	, item_pointer_pool(MakePoolOptions(ObjectPools::Config::Get().ItemNodePool()), &game_block)
	, brain_frame_pool(MakePoolOptions(ObjectPools::Config::Get().BrainFramePool()), std::pmr::new_delete_resource())
	, players(&creature_pointer_pool)
	, mappedPlayerGuids(&creature_pointer_pool)
{
	BlackTek::Common::FrameArena::Bind(&brain_frame_pool, ObjectPools::Config::Get().BrainFramePool().block_size);
	offlineTrainingWindow.defaultEnterButton = 0;
	offlineTrainingWindow.defaultEscapeButton = 1;
	offlineTrainingWindow.choices.emplace_back("Sword Fighting and Shielding", SKILL_SWORD);
	offlineTrainingWindow.choices.emplace_back("Axe Fighting and Shielding", SKILL_AXE);
	offlineTrainingWindow.choices.emplace_back("Club Fighting and Shielding", SKILL_CLUB);
	offlineTrainingWindow.choices.emplace_back("Distance Fighting and Shielding", SKILL_DISTANCE);
	offlineTrainingWindow.choices.emplace_back("Magic Level and Shielding", SKILL_MAGLEVEL);
	offlineTrainingWindow.buttons.emplace_back("Okay", offlineTrainingWindow.defaultEnterButton);
	offlineTrainingWindow.buttons.emplace_back("Cancel", offlineTrainingWindow.defaultEscapeButton);
	offlineTrainingWindow.priority = true;

	curl_global_init(CURL_GLOBAL_ALL);
	curl = curl_easy_init();
}

Game::~Game()
{
	if (curl)
	{
		curl_easy_cleanup(curl);
		curl = nullptr;
	}
	curl_global_cleanup();
}

void Game::start(ServiceManager* manager)
{
	serviceManager = manager;
	updateWorldTime();

	if (g_config.GetBoolean(ConfigManager::DEFAULT_WORLD_LIGHT)) {
		g_scheduler.addEvent(createSchedulerTask(EVENT_LIGHTINTERVAL, [this]() { checkLight(); }));
	}
	g_scheduler.addEvent(createSchedulerTask(20, [this]() { decay_clean_cycle(); }));

	boost::asio::co_spawn(g_scheduler.getIoContext(),[this]() { return BlackTek::Scheduling::RunDispatcherHeartbeat(g_scheduler, std::chrono::milliseconds(EVENT_CORO_TIMER_CYCLE), [this]() { coro_timer_cycle(); }); }, boost::asio::detached);
	boost::asio::co_spawn(g_scheduler.getIoContext(), []() { return BlackTek::Scheduling::RunDispatcherHeartbeat(g_scheduler, std::chrono::milliseconds(EVENT_MONSTER_AI_TIMER_CYCLE), []() { BlackTek::MonsterAi::Tick(); }); },	boost::asio::detached);

	g_scheduler.addEvent(createSchedulerTask(100, [this]() { item_decay_cycle(); }));
	g_scheduler.addEvent(createSchedulerTask(120, [this]() { equipment_decay_cycle(); }));
	g_scheduler.addEvent(createSchedulerTask(150, []() { Zones::ZoneManager{}.Supervise(); }));
}

void Game::initializeSpawnPool()
{
	Zones::ZoneManager::SetSpawnPool(&spawn_pool);
}

GameState_t Game::getGameState() const
{
	return gameState.load(std::memory_order_acquire);
}

void Game::setWorldType(WorldType_t type)
{
	worldType = type;
}

void Game::setGameState(GameState_t newState)
{
	const GameState_t currentState = gameState.load(std::memory_order_acquire);
	if (currentState == GAME_STATE_SHUTDOWN)
	{
		return; //this cannot be stopped
	}

	if (currentState == newState)
	{
		return;
	}

	gameState.store(newState, std::memory_order_release);
	switch (newState) {
		case GAME_STATE_INIT: {
			groups.load();
			g_chat->load();

			Zones::ZoneManager::ActivateAll();

			raids.loadFromToml();
			raids.startup();

			quests.loadFromToml();
			mounts.loadFromToml();

			loadMotdNum();
			loadPlayersRecord();
			loadAccountStorageValues();

			g_globalEvents->startup();
			break;
		}

		case GAME_STATE_SHUTDOWN: {
			g_globalEvents->save();
			g_globalEvents->shutdown();

			//kick all players that are still online
			auto it = players.begin();
			while (it != players.end()) {
				it->second->kickPlayer(true);
				it = players.begin();
			}

			saveMotdNum();
			saveGameState();

			g_dispatcher.addTask(
				createTask([this]() { shutdown(); }));

			g_scheduler.stop();
			g_databaseTasks.stop();
			g_dispatcher.stop();
			g_utility_boss.stop();
			break;
		}

		case GAME_STATE_CLOSED: {
			g_globalEvents->save();
			/* kick all players without the CanAlwaysLogin flag */
			auto it = players.begin();
			while (it != players.end()) {
				if (!it->second->hasFlag(PlayerFlag_CanAlwaysLogin)) {
					it->second->kickPlayer(true);
					it = players.begin();
				} else {
					++it;
				}
			}

			saveGameState();
			break;
		}

		default:
			break;
	}
}

void Game::saveGameState()
{
	if (gameState == GAME_STATE_NORMAL)
		setGameState(GAME_STATE_MAINTAIN);

	BlackTek::Console::Print("Saving server...");

	if (not saveAccountStorageValues())
		BlackTek::Console::Error("Failed to save account - level storage values.");

	for (const auto& it : players)
	{
		it.second->loginPosition = it.second->getPosition();
		IOLoginData::savePlayer(it.second);
	}

	Map::save();
	g_databaseTasks.flush();

	if (gameState == GAME_STATE_MAINTAIN)
		setGameState(GAME_STATE_NORMAL);
}

bool Game::loadMainMap(const std::string& filename)
{
	return map.loadMap("data/world/" + filename + ".otbm", true);
}

void Game::loadMap(const std::string& path)
{
	map.loadMap(path, false);
}

BlackTek::ItemLocation Game::resolveItemLocation(const PlayerPtr& player, const Position& pos)
{
	if (pos.x != 0xFFFF)
	{
		return { .tile = map.getTile(pos) };
	}

	//container
	if (pos.y & 0x40)
	{
		uint8_t fromCid = pos.y & 0x0F;
		auto container = player->getContainerByID(fromCid);
		return { .containerItem = container ? container->getOwner() : nullptr };
	}

	//inventory
	return { .player = player };
}

ItemPtr Game::filterHangableItem(const PlayerPtr& player, const TilePtr& tile, ItemPtr item) const
{
	if (item and player and item->isHangable() and tile->hasFlag(TILESTATE_SUPPORTS_HANGABLE))
	{
		if (tile->hasProperty(CONST_PROP_ISVERTICAL))
		{
			if (player->getPosition().x + 1 == tile->getPosition().x)
			{
				return nullptr;
			}
		}
		else
		{
			if (player->getPosition().y + 1 == tile->getPosition().y)
			{
				return nullptr;
			}
		}
	}
	return item;
}

ItemPtr Game::resolveItem(const PlayerPtr& player, const Position& pos, int32_t index, uint32_t spriteId, stackPosType_t type)
{
	if (pos.x != 0xFFFF) {
		auto tile = map.getTile(pos);
		if (!tile) {
			return nullptr;
		}

		ItemPtr item;
		switch (type) {
			case STACKPOS_MOVE: {
				if (auto topDownItem = tile->getTopDownItem(); topDownItem and topDownItem->isMoveable())
				{
					item = topDownItem;
				}
				break;
			}

			case STACKPOS_USEITEM: {
				item = tile->getUseItem(index);
				break;
			}

			case STACKPOS_TOPDOWN_ITEM: {
				item = tile->getTopDownItem();
				break;
			}

			default: {
				item = nullptr;
				break;
			}
		}
		return filterHangableItem(player, tile, item);
	}

	//container
	if (pos.y & 0x40) {
		uint8_t fromCid = pos.y & 0x0F;

		auto parentContainer = player->getContainerByID(fromCid);
		if (!parentContainer) {
			return nullptr;
		}

		uint8_t slot = pos.z;
		auto containerItem = parentContainer->getItemByIndex(player->getContainerIndex(fromCid) + slot);

		if (containerItem and containerItem->isHangable() and parentContainer->getOwner()->getID() == ITEM_BROWSEFIELD)
		{
			auto tile = parentContainer->getOwner()->getTile();
			if (tile && tile->hasFlag(TILESTATE_SUPPORTS_HANGABLE)) {
				if (tile->hasProperty(CONST_PROP_ISVERTICAL)) {
					if (player->getPosition().x + 1 == tile->getPosition().x) {
						return nullptr;
					}
				} else { // horizontal
					if (player->getPosition().y + 1 == tile->getPosition().y) {
						return nullptr;
					}
				}
			}
		}

		return containerItem;
	} else if (pos.y == 0 && pos.z == 0) {
		const ItemType& it = Item::items.getItemType(spriteId);
		if (it.getID() == 0) {
			return nullptr;
		}

		int32_t subType;
		if (it.isFluidContainer() && index < static_cast<int32_t>(sizeof(reverseFluidMap) / sizeof(uint8_t))) {
			subType = reverseFluidMap[index];
		} else {
			subType = -1;
		}

		return findItemOfType({ .player = player }, it.getID(), true, subType);
	}

	//inventory
	slots_t slot = static_cast<slots_t>(pos.y);
	if (slot == CONST_SLOT_STORE_INBOX) {
		return player->getStoreInbox()->getOwner();
	}

	return player->getInventoryItem(slot);
}

void Game::internalGetPosition(const ItemPtr& item, Position& pos, uint8_t& stackpos)
{
	pos.x = 0;
	pos.y = 0;
	pos.z = 0;
	stackpos = 0;

	if (auto player = item->getLocation().player)
	{
		pos.x = 0xFFFF;
		pos.y = player->getItemSlotIndex(item);
		stackpos = pos.y;
	}
	else if (auto tile = item->getTile())
	{
		pos = tile->getPosition();
		stackpos = tile->getItemStackIndex(item);
	}
}

CreaturePtr Game::getCreatureByID(const uint32_t id)
{
	if (id <= Player::playerAutoID) {
		return getPlayerByID(id);
	} else if (id <= Monster::monsterAutoID) {
		return getMonsterByID(id);
	} else if (id <= Npc::npcAutoID) {
		return getNpcByID(id);
	}
	return nullptr;
}

MonsterPtr Game::getMonsterByID(const uint32_t id)
{
	if (id == 0) {
		return nullptr;
	}

	const auto it = monsters.find(id);
	if (it == monsters.end()) {
		return nullptr;
	}
	return it->second;
}

NpcPtr Game::getNpcByID(const uint32_t id)
{
	if (id == 0) {
		return nullptr;
	}

	const auto it = npcs.find(id);
	if (it == npcs.end()) {
		return nullptr;
	}
	return it->second;
}

PlayerPtr Game::getPlayerByID(const uint32_t id)
{
	if (id == 0) {
		return nullptr;
	}

	const auto it = players.find(id);
	if (it == players.end()) {
		return nullptr;
	}
	return it->second;
}

CreaturePtr Game::getCreatureByName(const std::string& s)
{
	if (s.empty()) {
		return nullptr;
	}

	const std::string& lowerCaseName = asLowerCaseString(s);

	{
		const auto it = mappedPlayerNames.find(lowerCaseName);
		if (it != mappedPlayerNames.end()) {
			return it->second;
		}
	}

	auto equalCreatureName = [&](const std::pair<uint32_t, CreaturePtr>& it) {
		auto name = it.second->getName();
		return lowerCaseName.size() == name.size() && std::equal(lowerCaseName.begin(), lowerCaseName.end(), name.begin(), [](char a, char b) {
			return a == std::tolower(b);
		});
	};

	{
		if (const auto it = std::ranges::find_if(npcs, equalCreatureName); it != npcs.end()) {
			return it->second;
		}
	}

	{
		if (const auto it = std::ranges::find_if(monsters, equalCreatureName); it != monsters.end()) {
			return it->second;
		}
	}

	return nullptr;
}

NpcPtr Game::getNpcByName(const std::string& s) const
{
	if (s.empty()) {
		return nullptr;
	}

	const char* npcName = s.c_str();
	for (const auto& val : npcs | std::views::values) {
		if (caseInsensitiveEqual(npcName, val->getName())) {
			return val;
		}
	}
	return nullptr;
}

PlayerPtr Game::getPlayerByName(const std::string& s)
{
	if (s.empty()) {
		return nullptr;
	}

	const auto it = mappedPlayerNames.find(asLowerCaseString(s));
	if (it == mappedPlayerNames.end()) {
		return nullptr;
	}
	return it->second;
}

PlayerPtr Game::getPlayerByGUID(const uint32_t& guid)
{
	if (guid == 0) {
		return nullptr;
	}

	const auto it = mappedPlayerGuids.find(guid);
	if (it == mappedPlayerGuids.end()) {
		return nullptr;
	}
	return it->second;
}

ReturnValue Game::getPlayerByNameWildcard(const std::string& s, PlayerPtr& player)
{
	player = nullptr;
	const size_t strlen = s.length();
	if (strlen == 0 or strlen > PLAYER_NAME_LENGTH)
	{
		return RETURNVALUE_PLAYERWITHTHISNAMEISNOTONLINE;
	}

	if (s.back() == '~') {
		const std::string query = asLowerCaseString(s.substr(0, strlen - 1));
		std::string result;
		if (const ReturnValue ret = wildcardTree.findOne(query, result); ret != RETURNVALUE_NOERROR) {
			return ret;
		}

		player = getPlayerByName(result);
	} else {
		player = getPlayerByName(s);
	}

	if (not player)
	{
		return RETURNVALUE_PLAYERWITHTHISNAMEISNOTONLINE;
	}

	return RETURNVALUE_NOERROR;
}

PlayerPtr Game::getPlayerByAccount(const uint32_t acc)
{
	for (const auto& val : players | std::views::values) {
		if (val->getAccount() == acc) {
			return val;
		}
	}
	return nullptr;
}

bool Game::internalPlaceCreature(CreaturePtr creature, const Position& pos, bool extendedPos /*=false*/, bool forced /*= false*/)
{
	if (creature->getTile() != nullptr)
	{
		return false;
	}

	if (!map.placeCreature(pos, creature, extendedPos, forced)) {
		return false;
	}
	
	creature->setID();
	creature->addList();
	return true;
}

bool Game::placeCreature(CreaturePtr creature, const Position& pos, bool extendedPos /*=false*/, bool forced /*= false*/, MagicEffectClasses magicEffect /*= CONST_ME_TELEPORT*/)
{
	if (not internalPlaceCreature(creature, pos, extendedPos, forced))
	{
		return false;
	}

	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true);

	const std::span<const CreaturePtr> spectators_span(spectators.begin(), spectators.size());

	for (const auto& c : spectators.players())
		static_cast<Player*>(c.get())->sendCreatureAppear(creature, creature->getPosition(), magicEffect);

	for (const auto& spectator : spectators)
	{
		switch (spectator->getCreatureSubType())
		{
			case CreatureSubType::Player:
				static_cast<Player*>(spectator.get())->onCreatureAppear(creature, true);
				break;
			case CreatureSubType::Monster:
				static_cast<Monster*>(spectator.get())->onCreatureAppear(creature, true, spectators_span);
				break;
			case CreatureSubType::Npc:
				static_cast<Npc*>(spectator.get())->onCreatureAppear(creature, true, spectators_span);
				break;
			default:
				break;
		}
	}

	if (const auto tile = creature->getTile())
	{
		tile->notifyCreatureAdded(creature, nullptr, spectators_span);
	}

	addCreatureCheck(creature);
	creature->onPlacedCreature();

	if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(creature->getPosition()))
		spawnOverlay->Trigger(creature, Zones::SpawnTrigger::Enter);

	return true;
}

bool Game::removeCreature(CreaturePtr creature, bool isLogout/* = true*/)
{
	if (creature->isRemoved())
		return false;

	const auto tile = creature->getTile();

	std::vector<int32_t> oldStackPosVector;

	SpectatorVec spectators;
	map.getSpectators(spectators, tile->getPosition(), true);
	const std::span<const CreaturePtr> spectators_span(spectators.begin(), spectators.size());

	for (const auto& c : spectators.players())
	{
		const auto player = std::static_pointer_cast<Player>(c);
		oldStackPosVector.push_back(player->canSeeCreature(creature) ? tile->getClientIndexOfCreature(player, creature) : -1);
	}

	tile->removeCreature(creature);
	const Position& tilePosition = tile->getPosition();

	Zones::SpawnTrigger removalTrigger = Zones::SpawnTrigger::Leave;

	if (creature->getPlayer())
	{
		if (isLogout)
			removalTrigger = Zones::SpawnTrigger::Logout;
	}
	else if (creature->getMonster())
	{
		removalTrigger = Zones::SpawnTrigger::Despawn;
	}

	auto spawnOverlay = Zones::ZoneManager::GetSpawns(tilePosition);
	if (spawnOverlay)
		spawnOverlay->Trigger(creature, removalTrigger);

	if (const auto monster = creature->getMonster())
		Zones::ZoneManager::TriggerZoneById(monster->getSpawn(), creature, removalTrigger, spawnOverlay);

	//send to client
	size_t i = 0;
	for (const auto& c : spectators.players())
		static_cast<Player*>(c.get())->sendRemoveTileCreature(creature, tilePosition, oldStackPosVector[i++]);

	//event method
	for (const auto spectator : spectators)
	{
		switch (spectator->getCreatureSubType())
		{
			case CreatureSubType::Player:
				static_cast<Player*>(spectator.get())->onRemoveCreature(creature, isLogout);
				break;
			case CreatureSubType::Monster:
				static_cast<Monster*>(spectator.get())->onRemoveCreature(creature, isLogout);
				break;
			case CreatureSubType::Npc:
				static_cast<Npc*>(spectator.get())->onRemoveCreature(creature, isLogout);
				break;
			default:
				break;
		}
	}

	const auto master = creature->getMaster();

	if (master and not master->isRemoved())
		creature->setMaster(nullptr);

	if (const auto tile = creature->getTile())
		tile->notifyCreatureRemoved(creature, nullptr, spectators_span);

	creature->removeList();
	creature->setRemoved();
	// ReleaseCreature(creature);

	removeCreatureCheck(creature);

	for (auto summon : creature->summons)
	{
		summon->setSkillLoss(false);
		removeCreature(summon);
	}

	return true;
}

void Game::executeDeath(uint32_t creatureId)
{
	const auto creature = getCreatureByID(creatureId);
	if (creature && !creature->isRemoved()) {
		creature->onDeath();
	}
}

void Game::playerMoveRequest(const uint32_t playerId, const Position& fromPos,
                           const uint16_t spriteId, const uint8_t fromStackPos, const Position& toPos, uint8_t count)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	uint8_t fromIndex = 0;
	if (fromPos.x == 0xFFFF) {
		if (fromPos.y & 0x40) {
			fromIndex = fromPos.z;
		} else {
			fromIndex = static_cast<uint8_t>(fromPos.y);
		}
	} else {
		fromIndex = fromStackPos;
	}

	TilePtr fromTile;
	ItemPtr move_item;
	if (fromPos.x != 0xFFFF)
	{
		fromTile = map.getTile(fromPos);
		if (fromTile)
		{
			if (auto topDownItem = fromTile->getTopDownItem(); topDownItem and topDownItem->isMoveable())
			{
				move_item = filterHangableItem(player, fromTile, topDownItem);
				if (not move_item)
				{
					player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
					return;
				}
			}
		}
	}
	else
	{
		move_item = resolveItem(player, fromPos, fromIndex, 0, STACKPOS_MOVE);
	}

	if (move_item)
	{
		auto toLocation = resolveItemLocation(player, toPos);
		if (not toLocation)
		{
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}

		playerMoveItem(player, fromPos, spriteId, fromStackPos, toPos, count, move_item, toLocation);
		return;
	}

	if (not fromTile)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	auto movingCreature = fromTile->getTopVisibleCreature(player);
	if (not movingCreature)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	auto toTile = map.getTile(toPos);
	if (not toTile)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (Position::areInRange<1, 1, 0>(movingCreature->getPosition(), player->getPosition()) and not player->isAccessPlayer())
	{
		SchedulerTask* task = createSchedulerTask(MOVE_CREATURE_INTERVAL, [=, this, playerID = player->getID(), creatureID = movingCreature->getID()]() {
			playerMoveCreatureByID(playerID, creatureID, fromPos, toPos);
			});
		player->setNextActionTask(task);
	}
	else
	{
		playerMoveCreature(player, movingCreature, movingCreature->getPosition(), toTile);
	}
}

void Game::playerMoveCreatureByID(const uint32_t playerId, const uint32_t movingCreatureId, const Position& movingCreatureOrigPos, const Position& toPos)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	auto movingCreature = getCreatureByID(movingCreatureId);
	if (!movingCreature) {
		return;
	}

	auto toTile = map.getTile(toPos);
	if (!toTile) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	playerMoveCreature(player, movingCreature, movingCreatureOrigPos, toTile);
}

void Game::playerMoveCreature(PlayerPtr& player, CreaturePtr& movingCreature, const Position& movingCreatureOrigPos, TilePtr& toTile)
{
	if (!player->canDoAction() && !player->isAccessPlayer()) {
		uint32_t delay = player->getNextActionTime();
		SchedulerTask* task = createSchedulerTask(delay,
			[=, this, playerID = player->getID(), movingCreatureID = movingCreature->getID(), toPos = toTile->getPosition()]() {
				playerMoveCreatureByID(playerID, movingCreatureID, movingCreatureOrigPos, toPos);
			});
		player->setNextActionTask(task);
		return;
	}

	if (movingCreature->isMovementBlocked()) {
		player->sendCancelMessage(RETURNVALUE_NOTMOVEABLE);
		return;
	}

	player->setNextActionTask(nullptr);

	bool movingCreatureIsPushable;
	switch (movingCreature->getCreatureSubType())
	{
		case CreatureSubType::Player:
			movingCreatureIsPushable = std::static_pointer_cast<Player>(movingCreature)->isPushable();
			break;
		case CreatureSubType::Monster:
			movingCreatureIsPushable = std::static_pointer_cast<Monster>(movingCreature)->isPushable();
			break;
		case CreatureSubType::Npc:
			movingCreatureIsPushable = std::static_pointer_cast<Npc>(movingCreature)->isPushable();
			break;
		default:
			movingCreatureIsPushable = false;
			break;
	}

	if (player->isAccessPlayer()) {
		if ((not movingCreatureIsPushable and not player->hasFlag(PlayerFlag_CanPushAllCreatures)) or
			(movingCreature->isInGhostMode() && !player->canSeeGhostMode(movingCreature))) {
			player->sendCancelMessage(RETURNVALUE_NOTMOVEABLE);
			return;
		}
		ReturnValue ret = internalMoveCreature(movingCreature, toTile);
		if (ret != RETURNVALUE_NOERROR) {
			player->sendCancelMessage(ret);
		}
		return;
	}

	if (!Position::areInRange<1, 1, 0>(movingCreatureOrigPos, player->getPosition())) {
		//need to walk to the creature first before moving it
		std::vector<Direction> listDir;
		if (player->getPathTo(movingCreatureOrigPos, listDir, 0, 1, true, true)) {
			playerAutoWalk(player->getID(), listDir);
			SchedulerTask* task = createSchedulerTask(RANGE_MOVE_CREATURE_INTERVAL,
				[=, this, playerID = player->getID(), movingCreatureID = movingCreature->getID(), toPos = toTile->getPosition()] {
					playerMoveCreatureByID(playerID, movingCreatureID, movingCreatureOrigPos, toPos);
				});
			player->setNextWalkActionTask(task);
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	if ((not movingCreatureIsPushable and not player->hasFlag(PlayerFlag_CanPushAllCreatures)) or
	        (movingCreature->isInGhostMode() && !player->canSeeGhostMode(movingCreature))) {
		player->sendCancelMessage(RETURNVALUE_NOTMOVEABLE);
		return;
	}

	//check throw distance
	const Position& movingCreaturePos = movingCreature->getPosition();
	const Position& toPos = toTile->getPosition();
	if ((Position::getDistanceX(movingCreaturePos, toPos) > movingCreature->getThrowRange()) || (Position::getDistanceY(movingCreaturePos, toPos) > movingCreature->getThrowRange()) || (Position::getDistanceZ(movingCreaturePos, toPos) * 4 > movingCreature->getThrowRange())) {
		player->sendCancelMessage(RETURNVALUE_DESTINATIONOUTOFREACH);
		return;
	}

	if (!Position::areInRange<1, 1, 0>(movingCreaturePos, player->getPosition())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (player != movingCreature) {
		if (toTile->hasFlag(TILESTATE_BLOCKPATH)) {
			player->sendCancelMessage(RETURNVALUE_NOTENOUGHROOM);
			return;
		} else if ((movingCreature->getZone() == ZONE_PROTECTION && !Zones::ZoneManager::HasWorldFlag(toTile->getPosition(), Zones::ZoneFlag::Protection)) || (movingCreature->getZone() == ZONE_NOPVP && !Zones::ZoneManager::HasWorldFlag(toTile->getPosition(), Zones::ZoneFlag::NoPvp))) {
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		} else {
			if (const auto tileCreatures = toTile->getCreatures()) {
				for (const auto& tileCreature : tileCreatures->getList())
				{
					if (!tileCreature->isInGhostMode()) {
						player->sendCancelMessage(RETURNVALUE_NOTENOUGHROOM);
						return;
					}
				}
			}

			const auto movingNpc = movingCreature->getNpc();
			if (movingNpc && !Zones::ZoneManager::IsInZone(movingNpc->getMasterPos(), movingNpc->getMasterRadius(), toPos)) {
				player->sendCancelMessage(RETURNVALUE_NOTENOUGHROOM);
				return;
			}
		}
	}

	if (!g_events->eventPlayerOnMoveCreature(player, movingCreature, movingCreaturePos, toPos)) {
		return;
	}

	ReturnValue ret = internalMoveCreature(movingCreature, toTile);
	if (ret != RETURNVALUE_NOERROR) {
		player->sendCancelMessage(ret);
	}
}

ReturnValue Game::internalMoveCreature(CreaturePtr creature, const Direction direction, uint32_t flags /*= 0*/)
{
	creature->setLastPosition(creature->getPosition());
	const Position& currentPos = creature->getPosition();
	Position destPos = getNextPosition(direction, currentPos);
	auto player = creature->getPlayer();

	bool diagonalMovement = (direction & DIRECTION_DIAGONAL_MASK) != 0;
	if (player && !diagonalMovement) {
		//try to go up
		if (currentPos.z != 8 && creature->getTile()->hasHeight(3)) {
			auto tmpTile = map.getTile(currentPos.x, currentPos.y, currentPos.getZ() - 1);
			if (tmpTile == nullptr || (tmpTile->getGround() == nullptr && !tmpTile->hasFlag(TILESTATE_BLOCKSOLID))) {
				tmpTile = map.getTile(destPos.x, destPos.y, destPos.getZ() - 1);
				if (tmpTile && tmpTile->getGround() && !tmpTile->hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID)) {
					flags |= FLAG_IGNOREBLOCKITEM | FLAG_IGNOREBLOCKCREATURE;

					if (!tmpTile->hasFlag(TILESTATE_FLOORCHANGE)) {
						player->setDirection(direction);
						destPos.z--;
					}
				}
			}
		}

		//try to go down
		if (currentPos.z != 7 && currentPos.z == destPos.z) {
			auto tmpTile = map.getTile(destPos.x, destPos.y, destPos.z);
			if (tmpTile == nullptr || (tmpTile->getGround() == nullptr && !tmpTile->hasFlag(TILESTATE_BLOCKSOLID))) {
				tmpTile = map.getTile(destPos.x, destPos.y, destPos.z + 1);
				if (tmpTile && tmpTile->hasHeight(3) && !tmpTile->hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID)) {
					flags |= FLAG_IGNOREBLOCKITEM | FLAG_IGNOREBLOCKCREATURE;
					player->setDirection(direction);
					destPos.z++;
				}
			}
		}
	}

	const auto toTile = map.getTile(destPos);
	if (!toTile) {
		return RETURNVALUE_NOTPOSSIBLE;
	}
	return internalMoveCreature(creature, toTile, flags);
}

ReturnValue Game::internalMoveCreature(CreaturePtr creature, TilePtr toTile, uint32_t flags /*= 0*/)
{
	//check if we can move the creature to the destination
    ReturnValue ret = RETURNVALUE_NOERROR;
    if (creature->getCreatureSubType() == CreatureSubType::Player)
    {
        ret = toTile->canEnter(std::static_pointer_cast<Player>(creature), flags);
    }
    else if (creature->getCreatureSubType() == CreatureSubType::Monster)
    {
        ret = toTile->canEnter(std::static_pointer_cast<Monster>(creature), flags);
    }
    else if (creature->getCreatureSubType() == CreatureSubType::Npc)
    {
        ret = toTile->canEnter(std::static_pointer_cast<Npc>(creature), flags);
    }

	if (ret != RETURNVALUE_NOERROR) {
		return ret;
	}

	map.moveCreature(creature, toTile);
	if (creature->getTile() != toTile)
	{
		return RETURNVALUE_NOERROR;
	}

	TilePtr toDestTile = toTile;
	TilePtr fromDestTile = nullptr;
	uint32_t n = 0;

	TilePtr subTile;
	while ((subTile = toDestTile->resolveCreatureDestination(creature, flags)) != toDestTile)
	{
		map.moveCreature(creature, subTile);

		if (creature->getTile() != subTile)
		{
			//could happen if a script move the creature
			fromDestTile = nullptr;
			break;
		}

		fromDestTile = toDestTile;
		toDestTile = subTile;
		flags = 0;

		//to prevent infinite loop
		if (++n >= BlackTek::World::MaxLayers) {
			break;
		}
	}

	if (fromDestTile)
	{
		const Position& fromPosition = fromDestTile->getPosition();
		const Position& toPosition = toDestTile->getPosition();
		if (fromPosition.z != toPosition.z && (fromPosition.x != toPosition.x || fromPosition.y != toPosition.y)) {
			Direction dir = getDirectionTo(fromPosition, toPosition);
			if ((dir & DIRECTION_DIAGONAL_MASK) == 0) {
				internalCreatureTurn(creature, dir);
			}
		}
	}

	return RETURNVALUE_NOERROR;
}

void Game::playerMoveItemByPlayerID(const uint32_t playerId, const Position& fromPos, uint16_t spriteId, uint8_t fromStackPos, const Position& toPos, uint8_t count)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}
	ItemPtr item = nullptr;
	// perfect example of needing an optional
	playerMoveItem(player, fromPos, spriteId, fromStackPos, toPos, count, item, {});
}

void Game::playerMoveItem(const PlayerPtr& player,
							const Position& fromPos,
							uint16_t spriteId,
							uint8_t fromStackPos,
							const Position& toPos,
							uint8_t count,
							ItemPtr item,
							BlackTek::ItemLocation toLocation)
{
	if (not player->canDoAction() and not player->isAccessPlayer())
	{
		uint32_t delay = player->getNextActionTime();
		SchedulerTask* task = createSchedulerTask(delay, [=, this, playerID = player->getID()]() {
			playerMoveItemByPlayerID(playerID, fromPos, spriteId, fromStackPos, toPos, count);
			});
		player->setNextActionTask(task);
		return;
	}

	player->setNextActionTask(nullptr);

	if (item == nullptr)
	{
		uint8_t fromIndex = 0;
		if (fromPos.x == 0xFFFF)
		{
			if (fromPos.y & 0x40)
			{
				fromIndex = fromPos.z;
			}
			else
			{
				fromIndex = static_cast<uint8_t>(fromPos.y);
			}
		}
		else
		{
			fromIndex = fromStackPos;
		}

		item = resolveItem(player, fromPos, fromIndex, 0, STACKPOS_MOVE);
		if (not item)
		{
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}
	}

	if (item->getID() != spriteId)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	auto fromLocation = resolveItemLocation(player, fromPos);
	if (not fromLocation)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (not toLocation)
	{
		toLocation = resolveItemLocation(player, toPos);
		if (not toLocation)
		{
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}
	}

	if (not item->isPushable() or item->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID))
	{
		player->sendCancelMessage(RETURNVALUE_NOTMOVEABLE);
		return;
	}

	if (player->isAccessPlayer())
	{
		uint8_t toIndex = 0;
		if (toPos.x == 0xFFFF)
		{
			if (toPos.y & 0x40)
			{
				toIndex = toPos.z;
			}
			else
			{
				toIndex = static_cast<uint8_t>(toPos.y);
			}
		}

		ReturnValue ret = internalMoveItem(fromLocation, toLocation, toIndex, item, count, std::nullopt, 0, player, nullptr, &fromPos, &toPos);
		return;
	}

	TilePtr fromLocationTile;
	if (fromLocation.tile)
	{
		fromLocationTile = fromLocation.tile;
	}
	else if (fromLocation.player)
	{
		fromLocationTile = fromLocation.player->getTile();
	}
	else
	{
		fromLocationTile = fromLocation.containerItem->getTile();
	}

	const Position& playerPos = player->getPosition();
	const Position& mapFromPos = fromLocationTile->getPosition();
	if (playerPos.z != mapFromPos.z)
	{
		player->sendCancelMessage(playerPos.z > mapFromPos.z ? RETURNVALUE_FIRSTGOUPSTAIRS : RETURNVALUE_FIRSTGODOWNSTAIRS);
		return;
	}

	if (not Position::areInRange<1, 1>(playerPos, mapFromPos))
	{
		//need to walk to the item first before using it
		std::vector<Direction> listDir;
		if (player->getPathTo(item->getPosition(), listDir, 0, 1, true, true))
		{
			playerAutoWalk(player->getID(), listDir);
			SchedulerTask* task = createSchedulerTask(RANGE_MOVE_ITEM_INTERVAL, [=, this, playerID = player->getID()]() {
				playerMoveItemByPlayerID(playerID, fromPos, spriteId, fromStackPos, toPos, count);
				});
			player->setNextWalkActionTask(task);
		}
		else
		{
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	TilePtr toLocationTile;
	if (toLocation.tile)
	{
		toLocationTile = toLocation.tile;
	}
	else if (toLocation.player)
	{
		toLocationTile = toLocation.player->getTile();
	}
	else
	{
		toLocationTile = toLocation.containerItem->getTile();
	}

	const Position& mapToPos = toLocationTile->getPosition();

	//hangable item specific code
	if (item->isHangable() and toLocationTile->hasFlag(TILESTATE_SUPPORTS_HANGABLE))
	{
		//destination supports hangable objects so need to move there first
		bool vertical = toLocationTile->hasProperty(CONST_PROP_ISVERTICAL);
		if (vertical)
		{
			if (playerPos.x + 1 == mapToPos.x)
			{
				player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
				return;
			}
		}
		else
		{ // horizontal
			if (playerPos.y + 1 == mapToPos.y)
			{
				player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
				return;
			}
		}

		if (not Position::areInRange<1, 1, 0>(playerPos, mapToPos))
		{
			Position walkPos = mapToPos;
			if (vertical)
			{
				walkPos.x++;
			}
			else
			{
				walkPos.y++;
			}

			Position itemPos = fromPos;
			uint8_t itemStackPos = fromStackPos;

			if (fromPos.x != 0xFFFF and Position::areInRange<1, 1>(mapFromPos, playerPos)
			        and not Position::areInRange<1, 1, 0>(mapFromPos, walkPos))
			{
				//need to pickup the item first
				ItemPtr moveItem = nullptr;
				ReturnValue ret = internalMoveItem(fromLocation, { .player = player }, INDEX_ANYWHERE, item, count, std::ref(moveItem), 0, player, nullptr, &fromPos, &toPos);
				if (ret != RETURNVALUE_NOERROR)
				{
					player->sendCancelMessage(ret);
					return;
				}

				//changing the position since its now in the inventory of the player
				internalGetPosition(moveItem, itemPos, itemStackPos);
			}

			std::vector<Direction> listDir;
			if (player->getPathTo(walkPos, listDir, 0, 0, true, true))
			{
				playerAutoWalk(player->getID(), listDir);
				SchedulerTask* task = createSchedulerTask(RANGE_MOVE_ITEM_INTERVAL,
					[this, playerID = player->getID(), itemPos, spriteId, itemStackPos, toPos, count]() {
						playerMoveItemByPlayerID(playerID, itemPos, spriteId, itemStackPos, toPos, count);
					});
				player->setNextWalkActionTask(task);
			}
			else
			{
				player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
			}
			return;
		}
	}

	if (not item->isPickupable() and playerPos.z != mapToPos.z)
	{
		player->sendCancelMessage(RETURNVALUE_DESTINATIONOUTOFREACH);
		return;
	}

	int32_t throwRange = item->getThrowRange();
	if ((Position::getDistanceX(playerPos, mapToPos) > throwRange) or
	        (Position::getDistanceY(playerPos, mapToPos) > throwRange))
	{
		player->sendCancelMessage(RETURNVALUE_DESTINATIONOUTOFREACH);
		return;
	}

	if (not canThrowObjectTo(mapFromPos, mapToPos, true, false, throwRange, throwRange))
	{
		player->sendCancelMessage(RETURNVALUE_CANNOTTHROW);
		return;
	}

	uint8_t toIndex = 0;
	if (toPos.x == 0xFFFF)
	{
		if (toPos.y & 0x40)
		{
			toIndex = toPos.z;
		}
		else
		{
			toIndex = static_cast<uint8_t>(toPos.y);
		}
	}

	ReturnValue ret = internalMoveItem(fromLocation, toLocation, toIndex, item, count, std::nullopt, 0, player, nullptr, &fromPos, &toPos);
	if (ret != RETURNVALUE_NOERROR)
	{
		player->sendCancelMessage(ret);
	}
}

ReturnValue Game::internalMoveItem(BlackTek::ItemLocation fromLocation,
									BlackTek::ItemLocation toLocation,
									int32_t index,
									ItemPtr item,
									uint32_t count,
									std::optional<std::reference_wrapper<ItemPtr>> _moveItem,
									uint32_t flags				/* = 0*/,
									CreaturePtr actor			/* = nullptr*/,
									ItemPtr tradeItem			/* = nullptr*/,
									const Position* fromPos		/* = nullptr*/,
									const Position* toPos		/* = nullptr*/)
{
	PlayerPtr actorPlayer = actor ? actor->getPlayer() : nullptr;
	if (actorPlayer and fromPos and toPos)
	{
		const ReturnValue ret = g_events->eventPlayerOnMoveItem(actorPlayer, item, count, *fromPos, *toPos, fromLocation, toLocation);
		if (ret != RETURNVALUE_NOERROR)
		{
			return ret;
		}
	}

	if (fromLocation.containerItem)
	{
		if (const auto fromTile = fromLocation.containerItem->getTile())
		{
			if (const auto browseContainer = GetBrowseContainer(fromTile); browseContainer and browseContainer->getOwner() == fromLocation.containerItem)
			{
				fromLocation = { .tile = fromTile };
			}
		}
	}

	ItemPtr toItem = nullptr;

	ItemPtr swappedOutItem = nullptr;
	int32_t swappedOutItemSlot = -1;
	int32_t swappedOutOldIndex = -1;

	int floorN = 0;

	while (true)
	{
		BlackTek::ItemLocation destination;

		if (toLocation.tile)
		{
			destination = { .tile = toLocation.tile->resolveItemDestination(toItem, flags) };
		}
		else if (toLocation.player)
		{
			destination = toLocation.player->resolveItemDestination(index, item, toItem, flags);
		}
		else if (toLocation.containerItem)
		{
			auto toItemContainer = toLocation.containerItem->getContainer();

			if (not toItemContainer)
			{
				break;
			}

			destination = toItemContainer->resolveItemDestination(index, item, toItem, flags);
		}
		else
		{
			break;
		}

		if (destination == toLocation)
		{
			break;
		}
		toLocation = destination;

		//to prevent infinite loop
		if (++floorN >= BlackTek::World::MaxLayers)
		{
			break;
		}
	}

	//destination is the same as the source?
	if (item == toItem)
	{
		return RETURNVALUE_NOERROR; //silently ignore move
	}

	ContainerPtr fromContainer = fromLocation.containerItem ? fromLocation.containerItem->getContainer() : nullptr;
	ContainerPtr toContainer = toLocation.containerItem ? toLocation.containerItem->getContainer() : nullptr;

	if ((not fromContainer and not fromLocation.tile and not fromLocation.player) or
		(not toContainer and not toLocation.tile and not toLocation.player))
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	struct SwapRollbackGuard
	{
		ItemPtr&						swappedItem;
		int32_t&						oldIndex;
		int32_t							destinationIndex;
		const BlackTek::ItemLocation&	fromLoc;
		const BlackTek::ItemLocation&	toLoc;
		const ContainerPtr&				toCont;

		~SwapRollbackGuard()
		{
			if (not swappedItem)
			{
				return;
			}

			if (toCont)
			{
				toCont->addItemAt(oldIndex >= 0 ? oldIndex : 0, swappedItem);
				const int32_t restoredIndex = toCont->getItemIndex(swappedItem);
				if (restoredIndex != -1)
				{
					toCont->notifyItemAdded(swappedItem, fromLoc, restoredIndex);
				}
			}
			else if (toLoc.tile)
			{
				toLoc.tile->addItem(swappedItem);
				const int32_t restoredIndex = toLoc.tile->getItemStackIndex(swappedItem);
				if (restoredIndex != -1)
				{
					toLoc.tile->notifyItemAdded(swappedItem, fromLoc, restoredIndex);
				}
			}
			else if (toLoc.player)
			{
				toLoc.player->addInventoryItem(oldIndex >= 0 ? oldIndex : destinationIndex, swappedItem);
				const int32_t restoredIndex = toLoc.player->getItemSlotIndex(swappedItem);
				if (restoredIndex != -1)
				{
					toLoc.player->notifyItemAdded(swappedItem, fromLoc, restoredIndex);
				}
			}
			swappedItem.reset();
		}
	};

	SwapRollbackGuard swapRollback{ swappedOutItem, swappedOutOldIndex, index, fromLocation, toLocation, toContainer };

	if (tradeItem)
	{
		if (toLocation.containerItem == tradeItem)
		{
			return RETURNVALUE_NOTENOUGHROOM;
		}

		auto ancestor = toLocation.containerItem;
		while (ancestor)
		{
			auto next = ancestor->getContainerParent();
			if (next == tradeItem)
			{
				return RETURNVALUE_NOTENOUGHROOM;
			}
			ancestor = next;
		}
	}

	if (toContainer)
	{
		if (toContainer->isRewardCorpse() or toContainer->getOwner()->getID() == ITEM_REWARD_CONTAINER)
		{
			return RETURNVALUE_NOTPOSSIBLE;
		}
	}

	if (ContainerPtr itemContainer = item->getContainer())
	{
		if (itemContainer->isRewardCorpse() or item->getID() == ITEM_REWARD_CONTAINER)
		{
			return RETURNVALUE_NOERROR; // silently ignore move
		}
	}

	//check if we can add this item
	ReturnValue ret;
	if (toContainer)
	{
		ret = toContainer->canAddItem(index, item, count, flags, actor);
	}
	else if (toLocation.tile)
	{
		ret = toLocation.tile->canAddItem(item, flags, actor);
	}
	else
	{
		ret = toLocation.player->canAddItem(index, item, count, flags, actor);
		if (ret == RETURNVALUE_NOERROR)
		{
			ret = g_itemEvents->fireEquip(toLocation.player, item, static_cast<slots_t>(index), true);
		}
	}

	if (ret == RETURNVALUE_NEEDEXCHANGE)
	{
		int32_t fromItemIndex;
		if (fromContainer)
		{
			fromItemIndex = fromContainer->getItemIndex(item);
		}
		else if (fromLocation.tile)
		{
			fromItemIndex = fromLocation.tile->getItemStackIndex(item);
		}
		else
		{
			fromItemIndex = fromLocation.player->getItemSlotIndex(item);
		}

		if (fromContainer)
		{
			ret = fromContainer->canAddItem(fromItemIndex, toItem, toItem->getItemCount(), 0);
		}
		else if (fromLocation.tile)
		{
			ret = fromLocation.tile->canAddItem(toItem, 0, nullptr);
		}
		else
		{
			ret = fromLocation.player->canAddItem(fromItemIndex, toItem, toItem->getItemCount(), 0);
			if (ret == RETURNVALUE_NOERROR)
			{
				ret = g_itemEvents->fireEquip(fromLocation.player, toItem, static_cast<slots_t>(fromItemIndex), true);
			}
		}

		if (ret == RETURNVALUE_NOERROR)
		{
			if (actorPlayer and fromPos and toPos)
			{
				const ReturnValue eventRet = g_events->eventPlayerOnMoveItem(actorPlayer, toItem, toItem->getItemCount(), *toPos, *fromPos, toLocation, fromLocation);
				if (eventRet != RETURNVALUE_NOERROR)
				{
					return eventRet;
				}
			}

			//check how much we can move
			uint32_t maxExchangeQueryCount = 0;
			ReturnValue retExchangeMaxCount;
			if (fromContainer)
			{
				retExchangeMaxCount = fromContainer->checkAddCapacity(INDEX_ANYWHERE, toItem, toItem->getItemCount(), maxExchangeQueryCount, 0);
			}
			else if (fromLocation.tile)
			{
				retExchangeMaxCount = fromLocation.tile->checkAddCapacity(INDEX_ANYWHERE, toItem, toItem->getItemCount(), maxExchangeQueryCount, 0);
			}
			else
			{
				retExchangeMaxCount = fromLocation.player->checkAddCapacity(INDEX_ANYWHERE, toItem, toItem->getItemCount(), maxExchangeQueryCount, 0);
			}

			if (retExchangeMaxCount != RETURNVALUE_NOERROR and maxExchangeQueryCount == 0)
			{
				return retExchangeMaxCount;
			}

			ReturnValue toRemoveRet;
			if (toContainer)
			{
				toRemoveRet = toContainer->canRemoveItem(toItem, toItem->getItemCount(), flags, actor);
			}
			else if (toLocation.tile)
			{
				toRemoveRet = toLocation.tile->canRemoveItem(toItem, toItem->getItemCount(), flags, actor);
			}
			else
			{
				toRemoveRet = toLocation.player->canRemoveItem(toItem, toItem->getItemCount(), flags, actor);
			}

			if (toRemoveRet == RETURNVALUE_NOERROR)
			{
				int32_t oldToItemIndex;
				if (toContainer)
				{
					oldToItemIndex = toContainer->getItemIndex(toItem);
				}
				else if (toLocation.tile)
				{
					oldToItemIndex = toLocation.tile->getItemStackIndex(toItem);
				}
				else
				{
					oldToItemIndex = toLocation.player->getItemSlotIndex(toItem);
				}

				if (toContainer)
				{
					toContainer->removeItem(toItem, toItem->getItemCount());
				}
				else if (toLocation.tile)
				{
					toLocation.tile->removeItem(toItem, toItem->getItemCount());
				}
				else
				{
					toLocation.player->removeInventoryItem(toItem, toItem->getItemCount());
				}

				if (fromContainer)
				{
					fromContainer->addItemAt(0, toItem);
				}
				else if (fromLocation.tile)
				{
					fromLocation.tile->addItem(toItem);
				}
				else if (fromLocation.player)
				{
					swappedOutItem = toItem;
					swappedOutItemSlot = fromItemIndex;
					swappedOutOldIndex = oldToItemIndex;
				}

				if (oldToItemIndex != -1)
				{
					if (toContainer)
					{
						toContainer->notifyItemRemoved(toItem, fromLocation, oldToItemIndex);
					}
					else if (toLocation.tile)
					{
						toLocation.tile->notifyItemRemoved(toItem, fromLocation, oldToItemIndex);
					}
					else
					{
						toLocation.player->notifyItemRemoved(toItem, fromLocation, oldToItemIndex);
					}
				}

				int32_t newToItemIndex = -1;
				if (fromContainer)
				{
					newToItemIndex = fromContainer->getItemIndex(toItem);
				}
				else if (fromLocation.tile)
				{
					newToItemIndex = fromLocation.tile->getItemStackIndex(toItem);
				}
				else if (fromLocation.player)
				{
					newToItemIndex = fromLocation.player->getItemSlotIndex(toItem);
				}

				if (newToItemIndex != -1)
				{
					if (fromContainer)
					{
						fromContainer->notifyItemAdded(toItem, toLocation, newToItemIndex);
					}
					else if (fromLocation.tile)
					{
						fromLocation.tile->notifyItemAdded(toItem, toLocation, newToItemIndex);
					}
					else if (fromLocation.player)
					{
						fromLocation.player->notifyItemAdded(toItem, toLocation, newToItemIndex);
					}
				}

				if (toContainer)
				{
					ret = toContainer->canAddItem(index, item, count, flags);
				}
				else if (toLocation.tile)
				{
					ret = toLocation.tile->canAddItem(item, flags, nullptr);
				}
				else if (toLocation.player)
				{
					ret = toLocation.player->canAddItem(index, item, count, flags);
					if (ret == RETURNVALUE_NOERROR)
					{
						ret = g_itemEvents->fireEquip(toLocation.player, item, static_cast<slots_t>(index), true);
					}
				}

				if (actorPlayer and fromPos and toPos and not toItem->isRemoved())
				{
					g_events->eventPlayerOnItemMoved(actorPlayer, toItem, toItem->getItemCount(), *toPos, *fromPos, toLocation, fromLocation);
				}

				toItem = nullptr;
			}
		}
	}

	if (ret != RETURNVALUE_NOERROR)
	{
		return ret;
	}

	//check how much we can move
	uint32_t maxQueryCount = 0;
	ReturnValue retMaxCount;
	if (toContainer)
	{
		retMaxCount = toContainer->checkAddCapacity(index, item, count, maxQueryCount, flags);
	}
	else if (toLocation.tile)
	{
		retMaxCount = toLocation.tile->checkAddCapacity(index, item, count, maxQueryCount, flags);
	}
	else
	{
		retMaxCount = toLocation.player->checkAddCapacity(index, item, count, maxQueryCount, flags);
	}

	if (retMaxCount != RETURNVALUE_NOERROR and maxQueryCount == 0)
	{
		return retMaxCount;
	}

	uint32_t m;
	if (item->isStackable())
	{
		m = std::min<uint32_t>(count, maxQueryCount);
	}
	else
	{
		m = maxQueryCount;
	}

	ItemPtr moveItem = item;

	//check if we can remove this item
	if (fromContainer)
	{
		ret = fromContainer->canRemoveItem(item, m, flags, actor);
	}
	else if (fromLocation.tile)
	{
		ret = fromLocation.tile->canRemoveItem(item, m, flags, actor);
	}
	else
	{
		ret = fromLocation.player->canRemoveItem(item, m, flags, actor);
	}

	if (ret != RETURNVALUE_NOERROR)
	{
		return ret;
	}

	if (tradeItem)
	{
		if (toLocation.containerItem == tradeItem)
		{
			return RETURNVALUE_NOTENOUGHROOM;
		}

		auto ancestor = toLocation.containerItem;
		while (ancestor)
		{
			auto next = ancestor->getContainerParent();
			if (next == tradeItem)
			{
				return RETURNVALUE_NOTENOUGHROOM;
			}
			ancestor = next;
		}
	}

	//remove the item
	int32_t itemIndex;
	if (fromContainer)
	{
		itemIndex = fromContainer->getItemIndex(item);
	}
	else if (fromLocation.tile)
	{
		itemIndex = fromLocation.tile->getItemStackIndex(item);
	}
	else
	{
		itemIndex = fromLocation.player->getItemSlotIndex(item);
	}

	ItemPtr updateItem = nullptr;

	if (fromContainer)
	{
		fromContainer->removeItem(item, m);
	}
	else if (fromLocation.tile)
	{
		fromLocation.tile->removeItem(item, m);
	}
	else
	{
		fromLocation.player->removeInventoryItem(item, m);
	}

	if (swappedOutItem and fromLocation.player)
	{
		if (not fromLocation.player->getInventoryItem(static_cast<uint32_t>(swappedOutItemSlot)))
		{
			fromLocation.player->addInventoryItem(swappedOutItemSlot, swappedOutItem);

			const int32_t swappedOutItemIndex = fromLocation.player->getItemSlotIndex(swappedOutItem);
			if (swappedOutItemIndex != -1)
			{
				fromLocation.player->notifyItemAdded(swappedOutItem, toLocation, swappedOutItemIndex);
			}
		}
		else
		{
			internalAddItem(fromLocation, swappedOutItem, INDEX_ANYWHERE, FLAG_NOLIMIT);
		}
		swappedOutItem.reset();
	}

	//update item(s)
	if (item->isStackable())
	{
		uint32_t n;

		if (item->equals(toItem))
		{
			n = std::min<uint32_t>(100 - toItem->getItemCount(), m);
			if (toContainer)
			{
				toContainer->updateItem(toItem, toItem->getID(), toItem->getItemCount() + n);
			}
			else if (toLocation.tile)
			{
				toLocation.tile->updateItem(toItem, toItem->getID(), toItem->getItemCount() + n);
			}
			else
			{
				toLocation.player->updateInventoryItem(toItem, toItem->getID(), toItem->getItemCount() + n);
			}
			updateItem = toItem;
		}
		else
		{
			n = 0;
		}

		int32_t newCount = m - n;
		if (newCount > 0)
		{
			moveItem = item->clone();
			moveItem->setItemCount(newCount);
		}
		else
		{
			moveItem = nullptr;
		}
	}

	//add item
	if (moveItem /*m - n > 0*/)
	{
		if (toContainer)
		{
			toContainer->addItemAt(index, moveItem);
		}
		else if (toLocation.tile)
		{
			toLocation.tile->addItem(moveItem);
		}
		else
		{
			toLocation.player->addInventoryItem(index, moveItem);
		}
	}

	if (item and itemIndex != -1)
	{
		if (fromContainer)
		{
			fromContainer->notifyItemRemoved(item, toLocation, itemIndex);
		}
		else if (fromLocation.tile)
		{
			fromLocation.tile->notifyItemRemoved(item, toLocation, itemIndex);
		}
		else
		{
			fromLocation.player->notifyItemRemoved(item, toLocation, itemIndex);
		}
	}

	if (moveItem)
	{
		int32_t moveItemIndex;
		if (toContainer)
		{
			moveItemIndex = toContainer->getItemIndex(moveItem);
		}
		else if (toLocation.tile)
		{
			moveItemIndex = toLocation.tile->getItemStackIndex(moveItem);
		}
		else
		{
			moveItemIndex = toLocation.player->getItemSlotIndex(moveItem);
		}

		if (moveItemIndex != -1)
		{
			if (toContainer)
			{
				toContainer->notifyItemAdded(moveItem, fromLocation, moveItemIndex);
			}
			else if (toLocation.tile)
			{
				toLocation.tile->notifyItemAdded(moveItem, fromLocation, moveItemIndex);
			}
			else
			{
				toLocation.player->notifyItemAdded(moveItem, fromLocation, moveItemIndex);
			}
		}
	}

	if (updateItem)
	{
		int32_t updateItemIndex;
		if (toContainer)
		{
			updateItemIndex = toContainer->getItemIndex(updateItem);
		}
		else if (toLocation.tile)
		{
			updateItemIndex = toLocation.tile->getItemStackIndex(updateItem);
		}
		else
		{
			updateItemIndex = toLocation.player->getItemSlotIndex(updateItem);
		}

		if (updateItemIndex != -1)
		{
			if (toContainer)
			{
				toContainer->notifyItemAdded(updateItem, fromLocation, updateItemIndex);
			}
			else if (toLocation.tile)
			{
				toLocation.tile->notifyItemAdded(updateItem, fromLocation, updateItemIndex);
			}
			else
			{
				toLocation.player->notifyItemAdded(updateItem, fromLocation, updateItemIndex);
			}
		}
	}

	if (_moveItem)
	{
		if (moveItem)
		{
			_moveItem.value().get() = moveItem;
		}
		else
		{
			_moveItem.value().get() = item;
		}
	}

	//we could not move all, inform the player
	if (item and item->isStackable() and maxQueryCount < count)
	{
		return retMaxCount;
	}

	if (moveItem and moveItem->canDecay() and moveItem->getDuration() > 0)
	{
		const auto& item_type = Item::items[moveItem->getID()];
		const bool toIsPlayer = toLocation.player != nullptr;
		if (item_type.resumable)
		{
			if (toIsPlayer)
			{
				if (moveItem->getDecaying() != DECAYING_TRUE)
				{
					startDecay(moveItem);
				}
			}
			else if (moveItem->getDecaying() == DECAYING_TRUE)
			{
				const auto fake_proxy = Expirable(moveItem, 0, 0);
				if (auto it = decaying_eq.find(fake_proxy); it != decaying_eq.end())
				{
					const int64_t remaining = std::max<int64_t>(0, it->getExpiration() - Expirable::Now());
					moveItem->setDuration(static_cast<int32_t>(remaining));
					decaying_eq.erase(it);
				}
				moveItem->setDecaying(DECAYING_FALSE);
			}
		}
		else if (moveItem->getDecaying() != DECAYING_TRUE)
		{
			startDecay(moveItem);
		}
	}

	if (actorPlayer and fromPos and toPos)
	{
		if (updateItem and not updateItem->isRemoved())
		{
			g_events->eventPlayerOnItemMoved(actorPlayer, updateItem, count, *fromPos, *toPos, fromLocation, toLocation);
		}
		else if (moveItem and not moveItem->isRemoved())
		{
			g_events->eventPlayerOnItemMoved(actorPlayer, moveItem, count, *fromPos, *toPos, fromLocation, toLocation);
		}
		else if (item and not item->isRemoved())
		{
			g_events->eventPlayerOnItemMoved(actorPlayer, item, count, *fromPos, *toPos, fromLocation, toLocation);
		}
	}

	return ret;
}

ReturnValue Game::internalAddItem(BlackTek::ItemLocation toLocation, ItemPtr item, int32_t index /*= INDEX_ANYWHERE*/,
                                  uint32_t flags/* = 0*/, bool test/* = false*/)
{
	uint32_t remainderCount = 0;
	return internalAddItem(toLocation, item, index, flags, test, remainderCount);
}

ReturnValue Game::internalAddItem(BlackTek::ItemLocation toLocation, ItemPtr item, int32_t index,
                                  uint32_t flags, bool test, uint32_t& remainderCount)
{
	if (not toLocation or item == nullptr)
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const auto destLocation = toLocation;
	ItemPtr toItem = nullptr;

	if (toLocation.tile)
	{
		toLocation = { .tile = toLocation.tile->resolveItemDestination(toItem, flags) };
	}
	else if (toLocation.player)
	{
		toLocation = toLocation.player->resolveItemDestination(index, item, toItem, flags);
	}
	else if (toLocation.containerItem)
	{
		if (auto toItemContainer = toLocation.containerItem->getContainer())
		{
			toLocation = toItemContainer->resolveItemDestination(index, item, toItem, flags);
		}
	}

	ContainerPtr toContainer = toLocation.containerItem ? toLocation.containerItem->getContainer() : nullptr;
	if (not toContainer and not toLocation.tile and not toLocation.player)
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	//check if we can add this item
	ReturnValue ret = RETURNVALUE_NOTPOSSIBLE;
	if (toContainer)
	{
		ret = toContainer->canAddItem(index, item, item->getItemCount(), flags);
	}
	else if (toLocation.tile)
	{
		ret = toLocation.tile->canAddItem(item, flags, nullptr);
	}
	else if (toLocation.player)
	{
		ret = toLocation.player->canAddItem(index, item, item->getItemCount(), flags);
		if (ret == RETURNVALUE_NOERROR)
		{
			ret = g_itemEvents->fireEquip(toLocation.player, item, static_cast<slots_t>(index), true);
		}
	}

	if (ret != RETURNVALUE_NOERROR)
	{
		return ret;
	}

	/*
	Check if we can move add the whole amount, we do this by checking against the original destination,
	*/
	ContainerPtr destContainer = destLocation.containerItem ? destLocation.containerItem->getContainer() : nullptr;
	uint32_t maxQueryCount = 0;
	if (destContainer)
	{
		ret = destContainer->checkAddCapacity(INDEX_ANYWHERE, item, item->getItemCount(), maxQueryCount, flags);
	}
	else if (destLocation.tile)
	{
		ret = destLocation.tile->checkAddCapacity(INDEX_ANYWHERE, item, item->getItemCount(), maxQueryCount, flags);
	}
	else
	{
		ret = destLocation.player->checkAddCapacity(INDEX_ANYWHERE, item, item->getItemCount(), maxQueryCount, flags);
	}

	if (ret != RETURNVALUE_NOERROR)
	{
		return ret;
	}

	if (test)
	{
		return RETURNVALUE_NOERROR;
	}

	if (item->isStackable() and item->equals(toItem))
	{
		uint32_t m = std::min<uint32_t>(item->getItemCount(), maxQueryCount);
		uint32_t n = std::min<uint32_t>(100 - toItem->getItemCount(), m);

		if (toContainer)
		{
			toContainer->updateItem(toItem, toItem->getID(), toItem->getItemCount() + n);
		}
		else if (toLocation.tile)
		{
			toLocation.tile->updateItem(toItem, toItem->getID(), toItem->getItemCount() + n);
		}
		else
		{
			toLocation.player->updateInventoryItem(toItem, toItem->getID(), toItem->getItemCount() + n);
		}

		int32_t count = m - n;
		if (count > 0)
		{
			if (item->getItemCount() != count)
			{
				auto remainderItem = item->clone();
				remainderItem->setItemCount(count);
				if (internalAddItem(destLocation, remainderItem, INDEX_ANYWHERE, flags, false) != RETURNVALUE_NOERROR)
				{
					// ReleaseItem(remainderItem);
					remainderCount = count;
				}
			}
			else
			{
				SpectatorVec spectators;
				std::span<const CreaturePtr> spectators_span;

				if (toContainer)
				{
					map.getSpectators(spectators, toLocation.containerItem->getPosition(), true, true);
					spectators_span = { spectators.begin(), spectators.size() };
					toContainer->addItemAt(index, item, spectators_span);
				}
				else if (toLocation.tile)
				{
					spectators = toLocation.tile->addItem(item);
					spectators_span = { spectators.begin(), spectators.size() };
				}
				else
				{
					toLocation.player->addInventoryItem(index, item);
				}

				int32_t itemIndex;
				if (toContainer)
				{
					itemIndex = toContainer->getItemIndex(item);
				}
				else if (toLocation.tile)
				{
					itemIndex = toLocation.tile->getItemStackIndex(item);
				}
				else
				{
					itemIndex = toLocation.player->getItemSlotIndex(item);
				}

				if (itemIndex != -1)
				{
					if (toContainer)
					{
						toContainer->notifyItemAdded(item, {}, itemIndex, spectators_span);
					}
					else if (toLocation.tile)
					{
						toLocation.tile->notifyItemAdded(item, {}, itemIndex, spectators_span);
					}
					else
					{
						toLocation.player->notifyItemAdded(item, {}, itemIndex);
					}
				}
			}
		}
		else
		{
			//fully merged with toItem, item will be destroyed
			item->onRemoved();
			// ReleaseItem(item);

			int32_t itemIndex;
			if (toContainer)
			{
				itemIndex = toContainer->getItemIndex(toItem);
			}
			else if (toLocation.tile)
			{
				itemIndex = toLocation.tile->getItemStackIndex(toItem);
			}
			else
			{
				itemIndex = toLocation.player->getItemSlotIndex(toItem);
			}

			if (itemIndex != -1)
			{
				if (toContainer)
				{
					toContainer->notifyItemAdded(toItem, {}, itemIndex);
				}
				else if (toLocation.tile)
				{
					toLocation.tile->notifyItemAdded(toItem, {}, itemIndex);
				}
				else
				{
					toLocation.player->notifyItemAdded(toItem, {}, itemIndex);
				}
			}
		}
	}
	else
	{
		SpectatorVec spectators;
		std::span<const CreaturePtr> spectators_span;

		if (toContainer)
		{
			map.getSpectators(spectators, toLocation.containerItem->getPosition(), true, true);
			spectators_span = { spectators.begin(), spectators.size() };
			toContainer->addItemAt(index, item, spectators_span);
		}
		else if (toLocation.tile)
		{
			spectators = toLocation.tile->addItem(item);
			spectators_span = { spectators.begin(), spectators.size() };
		}
		else
		{
			toLocation.player->addInventoryItem(index, item);
		}

		int32_t itemIndex = -1;
		if (toContainer)
		{
			itemIndex = toContainer->getItemIndex(item);
		}
		else if (toLocation.tile)
		{
			itemIndex = toLocation.tile->getItemStackIndex(item);
		}
		else if (toLocation.player)
		{
			itemIndex = toLocation.player->getItemSlotIndex(item);
		}

		if (itemIndex != -1)
		{
			if (toContainer)
			{
				toContainer->notifyItemAdded(item, {}, itemIndex, spectators_span);
			}
			else if (toLocation.tile)
			{
				toLocation.tile->notifyItemAdded(item, {}, itemIndex, spectators_span);
			}
			else if (toLocation.player)
			{
				toLocation.player->notifyItemAdded(item, {}, itemIndex);
			}
		}
	}

	if (item->getDuration() > 0)
	{
		item->setDecaying(DECAYING_TRUE);

		const auto& item_type = Item::items[item->getID()];
		const uint32_t duration = item->getDuration();
		const int64_t call_time = Expirable::Now();
		const int64_t expiration = duration + call_time;
		auto expirable_data = Expirable(item, expiration, call_time);

		// Equippable expirable
		if (item_type.resumable)
		{
			g_game.equipped_decay_precache.push_back(std::move(expirable_data));
			return RETURNVALUE_NOERROR;
		}
		g_game.map_decay_precache.push_back(expirable_data);
	}
	return RETURNVALUE_NOERROR;
}

ReturnValue Game::internalRemoveItem(ItemPtr item, int32_t count /*= -1*/, bool test /*= false*/, uint32_t flags /*= 0*/)
{
	auto location = item->getLocation();

	if (not location)
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (location.containerItem)
	{
		if (auto fromTile = location.containerItem->getTile())
		{
			if (const auto browseContainer = GetBrowseContainer(fromTile); browseContainer and browseContainer == location.containerItem->getContainer())
			{
				location = { .tile = fromTile };
			}
		}
	}

	if (count == -1)
	{
		count = item->getItemCount();
	}

	ContainerPtr container = location.containerItem ? location.containerItem->getContainer() : nullptr;
	if (not container and not location.tile and not location.player)
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	//check if we can remove this item
	ReturnValue ret = RETURNVALUE_NOTPOSSIBLE;
	if (container)
	{
		ret = container->canRemoveItem(item, count, flags | FLAG_IGNORENOTMOVEABLE);
	}
	else if (location.tile)
	{
		ret = location.tile->canRemoveItem(item, count, flags | FLAG_IGNORENOTMOVEABLE);
	}
	else if (location.player)
	{
		ret = location.player->canRemoveItem(item, count, flags | FLAG_IGNORENOTMOVEABLE);
	}

	if (ret != RETURNVALUE_NOERROR)
	{
		return ret;
	}

	if (not item->canRemove())
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (not test)
	{
		int32_t index = -1;
		if (container)
		{
			index = container->getItemIndex(item);
		}
		else if (location.tile)
		{
			index = location.tile->getItemStackIndex(item);
		}
		else if (location.player)
		{
			index = location.player->getItemSlotIndex(item);
		}

		//remove the item
		if (container)
		{
			container->removeItem(item, count);
		}
		else if (location.tile)
		{
			location.tile->removeItem(item, count);
		}
		else if (location.player)
		{
			location.player->removeInventoryItem(item, count);
		}

		if (item->isRemoved())
		{
			if (location.player)
			{
				if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(location.player->getPosition()))
					spawnOverlay->Trigger(location.player, Zones::SpawnTrigger::Remove);
			}

			item->onRemoved();
			if (item->canDecay())
			{
				decaying_eq.erase(Expirable(item, 0, 0));
			}
		}

		if (container)
		{
			container->notifyItemRemoved(item, {}, index);
		}
		else if (location.tile)
		{
			location.tile->notifyItemRemoved(item, {}, index);
		}
		else if (location.player)
		{
			location.player->notifyItemRemoved(item, {}, index);
		}
	}

	return RETURNVALUE_NOERROR;
}

ReturnValue Game::internalPlayerAddItem(const PlayerPtr& player, ItemPtr item, bool dropOnMap /*= true*/, slots_t slot /*= CONST_SLOT_WHEREEVER*/)
{
	uint32_t remainderCount = 0;
	ReturnValue ret = internalAddItem({ .player = player }, item, static_cast<int32_t>(slot), 0, false, remainderCount);
	if (remainderCount != 0)
	{
		auto remainderItem = Item::CreateItem(item->getID(), remainderCount);
		ReturnValue remaindRet = internalAddItem({ .tile = player->getTile() }, remainderItem, INDEX_ANYWHERE, FLAG_NOLIMIT);
		if (remaindRet != RETURNVALUE_NOERROR)
		{
			// ReleaseItem(remainderItem);
		}
	}

	if (ret != RETURNVALUE_NOERROR and dropOnMap)
	{
		ret = internalAddItem({ .tile = player->getTile() }, item, INDEX_ANYWHERE, FLAG_NOLIMIT);
	}

	return ret;
}

ItemPtr Game::findItemOfType(const BlackTek::ItemLocation& location, uint16_t itemId,
                           bool depthSearch /*= true*/, int32_t subType /*= -1*/) const
{
	if (not location)
	{
		return nullptr;
	}

	std::vector<ContainerPtr> containers;

	auto matchesType = [&](const ItemPtr& item)
	{
		return item->getID() == itemId and (subType == -1 or subType == item->getSubType());
	};

	auto inspectItem = [&](const ItemPtr& item)
	{
		if (depthSearch)
		{
			if (auto container = item->getContainer())
			{
				containers.push_back(container);
			}
		}
	};

	if (const auto& tile = location.tile)
	{
		if (const auto& ground = tile->getGround())
		{
			if (matchesType(ground))
			{
				return ground;
			}

			inspectItem(ground);
		}

		if (const auto& items = tile->getItemList())
		{
			for (auto it = items->getBeginTopItem(), end = items->getEndTopItem(); it != end; ++it)
			{
				if (matchesType(*it))
				{
					return *it;
				}

				inspectItem(*it);
			}

			for (auto it = items->getBeginDownItem(), end = items->getEndDownItem(); it != end; ++it)
			{
				if (matchesType(*it))
				{
					return *it;
				}

				inspectItem(*it);
			}
		}
	}
	else if (const auto& player = location.player)
	{
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot)
		{
			const auto& item = player->getInventoryItem(static_cast<slots_t>(slot));
			if (not item)
			{
				continue;
			}

			if (matchesType(item))
			{
				return item;
			}

			inspectItem(item);
		}
	}
	else if (const auto& containerItem = location.containerItem)
	{
		if (const auto container = containerItem->getContainer())
		{
			for (const auto& item : container->getItemList())
			{
				if (matchesType(item))
				{
					return item;
				}

				inspectItem(item);
			}
		}
	}

	size_t i = 0;
	while (i < containers.size())
	{
		for (const auto container = containers[i++]; auto item : container->getItemList())
		{
			if (matchesType(item))
			{
				return item;
			}

			if (auto subContainer = item->getContainer())
			{
				containers.push_back(subContainer);
			}
		}
	}
	return nullptr;
}

bool Game::removeMoney(const BlackTek::ItemLocation& location, uint64_t money, uint32_t flags /*= 0*/)
{
	if (not location)
	{
		return false;
	}

	if (money == 0)
	{
		return true;
	}

	std::vector<ContainerPtr> containers;

	std::multimap<uint32_t, ItemPtr> moneyMap;
	uint64_t moneyCount = 0;

	auto collectCurrency = [&](const ItemPtr& item)
	{
		if (auto container = item->getContainer())
		{
			containers.push_back(container);
		}
		else
		{
			const uint32_t worth = item->getWorth();
			if (worth != 0)
			{
				moneyCount += worth;
				moneyMap.emplace(worth, item);
			}
		}
	};

	if (const auto& tile = location.tile)
	{
		if (const auto& ground = tile->getGround())
		{
			collectCurrency(ground);
		}

		if (const auto& items = tile->getItemList())
		{
			for (auto it = items->getBeginTopItem(), end = items->getEndTopItem(); it != end; ++it)
			{
				collectCurrency(*it);
			}

			for (auto it = items->getBeginDownItem(), end = items->getEndDownItem(); it != end; ++it)
			{
				collectCurrency(*it);
			}
		}
	}
	else if (const auto& player = location.player)
	{
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot)
		{
			if (const auto& item = player->getInventoryItem(static_cast<slots_t>(slot)))
			{
				collectCurrency(item);
			}
		}
	}
	else if (const auto& containerItem = location.containerItem)
	{
		if (const auto container = containerItem->getContainer())
		{
			containers.push_back(container);
		}
	}

	size_t i = 0;
	while (i < containers.size())
	{
		for (const auto container = containers[i++]; auto item : container->getItemList())
		{
			collectCurrency(item);
		}
	}

	if (moneyCount < money)
	{
		return false;
	}

	for (const auto& moneyEntry : moneyMap)
	{
		auto item = moneyEntry.second;
		if (moneyEntry.first < money)
		{
			internalRemoveItem(item);
			money -= moneyEntry.first;
		}
		else if (moneyEntry.first > money)
		{
			const uint32_t worth = moneyEntry.first / item->getItemCount();
			const uint32_t removeCount = std::ceil(money / static_cast<double>(worth));

			addMoney(location, (worth * removeCount) - money, flags);
			internalRemoveItem(item, removeCount);
			break;
		}
		else
		{
			internalRemoveItem(item);
			break;
		}
	}
	return true;
}

void Game::addMoney(const BlackTek::ItemLocation& location, uint64_t money, const uint32_t flags /*= 0*/)
{
	if (money == 0)
	{
		return;
	}

	for (const auto& it : Item::items.currencyItems)
	{
		const uint64_t worth = it.first;

		uint32_t currencyCoins = money / worth;
		if (currencyCoins <= 0)
		{
			continue;
		}

		money -= currencyCoins * worth;
		while (currencyCoins > 0)
		{
			const uint16_t count = std::min<uint32_t>(100, currencyCoins);

			auto remaindItem = Item::CreateItem(it.second, count);

			ReturnValue ret = internalAddItem(location, remaindItem, INDEX_ANYWHERE, flags);
			if (ret != RETURNVALUE_NOERROR)
			{
				TilePtr locationTile;
				if (location.tile)
				{
					locationTile = location.tile;
				}
				else if (location.player)
				{
					locationTile = location.player->getTile();
				}
				else
				{
					locationTile = location.containerItem->getTile();
				}

				internalAddItem({ .tile = locationTile }, remaindItem, INDEX_ANYWHERE, FLAG_NOLIMIT);
			}

			currencyCoins -= count;
		}
	}
}

ItemPtr Game::transformItem(const ItemPtr& item, const uint16_t newId, const int32_t newCount /*= -1*/)
{
	if (item->getID() == newId and (newCount == -1 or (newCount == item->getSubType() and newCount != 0)))
	{ //chargeless item placed on map = infinite
		return item;
	}

	if (item->isAugmented())
	{
		BlackTek::Console::Warn("Attempted to transform augmented item : {}", item->getName());
		return item;
	}

	auto location = item->getLocation();

	if (not location)
	{
		return item->isScriptDetached() ? item : nullptr;
	}

	if (location.containerItem)
	{
		if (auto fromTile = location.containerItem->getTile())
		{
			if (const auto browseContainer = GetBrowseContainer(fromTile); browseContainer and browseContainer == location.containerItem->getContainer())
			{
				location = { .tile = fromTile };
			}
		}
	}

	ContainerPtr container = location.containerItem ? location.containerItem->getContainer() : nullptr;
	if (not container and not location.tile and not location.player)
	{
		return item;
	}

	int32_t itemIndex = -1;
	if (container)
	{
		itemIndex = container->getItemIndex(item);
	}
	else if (location.tile)
	{
		itemIndex = location.tile->getItemStackIndex(item);
	}
	else if (location.player)
	{
		itemIndex = location.player->getItemSlotIndex(item);
	}

	if (itemIndex == -1)
	{
		return item;
	}

	if (not item->canTransform())
	{
		return item;
	}

	const ItemType& newType = Item::items[newId];
	if (newType.getID() == 0)
	{
		return item;
	}

	if (auto holder = item->getHoldingPlayer())
	{
		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(holder->getPosition()))
			spawnOverlay->Trigger(holder, Zones::SpawnTrigger::Transform);
	}

	const ItemType& curType = Item::items[item->getID()];
	if (location.tile and curType.alwaysOnTop != newType.alwaysOnTop)
	{
		//This only occurs when you transform items on tiles from a downItem to a topItem (or vice versa)
		//Remove the old, and add the new
		location.tile->removeItem(item, item->getItemCount());
		location.tile->notifyItemRemoved(item, location, itemIndex);

		item->setID(newId);
		if (newCount != -1)
		{
			item->setSubType(newCount);
		}

		location.tile->addItem(item);

		auto newLocation = item->getLocation();
		if (not newLocation)
		{
			// ReleaseItem(item);
			return nullptr;
		}

		if (newLocation.tile)
		{
			newLocation.tile->notifyItemAdded(item, location, newLocation.tile->getItemStackIndex(item));
		}
		return item;
	}

	if (curType.type == newType.type)
	{
		//Both items has the same type so we can safely change id/subtype
		if (newCount == 0 and (item->isStackable() or item->hasAttribute(ITEM_ATTRIBUTE_CHARGES)))
		{
			if (item->isStackable())
			{
				internalRemoveItem(item);
				return nullptr;
			}
			else
			{
				int32_t newItemId = newId;
				if (curType.getID() == newType.getID())
				{
					newItemId = item->getDecayTo();
				}

				if (newItemId < 0)
				{
					internalRemoveItem(item);
					return nullptr;
				}
				else if (newItemId != newId)
				{
					//Replacing the the old item with the new while maintaining the old position
					ItemPtr newItem = Item::CreateItem(newItemId, 1);
					if (newItem == nullptr)
					{
						return nullptr;
					}

					if (container)
					{
						container->replaceItem(itemIndex, newItem);
						container->notifyItemAdded(newItem, {}, itemIndex);
						item->clearParent();
						container->notifyItemRemoved(item, {}, itemIndex);
					}
					else if (location.tile)
					{
						location.tile->replaceItem(itemIndex, newItem);
						location.tile->notifyItemAdded(newItem, location, itemIndex);
						item->clearParent();
						location.tile->notifyItemRemoved(item, location, itemIndex);
					}
					else
					{
						location.player->replaceInventoryItem(itemIndex, newItem);
						location.player->notifyItemAdded(newItem, location, itemIndex);
						item->clearParent();
						location.player->notifyItemRemoved(item, location, itemIndex);
					}
					// ReleaseItem(item);
					return newItem;
				}
				else
				{
					return transformItem(item, newItemId);
				}
			}
		}
		else
		{
			if (container)
			{
				container->notifyItemRemoved(item, {}, itemIndex);
			}
			else if (location.tile)
			{
				location.tile->notifyItemRemoved(item, location, itemIndex);
			}
			else
			{
				location.player->notifyItemRemoved(item, location, itemIndex);
			}

			uint16_t itemId = item->getID();
			int32_t count = item->getSubType();

			if (curType.getID() != newType.getID())
			{
				if (newType.group != curType.group)
				{
					item->setDefaultSubtype();
				}

				itemId = newId;
			}

			if (newCount != -1 and newType.hasSubType())
			{
				count = newCount;
			}

			if (container)
			{
				container->updateItem(item, itemId, count);
				container->notifyItemAdded(item, {}, itemIndex);
			}
			else if (location.tile)
			{
				location.tile->updateItem(item, itemId, count);
				location.tile->notifyItemAdded(item, location, itemIndex);
			}
			else
			{
				location.player->updateInventoryItem(item, itemId, count);
				location.player->notifyItemAdded(item, location, itemIndex);
			}
			return item;
		}
	}

	//Replacing the old item with the new while maintaining the old position
	ItemPtr newItem;
	if (newCount == -1)
	{
		newItem = Item::CreateItem(newId);
	}
	else
	{
		newItem = Item::CreateItem(newId, newCount);
	}

	if (newItem == nullptr)
	{
		return nullptr;
	}

	if (container)
	{
		container->replaceItem(itemIndex, newItem);
		container->notifyItemAdded(newItem, {}, itemIndex);
		item->clearParent();
		container->notifyItemRemoved(item, {}, itemIndex);
	}
	else if (location.tile)
	{
		location.tile->replaceItem(itemIndex, newItem);
		location.tile->notifyItemAdded(newItem, location, itemIndex);
		item->clearParent();
		location.tile->notifyItemRemoved(item, location, itemIndex);
	}
	else
	{
		location.player->replaceInventoryItem(itemIndex, newItem);
		location.player->notifyItemAdded(newItem, location, itemIndex);
		item->clearParent();
		location.player->notifyItemRemoved(item, location, itemIndex);
	}
	// ReleaseItem(item);

	if (newItem->getDuration() > 0)
	{
		if (newItem->getDecaying() != DECAYING_TRUE)
		{
			newItem->setDecaying(DECAYING_TRUE);
            const auto& item_type = Item::items[newItem->getID()];
			const uint32_t duration = newItem->getDuration();
			const int64_t call_time = Expirable::Now();
			const int64_t expiration = duration + call_time;
			auto expirable_data = Expirable(newItem, expiration, call_time);

			// Equippable expirable
            if (item_type.resumable)
			{
                g_game.equipped_decay_precache.push_back(std::move(expirable_data));
				return newItem;
			}
			g_game.map_decay_precache.push_back(expirable_data);
			return newItem;
		}
	}

	return newItem;
}

ReturnValue Game::internalTeleport(const CreaturePtr& creature, const Position& newPos, bool pushMove/* = true*/, uint32_t flags /*= 0*/)
{
	if (newPos == creature->getPosition())
	{
		return RETURNVALUE_NOERROR;
	}
	else if (creature->isRemoved())
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const TilePtr toTile = map.getTile(newPos);
	if (not toTile)
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	ReturnValue ret = RETURNVALUE_NOERROR;
	if (creature->getCreatureSubType() == CreatureSubType::Player)
	{
		ret = toTile->canEnter(std::static_pointer_cast<Player>(creature), FLAG_NOLIMIT);
	}
	else if (creature->getCreatureSubType() == CreatureSubType::Monster)
	{
		ret = toTile->canEnter(std::static_pointer_cast<Monster>(creature), FLAG_NOLIMIT);
	}
	else if (creature->getCreatureSubType() == CreatureSubType::Npc)
	{
		ret = toTile->canEnter(std::static_pointer_cast<Npc>(creature), FLAG_NOLIMIT);
	}

	if (ret != RETURNVALUE_NOERROR)
	{
		return ret;
	}

	auto movingCreature = creature;
	map.moveCreature(movingCreature, toTile, not pushMove);
	return RETURNVALUE_NOERROR;
}

ReturnValue Game::internalTeleport(const ItemPtr& item, const Position& newPos, bool pushMove/* = true*/, uint32_t flags /*= 0*/)
{
	if (newPos == item->getPosition())
	{
		return RETURNVALUE_NOERROR;
	}
	else if (item->isRemoved())
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const TilePtr toTile = map.getTile(newPos);
	if (not toTile)
	{
		return RETURNVALUE_NOTPOSSIBLE;
	}

	return internalMoveItem(item->getLocation(), { .tile = toTile }, INDEX_ANYWHERE, item, item->getItemCount(), std::nullopt, flags);
}

ItemPtr searchForItem(const ContainerPtr& container, const uint16_t itemId)
{
	for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
		if ((*it)->getID() == itemId) {
			return *it;
		}
	}

	return nullptr;
}

slots_t getSlotType(const ItemType& it)
{
	slots_t slot = CONST_SLOT_RIGHT;
	if (it.weaponType != WeaponType_t::WEAPON_SHIELD) {
		int32_t slotPosition = it.slotPosition;

		if (slotPosition & SLOTP_HEAD) {
			slot = CONST_SLOT_HEAD;
		} else if (slotPosition & SLOTP_NECKLACE) {
			slot = CONST_SLOT_NECKLACE;
		} else if (slotPosition & SLOTP_ARMOR) {
			slot = CONST_SLOT_ARMOR;
		} else if (slotPosition & SLOTP_LEGS) {
			slot = CONST_SLOT_LEGS;
		} else if (slotPosition & SLOTP_FEET) {
			slot = CONST_SLOT_FEET;
		} else if (slotPosition & SLOTP_RING) {
			slot = CONST_SLOT_RING;
		} else if (slotPosition & SLOTP_AMMO) {
			slot = CONST_SLOT_AMMO;
		} else if (slotPosition & SLOTP_TWO_HAND || slotPosition & SLOTP_LEFT) {
			slot = CONST_SLOT_LEFT;
		}
	}

	return slot;
}

//Implementation of player invoked events
void Game::playerEquipItem(const uint32_t playerId, const uint16_t spriteId)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto item = player->getInventoryItem(CONST_SLOT_BACKPACK);
	if (!item) {
		return;
	}

	const auto backpack = item->getContainer();
	if (!backpack) {
		return;
	}

	const ItemType& it = Item::items.getItemType(spriteId);
	const slots_t slot = getSlotType(it);

	const auto slotItem = player->getInventoryItem(slot);
	const auto equipItem = searchForItem(backpack, it.getID());

	Position fromPos, toPos;
	uint8_t fromStackPos, toStackPos;
	if (slotItem) {
		internalGetPosition(slotItem, toPos, toStackPos);
	}

	if (equipItem) {
		internalGetPosition(equipItem, fromPos, fromStackPos);
	}

	if (slotItem && slotItem->getID() == it.getID() && (!it.stackable || slotItem->getItemCount() == 100 || !equipItem)) {
		internalMoveItem(slotItem->getLocation(), { .player = player }, CONST_SLOT_WHEREEVER, slotItem, slotItem->getItemCount(), std::nullopt, 0, player, nullptr, &fromPos, &toPos);
	} else if (equipItem) {
		internalMoveItem(equipItem->getLocation(), { .player = player }, slot, equipItem, equipItem->getItemCount(), std::nullopt, 0, player, nullptr, &fromPos, &toPos);
	}
}

void Game::playerMove(const uint32_t playerId, const Direction direction)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (player->isMovementBlocked()) {
		player->sendCancelWalk();
		return;
	}

	player->resetIdleTime();
	player->setNextWalkActionTask(nullptr);

	player->startAutoWalk(direction);
}

// for account manager
void Game::playerCancelMove(uint32_t playerId)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->sendCancelWalk();
}

bool Game::playerBroadcastMessage(const PlayerPtr& player, const std::string& text) const
{
	if (not player->hasFlag(PlayerFlag_CanBroadcast))
		return false;

	BlackTek::Console::Player::Info("> {} broadcasted: {}.", player->getName(), text);

	for (const auto& val : players | std::views::values)
		val->sendPrivateMessage(player, TALKTYPE_BROADCAST, text);

	return true;
}

void Game::playerCreatePrivateChannel(const uint32_t playerId)
{
	const auto& player = getPlayerByID(playerId);

	if (not player or not player->isPremium())
		return;

	ChatChannel* channel = g_chat->createChannel(player, CHANNEL_PRIVATE);

	if (not channel or not channel->addUser(player))
		return;

	player->sendCreatePrivateChannel(channel->getId(), channel->getName());
}

void Game::playerChannelInvite(const uint32_t playerId, const std::string& name)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	PrivateChatChannel* channel = g_chat->getPrivateChannel(player);
	if (!channel) {
		return;
	}

	const auto invitePlayer = getPlayerByName(name);
	if (!invitePlayer) {
		return;
	}

	if (player == invitePlayer) {
		return;
	}

	channel->invitePlayer(player, invitePlayer);
}

void Game::playerChannelExclude(const uint32_t playerId, const std::string& name)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	PrivateChatChannel* channel = g_chat->getPrivateChannel(player);
	if (!channel) {
		return;
	}

	const auto excludePlayer = getPlayerByName(name);
	if (!excludePlayer) {
		return;
	}

	if (player == excludePlayer) {
		return;
	}

	channel->excludePlayer(player, excludePlayer);
}

void Game::playerRequestChannels(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->sendChannelsDialog();
}

void Game::playerOpenChannel(const uint32_t playerId, uint16_t channelId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	ChatChannel* channel = g_chat->addUserToChannel(player, channelId);
	if (!channel) {
		return;
	}

	const InvitedMap* invitedUsers = channel->getInvitedUsers();
	const UsersMap* users;
	if (!channel->isPublicChannel()) {
		users = &channel->getUsers();
	} else {
		users = nullptr;
	}

	player->sendChannel(channel->getId(), channel->getName(), users, invitedUsers);
}

void Game::playerCloseChannel(const uint32_t playerId, uint16_t channelId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	g_chat->removeUserFromChannel(player, channelId);
}

void Game::playerOpenPrivateChannel(const uint32_t playerId, std::string receiver)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!IOLoginData::formatPlayerName(receiver)) {
		player->sendCancelMessage("A player with this name does not exist.");
		return;
	}

	if (player->getName() == receiver) {
		player->sendCancelMessage("You cannot set up a private message channel with yourself.");
		return;
	}

	player->sendOpenPrivateChannel(receiver);
}

void Game::playerCloseNpcChannel(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	SpectatorVec spectators;
	map.getSpectators(spectators, player->getPosition());
	for (const auto spectator : spectators) {
		if (const auto npc = spectator->getNpc()) {
			npc->onPlayerCloseChannel(player);
		}
	}
}

void Game::playerReceivePing(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->receivePing();
}

void Game::playerReceivePingBack(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->sendPingBack();
}

void Game::playerAutoWalk(const uint32_t playerId, const std::vector<Direction>& listDir)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->resetIdleTime();
	player->startAutoWalk(listDir);
}

void Game::playerStopAutoWalk(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->stopWalk();
}

void Game::playerUseItemEx(const uint32_t playerId, const Position& fromPos, const uint8_t fromStackPos, const uint16_t fromSpriteId,
                           const Position& toPos, const uint8_t toStackPos, const uint16_t toSpriteId)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const bool isHotkey = (fromPos.x == 0xFFFF && fromPos.y == 0 && fromPos.z == 0);
	if (isHotkey && !g_config.GetBoolean(ConfigManager::AIMBOT_HOTKEY_ENABLED)) {
		return;
	}

	const auto item = resolveItem(player, fromPos, fromStackPos, fromSpriteId, STACKPOS_USEITEM);
	if (not item)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (item->getID() != fromSpriteId)
	{
		player->sendCancelMessage(RETURNVALUE_CANNOTUSETHISOBJECT);
		return;
	}

	Position walkToPos = fromPos;
	ReturnValue ret = g_itemEvents->canUse(player, fromPos);
	if (ret == RETURNVALUE_NOERROR) {
		ret = g_itemEvents->canUse(player, toPos, item);
		if (ret == RETURNVALUE_TOOFARAWAY) {
			walkToPos = toPos;
		}
	}

	if (ret != RETURNVALUE_NOERROR) {
		if (ret == RETURNVALUE_TOOFARAWAY) {
			Position itemPos = fromPos;
			uint8_t itemStackPos = fromStackPos;

			if (fromPos.x != 0xFFFF && toPos.x != 0xFFFF && Position::areInRange<1, 1, 0>(fromPos, player->getPosition()) &&
			        !Position::areInRange<1, 1, 0>(fromPos, toPos)) {
				ItemPtr moveItem = nullptr;

				ret = internalMoveItem(item->getLocation(), { .player = player }, INDEX_ANYWHERE, item, item->getItemCount(), std::ref(moveItem), 0, player, nullptr, &fromPos, &toPos);
				if (ret != RETURNVALUE_NOERROR) {
					player->sendCancelMessage(ret);
					return;
				}

				if (!moveItem) {
					// to-do put a logger here, as this should never happen.
					player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
					return;
				}

				//changing the position since its now in the inventory of the player
				internalGetPosition(moveItem, itemPos, itemStackPos);
			}

			std::vector<Direction> listDir;
			if (player->getPathTo(walkToPos, listDir, 0, 1, true, true)) {
				playerAutoWalk(player->getID(), listDir);
				SchedulerTask* task = createSchedulerTask(RANGE_USE_ITEM_EX_INTERVAL, [=, this]() {
					playerUseItemEx(playerId, itemPos, itemStackPos, fromSpriteId, toPos, toStackPos, toSpriteId);
					});
				player->setNextWalkActionTask(task);
			} else {
				player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
			}
			return;
		}

		player->sendCancelMessage(ret);
		return;
	}

	if (!player->canDoAction()) {
		const uint32_t delay = player->getNextActionTime();
		SchedulerTask* task = createSchedulerTask(delay, [=, this]() {
			playerUseItemEx(playerId, fromPos, fromStackPos, fromSpriteId, toPos, toStackPos, toSpriteId);
			});
		player->setNextActionTask(task);
		return;
	}

	player->resetIdleTime();
	player->setNextActionTask(nullptr);

	if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(player->getPosition()))
		spawnOverlay->Trigger(player, Zones::SpawnTrigger::Use);

	g_itemEvents->useItemEx(player, fromPos, toPos, toStackPos, item, isHotkey);
}

void Game::playerUseItem(const uint32_t playerId, const Position& pos, const uint8_t stackPos,
                         const uint8_t index, const uint16_t spriteId)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const bool isHotkey = (pos.x == 0xFFFF && pos.y == 0 && pos.z == 0);
	if (isHotkey && !g_config.GetBoolean(ConfigManager::AIMBOT_HOTKEY_ENABLED)) {
		return;
	}

	const auto item = resolveItem(player, pos, stackPos, spriteId, STACKPOS_USEITEM);
	if (not item)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (item->getID() != spriteId)
	{
		player->sendCancelMessage(RETURNVALUE_CANNOTUSETHISOBJECT);
		return;
	}

	if (ReturnValue ret = g_itemEvents->canUse(player, pos); ret != RETURNVALUE_NOERROR) {
		if (ret == RETURNVALUE_TOOFARAWAY) {
			if (std::vector<Direction> listDir; player->getPathTo(pos, listDir, 0, 1, true, true)) {
				playerAutoWalk(player->getID(), listDir);
				SchedulerTask* task = createSchedulerTask(RANGE_USE_ITEM_INTERVAL, [=, this]() { playerUseItem(playerId, pos, stackPos, index, spriteId); });
				player->setNextWalkActionTask(task);
				return;
			}

			ret = RETURNVALUE_THEREISNOWAY;
		}

		player->sendCancelMessage(ret);
		return;
	}

	if (!player->canDoAction()) {
		const uint32_t delay = player->getNextActionTime();
		SchedulerTask* task = createSchedulerTask(delay, [=, this]() { playerUseItem(playerId, pos, stackPos, index, spriteId); });
		player->setNextActionTask(task);
		return;
	}

	player->resetIdleTime();
	player->setNextActionTask(nullptr);

	if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(player->getPosition()))
		spawnOverlay->Trigger(player, Zones::SpawnTrigger::Use);

	g_itemEvents->useItem(player, pos, index, item, isHotkey);
}

void Game::playerUseWithCreature(const uint32_t playerId, const Position& fromPos, const uint8_t fromStackPos, const uint32_t creatureId, const uint16_t spriteId)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto creature = getCreatureByID(creatureId);
	if (!creature) {
		return;
	}
	if (!Position::areInRange<7, 5, 0>(creature->getPosition(), player->getPosition())) {
		return;
	}

	const bool isHotkey = (fromPos.x == 0xFFFF && fromPos.y == 0 && fromPos.z == 0);
	if (!g_config.GetBoolean(ConfigManager::AIMBOT_HOTKEY_ENABLED)) {
		if (creature->getPlayer() || isHotkey) {
			player->sendCancelMessage(RETURNVALUE_DIRECTPLAYERSHOOT);
			return;
		}
	}

	const auto item = resolveItem(player, fromPos, fromStackPos, spriteId, STACKPOS_USEITEM);
	if (not item)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (item->getID() != spriteId)
	{
		player->sendCancelMessage(RETURNVALUE_CANNOTUSETHISOBJECT);
		return;
	}

	const Position toPos = creature->getPosition();
	Position walkToPos = fromPos;
	ReturnValue ret = g_itemEvents->canUse(player, fromPos);
	if (ret == RETURNVALUE_NOERROR) {
		ret = g_itemEvents->canUse(player, toPos, item);
		if (ret == RETURNVALUE_TOOFARAWAY) {
			walkToPos = toPos;
		}
	}

	if (ret != RETURNVALUE_NOERROR) {
		if (ret == RETURNVALUE_TOOFARAWAY) {
			Position itemPos = fromPos;
			uint8_t itemStackPos = fromStackPos;

			if (fromPos.x != 0xFFFF && Position::areInRange<1, 1, 0>(fromPos, player->getPosition()) && !Position::areInRange<1, 1, 0>(fromPos, toPos)) {
				ItemPtr moveItem = nullptr;

				ret = internalMoveItem(item->getLocation(), { .player = player }, INDEX_ANYWHERE, item, item->getItemCount(), std::ref(moveItem), 0, player, nullptr, &fromPos, &toPos);
				if (ret != RETURNVALUE_NOERROR) {
					player->sendCancelMessage(ret);
					return;
				}

				//changing the position since its now in the inventory of the player
				internalGetPosition(moveItem, itemPos, itemStackPos);
			}

			if (std::vector<Direction> listDir; player->getPathTo(walkToPos, listDir, 0, 1, true, true)) {
				playerAutoWalk(player->getID(), listDir);
				SchedulerTask* task = createSchedulerTask(RANGE_USE_WITH_CREATURE_INTERVAL, [=, this]() {
					playerUseWithCreature(playerId, itemPos, itemStackPos, creatureId, spriteId);
					});
				player->setNextWalkActionTask(task);
			} else {
				player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
			}
			return;
		}

		player->sendCancelMessage(ret);
		return;
	}

	if (!player->canDoAction()) {
		const uint32_t delay = player->getNextActionTime();
		SchedulerTask* task = createSchedulerTask(delay, [=, this]() { playerUseWithCreature(playerId, fromPos, fromStackPos, creatureId, spriteId); });
		player->setNextActionTask(task);
		return;
	}

	player->resetIdleTime();
	player->setNextActionTask(nullptr);

	g_itemEvents->useItemEx(player, fromPos, creature->getPosition(), creature->getTile()->getCreatureStackIndex(creature), item, isHotkey, creature);
}

void Game::playerCloseContainer(const uint32_t playerId, const uint8_t cid)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->closeContainer(cid);
	player->sendCloseContainer(cid);
}

ContainerPtr Game::GetBrowseContainer(const TilePtr& tile) const noexcept
{
	if (const auto it = browseFields.find(tile); it != browseFields.end())
	{
		return it->second.lock();
	}

	return nullptr;
}

void Game::playerMoveUpContainer(const uint32_t playerId, uint8_t cid)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto container = player->getContainerByID(cid);
	if (!container) {
		return;
	}

	auto ownerItem = container->getOwner();
	ContainerPtr parentContainer;
	if (container->getContainerSubType() != ContainerSubType::Inbox)
	{
		if (auto containerParentItem = ownerItem->getContainerParent())
		{
			parentContainer = containerParentItem->getContainer();
		}
	}
	if (!parentContainer) {
		const auto tile = container->getOwner()->getTile();
		if (!tile) {
			return;
		}

		if (!g_events->eventPlayerOnBrowseField(player, tile->getPosition())) {
			return;
		}

		parentContainer = GetBrowseContainer(tile);

		if (not parentContainer)
		{
			auto browseItem = std::make_shared<Item>(ITEM_BROWSEFIELD);
			browseItem->attachContainer(30, false, true);
			browseItem->setTileParent(tile);
			parentContainer = browseItem->getContainer();
			browseFields[tile] = parentContainer;
			parentContainer->setParentToTileItems(tile);
		}
	}

	player->addContainer(cid, parentContainer);
	player->sendContainer(cid, parentContainer, parentContainer->hasParent(), player->getContainerIndex(cid));
}

void Game::playerUpdateContainer(const uint32_t playerId, uint8_t cid)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	auto container = player->getContainerByID(cid);
	if (!container) {
		return;
	}

	player->sendContainer(cid, container, container->hasParent(), player->getContainerIndex(cid));
}

void Game::playerRotateItem(const uint32_t playerId, const Position& pos, const uint8_t stackPos, const uint16_t spriteId)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto item = resolveItem(player, pos, stackPos, 0, STACKPOS_TOPDOWN_ITEM);
	if (not item)
	{
		return;
	}

	if (item->getID() != spriteId or not item->isRotatable() or item->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID))
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (pos.x != 0xFFFF && !Position::areInRange<1, 1, 0>(pos, player->getPosition())) {
		if (std::vector<Direction> listDir; player->getPathTo(pos, listDir, 0, 1, true, true)) {
			playerAutoWalk(player->getID(), listDir);
			SchedulerTask* task = createSchedulerTask(RANGE_ROTATE_ITEM_INTERVAL, [=, this]() { playerRotateItem(playerId, pos, stackPos, spriteId); });
			player->setNextWalkActionTask(task);
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	if (const uint16_t newId = Item::items[item->getID()].rotateTo; newId != 0) {
		g_events->eventPlayerOnRotateItem(player, item);
	}
}

void Game::playerWriteItem(const uint32_t playerId, const uint32_t windowTextId, const std::string& text)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	uint16_t maxTextLength = 0;
	uint32_t internalWindowTextId = 0;

	const auto writeItem = player->getWriteItem(internalWindowTextId, maxTextLength);
	if (text.length() > maxTextLength || windowTextId != internalWindowTextId) {
		return;
	}

	if (!writeItem || writeItem->isRemoved()) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (const auto& owner = writeItem->getHoldingPlayer(); owner and owner != player)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (!Position::areInRange<1, 1, 0>(writeItem->getPosition(), player->getPosition())) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	for (const auto creatureEvent : player->getCreatureEvents(CREATURE_EVENT_TEXTEDIT)) {
		if (!creatureEvent->executeTextEdit(player, writeItem, text)) {
			player->setWriteItem(nullptr);
			return;
		}
	}

	if (!text.empty()) {
		if (writeItem->getText() != text) {
			writeItem->setText(text);
			writeItem->setWriter(player->getName());
			writeItem->setDate(time(nullptr));
		}
	} else {
		writeItem->resetText();
		writeItem->resetWriter();
		writeItem->resetDate();
	}

	uint16_t newId = Item::items[writeItem->getID()].writeOnceItemId;
	if (newId != 0) {
		transformItem(writeItem, newId);
	}

	player->setWriteItem(nullptr);
}

void Game::playerBrowseField(const uint32_t playerId, const Position& pos)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const Position& playerPos = player->getPosition();
	if (playerPos.z != pos.z) {
		player->sendCancelMessage(playerPos.z > pos.z ? RETURNVALUE_FIRSTGOUPSTAIRS : RETURNVALUE_FIRSTGODOWNSTAIRS);
		return;
	}

	if (!Position::areInRange<1, 1>(playerPos, pos)) {
		if (std::vector<Direction> listDir; player->getPathTo(pos, listDir, 0, 1, true, true)) {
			playerAutoWalk(player->getID(), listDir);
			SchedulerTask* task = createSchedulerTask(RANGE_BROWSE_FIELD_INTERVAL, [=, this]() { playerBrowseField(playerId, pos); });
			player->setNextWalkActionTask(task);
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	const auto tile = map.getTile(pos);
	if (!tile) {
		return;
	}

	if (!g_events->eventPlayerOnBrowseField(player, pos)) {
		return;
	}

	ContainerPtr container = GetBrowseContainer(tile);

	if (not container)
	{
		auto browseItem = std::make_shared<Item>(ITEM_BROWSEFIELD);
		browseItem->attachContainer(30, false, true);
		browseItem->setTileParent(tile);
		container = browseItem->getContainer();
		browseFields[tile] = container;
		container->setParentToTileItems(tile);
	}

	const uint8_t dummyContainerId = 0xF - ((pos.x % 3) * 3 + (pos.y % 3));
	if (const auto openContainer = player->getContainerByID(dummyContainerId)) {
		player->onCloseContainer(openContainer);
		player->closeContainer(dummyContainerId);
	} else {
		player->addContainer(dummyContainerId, container);
		player->sendContainer(dummyContainerId, container, false, 0);
	}
}

void Game::playerSeekInContainer(const uint32_t playerId, uint8_t containerId, uint16_t index)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto container = player->getContainerByID(containerId);
	if (!container || !container->hasPagination()) {
		return;
	}

	if ((index % container->capacity()) != 0 || index >= container->size()) {
		return;
	}

	player->setContainerIndex(containerId, index);
	player->sendContainer(containerId, container, container->hasParent(), index);
}

void Game::playerUpdateHouseWindow(const uint32_t playerId, const uint8_t listId, const uint32_t windowTextId, const std::string& text)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	uint32_t internalWindowTextId;
	uint32_t internalListId;

	auto house = player->getEditHouse(internalWindowTextId, internalListId);
	if (house && house->canEditAccessList(internalListId, player) && internalWindowTextId == windowTextId && listId == 0) {
		house->setAccessList(internalListId, text);
	}

	player->setEditHouse(nullptr);
}

void Game::playerWrapItem(const uint32_t playerId, const Position& position, const uint8_t stackPos, const uint16_t spriteId)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto item = resolveItem(player, position, stackPos, 0, STACKPOS_TOPDOWN_ITEM);
	if (not item)
	{
		return;
	}

	if (item->getID() != spriteId or not item->hasAttribute(ITEM_ATTRIBUTE_WRAPID) or item->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID))
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (position.x != 0xFFFF && !Position::areInRange<1, 1, 0>(position, player->getPosition())) {
		if (std::vector<Direction> listDir; player->getPathTo(position, listDir, 0, 1, true, true)) {
			playerAutoWalk(player->getID(), listDir);
			const auto task = createSchedulerTask(RANGE_WRAP_ITEM_INTERVAL, [=, this]() { playerWrapItem(playerId, position, stackPos, spriteId); });
			player->setNextWalkActionTask(task);
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	g_events->eventPlayerOnWrapItem(player, item);
}

void Game::playerRequestTrade(const uint32_t playerId, const Position& pos, uint8_t stackPos,
                              const uint32_t tradePlayerId, const uint16_t spriteId)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (Zones::ZoneManager::HasWorldFlag(player->getPosition(), Zones::ZoneFlag::NoTrading))
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	const auto tradePartner = getPlayerByID(tradePlayerId);
	if (!tradePartner || tradePartner == player) {
		player->sendCancelMessage("Select a player to trade with.");
		return;
	}

	if (Zones::ZoneManager::HasWorldFlag(tradePartner->getPosition(), Zones::ZoneFlag::NoTrading))
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (!Position::areInRange<2, 2, 0>(tradePartner->getPosition(), player->getPosition())) {
		player->sendCancelMessage(RETURNVALUE_DESTINATIONOUTOFREACH);
		return;
	}

	if (!canThrowObjectTo(tradePartner->getPosition(), player->getPosition(), true, true)) {
		player->sendCancelMessage(RETURNVALUE_CANNOTTHROW);
		return;
	}

	auto tradeItem = resolveItem(player, pos, stackPos, 0, STACKPOS_TOPDOWN_ITEM);
	if (not tradeItem)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (tradeItem->getID() != spriteId || !tradeItem->isPickupable() || tradeItem->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (g_config.GetBoolean(ConfigManager::ONLY_INVITED_CAN_MOVE_HOUSE_ITEMS)) {
		if (const auto groundTile = tradeItem->getTile(); groundTile and groundTile->isHouseTile())
		{
			ItemPtr topContainerItem = tradeItem;
			while (auto containerOwner = topContainerItem->getContainerParent())
			{
				topContainerItem = containerOwner;
			}

			const bool topParentIsPlayer = (topContainerItem->getLocation().player == player);
			if (not topParentIsPlayer and not groundTile->getHouse()->isInvited(player))
			{
				player->sendCancelMessage(RETURNVALUE_PLAYERISNOTINVITED);
				return;
			}
		}
	}

	const Position& playerPosition = player->getPosition();
	const Position& tradeItemPosition = tradeItem->getPosition();
	if (playerPosition.z != tradeItemPosition.z) {
		player->sendCancelMessage(playerPosition.z > tradeItemPosition.z ? RETURNVALUE_FIRSTGOUPSTAIRS : RETURNVALUE_FIRSTGODOWNSTAIRS);
		return;
	}

	if (!Position::areInRange<1, 1>(tradeItemPosition, playerPosition)) {
		if (std::vector<Direction> listDir; player->getPathTo(pos, listDir, 0, 1, true, true)) {
			playerAutoWalk(player->getID(), listDir);
			const auto task = createSchedulerTask(RANGE_REQUEST_TRADE_INTERVAL, [=, this]() {
				playerRequestTrade(playerId, pos, stackPos, tradePlayerId, spriteId);
				});
			player->setNextWalkActionTask(task);
		} else {
			player->sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		}
		return;
	}

	if (const auto tradeItemContainer = tradeItem->getContainer()) {
		for (const auto& key : tradeItems | std::views::keys) {
			const auto item = key;
			if (tradeItem == item) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}

			if (tradeItemContainer->isHoldingItem(item)) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}

			if (const auto container = item->getContainer(); container && container->isHoldingItem(tradeItem)) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}
		}
	} else {
		for (const auto& key : tradeItems | std::views::keys) {
			const auto item = key;
			if (tradeItem == item) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}

			if (const auto container = item->getContainer(); container && container->isHoldingItem(tradeItem)) {
				player->sendCancelMessage("This item is already being traded.");
				return;
			}
		}
	}

	if (const auto tradeContainer = tradeItem->getContainer(); tradeContainer && tradeContainer->getItemHoldingCount() + 1 > 100) {
		player->sendCancelMessage("You can only trade up to 100 objects at once.");
		return;
	}

	if (!g_events->eventPlayerOnTradeRequest(player, tradePartner, tradeItem)) {
		return;
	}

	internalStartTrade(player, tradePartner, tradeItem);
}

bool Game::internalStartTrade(const PlayerPtr& player, const PlayerPtr& tradePartner, const ItemPtr& tradeItem)
{
	if (player->tradeState != TRADE_NONE && !(player->tradeState == TRADE_ACKNOWLEDGE && player->tradePartner == tradePartner)) {
		player->sendCancelMessage(RETURNVALUE_YOUAREALREADYTRADING);
		return false;
	} else if (tradePartner->tradeState != TRADE_NONE && tradePartner->tradePartner != player) {
		player->sendCancelMessage(RETURNVALUE_THISPLAYERISALREADYTRADING);
		return false;
	}

	player->tradePartner = tradePartner;
	player->tradeItem = tradeItem;
	player->tradeState = TRADE_INITIATED;
	tradeItems[tradeItem] = player->getID();

	player->sendTradeItemRequest(player->getName(), tradeItem, true);

	if (tradePartner->tradeState == TRADE_NONE) {
		tradePartner->sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("{:s} wants to trade with you.", player->getName()));
		tradePartner->tradeState = TRADE_ACKNOWLEDGE;
		tradePartner->tradePartner = player;
	} else {
		const auto counterOfferItem = tradePartner->tradeItem;
		player->sendTradeItemRequest(tradePartner->getName(), counterOfferItem, false);
		tradePartner->sendTradeItemRequest(player->getName(), tradeItem, false);
	}

	return true;
}

void Game::playerAcceptTrade(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!(player->getTradeState() == TRADE_ACKNOWLEDGE || player->getTradeState() == TRADE_INITIATED)) {
		return;
	}

	const auto tradePartner = player->tradePartner;
	if (!tradePartner) {
		return;
	}
	player->setTradeState(TRADE_ACCEPT);

	if (tradePartner->getTradeState() == TRADE_ACCEPT) {
		if (!canThrowObjectTo(tradePartner->getPosition(), player->getPosition(), true, true)) {
			internalCloseTrade(player, false);
			player->sendCancelMessage(RETURNVALUE_CANNOTTHROW);
			tradePartner->sendCancelMessage(RETURNVALUE_CANNOTTHROW);
			return;
		}

		const auto playerTradeItem = player->tradeItem;
		const auto partnerTradeItem = tradePartner->tradeItem;

		if (!g_events->eventPlayerOnTradeAccept(player, tradePartner, playerTradeItem, partnerTradeItem)) {
			internalCloseTrade(player, false);
			return;
		}

		player->setTradeState(TRADE_TRANSFER);
		tradePartner->setTradeState(TRADE_TRANSFER);

		auto it = tradeItems.find(playerTradeItem);
		if (it != tradeItems.end()) {
			// ReleaseItem(it->first);
			tradeItems.erase(it);
		}

		it = tradeItems.find(partnerTradeItem);
		if (it != tradeItems.end()) {
			// ReleaseItem(it->first);
			tradeItems.erase(it);
		}

		bool isSuccess = false;

		ReturnValue tradePartnerRet = RETURNVALUE_NOERROR;
		ReturnValue playerRet = RETURNVALUE_NOERROR;

		// if player is trying to trade its own backpack
		if (tradePartner->getInventoryItem(CONST_SLOT_BACKPACK) == partnerTradeItem) {
			tradePartnerRet = (tradePartner->getInventoryItem(getSlotType(Item::items[playerTradeItem->getID()])) ? RETURNVALUE_NOTENOUGHROOM : RETURNVALUE_NOERROR);
		}

		if (player->getInventoryItem(CONST_SLOT_BACKPACK) == playerTradeItem) {
			playerRet = (player->getInventoryItem(getSlotType(Item::items[partnerTradeItem->getID()])) ? RETURNVALUE_NOTENOUGHROOM : RETURNVALUE_NOERROR);
		}

		// both players try to trade equipped backpacks
		if (player->getInventoryItem(CONST_SLOT_BACKPACK) == playerTradeItem && tradePartner->getInventoryItem(CONST_SLOT_BACKPACK) == partnerTradeItem) {
			playerRet = RETURNVALUE_NOTENOUGHROOM;
		}
		
		if (tradePartnerRet == RETURNVALUE_NOERROR && playerRet == RETURNVALUE_NOERROR) {
			tradePartnerRet = internalAddItem({ .player = tradePartner }, playerTradeItem, INDEX_ANYWHERE, FLAG_IGNOREAUTOSTACK, true);
			playerRet = internalAddItem({ .player = player }, partnerTradeItem, INDEX_ANYWHERE, FLAG_IGNOREAUTOSTACK, true);
			if (tradePartnerRet == RETURNVALUE_NOERROR && playerRet == RETURNVALUE_NOERROR) {
				playerRet = internalRemoveItem(playerTradeItem, playerTradeItem->getItemCount(), true);
				tradePartnerRet = internalRemoveItem(partnerTradeItem, partnerTradeItem->getItemCount(), true);
				if (tradePartnerRet == RETURNVALUE_NOERROR && playerRet == RETURNVALUE_NOERROR) {
					const auto playerTradeItemOrigin = playerTradeItem->getLocation();
					ItemPtr transferredItem;

					tradePartnerRet = internalMoveItem(playerTradeItemOrigin, { .player = tradePartner }, INDEX_ANYWHERE, playerTradeItem, playerTradeItem->getItemCount(), std::ref(transferredItem), FLAG_IGNOREAUTOSTACK, nullptr, partnerTradeItem);
					if (tradePartnerRet == RETURNVALUE_NOERROR)
					{
						playerRet = internalMoveItem(partnerTradeItem->getLocation(), { .player = player }, INDEX_ANYWHERE, partnerTradeItem, partnerTradeItem->getItemCount(), std::nullopt, FLAG_IGNOREAUTOSTACK);
						if (playerRet == RETURNVALUE_NOERROR)
						{
							playerTradeItem->onTradeEvent(ON_TRADE_TRANSFER, tradePartner);
							partnerTradeItem->onTradeEvent(ON_TRADE_TRANSFER, player);
							isSuccess = true;
						}
						else if (transferredItem and transferredItem->getLocation())
						{
							const ReturnValue restoreRet = internalMoveItem(transferredItem->getLocation(), playerTradeItemOrigin, INDEX_ANYWHERE, transferredItem, transferredItem->getItemCount(), std::nullopt, FLAG_IGNOREAUTOSTACK);
							if (restoreRet != RETURNVALUE_NOERROR)
							{
								BlackTek::Console::Error("Game::playerAcceptTrade: failed to restore item {} to its owner after the trade partner's item could not be delivered, error: {}", transferredItem->getID(), static_cast<int>(restoreRet));
							}
						}
					}
				}
			}
		}

		if (!isSuccess) {
			std::string errorDescription;

			if (tradePartner->tradeItem) {
				errorDescription = getTradeErrorDescription(tradePartnerRet, playerTradeItem);
				tradePartner->sendTextMessage(MESSAGE_EVENT_ADVANCE, errorDescription);
				tradePartner->tradeItem->onTradeEvent(ON_TRADE_CANCEL, tradePartner);
			}

			if (player->tradeItem) {
				errorDescription = getTradeErrorDescription(playerRet, partnerTradeItem);
				player->sendTextMessage(MESSAGE_EVENT_ADVANCE, errorDescription);
				player->tradeItem->onTradeEvent(ON_TRADE_CANCEL, player);
			}
		}

		g_events->eventPlayerOnTradeCompleted(player, tradePartner, playerTradeItem, partnerTradeItem, isSuccess);

		player->setTradeState(TRADE_NONE);
		player->tradeItem = nullptr;
		player->tradePartner = nullptr;
		player->sendTradeClose();

		tradePartner->setTradeState(TRADE_NONE);
		tradePartner->tradeItem = nullptr;
		tradePartner->tradePartner = nullptr;
		tradePartner->sendTradeClose();
	}
}

std::string Game::getTradeErrorDescription(const ReturnValue ret, const ItemPtr& item)
{
	if (item) {
		if (ret == RETURNVALUE_NOTENOUGHCAPACITY) {
			return fmt::format("You do not have enough capacity to carry {:s}.\n {:s}", item->isStackable() && item->getItemCount() > 1 ? "these objects" : "this object", item->getWeightDescription());
		} else if (ret == RETURNVALUE_NOTENOUGHROOM || ret == RETURNVALUE_CONTAINERNOTENOUGHROOM) {
			return fmt::format("You do not have enough room to carry {:s}.", item->isStackable() && item->getItemCount() > 1 ? "these objects" : "this object");
		}
	}
	return "Trade could not be completed.";
}

void Game::playerLookInTrade(const uint32_t playerId, const bool lookAtCounterOffer, uint8_t index)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto tradePartner = player->tradePartner;
	if (!tradePartner) {
		return;
	}

	ItemPtr tradeItem;
	if (lookAtCounterOffer) {
		tradeItem = tradePartner->getTradeItem();
	} else {
		tradeItem = player->getTradeItem();
	}

	if (!tradeItem) {
		return;
	}

	const Position& playerPosition = player->getPosition();
	const Position& tradeItemPosition = tradeItem->getPosition();

	int32_t lookDistance = std::max<int32_t>(Position::getDistanceX(playerPosition, tradeItemPosition),
	                                         Position::getDistanceY(playerPosition, tradeItemPosition));
	if (index == 0) {
		g_events->eventPlayerOnLookInTrade(player, tradePartner, tradeItem, lookDistance);
		return;
	}

	const auto tradeContainer = tradeItem->getContainer();
	if (!tradeContainer) {
		return;
	}

	std::vector<ContainerPtr> containers {tradeContainer};
	size_t i = 0;
	while (i < containers.size()) {
		for (const auto container = containers[i++]; const auto item : container->getItemList()) {
			if (auto tmpContainer = item->getContainer()) {
				containers.push_back(tmpContainer);
			}

			if (--index == 0) {
				g_events->eventPlayerOnLookInTrade(player, tradePartner, item, lookDistance);
				return;
			}
		}
	}
}

void Game::playerCloseTrade(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	internalCloseTrade(player);
}

void Game::internalCloseTrade(const PlayerPtr& player, const bool sendCancel/* = true*/)
{
	auto tradePartner = player->tradePartner;
	if ((tradePartner && tradePartner->getTradeState() == TRADE_TRANSFER) || player->getTradeState() == TRADE_TRANSFER) {
		return;
	}

	if (player->getTradeItem()) {
		if (const auto it = tradeItems.find(player->getTradeItem()); it != tradeItems.end()) {
			// ReleaseItem(it->first);
			tradeItems.erase(it);
		}

		player->tradeItem->onTradeEvent(ON_TRADE_CANCEL, player);
		player->tradeItem = nullptr;
	}

	player->setTradeState(TRADE_NONE);
	player->tradePartner = nullptr;

	if (sendCancel) {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, "Trade cancelled.");
	}
	player->sendTradeClose();

	if (tradePartner) {
		if (tradePartner->getTradeItem()) {
			if (const auto it = tradeItems.find(tradePartner->getTradeItem()); it != tradeItems.end()) {
				// ReleaseItem(it->first);
				tradeItems.erase(it);
			}

			tradePartner->tradeItem->onTradeEvent(ON_TRADE_CANCEL, tradePartner);
			tradePartner->tradeItem = nullptr;
		}

		tradePartner->setTradeState(TRADE_NONE);
		tradePartner->tradePartner = nullptr;

		if (sendCancel) {
			tradePartner->sendTextMessage(MESSAGE_STATUS_SMALL, "Trade cancelled.");
		}
		tradePartner->sendTradeClose();
	}
}

void Game::playerPurchaseItem(const uint32_t playerId, const uint16_t spriteId, const uint8_t count, uint8_t amount,
                              bool ignoreCap/* = false*/, bool inBackpacks/* = false*/)
{
	if (amount == 0 || amount > 100) {
		return;
	}

	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	int32_t onBuy, onSell;

	auto merchant = player->getShopOwner(onBuy, onSell);
	if (!merchant) {
		return;
	}

	const ItemType& it = Item::items.getItemType(spriteId);
	if (it.getID() == 0) {
		return;
	}

	uint8_t subType;
	if (it.isSplash() || it.isFluidContainer()) {
		subType = clientFluidToServer(count);
	} else {
		subType = count;
	}

	if (!player->hasShopItemForSale(it.getID(), subType)) {
		return;
	}

	merchant->onPlayerTrade(player, onBuy, it.getID(), subType, amount, ignoreCap, inBackpacks);
}

void Game::playerSellItem(const uint32_t playerId, const uint16_t spriteId, const uint8_t count, uint8_t amount, bool ignoreEquipped)
{
	if (amount == 0 || amount > 100) {
		return;
	}

	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	int32_t onBuy, onSell;

	auto merchant = player->getShopOwner(onBuy, onSell);
	if (!merchant) {
		return;
	}

	const ItemType& it = Item::items.getItemType(spriteId);
	if (it.getID() == 0) {
		return;
	}

	uint8_t subType;
	if (it.isSplash() || it.isFluidContainer()) {
		subType = clientFluidToServer(count);
	} else {
		subType = count;
	}

	merchant->onPlayerTrade(player, onSell, it.getID(), subType, amount, ignoreEquipped);
}

void Game::playerCloseShop(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->closeShopWindow();
}

void Game::playerLookInShop(const uint32_t playerId, const uint16_t spriteId, const uint8_t count)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	int32_t onBuy, onSell;

	if (const auto merchant = player->getShopOwner(onBuy, onSell); !merchant) {
		return;
	}

	const ItemType& it = Item::items.getItemType(spriteId);
	if (it.getID() == 0) {
		return;
	}

	int32_t subType;
	if (it.isFluidContainer() || it.isSplash()) {
		subType = clientFluidToServer(count);
	} else {
		subType = count;
	}

	if (!player->hasShopItemForSale(it.getID(), subType)) {
		return;
	}

	const std::string& description = Item::getDescription(it, 1, nullptr, subType);
	g_events->eventPlayerOnLookInShop(player, &it, subType, description);
}

void Game::playerLookAt(const uint32_t playerId, const Position& pos, uint8_t stackPos)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	GameModel resolution;
	if (pos.x != 0xFFFF)
	{
		auto tile = map.getTile(pos);
		if (not tile)
		{
			player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return;
		}
		resolution = tile->getTopVisibleGameModel(player);
		resolution.item = filterHangableItem(player, tile, resolution.item);
	}
	else
	{
		resolution.item = resolveItem(player, pos, stackPos, 0, STACKPOS_LOOK);
	}

	if (not resolution)
	{
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	const Position thingPos = resolution.creature ? resolution.creature->getPosition() : resolution.item->getPosition();
	if (!player->canSee(thingPos)) {
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	const Position playerPos = player->getPosition();

	int32_t lookDistance;
	if (resolution.creature != player)
	{
		lookDistance = std::max<int32_t>(Position::getDistanceX(playerPos, thingPos), Position::getDistanceY(playerPos, thingPos));
		if (playerPos.z != thingPos.z) {
			lookDistance += 15;
		}
	} else {
		lookDistance = -1;
	}

	if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(playerPos))
		spawnOverlay->Trigger(player, Zones::SpawnTrigger::Look);

	g_events->eventPlayerOnLook(player, pos, resolution, stackPos, lookDistance);
}

void Game::playerLookInBattleList(const uint32_t playerId, const uint32_t creatureId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto creature = getCreatureByID(creatureId);
	if (!creature) {
		return;
	}

	if (!player->canSeeCreature(creature)) {
		return;
	}

	const Position& creaturePos = creature->getPosition();
	if (!player->canSee(creaturePos)) {
		return;
	}

	int32_t lookDistance;
	if (creature != player) {
		const Position& playerPos = player->getPosition();
		lookDistance = std::max<int32_t>(Position::getDistanceX(playerPos, creaturePos), Position::getDistanceY(playerPos, creaturePos));
		if (playerPos.z != creaturePos.z) {
			lookDistance += 15;
		}
	} else {
		lookDistance = -1;
	}

	g_events->eventPlayerOnLookInBattleList(player, creature, lookDistance);
}

void Game::playerCancelAttackAndFollow(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	playerSetAttackedCreature(playerId, 0);
	playerFollowCreature(playerId, 0);
	player->stopWalk();
}

void Game::playerSetAttackedCreature(const uint32_t playerId, const uint32_t creatureId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (player->getAttackedCreature() && creatureId == 0) {
		player->setAttackedCreature(nullptr);
		player->sendCancelTarget();
		return;
	}

	const auto attackCreature = getCreatureByID(creatureId);
	if (!attackCreature) {
		player->setAttackedCreature(nullptr);
		player->sendCancelTarget();
		return;
	}

	if (const auto& targetPlayer = attackCreature->getPlayer())
	{
		if (targetPlayer != player)
		{
			BlackTek::Combat eligibility;
			const auto targetCode = eligibility.target(player, targetPlayer);
			ReturnValue ret = RETURNVALUE_NOERROR;

			switch (targetCode)
			{
				case BlackTek::Combat::TargetCode::CanNotAttackThisPlayer:
					ret = RETURNVALUE_YOUMAYNOTATTACKTHISPLAYER;
					break;

				case BlackTek::Combat::TargetCode::YouAreInProtectionZone:
					ret = RETURNVALUE_YOUMAYNOTATTACKAPERSONWHILEINPROTECTIONZONE;
					break;

				case BlackTek::Combat::TargetCode::TargetIsInProtectionZone:
					ret = RETURNVALUE_YOUMAYNOTATTACKAPERSONINPROTECTIONZONE;
					break;

				default:
					break;
			}

			if (ret == RETURNVALUE_NOERROR and player->hasSecureMode() and player->getSkullClient(targetPlayer) == SKULL_NONE
					and not Zones::ZoneManager::HasWorldFlag(player->getPosition(), Zones::ZoneFlag::Pvp))
			{
				ret = RETURNVALUE_TURNSECUREMODETOATTACKUNMARKEDPLAYERS;
			}

			if (ret != RETURNVALUE_NOERROR)
			{
				player->sendCancelMessage(ret);
				player->sendCancelTarget();
				player->setAttackedCreature(nullptr);
				return;
			}
		}
	}
	else if (attackCreature->getMonster() and player->hasFlag(PlayerFlag_CannotAttackMonster))
	{
		player->sendCancelMessage(RETURNVALUE_YOUMAYNOTATTACKTHISCREATURE);
		player->sendCancelTarget();
		player->setAttackedCreature(nullptr);
		return;
	}

	player->setAttackedCreature(attackCreature);
	updateCreatureWalk(player->getID());
}

void Game::playerFollowCreature(const uint32_t playerId, const uint32_t creatureId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto followCreature = getCreatureByID(creatureId);
	player->setAttackedCreature(nullptr);
	player->setFollowCreature(followCreature);
	updateCreatureWalk(player->getID());
}

void Game::playerSetFightModes(const uint32_t playerId, const fightMode_t fightMode, const bool chaseMode, const bool secureMode)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->setFightMode(fightMode);
	player->setChaseMode(chaseMode);
	player->setSecureMode(secureMode);
}

void Game::playerRequestAddVip(const uint32_t playerId, const std::string& name)
{
	if (name.length() > PLAYER_NAME_LENGTH) {
		return;
	}

	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto vipPlayer = getPlayerByName(name);
	if (!vipPlayer) {
		uint32_t guid;
		bool specialVip;
		std::string formattedName = name;
		if (!IOLoginData::getGuidByNameEx(guid, specialVip, formattedName)) {
			player->sendTextMessage(MESSAGE_STATUS_SMALL, "A player with this name does not exist.");
			return;
		}

		if (specialVip && !player->hasFlag(PlayerFlag_SpecialVIP)) {
			player->sendTextMessage(MESSAGE_STATUS_SMALL, "You can not add this player.");
			return;
		}

		player->addVIP(guid, formattedName, VIPSTATUS_OFFLINE);
	} else {
		if (vipPlayer->hasFlag(PlayerFlag_SpecialVIP) && !player->hasFlag(PlayerFlag_SpecialVIP)) {
			player->sendTextMessage(MESSAGE_STATUS_SMALL, "You can not add this player.");
			return;
		}

		if (!vipPlayer->isInGhostMode() || player->canSeeGhostMode(vipPlayer)) {
			player->addVIP(vipPlayer->getGUID(), vipPlayer->getName(), VIPSTATUS_ONLINE);
		} else {
			player->addVIP(vipPlayer->getGUID(), vipPlayer->getName(), VIPSTATUS_OFFLINE);
		}
	}
}

void Game::playerRequestRemoveVip(const uint32_t playerId, const uint32_t guid)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->removeVIP(guid);
}

void Game::playerRequestEditVip(const uint32_t playerId, const uint32_t guid, const std::string& description, const uint32_t icon, const bool notify)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->editVIP(guid, description, icon, notify);
}

void Game::playerTurn(const uint32_t playerId, const Direction dir)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!g_events->eventPlayerOnTurn(player, dir)) {
		return;
	}

	player->resetIdleTime();
	internalCreatureTurn(player, dir);
}

void Game::playerRequestOutfit(const uint32_t playerId)
{
	if (!g_config.GetBoolean(ConfigManager::ALLOW_CHANGEOUTFIT)) {
		return;
	}

	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->sendOutfitWindow();
}

void Game::playerToggleMount(const uint32_t playerId, const bool mount)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->toggleMount(mount);
}

void Game::playerChangeOutfit(const uint32_t playerId, Outfit_t outfit)
{
	if (!g_config.GetBoolean(ConfigManager::ALLOW_CHANGEOUTFIT)) {
		return;
	}

	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (const auto playerOutfit = Outfits::getInstance().getOutfitByLookType(player->getSex(), outfit.lookType); !playerOutfit) {
		outfit.lookMount = 0;
	}

	if (outfit.lookMount != 0) {
		const auto mount = mounts.getMountByClientID(outfit.lookMount);
		if (!mount) {
			return;
		}

		if (!player->hasMount(mount)) {
			return;
		}

		if (player->isMounted()) {
			if (const auto prevMount = mounts.getMountByID(player->getCurrentMount())) {
				changeSpeed(player, mount->speed - prevMount->speed);
			}

			player->setCurrentMount(mount->id);
		} else {
			player->setCurrentMount(mount->id);
			outfit.lookMount = 0;
		}
	} else if (player->isMounted()) {
		player->dismount();
	}

	if (player->canWear(outfit.lookType, outfit.lookAddons)) {
		player->defaultOutfit = outfit;

		if (player->hasCondition(CONDITION_OUTFIT)) {
			return;
		}

		internalCreatureChangeOutfit(player, outfit);
	}
}

void Game::playerShowQuestLog(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->sendQuestLog();
}

void Game::playerShowQuestLine(const uint32_t playerId, const uint16_t questId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto quest = quests.getQuestByID(questId);
	if (!quest) {
		return;
	}

	player->sendQuestLine(quest);
}

void Game::playerSay(const uint32_t playerId, const uint16_t channelId, const SpeakClasses type,
                     const std::string& receiver, const std::string& text)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->resetIdleTime();

	if (playerSaySpell(player, type, text)) {
		return;
	}

	if (type == TALKTYPE_PRIVATE_PN) {
		playerSpeakToNpc(player, text);
		return;
	}

	if (const uint32_t muteTime = player->isMuted(); muteTime > 0) {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("You are still muted for {:d} seconds.", muteTime));
		return;
	}

	if (!text.empty() && text.front() == '/' && player->isAccessPlayer()) {
		return;
	}

	player->removeMessageBuffer();

	switch (type) {
		case TALKTYPE_SAY:
			internalCreatureSay(player, TALKTYPE_SAY, text, false);
			break;

		case TALKTYPE_WHISPER:
			playerWhisper(player, text);
			break;

		case TALKTYPE_YELL:
			playerYell(player, text);
			break;

		case TALKTYPE_PRIVATE_TO:
		case TALKTYPE_PRIVATE_RED_TO:
			playerSpeakTo(player, type, receiver, text);
			break;

		case TALKTYPE_CHANNEL_O:
		case TALKTYPE_CHANNEL_Y:
		case TALKTYPE_CHANNEL_R1:
			g_chat->talkToChannel(player, type, text, channelId);
			break;

		case TALKTYPE_BROADCAST:
			playerBroadcastMessage(player, text);
			break;

		default:
			break;
	}
}

ModalWindow Game::CreatePrivateAccountManagerWindow(const uint32_t modalWindowId, const uint32_t optionId)
{
	return CreatePrivateAccountManagerWindow(modalWindowId, nullptr, optionId);
}

ModalWindow Game::CreatePrivateAccountManagerWindow(const uint32_t modalWindowId, const PlayerPtr& player, const uint32_t optionId)
{	// todo : trade out magic numbers here and below with enums
	auto window = ModalWindow(modalWindowId, "Account Manager", "");
	window.priority = true;
	window.defaultEnterButton = ButtonID::PRIMARY;
	window.defaultEscapeButton = ButtonID::SECONDARY;


	switch (modalWindowId)
	{
		// MAIN MENU
		case AccountManager::PRIVATE_LOGIN:
		{
			window.message = "Welcome back my friend! How may I be of assistance today?";
			window.choices.emplace_back("Create Character", ChoiceID::FIRST); // enums
			window.choices.emplace_back("Create New Account", ChoiceID::SECOND);
			window.choices.emplace_back("Change Password", ChoiceID::THIRD);
			window.buttons.emplace_back("Select", ButtonID::PRIMARY);
			window.buttons.emplace_back("Quit", ButtonID::SECONDARY);
			break;

		}

		// CHARACTER CREATION
		case AccountManager::PRIVATE_CHARACTER_VOCATION: // asks for vocation
		{
			window.message = "This is a great day to be born anew! Which cast shall you take?";
			bool hasChoices = false;
			for (const auto& choice : character_options) 
			{
				if (choice.premium and not (player and player->isPremium()) and not choice.showPremiumOption) {
					continue;
				}
				auto sex = choice.sex ? " (male)" : " (female)";
				auto displayName = choice.name + sex;
				if (choice.premium) {
					displayName += " (Premium)";
				}
				window.choices.emplace_back(displayName, choice.id);
				hasChoices = true;
			}
			if (hasChoices) {
				window.buttons.emplace_back("Select", ButtonID::PRIMARY);
				window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			} else {
				window.message = "No character options are available for your account.";
				window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			}
			break;
		}

		case AccountManager::PRIVATE_CHARACTER_TOWN: // asks for town
		{
			window.message = "Ahhh, yes. A good fit for ye indeed!\n\nNow choose where to begin:";

			if (optionId < character_options.size())
			{
				for (const auto& town_id : character_options[optionId].town_list)
				{
					if (const auto* town = map.towns.getTown(town_id))
					{
						window.choices.emplace_back(town->getName(), town_id);
					}
				}
			}

			window.buttons.emplace_back("Select", ButtonID::PRIMARY);
			window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			window.buttons.emplace_back("Cancel", ButtonID::TERTIARY);
			break;
		}

		case AccountManager::PRIVATE_CHARACTER: // asks for name
		{
			window.message = "Now, what shall we call you?\n\nYou ponder that and let me know when you are ready!";
			window.buttons.emplace_back("Ready", ButtonID::PRIMARY);
			window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			window.buttons.emplace_back("Main Menu", ButtonID::TERTIARY);
			break;
		}

		case AccountManager::PRIVATE_CHARACTER_FAILED: // asks for name
		{
			window.title = "Unacceptable Name";
			window.message = "Well I know you like to be creative, but we both know you can't use that as a character name... I don't believe I need to tell you why!\n\n Let me know when you have come up with something more appropriate";
			window.buttons.emplace_back("Ready", ButtonID::PRIMARY);
			window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			window.buttons.emplace_back("Main Menu", ButtonID::TERTIARY);
			break;
		}

		case AccountManager::PRIVATE_CHARACTER_PREMIUM_REQUIRED:
		{
			window.title = "Premium Required";
			window.message = "That character option requires a premium account.";
			window.buttons.emplace_back("Back", ButtonID::PRIMARY);
			window.buttons.emplace_back("Main Menu", ButtonID::SECONDARY);
			break;
		}

		case AccountManager::PRIVATE_CHARACTER_CONFIRMATION:
		{
			window.message = "Well then, not exactly what I would have taken, but hey if you are certain..\n\nYou are certain, right?";
			window.buttons.emplace_back("Yes", ButtonID::PRIMARY);
			window.buttons.emplace_back("No", ButtonID::SECONDARY);
			break;
		}

		case AccountManager::PRIVATE_CHARACTER_SUCCESS: // says you successfully created a character
		{
			window.message = "\nBy my Divine Power, It is done!\n";
			window.buttons.emplace_back("Main Menu", ButtonID::PRIMARY);
			window.buttons.emplace_back("Logout", ButtonID::SECONDARY);
			break;
		}

		// ACCOUNT CREATION
		case AccountManager::PRIVATE_ACCOUNT:
		{
			window.message = "I know that you have some experience with this already, but just as a reminder...\n\nAn account name or password must abide by the following rules:\n\n- Must be a minimum of 6 characters and maximum of 15\n- Must contain no special characters or symbols\n- Can contain no space\n\n Do you understand and wish to continue?";
			window.buttons.emplace_back("Yes", ButtonID::PRIMARY);
			window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			break;
		}

		case AccountManager::PRIVATE_ACCOUNT_FAILED:
		{
			window.message = "The account name you entered was not accepted for one of the following reasons:\n\n-It contained illegal characters, such as symbols or spaces\n-It contained more characters than allowed\n-It did not contain enough characters\n-Account Name is forbidden or in use already.\n\nAre you ready to try again?";
			window.buttons.emplace_back("Retry", ButtonID::PRIMARY);
			window.buttons.emplace_back("Main Menu", ButtonID::SECONDARY);
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_WINDOW: // tells you password requirements
		{
			window.message = "Passwords must adhere to the following requirements\n\nCannot:\n\n-Contain symbols\n-Contain spaces\n-Contain more than 15 characters\n-Contain less than 6 characters\n\nDo you understand the requirements and wish to proceed?";
			window.buttons.emplace_back("Yes", ButtonID::PRIMARY);
			window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_CONFIRMATION: // tells you to confirm password
		{
			window.message = "Well chosen! I just need you to confirm that password one more time for me, ok?";
			window.buttons.emplace_back("Yes", ButtonID::PRIMARY);
			window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			window.buttons.emplace_back("Cancel", ButtonID::TERTIARY);
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_SUCCESS: // tells you password was successfully changed
		{
			window.title = "Success!";
			window.message = "Congratulations! You have successfully created a new account, you may login with it anytime to create a character!\n\n What would you like to do?";
			window.buttons.emplace_back("Logout", ButtonID::PRIMARY);
			window.buttons.emplace_back("Main Menu", ButtonID::SECONDARY);
			break;
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_FAILED: // says password doesn't meet requirements
		{
			window.message = "The password you have entered was not accepted because of one of the following reasons:\n\n-Contains symbols\n-Contains spaces\n-Contains more than 15 characters\n-Contains less than 6 characters\n\nAre you ready to try a different password?";
			window.buttons.emplace_back("Yes", ButtonID::PRIMARY);
			window.buttons.emplace_back("Cancel", ButtonID::SECONDARY);
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_MISMATCH: // says passwords don't match
		{
			window.title = "Invalid Password!";
			window.message = "I'm sorry, but that didn't quite match what you entered the first time. Please ensure you enter the same password you entered before..\nAre you ready to proceed? Or shall we start again?";
			window.buttons.emplace_back("Retry", ButtonID::PRIMARY);
			window.buttons.emplace_back("New Pass", ButtonID::SECONDARY);
			window.buttons.emplace_back("Main Menu", ButtonID::TERTIARY);
			break;
		}

		// PASSWORD RESET
		case AccountManager::PRIVATE_PASSWORD_RESET:
		{
			window.message = "Passwords must adhere to the following requirements\n\nCannot:\n\n-Contain symbols\n-Contain spaces\n-Contain more than 15 characters\n-Contain less than 6 characters\n\nDo you understand the requirements and wish to proceed?";
			window.buttons.emplace_back("Yes", ButtonID::PRIMARY);
			window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_RESET_CONFIRMATION: // tells you to confirm password
		{
			window.message = "Well chosen! I just need you to confirm that password one more time for me, ok?";
			window.buttons.emplace_back("Yes", ButtonID::PRIMARY);
			window.buttons.emplace_back("Back", ButtonID::SECONDARY);
			window.buttons.emplace_back("Cancel", ButtonID::TERTIARY);
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_RESET_SUCCESS: // tells you password was successfully changed
		{
			window.title = "Success!";
			window.message = "Excellent job, wise master! Your password has been successfully changed!\n\nWhat would you like to do now?";
			window.buttons.emplace_back("Main Menu", ButtonID::PRIMARY);
			window.buttons.emplace_back("Logout", ButtonID::SECONDARY);
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_RESET_FAILED: // says password doesn't meet requirements
		{
			window.title = "Failed!";
			window.message = "The password you have entered was not accepted because of one of the following reasons:\n\n-Contains symbols\n-Contains spaces\n-Contains more than 15 characters\n-Contains less than 6 characters\n\nAre you ready to try a different password?";
			window.buttons.emplace_back("Yes", ButtonID::PRIMARY);
			window.buttons.emplace_back("Cancel", ButtonID::SECONDARY);
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_RESET_MISMATCH: // says passwords don't match
		{
			window.title = "Password Mismatch!";
			window.message = "I'm sorry, but that didn't quite match what you entered the first time. Please ensure you enter the same password you entered before..\nAre you ready to proceed? Or shall we start again?";
			window.buttons.emplace_back("Retry", ButtonID::PRIMARY);
			window.buttons.emplace_back("New Pass", ButtonID::SECONDARY);
			window.buttons.emplace_back("Main Menu", ButtonID::TERTIARY);
			break;
		}
	}
	return window;
}

void Game::onPrivateAccountManagerInput(const PlayerPtr& player, const uint32_t modalWindowId, const uint8_t button, const uint8_t choice)
{
	switch (modalWindowId)
	{
		/////////////////////////////////
		//////// MAIN MENU
		/////////////////////////////////
		case AccountManager::PRIVATE_LOGIN:
		{
			if (button == ButtonID::PRIMARY)
			{
				if (choice == ChoiceID::FIRST)
				{
					player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_VOCATION, player));
					return;
				}
				if (choice == ChoiceID::SECOND)
				{
					player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_ACCOUNT));
					return;
				}
				if (choice == ChoiceID::THIRD)
				{
					player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_PASSWORD_RESET));
					return;
				}
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->kickPlayer(false);
				return;
			}
			break;
		}

		/////////////////////////////////
		//////// CHARACTER CREATION
		/////////////////////////////////
		case AccountManager::PRIVATE_CHARACTER_VOCATION:
		{
			if (button == ButtonID::PRIMARY)
			{
				if (choice >= character_options.size()) {
					player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_VOCATION, player));
					return;
				}

				if (character_options[choice].premium and not (player and player->isPremium())) {
					player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_PREMIUM_REQUIRED));
					return;
				}

				player->setTempCharacterChoice(choice);
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_TOWN, choice));
				return;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				return;
			}
			break;
		}

		case AccountManager::PRIVATE_CHARACTER_TOWN:
		{	// this window should only be sent if the choice has towns and there is more than 1.
			if (button == ButtonID::PRIMARY)
			{
				const auto optionId = player->getTempCharacterChoice();
				if (optionId >= character_options.size())
				{
					player->onModalWindowHandled(modalWindowId);
					player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_VOCATION, player));
					return;
				}

				Town* town = nullptr;
				const auto& townList = character_options[optionId].town_list;

				if (std::ranges::find(townList, static_cast<int32_t>(choice)) != townList.end())
					town = map.towns.getTown(choice);

				if (not town)
				{
					player->onModalWindowHandled(modalWindowId);
					player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_TOWN, optionId));
					return;
				}

				player->setTempPosition(town->getTemplePosition());
				player->setTempTownId(choice);
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER));
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->onModalWindowHandled(modalWindowId);
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_VOCATION, player));
				break;
			}
			if (button == ButtonID::TERTIARY)
			{
				player->onModalWindowHandled(modalWindowId);
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_CHARACTER:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->sendAccountManagerTextWindow(AccountManager::CHARACTER_NAME_TEXT_BOX, "Character Name");
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_TOWN, player->getTempCharacterChoice()));
				break;
			}
			if (button == ButtonID::TERTIARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_CHARACTER_FAILED:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->sendAccountManagerTextWindow(AccountManager::CHARACTER_NAME_TEXT_BOX, "Character Name");
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_TOWN, player->getTempCharacterChoice()));
				break;
			}
			if (button == ButtonID::TERTIARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_CHARACTER_PREMIUM_REQUIRED:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_VOCATION, player));
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_CHARACTER_SUCCESS:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->kickPlayer(false);
				break;
			}
			break;
		}

		/////////////////////////////////
		//////// NEW ACCOUNT CREATION
		/////////////////////////////////
		case AccountManager::PRIVATE_ACCOUNT:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->sendAccountManagerTextWindow(AccountManager::ACCOUNT_NAME_TEXT_BOX, "Account Name");
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_ACCOUNT_FAILED:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->sendAccountManagerTextWindow(AccountManager::ACCOUNT_NAME_TEXT_BOX, "Account Name");
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_WINDOW:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_TEXT_BOX, "Password");
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_CONFIRMATION:
		{
			if (button == ButtonID::PRIMARY) // Yes
			{
				player->sendAccountManagerTextWindow(AccountManager::CONFIRMATION_TEXT_BOX, "Repeat Password");
				break;
			}
			if (button == ButtonID::SECONDARY) // Back
			{
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_TEXT_BOX, "Password");
				break;
			}
			if (button == ButtonID::TERTIARY) // Cancel
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_SUCCESS:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->kickPlayer(false);
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_FAILED:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_TEXT_BOX, "Password");
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;

		}

		case AccountManager::PRIVATE_PASSWORD_MISMATCH:
		{

			if (button == ButtonID::PRIMARY) // Retry
			{
				player->sendAccountManagerTextWindow(AccountManager::CONFIRMATION_TEXT_BOX, "Repeat Password");
				break;
			}
			if (button == ButtonID::SECONDARY) // New pass
			{
				player->setTempPassword("");
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_TEXT_BOX, "Password");
				break;
			}
			if (button == ButtonID::TERTIARY) // Main Menu
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		/////////////////////////////////
		//////// PASSWORD RESET
		/////////////////////////////////
		case AccountManager::PRIVATE_PASSWORD_RESET:
		{
			if (button == ButtonID::PRIMARY) // Yes
			{
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_RESET, "New Password");
				break;
			}
			if (button == ButtonID::SECONDARY) // No / Cancel / Back
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_RESET_CONFIRMATION:
		{
			if (button == ButtonID::PRIMARY) // Yes
			{
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_RESET_CONFIRM, "Repeat New Password");
				break;
			}
			if (button == ButtonID::SECONDARY) // Back
			{
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_RESET, "New Password");
				break;
			}
			if (button == ButtonID::TERTIARY) // Cancel
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_RESET_SUCCESS:
		{
			if (button == ButtonID::PRIMARY)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			if (button == ButtonID::SECONDARY)
			{
				player->kickPlayer(true);
				break;
			}
			break;
		}

		case AccountManager::PRIVATE_PASSWORD_RESET_FAILED:
		{
			if (button == ButtonID::PRIMARY) // Retry
			{
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_RESET, "New Password");
				break;
			}
			if (button == ButtonID::SECONDARY) // Cancel
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;

		}

		case AccountManager::PRIVATE_PASSWORD_RESET_MISMATCH:
		{

			if (button == ButtonID::PRIMARY) // Retry
			{
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_RESET_CONFIRM, "Repeat New Password");
				break;
			}
			if (button == ButtonID::SECONDARY) // New Pass
			{
				player->setTempPassword("");
				player->sendAccountManagerTextWindow(AccountManager::PASSWORD_RESET, "New Password");
				break;
			}
			if (button == ButtonID::TERTIARY) // Main Menu
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN));
				break;
			}
			break;
		}
	}
	player->onModalWindowHandled(modalWindowId);
}

void Game::onPrivateAccountManagerRecieveText(const uint32_t player_id, uint32_t window_id, const std::string& text)
{
	const auto player = getPlayerByID(player_id);
	if (not player or not player->isAccountManager())
	{
		return;
	}

	if (window_id == AccountManager::NO_TEXT_WINDOW or player->getExpectedAccountManagerTextBox() != window_id)
	{
		return;
	}
	player->clearExpectedAccountManagerTextBox();

	switch (window_id)
	{
		case AccountManager::ACCOUNT_NAME_TEXT_BOX: // Received Account Name
		{
			if (isAllowedRegistration(text) and not IOLoginData::accountExists(text))
			{
				player->setTempAccountName(text);
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_PASSWORD_WINDOW));
				break;
			} // else

			player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_ACCOUNT_FAILED));
			break;
		}

		case AccountManager::PASSWORD_TEXT_BOX: // Received Password
		{
			if (isAllowedRegistration(text))
			{
				player->setTempPassword(text);
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_PASSWORD_CONFIRMATION));
				break;
			} // else

			player->setTempPassword("");
			player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_PASSWORD_FAILED));
			break;
		}

		case AccountManager::CONFIRMATION_TEXT_BOX: // Recieved Confirmation Password
		{
			const std::string tempAccountName = player->getTempAccountName();
			const std::string tempPassword = player->getTempPassword();
			if (not tempAccountName.empty() and not tempPassword.empty() and isAllowedRegistration(tempAccountName) and isAllowedRegistration(text) and text == tempPassword)
			{
				Database& db = Database::getInstance();

				const bool created = db.executeQuery(fmt::format("INSERT INTO `accounts` (`name`, `password`, `secret`, `type`, `premium_ends_at`, `email`, `creation`) "
																 "VALUES ({:s}, {:s}, NULL, 1, 0, '', UNIX_TIMESTAMP())",
					db.escapeString(tempAccountName),
					db.escapeString(transformToSHA1(text))));

				player->sendModalWindow(CreatePrivateAccountManagerWindow(created ? AccountManager::PRIVATE_PASSWORD_SUCCESS : AccountManager::PRIVATE_ACCOUNT_FAILED));
				player->setTempAccountName("");
				player->setTempPassword("");
				break;
			} // else

			player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_PASSWORD_MISMATCH));
			break;
		}

		case AccountManager::CHARACTER_NAME_TEXT_BOX:
		{
			if (text.empty() or text.size() > PLAYER_NAME_LENGTH or text.find_first_not_of(' ') == std::string::npos)
			{
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_FAILED));
				return;
			}

			for (char ch : text) {
				if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != ' ') {
					// invalid name, contains symbols
					player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_FAILED));
					return;
				}
			}

			// insert here any list of names to filter, probably in config.lua or extend the accountmanager.toml parser.

			auto& db = Database::getInstance();
			const auto choice = player->getTempCharacterChoice();
			if (choice >= character_options.size()) {
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_FAILED));
				break;
			}
			const auto& config = character_options[choice];
			if (config.premium and not (player and player->isPremium())) {
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_PREMIUM_REQUIRED));
				break;
			}
			const auto& vocation = g_vocations.getVocation(config.vocation);
			if (not vocation or config.level == 0)
			{
				BlackTek::Console::Error("Game::onPrivateAccountManagerRecieveText: invalid starting vocation or level");
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_FAILED));
				return;
			}
			const auto& startingPos = player->getTempPosition();
			const auto sex = config.sex ? 1 : 0;
			const auto level = config.level;
			const auto health = static_cast<uint64_t>(config.baseHealth) + static_cast<uint64_t>(vocation->getHPGain()) * (level - 1);
			const auto healthmax = health;
			const auto mana = static_cast<uint64_t>(config.baseMana) + static_cast<uint64_t>(vocation->getManaGain()) * (level - 1);
			const auto manamax = mana;
			const auto cap = static_cast<uint64_t>(config.baseCapacity) + static_cast<uint64_t>(vocation->getCapGain() / 100) * (level - 1);
			if (health > std::numeric_limits<int32_t>::max() or mana > std::numeric_limits<int32_t>::max() or cap > std::numeric_limits<int32_t>::max())
			{
				BlackTek::Console::Error("Game::onPrivateAccountManagerRecieveText: starting stats exceed player column limits");
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_FAILED));
				return;
			}

			std::string query = fmt::format(fmt::runtime(
				"INSERT INTO `players` ("
								"`account_id`, `name`, `vocation`, `health`, `healthmax`, `maglevel`, `mana`, `manamax`, `cap`, `sex`, `level`,"
				"`skill_fist`,"
				"`skill_club`,"
				"`skill_sword`,"
				"`skill_axe`,"
				"`skill_dist`,"
				"`skill_shielding`,"
				"`skill_fishing`,"
				"`looktype`,`lookhead`,`lookbody`,`looklegs`,`lookfeet`,`lookaddons`,"
				"`town_id`,`posx`,`posy`,`posz`"
				") VALUES ("
				"{:d}, {:s}, {:d}, {:d}, {:d}, {:d}, {:d}, {:d}, {:d}, {:d}, {:d},"
				"{:d}, "
				"{:d}, "
				"{:d}, "
				"{:d}, "
				"{:d}, "
				"{:d}, "
				"{:d}, "
				"{:d}, {:d}, {:d}, {:d}, {:d}, {:d}, "
				"{:d}, {:d}, {:d}, {:d}"
				")"),
				player->getAccount(),
				db.escapeString(text),
				config.vocation,
				health, healthmax,
				config.magiclevel,
				mana, manamax,
				cap, sex, level,
				config.skills[SKILL_FIST],
				config.skills[SKILL_CLUB],
				config.skills[SKILL_SWORD],
				config.skills[SKILL_AXE],
				config.skills[SKILL_DISTANCE],
				config.skills[SKILL_SHIELD],
				config.skills[SKILL_FISHING],
				config.outfit[0], config.outfit[3], config.outfit[4], config.outfit[5], config.outfit[6], config.outfit[7],
				player->getTempTownId(),
				startingPos.x, startingPos.y, startingPos.z
			);

			if (const auto& result = db.executeQuery(query))
			{
				const auto playerId = db.getLastInsertId();
				if (not (playerId == 0) and config.outfit[7] > 0) {
					const uint32_t storageKey = PSTRG_OUTFITS_RANGE_START + 1;
					const uint32_t storageValue = (static_cast<uint32_t>(config.outfit[0]) << 16)
						| (static_cast<uint32_t>(config.outfit[7]) & 0xFF);
					db.executeQuery(fmt::format(
						"INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES ({:d}, {:d}, {:d})",
						playerId, storageKey, storageValue));
				}
				if (not (playerId == 0) and config.outfit[2] > 0) {
					const auto mountClientId = static_cast<uint16_t>(config.outfit[2]);
					const auto mount = mounts.getMountByClientID(mountClientId);
					if (mount) {
						const uint8_t mountId = mount->id;
						const uint8_t tmpMountId = mountId - 1;
						const uint32_t mountKey = PSTRG_MOUNTS_RANGE_START + (tmpMountId / 31);
						const uint32_t mountValueBits = (1 << (tmpMountId % 31));
						db.executeQuery(fmt::format(
							"INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES ({:d}, {:d}, {:d})",
							playerId, mountKey, mountValueBits));
						db.executeQuery(fmt::format(
							"INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES ({:d}, {:d}, {:d})",
							playerId, PSTRG_MOUNTS_CURRENTMOUNT, mountId));
					}
				}
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_SUCCESS));
				break;
			} // else

			player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_CHARACTER_FAILED));
			break;
		}
		
		case AccountManager::PASSWORD_RESET:
		{
			if (isAllowedRegistration(text))
			{
				player->setTempPassword(text);
				player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_PASSWORD_RESET_CONFIRMATION));
				break;
			} // else

			player->setTempPassword("");
			player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_PASSWORD_RESET_FAILED));
			break;
		}

		case AccountManager::PASSWORD_RESET_CONFIRM:
		{
			const std::string tempPassword = player->getTempPassword();
			if (not tempPassword.empty() and isAllowedRegistration(text) and text == tempPassword)
			{
				Database& db = Database::getInstance();
				Account account = IOLoginData::loadAccount(player->getAccount());
				if (db.executeQuery(fmt::format("UPDATE `accounts` SET `password` = {:s} WHERE `name` = {:s}",
					db.escapeString(transformToSHA1(text)), db.escapeString(account.name))))
				{
					player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_PASSWORD_RESET_SUCCESS));
					player->setTempAccountName("");
					player->setTempPassword("");
					break;
				} // else

				// todo: send a failure window to the player
				BlackTek::Console::Database::Error("Game::onPrivateAccountManagerInput: failed to update password for account {}", account.name);
				break;
			}

			player->sendModalWindow(CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_PASSWORD_RESET_MISMATCH));
			break;
		}

		default:
		{
			break;
		}
	}
}

ModalWindow Game::CreateAccountManagerWindow(const uint32_t modalWindowId)
{	
	using Button = std::pair<std::string, uint8_t>;

	auto window = ModalWindow(modalWindowId, "Account Manager", "");
	window.priority = true;
	window.defaultEnterButton = 1;
	window.defaultEscapeButton = 2;
	
	Button Accept = { "Yes", 1 };
	Button Decline = { "No", 2 };
	Button Ok = { "Ok", 1 };
	Button RetryPassword = {"Retry", 1};
	Button NewPassword = { "New Pass", 2 };
	Button Restart = { "Restart", 3 };

	window.buttons.emplace_back(Accept);
	window.buttons.emplace_back(Decline);

	switch(modalWindowId)
	{
		case AccountManager::COMMON_LOGIN:
		{
			window.title = "Welcome!";
			window.message = "Welcome new spirit, are you ready to begin your destiny?";
			break;
		}

		case AccountManager::COMMON_ACCOUNT:
		{
			window.message = "First thing we need to do is create an account name. \nAn account name or password must abide by the following rules:\n\n- Must be a minimum of 6 characters and maximum of 15\n- Must contain no special characters or symbols\n- Can contain no space\n\n Do you understand and wish to continue?";
			break;
		}

		case AccountManager::COMMON_PASSWORD:
		{
			window.message = "Perfect! Now we shall set a password, ok?";
			break;
		}

		case AccountManager::COMMON_CONFIRMATION:
		{
			window.message = "Well chosen! I just need you to confirm that password one more time for me, ok?";
			break;
		}

		case AccountManager::COMMON_SUCCESS:
		{
			window.title = "Success!";
			window.message = "Your account has been successfully created! Please logout, and then back in using your newly created credentials";
			window.buttons.clear();
			window.buttons.emplace_back(Ok);
			break;
		}

		case AccountManager::COMMON_ACCOUNT_FAILED:
		{
			window.title = "Account Creation Failed!";
			window.message = "The account name you entered was not accepted for one of the following reasons:\n\n-It contained illegal characters, such as symbols or spaces\n-It contained more characters than allowed\n-It did not contain enough characters\n-Account Name is forbidden or in use already.\n\nAre you ready to try again?";
			break;
		}

		case AccountManager::COMMON_PASSWORD_FAILED:
		{
			window.title = "Invalid Password!";
			window.message = "The password you have entered was not accepted because of one of the following reasons:\n\n-Contains symbols\n-Contains spaces\n-Contains more than 15 characters\n-Contains less than 6 characters\n\nAre you ready to try a different password?";
			break;
		}

		case AccountManager::COMMON_CONFIRMATION_FAILED:
		{
			window.message = "Your passwords did not match! Please retry your chosen password or choose a new password.";
			window.buttons.clear();
			window.buttons.emplace_back(RetryPassword);
			window.buttons.emplace_back(NewPassword);
			window.buttons.emplace_back(Restart);
			break;
		}

		case AccountManager::COMMON_CANCEL:
		{
			window.title = "Quit?";
			window.message = "If you quit now, all your progress will be lost! \n\nYou can restart if that is what you wish.\nAre you certain you wish to cancel and exit the game";
			window.buttons.clear();
			window.buttons.emplace_back("Exit", 1); // enums needed here
			window.buttons.emplace_back("Back", 2);
			window.buttons.emplace_back(Restart);
			break;
		}
	}
	return window;
}

void Game::onAccountManagerRecieveText(const uint32_t player_id, uint32_t window_id, const std::string& text)
{
	// Here we handle all text received by account manager
	const auto player = getPlayerByID(player_id);
	if (not player or not player->isAccountManager())
	{
		return;
	}

	if (window_id == AccountManager::NO_TEXT_WINDOW or player->getExpectedAccountManagerTextBox() != window_id)
	{
		return;
	}
	player->clearExpectedAccountManagerTextBox();

	switch (window_id)
	{
		case AccountManager::ACCOUNT_NAME_TEXT_BOX: // Received Account Name
		{
			if (isAllowedRegistration(text) and not IOLoginData::accountExists(text))
			{
				player->setTempAccountName(text);
				player->sendModalWindow(CreateAccountManagerWindow(AccountManager::COMMON_PASSWORD));
				break;
			} // else

			player->sendModalWindow(CreateAccountManagerWindow(AccountManager::COMMON_ACCOUNT_FAILED));
			break;
		}

		case AccountManager::PASSWORD_TEXT_BOX: // Received Password (first time)
		{
			if (isAllowedRegistration(text)) 
			{
				player->setTempPassword(text);
				player->sendModalWindow(CreateAccountManagerWindow(AccountManager::COMMON_CONFIRMATION));
				break;
			} // else

			player->setTempPassword("");
			player->sendModalWindow(CreateAccountManagerWindow(AccountManager::COMMON_PASSWORD_FAILED));
			break;
		}

		case AccountManager::CONFIRMATION_TEXT_BOX: // Recieved Confirmation Password
		{
			const std::string tempAccountName = player->getTempAccountName();
			const std::string tempPassword = player->getTempPassword();
			if (not tempAccountName.empty() and not tempPassword.empty() and isAllowedRegistration(tempAccountName) and isAllowedRegistration(text) and text == tempPassword)
			{
				Database& db = Database::getInstance();

				const bool created = db.executeQuery(fmt::format("INSERT INTO `accounts` (`name`, `password`, `secret`, `type`, `premium_ends_at`, `email`, `creation`) "
																 "VALUES ({:s}, {:s}, NULL, 1, 0, '', UNIX_TIMESTAMP())",
					db.escapeString(tempAccountName),
					db.escapeString(transformToSHA1(text))));

				player->sendModalWindow(CreateAccountManagerWindow(created ? AccountManager::COMMON_SUCCESS : AccountManager::COMMON_ACCOUNT_FAILED));
				player->setTempAccountName("");
				player->setTempPassword("");
				break;
			} // else

			player->sendModalWindow(CreateAccountManagerWindow(AccountManager::COMMON_CONFIRMATION_FAILED));
			break;
		}
	}
}

void Game::onAccountManagerInput(const PlayerPtr& player, const uint32_t modalWindowId, const uint8_t button, const uint8_t choice)
{
	switch (button)
	{
		case AccountManager::DEFAULT_YES:
		{
			switch (modalWindowId)
			{
				case AccountManager::COMMON_LOGIN: // Welcome / Login Window
				{
					player->setAccountManagerLastState(modalWindowId);
					player->sendModalWindow(CreateAccountManagerWindow(AccountManager::COMMON_ACCOUNT));
					break;
				}

				case AccountManager::COMMON_ACCOUNT: // Account Window
				{
					player->sendAccountManagerTextWindow(AccountManager::ACCOUNT_NAME_TEXT_BOX, "account name");
					break;
				}

				case AccountManager::COMMON_PASSWORD: // Password Window
				{
					player->sendAccountManagerTextWindow(AccountManager::PASSWORD_TEXT_BOX, "password");
					break;
				}

				case AccountManager::COMMON_CONFIRMATION: // Password Confirmation Window
				{
					player->sendAccountManagerTextWindow(AccountManager::CONFIRMATION_TEXT_BOX, "retype password");
					break;
				}

				case AccountManager::COMMON_CANCEL:
				{
					player->kickPlayer(false);
					break;
				}

				case AccountManager::COMMON_SUCCESS:
				{
					player->kickPlayer(false);
					break;
				}

				case AccountManager::COMMON_ACCOUNT_FAILED:
				{
					player->sendAccountManagerTextWindow(AccountManager::ACCOUNT_NAME_TEXT_BOX, "account name");
					break;
				}

				case AccountManager::COMMON_PASSWORD_FAILED:
				{
					player->sendAccountManagerTextWindow(AccountManager::PASSWORD_TEXT_BOX, "password");
					break;
				}

				case AccountManager::COMMON_CONFIRMATION_FAILED:
				{
					player->sendAccountManagerTextWindow(AccountManager::CONFIRMATION_TEXT_BOX, "retype password");
					break;
				}

				default: // Shouldn't happen
				{
					player->kickPlayer(false);
					break;
				}
			}
			break;
		}

		case AccountManager::DEFAULT_NO:
		{	
			switch (modalWindowId)
			{
				case AccountManager::COMMON_LOGIN:
				case AccountManager::COMMON_ACCOUNT:
				case AccountManager::COMMON_PASSWORD:
				case AccountManager::COMMON_CONFIRMATION:
				case AccountManager::COMMON_ACCOUNT_FAILED:
				case AccountManager::COMMON_PASSWORD_FAILED:
				{
					player->setAccountManagerLastState(modalWindowId);
					player->sendModalWindow(CreateAccountManagerWindow(AccountManager::COMMON_CANCEL));
					break;
				}

				case AccountManager::COMMON_CONFIRMATION_FAILED:
				{
					player->sendAccountManagerTextWindow(AccountManager::PASSWORD_TEXT_BOX, "password");
					break;
				}

				case AccountManager::COMMON_CANCEL:
				{
					uint8_t last_state = player->getAccountManagerLastState();
					player->setAccountManagerLastState(0);
					player->sendModalWindow(CreateAccountManagerWindow(last_state));
					break;
				}
			}
			break;
		}

		case AccountManager::DEFAULT_RESET:
		{ 
			doAccountManagerReset(player->getID());
			break;
		}
	}
	player->onModalWindowHandled(modalWindowId);
}

void Game::doAccountManagerLogin(const PlayerPtr& player)
{

	// we do these resets incase player got here and it isn't when they logged in,
	// but rather from canceling and getting this window again or a doing a reset.
	player->setTempAccountName("");
	player->setTempPassword("");
	player->setAccountManagerLastState(0);

	auto isUnregisteredAccount = (player->getAccount() == 1);
	// make enums for the window ids

	if (isUnregisteredAccount)
	{
		auto welcomeWindow = CreateAccountManagerWindow(AccountManager::COMMON_LOGIN);
		player->sendModalWindow(welcomeWindow);
		return;
	}
	else // Account Manager on player's personal account
	{
		auto loginWindow = CreatePrivateAccountManagerWindow(AccountManager::PRIVATE_LOGIN);
		player->sendModalWindow(loginWindow);
		return;
	}
}

PlayerPtr Game::MakePlayer(ProtocolGame_ptr client)
{
	std::pmr::polymorphic_allocator<Player> allocator(&player_pool);
	auto player = std::allocate_shared<Player>(allocator, client);
	player->storeInbox->getOwner()->setInventoryOwner(player);
	return player;
}

MonsterPtr Game::MakeMonster(const std::string& name)
{
	const auto& mType = g_monsters.getMonsterType(name);

	if (not mType) return nullptr;

	std::pmr::polymorphic_allocator<Monster> allocator(&monster_pool);
	auto monster = std::allocate_shared<Monster>(allocator, mType);
	return monster;
}

NpcPtr Game::MakeNpc(const std::string& name)
{
	std::pmr::polymorphic_allocator<Npc> allocator(&npc_pool);
	auto npc = std::allocate_shared<Npc>(allocator, name);
	if (not npc->load())
	{
		return nullptr;
	}

	npc->setCustomSkills(Npcs::getRegisteredSkills(name));
	return npc;
}

bool Game::playerSaySpell(const PlayerPtr& player, const SpeakClasses type, const std::string& text)
{
	std::string words = text;

	TalkActionResult_t result = g_talkActions->playerSaySpell(player, type, words);
	if (result == TALKACTION_BREAK) {
		return true;
	}

	result = g_spells->playerSaySpell(player, words);
	if (result == TALKACTION_BREAK) {
		if (!g_config.GetBoolean(ConfigManager::EMOTE_SPELLS)) {
			return internalCreatureSay(player, TALKTYPE_SAY, words, false);
		} else {
			return internalCreatureSay(player, TALKTYPE_MONSTER_SAY, words, false);
		}

	} else if (result == TALKACTION_FAILED) {
		return true;
	}

	return false;
}

void Game::playerWhisper(const PlayerPtr& player, const std::string& text)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, player->getPosition(), false, false,
	              Map::maxClientViewportX, Map::maxClientViewportX,
	              Map::maxClientViewportY, Map::maxClientViewportY);

	//send to client + trigger event callback
	for (const auto& c : spectators.players()) {
		const auto spectatorPlayer = std::static_pointer_cast<Player>(c);
		if (!Position::areInRange<1, 1>(player->getPosition(), spectatorPlayer->getPosition())) {
			spectatorPlayer->sendCreatureSay(player, TALKTYPE_WHISPER, "pspsps");
		} else {
			spectatorPlayer->sendCreatureSay(player, TALKTYPE_WHISPER, text);
		}
	}
	for (const auto& spectator : spectators) {
		spectator->onCreatureSay(player, TALKTYPE_WHISPER, text);
	}
}

bool Game::playerYell(const PlayerPtr& player, const std::string& text)
{
	if (player->hasCondition(CONDITION_YELLTICKS)) {
		player->sendCancelMessage(RETURNVALUE_YOUAREEXHAUSTED);
		return false;
	}

	if (uint32_t minimumLevel = g_config.GetNumber(ConfigManager::YELL_MINIMUM_LEVEL); player->getLevel() < minimumLevel) {
		if (g_config.GetBoolean(ConfigManager::YELL_ALLOW_PREMIUM)) {
			if (player->isPremium()) {
				internalCreatureSay(player, TALKTYPE_YELL, asUpperCaseString(text), false);
				return true;
			} else {
				player->sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("You may not yell unless you have reached level {:d} or have a premium account.", minimumLevel));
			}
		} else {
			player->sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("You may not yell unless you have reached level {:d}.", minimumLevel));
		}
		return false;
	}

	if (player->getAccountType() < ACCOUNT_TYPE_GAMEMASTER) {
		auto condition = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_YELLTICKS, 30000, 0);
		player->addCondition(std::move(condition));
	}

	internalCreatureSay(player, TALKTYPE_YELL, asUpperCaseString(text), false);
	return true;
}

bool Game::playerSpeakTo(const PlayerPtr& player, SpeakClasses type, const std::string& receiver,
                         const std::string& text)
{
	const auto toPlayer = getPlayerByName(receiver);
	if (!toPlayer) {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, "A player with this name is not online.");
		return false;
	}

	if (type == TALKTYPE_PRIVATE_RED_TO && (player->hasFlag(PlayerFlag_CanTalkRedPrivate) || player->getAccountType() >= ACCOUNT_TYPE_GAMEMASTER)) {
		type = TALKTYPE_PRIVATE_RED_FROM;
	} else {
		type = TALKTYPE_PRIVATE_FROM;
	}

	if (!player->isAccessPlayer()) {
		if (uint32_t minimumLevel = g_config.GetNumber(ConfigManager::MINIMUM_LEVEL_TO_SEND_PRIVATE); player->getLevel() < minimumLevel) {
			if (g_config.GetBoolean(ConfigManager::PREMIUM_TO_SEND_PRIVATE)) {
				if (!player->isPremium()) {
					player->sendTextMessage(
						MESSAGE_STATUS_SMALL,
						fmt::format(
							"You may not send private messages unless you have reached level {:d} or have a premium account.",
							minimumLevel));
					return false;
				}
			}
			else {
				player->sendTextMessage(
					MESSAGE_STATUS_SMALL,
					fmt::format("You may not send private messages unless you have reached level {:d}.", minimumLevel));
				return false;
			}
		}
	}

	toPlayer->sendPrivateMessage(player, type, text);
	toPlayer->onCreatureSay(player, type, text);

	if (toPlayer->isInGhostMode() && !player->canSeeGhostMode(toPlayer)) {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, "A player with this name is not online.");
	} else {
		player->sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("Message sent to {:s}.", toPlayer->getName()));
	}
	return true;
}

void Game::playerSpeakToNpc(const PlayerPtr& player, const std::string& text)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, player->getPosition());
	for (const auto spectator : spectators) {
		if (spectator->getNpc()) {
			spectator->onCreatureSay(player, TALKTYPE_PRIVATE_PN, text);
		}
	}
}

//--
bool Game::canThrowObjectTo(const Position& fromPos, const Position& toPos, const bool checkLineOfSight /*= true*/, const bool sameFloor /*= false*/,
                            const int32_t rangex /*= Map::maxClientViewportX*/, const int32_t rangey /*= Map::maxClientViewportY*/)
{
	return map.canThrowObjectTo(fromPos, toPos, checkLineOfSight, sameFloor, rangex, rangey);
}

bool Game::isSightClear(const Position& fromPos, const Position& toPos, const bool sameFloor /*= false*/)
{
	return map.isSightClear(fromPos, toPos, sameFloor);
}

bool Game::internalCreatureTurn(const CreaturePtr& creature, const Direction dir)
{
	if (creature->getDirection() == dir) {
		return false;
	}

	creature->setDirection(dir);

	//send to client
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);

	for (const auto& spectator : spectators.players())
	{
		std::static_pointer_cast<Player>(spectator)->sendCreatureTurn(creature);
	}
	return true;
}

bool Game::internalCreatureSay(const CreaturePtr& creature, const SpeakClasses type, const std::string& text,
                               const bool ghostMode, SpectatorVec* spectatorsPtr/* = nullptr*/, const Position* pos/* = nullptr*/, const bool echo/* = false*/)
{
	if (text.empty()) {
		return false;
	}

	if (!pos) {
		pos = &creature->getPosition();
	}

	if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(*pos))
		spawnOverlay->Trigger(creature, Zones::SpawnTrigger::Speak);

	SpectatorVec spectators;

	if (!spectatorsPtr || spectatorsPtr->empty()) {
		// This somewhat complex construct ensures that the cached SpectatorVec
		// is used if available and if it can be used, else a local vector is
		// used (hopefully the compiler will optimize away the construction of
		// the temporary when it's not used).
		if (type != TALKTYPE_YELL && type != TALKTYPE_MONSTER_YELL) {
			map.getSpectators(spectators, *pos, false, false,
			              Map::maxClientViewportX, Map::maxClientViewportX,
			              Map::maxClientViewportY, Map::maxClientViewportY);
		} else {
			map.getSpectators(spectators, *pos, true, false, 18, 18, 14, 14);
		}
	} else {
		spectators = (*spectatorsPtr);
	}

	auto can_see_interaction = [&](const auto& c)
	{
		auto player = std::static_pointer_cast<Player>(c);
		return not ghostMode or player->canSeeCreature(creature);
	};

	for (auto player : spectators.players()
		| std::views::filter(can_see_interaction)
		| std::views::transform([](auto& c) { return std::static_pointer_cast<Player>(c); }))
	{
		player->sendCreatureSay(creature, type, text, pos);
	}
	if (not echo)
	{
		for (const auto& spectator : spectators)
		{
			spectator->onCreatureSay(creature, type, text);

			if (creature != spectator)
				g_events->eventCreatureOnHear(spectator, creature, text, type);
		}
	}
	return true;
}

// Todo : Investigate the actual necessity of creature->getHealth() > 0 checks in these methods
void Game::checkCreatureWalk(const uint32_t creatureId) noexcept
{
	const auto& creature = getCreatureByID(creatureId);
	if (creature and creature->getHealth() > 0) 
	{
		creature->onWalk();
	}
}

void Game::updateCreatureWalk(const uint32_t creatureId) noexcept
{
	const auto& creature = getCreatureByID(creatureId);
	if (creature and creature->getHealth() > 0) 
	{
		creature->goToFollowCreature();
	}
}

void Game::checkCreatureAttack(const uint32_t creatureId) noexcept
{
	const auto& creature = getCreatureByID(creatureId);
	if (creature and creature->getHealth() > 0)
	{
		creature->onAttacking(0);
	}
}

void Game::playerSecondaryAttack(const uint32_t playerId, const uint32_t targetId) noexcept
{
	const auto& player = getPlayerByID(playerId);
	if (not player or player->getHealth() <= 0)
		return;

	const auto& target = getCreatureByID(targetId);
	if (not target or target->getHealth() <= 0)
		return;

	if (player->getAttackedCreature() != target)
		return;

	player->doSecondaryAttack(target);
}

void Game::playerParryCounter(const uint32_t playerId, const uint32_t attackerId) noexcept
{
	const auto& player = getPlayerByID(playerId);
	if (not player or player->getHealth() <= 0)
		return;

	const auto& attacker = getCreatureByID(attackerId);
	if (not attacker or attacker->getHealth() <= 0)
		return;

	if (not Position::areInRange<1, 1>(player->getPosition(), attacker->getPosition()))
		return;

	const auto* voc = player->getVocation();
	if (not voc or voc->dualWield.parry_counter_multiplier <= 0.0f)
		return;

	const auto& shield = player->getInventoryItem(CONST_SLOT_LEFT);
	if (not shield or shield->getWeaponType() != WEAPON_SHIELD)
		return;

	const int32_t shieldSkill   = player->getSkillLevel(SKILL_SHIELD);
	const int32_t shieldDefense = std::max<int32_t>(0, shield->getDefense());
	const float attackFactor    = player->getAttackFactor();
	const int32_t maxDmg = static_cast<int32_t>(
		ItemEvents::getMaxWeaponDamage(player->getLevel(), shieldSkill, shieldDefense, attackFactor)
		* voc->dualWield.parry_counter_multiplier
	);

	if (maxDmg <= 0)
		return;

	auto strike = BlackTek::g_combat_registry.Create(
		static_cast<uint16_t>(BlackTek::Combat::DamageType::Physical),
		static_cast<uint32_t>(normal_random(0, maxDmg))
	);
	strike->SetConfig(BlackTek::Combat::Config::BlockedByArmor);
	strike->SetConfig(BlackTek::Combat::Config::Aggressive);
	strike->setOrigin(BlackTek::Combat::Origin::Melee);
	strike->strike_target(player, attacker);
}



void Game::addCreatureCheck(const CreaturePtr& creature) noexcept
{
	if (not creature or creature->getCreatureSubType() == CreatureSubType::Monster)
		return;

	auto c_check = creature->creatureCheck;
	auto v_check = creature->inCheckCreaturesVector;
	auto reinit = (not c_check and not v_check);
	creature->creatureCheck = true;

	if (creature->inCheckCreaturesVector)
	{
		return;
	}

	creature->inCheckCreaturesVector = true;

	if (reinit)
    {
        slots_[uniform_random(0, MaxCreatureThinkSlots - 1)].push_back(creature);
    }
    else
    {
        slots_[(current_slot_ + 1) % MaxCreatureThinkSlots].push_back(creature);
    }
}

void Game::removeCreatureCheck(const CreaturePtr& creature) noexcept
{
    if (creature->inCheckCreaturesVector)
    {
        creature->creatureCheck = false;
    }
}

void Game::creature_think_cycle() noexcept
{
    auto& checkCreatureList = slots_[current_slot_];
    current_slot_ = (current_slot_ + 1) % MaxCreatureThinkSlots;
	auto valid_creatures = checkCreatureList | std::views::filter([](const auto& creature) { return creature and creature->creatureCheck and not creature->isRemoved(); }) |
		std::views::filter([](const auto& creature) { return creature->getHealth() > 0; });

	for (auto& creature : valid_creatures)
    {
        creature->onThink(1000);
		if (creature->isRemoved() or creature->getHealth() <= 0)
		{
			continue;
		}
		creature->onAttacking(1000);
		if (creature->isRemoved() or creature->getHealth() <= 0)
		{
			continue;
		}
		creature->executeConditions(1000);
    }

    std::erase_if(checkCreatureList, [](const auto& creature) 
	{
        if (not creature->creatureCheck) 
		{
            creature->inCheckCreaturesVector = false;
            return true;
        }
        return false;
    });
}

void Game::changeSpeed(const CreaturePtr& creature, const int32_t varSpeedDelta)
{
	int32_t varSpeed = creature->getSpeed() - creature->getBaseSpeed();
	varSpeed += varSpeedDelta;

	creature->setSpeed(varSpeed);

	//send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), false, true);

	for (const auto& spectator : spectators.players())
		std::static_pointer_cast<Player>(spectator)->sendChangeSpeed(creature, creature->getStepSpeed());
}

void Game::internalCreatureChangeOutfit(const CreaturePtr& creature, const Outfit_t& outfit)
{
	if (not g_events->eventCreatureOnChangeOutfit(creature, outfit))
		return;

	creature->setCurrentOutfit(outfit);

	if (creature->isInvisible())
		return;

	//send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);

	for (const auto& spectator : spectators.players())
		std::static_pointer_cast<Player>(spectator)->sendCreatureChangeOutfit(creature, outfit);
}

void Game::internalCreatureChangeVisible(const CreaturePtr& creature, bool visible)
{
	//send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);

	for (const auto& spectator : spectators.players())
		std::static_pointer_cast<Player>(spectator)->sendCreatureChangeVisible(creature, visible);
}

void Game::changeLight(const CreatureConstPtr& creature)
{
	//send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);

	for (const auto& spectator : spectators.players())
		std::static_pointer_cast<Player>(spectator)->sendCreatureLight(creature);
}

void Game::addCreatureHealth(const CreatureConstPtr& target)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, target->getPosition(), true, true);
	addCreatureHealth(spectators, target);
}

void Game::addCreatureHealth(const CreatureConstPtr& target, std::span<const CreaturePtr> spectators)
{
	if (spectators.empty())
		return;

	NetworkMessage msg;
	ProtocolGame::AddCreatureHealth(msg, target);

	for (const auto& c : spectators)
	{
		auto* player = static_cast<Player*>(c.get());
		player->writeToOutputBuffer(msg);
	}
}

void Game::addCreatureHealth(const SpectatorVec& spectators, const CreatureConstPtr& target)
{
	const auto players = spectators.players();

	if (players.empty())
		return;

	NetworkMessage msg;
	ProtocolGame::AddCreatureHealth(msg, target);

	for (const auto& c : players)
	{
		auto* player = static_cast<Player*>(c.get());
		player->writeToOutputBuffer(msg);
	}
}

void Game::addMagicEffect(const Position& position, const uint8_t effect, std::span<const CreaturePtr> spectators)
{
	if (spectators.empty())
		return;

	NetworkMessage msg;
	ProtocolGame::AddMagicEffect(msg, position, effect);

	for (const auto& c : spectators)
	{
		auto* player = static_cast<Player*>(c.get());

		if (player->canSee(position))
			player->writeToOutputBuffer(msg);
	}
}

void Game::addMagicEffect(const Position& position, const uint8_t effect)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, position, true, true);
	addMagicEffect(spectators, position, effect);
}

void Game::addMagicEffect(const SpectatorVec& spectators, const Position& position, const uint8_t effect)
{
	const auto players = spectators.players();

	if (players.empty())
		return;

	NetworkMessage msg;
	ProtocolGame::AddMagicEffect(msg, position, effect);

	for (const auto& c : players)
	{
		auto* player = static_cast<Player*>(c.get());

		if (player->canSee(position))
			player->writeToOutputBuffer(msg);
	}
}

void Game::addDistanceEffect(const Position& fromPos, const Position& toPos, const uint8_t effect)
{
	SpectatorVec spectators, toPosSpectators;
	map.getSpectators(spectators, fromPos, true, true);
	map.getSpectators(toPosSpectators, toPos, true, true);
	spectators.addSpectators(toPosSpectators);

	addDistanceEffect(spectators, fromPos, toPos, effect);
}

void Game::addDistanceEffect(std::span<const CreaturePtr> spectators, const Position& fromPos, const Position& toPos, uint8_t effect)
{
	if (spectators.empty())
		return;

	NetworkMessage msg;
	ProtocolGame::AddDistanceShoot(msg, fromPos, toPos, effect);

	for (const auto& c : spectators)
	{
		auto* player = static_cast<Player*>(c.get());
		player->writeToOutputBuffer(msg);
	}
}

void Game::addDistanceEffect(const SpectatorVec& spectators, const Position& fromPos, const Position& toPos, uint8_t effect)
{
	const auto players = spectators.players();

	if (players.empty())
		return;

	NetworkMessage msg;
	ProtocolGame::AddDistanceShoot(msg, fromPos, toPos, effect);

	for (const auto& c : players)
	{
		auto* player = static_cast<Player*>(c.get());
		player->writeToOutputBuffer(msg);
	}
}

void Game::setAccountStorageValue(const uint32_t accountId, const uint32_t key, const int32_t value)
{
	if (value == -1) {
		accountStorageMap[accountId].erase(key);
		return;
	}

	accountStorageMap[accountId][key] = value;
}

int32_t Game::getAccountStorageValue(const uint32_t accountId, const uint32_t key) const
{
	const auto& accountMapIt = accountStorageMap.find(accountId);
	if (accountMapIt != accountStorageMap.end()) {
		const auto& storageMapIt = accountMapIt->second.find(key);
		if (storageMapIt != accountMapIt->second.end()) {
			return storageMapIt->second;
		}
	}
	return -1;
}

void Game::loadAccountStorageValues()
{
	Database& db = Database::getInstance();

	DBResult_ptr result;
	if ((result = db.storeQuery("SELECT `account_id`, `key`, `value` FROM `account_storage`"))) {
		do {
			g_game.setAccountStorageValue(result->getNumber<uint32_t>("account_id"), result->getNumber<uint32_t>("key"), result->getNumber<int32_t>("value"));
		} while (result->next());
	}
}

bool Game::saveAccountStorageValues() const
{
	DBTransaction transaction;
	Database& db = Database::getInstance();

	if (!transaction.begin()) {
		return false;
	}

	if (!db.executeQuery("DELETE FROM `account_storage`")) {
		return false;
	}

	for (const auto& accountIt : g_game.accountStorageMap) {
		if (accountIt.second.empty()) {
			continue;
		}

		DBInsert accountStorageQuery("INSERT INTO `account_storage` (`account_id`, `key`, `value`) VALUES");
		for (const auto& storageIt : accountIt.second) {
			if (!accountStorageQuery.addRow(fmt::format("{:d}, {:d}, {:d}", accountIt.first, storageIt.first, storageIt.second))) {
				return false;
			}
		}

		if (!accountStorageQuery.execute()) {
			return false;
		}
	}

	return transaction.commit();
}

void Game::startDecay(const ItemPtr& item)
{
	if (!item || !item->canDecay()) {
		return;
	}

	ItemDecayState_t decayState = item->getDecaying();
	if (decayState == DECAYING_TRUE) {
		return;
	}

	if (item->getDuration() > 0) {
		item->setDecaying(DECAYING_TRUE);
		const auto& item_type = Item::items[item->getID()];
		const uint32_t duration = item->getDuration();
		const int64_t call_time = Expirable::Now();
		const int64_t expiration = duration + call_time;
		auto expirable_data = Expirable(item, expiration, call_time);

		// Equippable expirable
        if (item_type.resumable)
		{
            g_game.equipped_decay_precache.push_back(std::move(expirable_data));
			return;
		}
		g_game.map_decay_precache.push_back(expirable_data);
	} else {
		internalDecayItem(item);
	}
}

void Game::internalDecayItem(const ItemPtr& item)
{
    const int32_t decayTo = item->getDecayTo();

    if (decayTo > 0) 
	{
        startDecay(transformItem(item, decayTo));
    }
    else if (decayTo == 0)
	{
        const auto location = item->getLocation();
        if (not location)
		{
			BlackTek::Console::Error("Game::internalDecayItem ~ Item has decayTo of 0 but no parent, item id: {}", item->getID());
            return;
        }

        if (const ReturnValue ret = internalRemoveItem(item); ret != RETURNVALUE_NOERROR) 
		{
			BlackTek::Console::Warn("Game::internalDecayItem ~ Failed to remove item, error: {}, item id: {}", static_cast<int>(ret), item->getID());
        }
    }
    else 
	{
        BlackTek::Console::Error("Game::internalDecayItem ~ Invalid decayTo value: {}, item id: {}", decayTo, item->getID());
    }
}

void Game::addEquippedItemDecay(Expirable entry) noexcept
{
	decaying_eq.erase(entry);
	decaying_eq.insert(entry);
	equipped_expirables.push(std::move(entry));
}

void Game::addMapItemDecay(Expirable entry) noexcept
{
    map_expirables.push(entry);
}

BlackTek::Common::CoroTask Game::equipment_decay_cycle() noexcept
{
    while (true) 
    {
        const int64_t call_time = Expirable::Now();
        while (not equipped_expirables.empty() and equipped_expirables.top().getExpiration() <= call_time)
        {
            Expirable expired_data = equipped_expirables.top();
            equipped_expirables.pop();

			if (auto it = decaying_eq.find(expired_data); it != decaying_eq.end() and it->getExpiration() == expired_data.getExpiration())
			{
				const auto item = expired_data.getItem();
				decaying_eq.erase(it);
				if (item and not item->isRemoved() and item->getDecaying() == DECAYING_TRUE)
					internalDecayItem(item);
			}
        }

        uint32_t next_time = EquipmentDecayMaxInterval;
        if (not equipped_expirables.empty()) 
        {
            const int64_t next_expiration_time = equipped_expirables.top().getExpiration();
            next_time = static_cast<uint32_t>(std::min<int64_t>((next_expiration_time - call_time), EquipmentDecayMaxInterval));
        }
        co_await SleepFor{next_time};
    }
}

BlackTek::Common::CoroTask Game::item_decay_cycle() noexcept
{
    while (true) 
	{
        const int64_t call_time = Expirable::Now();
       while (not map_expirables.empty() and map_expirables.top().getExpiration() <= call_time)
		{
			auto item = map_expirables.top().getItem();
			map_expirables.pop();
    
			if (item and not item->isRemoved() and item->getDecaying() == DECAYING_TRUE)
			{
				internalDecayItem(item);
			}
		}

        uint32_t next_time = MapDecayMaxInterval;
        if (not map_expirables.empty()) 
		{
            const int64_t next_expiration_time = map_expirables.top().getExpiration();
            next_time = static_cast<uint32_t>(std::min<int64_t>((next_expiration_time - call_time), MapDecayMaxInterval));
        }
        co_await SleepFor{next_time};
    }
}

void Game::checkLight()
{
	static auto next_tick = std::chrono::steady_clock::now();
	g_scheduler.addEvent(createSchedulerTask(BlackTek::NextResyncDelay(next_tick, EVENT_LIGHTINTERVAL), [=, this]() { checkLight(); }));
	uint8_t previousLightLevel = lightLevel;
	updateWorldLightLevel();
	
	if (previousLightLevel != lightLevel) {
		LightInfo lightInfo = getWorldLightInfo();

		for (const auto& val : players | std::views::values) {
			val->sendWorldLight(lightInfo);
		}
	}
}

void Game::updateWorldLightLevel()
{
	if (getWorldTime() >= GAME_SUNRISE && getWorldTime() <= GAME_DAYTIME) {
		lightLevel = ((GAME_DAYTIME - GAME_SUNRISE) - (GAME_DAYTIME - getWorldTime())) * static_cast<float>(LIGHT_CHANGE_SUNRISE) + LIGHT_NIGHT;
	} else if (getWorldTime() >= GAME_SUNSET && getWorldTime() <= GAME_NIGHTTIME) {
		lightLevel = LIGHT_DAY - ((getWorldTime() - GAME_SUNSET) * static_cast<float>(LIGHT_CHANGE_SUNSET));
	} else if (getWorldTime() >= GAME_NIGHTTIME || getWorldTime() < GAME_SUNRISE) {
		lightLevel = LIGHT_NIGHT;
	} else {
		lightLevel = LIGHT_DAY;
	}
}

void Game::updateWorldTime()
{
	static auto next_tick = std::chrono::steady_clock::now();
	g_scheduler.addEvent(createSchedulerTask(BlackTek::NextResyncDelay(next_tick, EVENT_WORLDTIMEINTERVAL), [=, this]() { updateWorldTime(); }));
	const time_t osTime = time(nullptr);
	const auto timeInfo = localtime(&osTime);
	worldTime = (timeInfo->tm_sec + (timeInfo->tm_min * 60)) / 2.5f;
}

Guild_ptr Game::getGuild(uint32_t id) const
{
	auto it = guilds.find(id);
	if (it == guilds.end()) {
		return nullptr;
	}
	return it->second;
}

void Game::addGuild(Guild_ptr guild) { 
	if (!guild) {
		return;
	}

	guilds[guild->getId()] = guild;
}

void Game::removeGuild(uint32_t guildId) {
	guilds.erase(guildId);
}

void Game::shutdown()
{
	std::cout << "Shutting down..." << std::flush;

	g_scheduler.shutdown();
	g_databaseTasks.shutdown();
	g_dispatcher.shutdown();
	g_utility_boss.shutdown();

	BlackTek::MonsterAi::g_registry.Shutdown();
	g_monsters.ReleaseSnapshots();

	BlackTek::Console::Info(
		"FrameArena stats at shutdown: total_allocs={}, max_frame_bytes={}, oversize_allocs={}, live_frames={}",
		BlackTek::Common::FrameArena::TotalAllocations(),
		BlackTek::Common::FrameArena::MaxFrameSize(),
		BlackTek::Common::FrameArena::Oversize(),
		BlackTek::Common::FrameArena::Live());

	BlackTek::Common::FrameArena::Unbind();

	Zones::ZoneManager::Clear();
	raids.clear();

	decay_clean_cycle();

	if (serviceManager) {
		serviceManager->stop();
	}

	ConnectionManager::getInstance().closeAll();

	std::cout << " done!" << std::endl;
}

void Game::coro_timer_cycle()
{
	creature_think_cycle();
	g_timer_queue.tick();

	Zones::ZoneManager::DrainGraveyard();
}

void Game::decay_clean_cycle()
{
	for (auto& expirable : equipped_decay_precache) 
	{
		addEquippedItemDecay(std::move(expirable));
	}

	for (auto& expirable : map_decay_precache)
	{
		addMapItemDecay(std::move(expirable));
	}

	equipped_decay_precache.clear();
    map_decay_precache.clear();

	static auto next_tick = std::chrono::steady_clock::now();
	g_scheduler.addEvent(createSchedulerTask(BlackTek::NextResyncDelay(next_tick, EVENT_DUMP_DECAY), [this]() { decay_clean_cycle(); }));
}

void Game::broadcastMessage(const std::string& text, const MessageClasses type) const
{
	std::cout << "> Broadcasted message: \"" << text << "\"." << std::endl;
	for (const auto& val : players | std::views::values) {
		val->sendTextMessage(type, text);
	}
}

void Game::updateCreatureWalkthrough(const CreatureConstPtr& creature)
{
	//send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);

	for (const auto& spectator : spectators.players())
	{
		const auto& spectatorPlayer = std::static_pointer_cast<Player>(spectator);
		spectatorPlayer->sendCreatureWalkthrough(creature, spectatorPlayer->canWalkthroughEx(creature));
	}
}

void Game::notifySpectators(const CreatureConstPtr& creature)
{
	// send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);

	for (const auto& spectator : spectators.players())
	{
		std::static_pointer_cast<Player>(spectator)->sendUpdateTileCreature(creature);
	}
}

void Game::updateCreatureSkull(const CreatureConstPtr& creature)
{
	if (getWorldType() != WORLD_TYPE_PVP)
		return;

	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);

	for (const auto& spectator : spectators.players())
	{
		std::static_pointer_cast<Player>(spectator)->sendCreatureSkull(creature);
	}
}

void Game::updatePlayerShield(const PlayerPtr& player)
{
	SpectatorVec spectators;
	map.getSpectators(spectators, player->getPosition(), true, true);

	for (const auto& spectator : spectators.players())
		std::static_pointer_cast<Player>(spectator)->sendCreatureShield(player);
}

void Game::updatePlayerHelpers(const PlayerConstPtr& player)
{
	uint32_t creatureId = player->getID();
	uint16_t helpers = player->getHelpers();

	SpectatorVec spectators;
	map.getSpectators(spectators, player->getPosition(), true, true);

	for (const auto& spectator : spectators.players())
		std::static_pointer_cast<Player>(spectator)->sendCreatureHelpers(creatureId, helpers);
}

void Game::updateCreatureType(const CreaturePtr& creature)
{
	PlayerPtr masterPlayer = nullptr;

	const uint32_t creatureId = creature->getID();
	CreatureType_t creatureType = creature->getType();
	if (creatureType == CREATURETYPE_MONSTER) {
		if (const auto master = creature->getMaster()) {
			masterPlayer = master->getPlayer();
			if (masterPlayer) {
				creatureType = CREATURETYPE_SUMMON_HOSTILE;
			}
		}
	}

	//send to clients
	SpectatorVec spectators;
	map.getSpectators(spectators, creature->getPosition(), true, true);

	if (creatureType == CREATURETYPE_SUMMON_HOSTILE)
	{
		for (const auto& c : spectators.players())
		{
			const auto* player = static_cast<Player*>(c.get());

			if (masterPlayer.get() == player)
				player->sendCreatureType(creatureId, CREATURETYPE_SUMMON_OWN);
			else
				player->sendCreatureType(creatureId, creatureType);
		}
	}
	else
	{
		for (const auto& c : spectators.players())
			static_cast<Player*>(c.get())->sendCreatureType(creatureId, creatureType);
	}
}

void Game::loadMotdNum()
{
	Database& db = Database::getInstance();

	DBResult_ptr result = db.storeQuery("SELECT `value` FROM `server_config` WHERE `config` = 'motd_num'");
	if (result) {
		motdNum = result->getNumber<uint32_t>("value");
	} else {
		db.executeQuery("INSERT INTO `server_config` (`config`, `value`) VALUES ('motd_num', '0')");
	}

	result = db.storeQuery("SELECT `value` FROM `server_config` WHERE `config` = 'motd_hash'");
	if (result) {
		motdHash = result->getString("value");
		if (motdHash != transformToSHA1(g_config.GetString(ConfigManager::MOTD))) {
			++motdNum;
		}
	} else {
		db.executeQuery("INSERT INTO `server_config` (`config`, `value`) VALUES ('motd_hash', '')");
	}
}

void Game::saveMotdNum() const
{
	Database& db = Database::getInstance();
	db.executeQuery(fmt::format("UPDATE `server_config` SET `value` = '{:d}' WHERE `config` = 'motd_num'", motdNum));
	db.executeQuery(fmt::format("UPDATE `server_config` SET `value` = '{:s}' WHERE `config` = 'motd_hash'", transformToSHA1(g_config.GetString(ConfigManager::MOTD))));
}

void Game::checkPlayersRecord()
{
	const size_t playersOnline = getPlayersOnline();
	if (playersOnline > playersRecord) {
		const uint32_t previousRecord = playersRecord;
		playersRecord = playersOnline;

		for (auto& it : g_globalEvents->getEventMap(GLOBALEVENT_RECORD)) {
			it.second.executeRecord(playersRecord, previousRecord);
		}
		updatePlayersRecord();
	}
}

void Game::updatePlayersRecord() const
{
	Database& db = Database::getInstance();
	db.executeQuery(fmt::format("UPDATE `server_config` SET `value` = '{:d}' WHERE `config` = 'players_record'", playersRecord));
}

void Game::loadPlayersRecord()
{
	Database& db = Database::getInstance();

	if (const DBResult_ptr result = db.storeQuery("SELECT `value` FROM `server_config` WHERE `config` = 'players_record'")) {
		playersRecord = result->getNumber<uint32_t>("value");
	} else {
		db.executeQuery("INSERT INTO `server_config` (`config`, `value`) VALUES ('players_record', '0')");
	}
}

void Game::playerInviteToParty(const uint32_t playerId, const uint32_t invitedId)
{
	if (playerId == invitedId)
		return;

	const auto player = getPlayerByID(playerId);

	if (not player)
		return;

	if (Zones::ZoneManager::HasWorldFlag(player->getPosition(), Zones::ZoneFlag::NoParty))
		return;

	auto invitedPlayer = getPlayerByID(invitedId);

	if (not invitedPlayer or invitedPlayer->isInviting(player))
		return;

	if (invitedPlayer->getParty())
	{
		player->sendTextMessage(MESSAGE_INFO_DESCR, fmt::format("{:s} is already in a party.", invitedPlayer->getName()));
		return;
	}

	auto party = player->getParty();
	if (not party) 
	{
		party = Party::make(player);
		player->setParty(party->getId());
	}
	else if (party->getLeader() != player)
	{
		return;
	}

	if (not party->invitePlayer(invitedPlayer))
		party->DiscardIfEmpty();
}

void Game::playerJoinParty(const uint32_t playerId, const uint32_t leaderId)
{
	auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (Zones::ZoneManager::HasWorldFlag(player->getPosition(), Zones::ZoneFlag::NoParty))
		return;

	const auto leader = getPlayerByID(leaderId);
	if (!leader || !leader->isInviting(player)) {
		return;
	}

	const auto party = leader->getParty();
	if (!party || party->getLeader() != leader) {
		return;
	}

	if (player->getParty()) {
		player->sendTextMessage(MESSAGE_INFO_DESCR, "You are already in a party.");
		return;
	}

	party->joinParty(player);
}

void Game::playerRevokePartyInvitation(const uint32_t playerId, const uint32_t invitedId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto party = player->getParty();
	if (!party || party->getLeader() != player) {
		return;
	}

	auto invitedPlayer = getPlayerByID(invitedId);
	if (!invitedPlayer || !player->isInviting(invitedPlayer)) {
		return;
	}

	party->revokeInvitation(invitedPlayer);
}

void Game::playerPassPartyLeadership(const uint32_t playerId, const uint32_t newLeaderId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto party = player->getParty();
	if (!party || party->getLeader() != player) {
		return;
	}

	const auto newLeader = getPlayerByID(newLeaderId);
	if (!newLeader || !player->isPartner(newLeader)) {
		return;
	}

	party->passPartyLeadership(newLeader);
}

void Game::playerLeaveParty(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto party = player->getParty();
	if (!party) {
		return;
	}

	if (player->hasCondition(CONDITION_INFIGHT)) {
		player->sendCancelMessage("You may not leave the party during a fight.");
		return;
	}

	party->leaveParty(player);
}

void Game::playerEnableSharedPartyExperience(const uint32_t playerId, bool sharedExpActive)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	const auto party = player->getParty();
	if (!party) {
		return;
	}

	if (player->hasCondition(CONDITION_INFIGHT) && player->getZone() != ZONE_PROTECTION) {
		player->sendCancelMessage("You cannot enable shared experience during a fight.");
		return;
	}

	party->setSharedExperience(player, sharedExpActive);
}

void Game::openPlayerStore(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (not player)
	{
		return;
	}

	player->sendOpenStore(player);
}

void Game::playerSelectStoreCategory(const uint32_t playerId, const std::string& categoryName)
{
	const auto player = getPlayerByID(playerId);
	if (not player)
	{
		return;
	}

	const auto window = g_storeManager.getWindowForAccountType(player->getAccountType());
	if (not window)
	{
		return;
	}

	if (const auto* category = window->getCategoryByName(categoryName))
	{
		player->sendStoreOffers(*category);
	}
}

void Game::playerOpenStoreHistory(const uint32_t /* playerId */, const uint8_t /* entryType */)
{
}

void Game::playerRequestStoreHistory(const uint32_t /* playerId */, const uint32_t /* page */)
{
}

void Game::playerTransferCoins(const uint32_t playerId, const std::string& recipientName, const uint16_t amount)
{
	const auto player = getPlayerByID(playerId);
	if (not player)
	{
		return;
	}

	const uint32_t currentCoins = player->getStoreCoins();
	const uint32_t currentTransferableCoins = player->getStoreTransferableCoins();
	player->sendStorePurchaseResult(false, "Coin transfers are not currently available.", currentCoins, currentTransferableCoins);
}

void Game::playerPurchaseStoreOffer(
    const uint32_t      playerId,
    const uint32_t      offerId,
    const uint8_t       offerType,
    const std::string&  param)
{
	const auto player = getPlayerByID(playerId);
	if (not player)
	{
		return;
	}

	const auto window = g_storeManager.getWindowForAccountType(player->getAccountType());
	if (not window)
	{
		return;
	}

	for (const auto& category : window->getCategories())
	{
		const auto* product = category->getProductById(offerId);
		if (not product)
		{
			continue;
		}

		if (not product->enabled)
		{
			player->sendStorePurchaseResult(false, "This offer is not available.", player->getStoreCoins(), player->getStoreTransferableCoins());
			return;
		}

		if (product->price > 0)
		{
			player->sendStorePurchaseResult(false, "This offer cannot be purchased because no coin balance is available.", player->getStoreCoins(), player->getStoreTransferableCoins());
			return;
		}

		std::string reason;
		if (category->canPurchaseScriptId != -1 and not category->executeCanPurchase(player, offerId, reason))
		{
			player->sendStorePurchaseResult(false, reason, player->getStoreCoins(), player->getStoreTransferableCoins());
			return;
		}

		bool purchased = true;
		if (category->onPurchaseScriptId != -1)
		{
			purchased = category->executePurchase(player, offerId, offerType, param);
		}

		player->sendStorePurchaseResult(purchased, purchased ? "Purchase successful!" : "Purchase failed.", player->getStoreCoins(), player->getStoreTransferableCoins());
		return;
	}
}

void Game::sendGuildMotd(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (const auto guild = player->getGuild()) {
		player->sendChannelMessage("Message of the Day", guild->getMotd(), TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
	}
}

void Game::kickPlayer(const uint32_t playerId, const bool displayEffect)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->kickPlayer(displayEffect);
}

void Game::playerReportRuleViolation(const uint32_t playerId, const std::string& targetName, uint8_t reportType, uint8_t reportReason, const std::string& comment, const std::string& translation)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	g_events->eventPlayerOnReportRuleViolation(player, targetName, reportType, reportReason, comment, translation);
}

void Game::playerReportBug(const uint32_t playerId, const std::string& message, const Position& position, uint8_t category)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	g_events->eventPlayerOnReportBug(player, message, position, category);
}

void Game::playerDebugAssert(const uint32_t playerId, const std::string& assertLine, const std::string& date, const std::string& description, const std::string& comment)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	// TODO: move debug assertions to database
	if (const auto file = fopen("client_assertions.txt", "a")) {
		fprintf(file, "----- %s - %s (%s) -----\n", formatDate(time(nullptr)).c_str(), player->getName().c_str(), convertIPToString(player->getIP()).c_str());
		fprintf(file, "%s\n%s\n%s\n%s\n", assertLine.c_str(), date.c_str(), description.c_str(), comment.c_str());
		fclose(file);
	}
}

void Game::playerLeaveMarket(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	player->setInMarket(false);
}

void Game::playerBrowseMarket(const uint32_t playerId, const uint16_t itemID)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!player->isInMarket()) {
		return;
	}

	const ItemType& it = Item::items[itemID];
	if (it.getID() == 0 or it.wareId == 0) {
		return;
	}

	const MarketOfferList& buyOffers = IOMarket::getActiveOffers(MARKETACTION_BUY, it.getID());
	const MarketOfferList& sellOffers = IOMarket::getActiveOffers(MARKETACTION_SELL, it.getID());
	player->sendMarketBrowseItem(it.getID(), buyOffers, sellOffers);
	// player->sendMarketDetail(it.id); // we temporarily disable this until we discover which part of the method is sending back packets
}

void Game::playerBrowseMarketOwnOffers(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!player->isInMarket()) {
		return;
	}

	const MarketOfferList& buyOffers = IOMarket::getOwnOffers(MARKETACTION_BUY, player->getGUID());
	const MarketOfferList& sellOffers = IOMarket::getOwnOffers(MARKETACTION_SELL, player->getGUID());
	player->sendMarketBrowseOwnOffers(buyOffers, sellOffers);
}

void Game::playerBrowseMarketOwnHistory(const uint32_t playerId)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!player->isInMarket()) {
		return;
	}

	const HistoryMarketOfferList& buyOffers = IOMarket::getOwnHistory(MARKETACTION_BUY, player->getGUID());
	const HistoryMarketOfferList& sellOffers = IOMarket::getOwnHistory(MARKETACTION_SELL, player->getGUID());
	player->sendMarketBrowseOwnHistory(buyOffers, sellOffers);
}

void Game::playerCreateMarketOffer(const uint32_t playerId, uint8_t type, const uint16_t spriteId, const uint16_t amount, const uint32_t price, const bool anonymous)
{
	if (amount == 0 || amount > 64000) {
		return;
	}

	if (price == 0 || price > 999999999) {
		return;
	}

	if (type != MARKETACTION_BUY && type != MARKETACTION_SELL) {
		return;
	}

	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!player->isInMarket()) {
		return;
	}

	if (Zones::ZoneManager::HasWorldFlag(player->getPosition(), Zones::ZoneFlag::NoTransaction))
		return;

	if (g_config.GetBoolean(ConfigManager::MARKET_PREMIUM) && !player->isPremium()) {
		player->sendMarketLeave();
		return;
	}

	const ItemType& itt = Item::items.getItemType(spriteId);
	if (itt.getID() == 0 || itt.wareId == 0) {
		return;
	}

	const ItemType& it = Item::items.getItemType(itt.wareId);
	if (it.getID() == 0 || it.wareId == 0) {
		return;
	}

	if (!it.stackable && amount > 2000) {
		return;
	}

	const uint32_t maxOfferCount = g_config.GetNumber(ConfigManager::MAX_MARKET_OFFERS_AT_A_TIME_PER_PLAYER);
	if (maxOfferCount != 0 && IOMarket::getPlayerOfferCount(player->getGUID()) >= maxOfferCount) {
		return;
	}

	uint64_t fee = (price / 100.) * amount;
	if (fee < 20) {
		fee = 20;
	} else if (fee > 1000) {
		fee = 1000;
	}

	uint64_t playerMoney = player->getMoney();
	uint64_t totalDebit = fee;
	std::vector<ItemPtr> itemList;
	if (type == MARKETACTION_SELL) {
		if (fee > (playerMoney + player->bankBalance)) {
			return;
		}

		itemList = getMarketItemList(it.wareId, amount, player);
		if (itemList.empty()) {
			return;
		}
	} else {
		totalDebit += static_cast<uint64_t>(price) * amount;
		if (totalDebit > (playerMoney + player->bankBalance)) {
			return;
		}
	}

	if (not IOMarket::createOffer(player->getGUID(), static_cast<MarketAction_t>(type), it.getID(), amount, price, anonymous))
	{
		BlackTek::Console::Database::Error("Game::playerCreateMarketOffer: failed to insert market offer for player {}, no items or money were taken", player->getGUID());
		player->sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
		return;
	}

	if (type == MARKETACTION_SELL)
	{
		if (it.stackable) {
			uint16_t tmpAmount = amount;
			for (const auto item : itemList) {
				const uint16_t removeCount = std::min<uint16_t>(tmpAmount, item->getItemCount());
				tmpAmount -= removeCount;
				internalRemoveItem(item, removeCount);

				if (tmpAmount == 0) {
					break;
				}
			}
		} else {
			for (const auto item : itemList) {
				internalRemoveItem(item);
			}
		}
	}

	const auto debitCash = std::min(playerMoney, totalDebit);
	const auto debitBank = totalDebit - debitCash;
	removeMoney({ .player = player }, debitCash);
	player->bankBalance -= debitBank;

	player->sendMarketEnter();
	const MarketOfferList& buyOffers = IOMarket::getActiveOffers(MARKETACTION_BUY, it.getID());
	const MarketOfferList& sellOffers = IOMarket::getActiveOffers(MARKETACTION_SELL, it.getID());
	player->sendMarketBrowseItem(it.getID(), buyOffers, sellOffers);
}

void Game::playerCancelMarketOffer(const uint32_t playerId, const uint32_t timestamp, const uint16_t counter)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!player->isInMarket()) {
		return;
	}

	MarketOfferEx offer = IOMarket::getOfferByCounter(timestamp, counter);
	if (offer.id == 0 || offer.playerId != player->getGUID()) {
		return;
	}

	const ItemType& it = Item::items[offer.itemId];
	if (offer.type != MARKETACTION_BUY and it.getID() == 0)
		return;

	if (not IOMarket::moveOfferToHistory(offer.id, OFFERSTATE_CANCELLED))
		return;

	if (offer.type == MARKETACTION_BUY) {
		player->bankBalance += static_cast<uint64_t>(offer.price) * offer.amount;
		player->sendMarketEnter();
	} else {
		const ItemPtr inbox = player->getInbox()->getOwner();
		if (it.stackable) {
			uint16_t tmpAmount = offer.amount;
			while (tmpAmount > 0) {
				int32_t stackCount = std::min<int32_t>(100, tmpAmount);
				auto item = Item::CreateItem(it.getID(), stackCount);
				if (internalAddItem({ .containerItem = inbox }, item, INDEX_ANYWHERE, FLAG_NOLIMIT) != RETURNVALUE_NOERROR)
				{
					item.reset();
					break;
				}

				tmpAmount -= stackCount;
			}
		} else {
			int32_t subType;
			if (it.charges != 0) {
				subType = it.charges;
			} else {
				subType = -1;
			}

			for (uint16_t i = 0; i < offer.amount; ++i) {
				auto item = Item::CreateItem(it.getID(), subType);
				if (internalAddItem({ .containerItem = inbox }, item, INDEX_ANYWHERE, FLAG_NOLIMIT) != RETURNVALUE_NOERROR)
				{
					item.reset();
					break;
				}
			}
		}
	}

	offer.amount = 0;
	offer.timestamp += g_config.GetNumber(ConfigManager::MARKET_OFFER_DURATION);
	player->sendMarketCancelOffer(offer);
	player->sendMarketEnter();
}

void Game::playerAcceptMarketOffer(const uint32_t playerId, const uint32_t timestamp, const uint16_t counter, const uint16_t amount)
{
	if (amount == 0 || amount > 64000) {
		return;
	}

	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!player->isInMarket()) {
		return;
	}

	if (Zones::ZoneManager::HasWorldFlag(player->getPosition(), Zones::ZoneFlag::NoTransaction))
		return;

	MarketOfferEx offer = IOMarket::getOfferByCounter(timestamp, counter);
	if (offer.id == 0) {
		return;
	}

	uint32_t offerAccountId = IOLoginData::getAccountIdByPlayerId(offer.playerId);
	if (offerAccountId == player->getAccount()) {
		return;
	}

	if (amount > offer.amount) {
		return;
	}

	const ItemType& it = Item::items[offer.itemId];
	if (it.getID() == 0) {
		return;
	}

	uint64_t totalPrice = static_cast<uint64_t>(offer.price) * amount;

	if (offer.type == MARKETACTION_BUY) {
		const auto& itemList = getMarketItemList(it.wareId, amount, player);
		if (itemList.empty()) {
			return;
		}

		auto buyerPlayer = getPlayerByGUID(offer.playerId);
		if (!buyerPlayer) {
			buyerPlayer = std::make_shared<Player>(nullptr);
			if (!IOLoginData::loadPlayerById(buyerPlayer, offer.playerId)) {
				return;
			}
		}

		if (not IOMarket::SettleAcceptedOffer(offer, player->getGUID(), amount, player->bankBalance))
			return;

		if (it.stackable) {
			uint16_t tmpAmount = amount;
			for (const auto& item : itemList) {
				const uint16_t removeCount = std::min<uint16_t>(tmpAmount, item->getItemCount());
				tmpAmount -= removeCount;
				internalRemoveItem(item, removeCount);

				if (tmpAmount == 0) {
					break;
				}
			}
		} else {
			for (const auto& item : itemList) {
				internalRemoveItem(item);
			}
		}

		player->bankBalance += totalPrice;

		const ItemPtr inbox = buyerPlayer->getInbox()->getOwner();
		if (it.stackable) {
			uint16_t tmpAmount = amount;
			while (tmpAmount > 0) {
				uint16_t stackCount = std::min<uint16_t>(100, tmpAmount);
				auto item = Item::CreateItem(it.getID(), stackCount);
				if (internalAddItem({ .containerItem = inbox }, item, INDEX_ANYWHERE, FLAG_NOLIMIT) != RETURNVALUE_NOERROR)
				{
					break;
				}

				tmpAmount -= stackCount;
			}
		} else {
			int32_t subType;
			if (it.charges != 0) {
				subType = it.charges;
			} else {
				subType = -1;
			}

			for (uint16_t i = 0; i < amount; ++i) {
				auto item = Item::CreateItem(it.getID(), subType);
				if (internalAddItem({ .containerItem = inbox }, item, INDEX_ANYWHERE, FLAG_NOLIMIT) != RETURNVALUE_NOERROR)
				{
					break;
				}
			}
		}

		if (buyerPlayer->isOffline()) {
			IOLoginData::savePlayer(buyerPlayer);
		} else {
			buyerPlayer->onReceiveMail();
		}
	} else {
		if (totalPrice > (player->getMoney() + player->bankBalance)) {
			return;
		}

		const auto debitCash = std::min(player->getMoney(), totalPrice);
		const auto debitBank = totalPrice - debitCash;
		const auto sellerPlayer = getPlayerByGUID(offer.playerId);
		const std::optional<uint64_t> sellerBalance = sellerPlayer ? std::optional<uint64_t>(sellerPlayer->bankBalance) : std::nullopt;
		if (not IOMarket::SettleAcceptedOffer(offer, player->getGUID(), amount, sellerBalance))
			return;

		removeMoney({ .player = player }, debitCash);
		player->bankBalance -= debitBank;

		const ItemPtr inbox = player->getInbox()->getOwner();
		if (it.stackable) {
			uint16_t tmpAmount = amount;
			while (tmpAmount > 0) {
				uint16_t stackCount = std::min<uint16_t>(100, tmpAmount);
				auto item = Item::CreateItem(it.getID(), stackCount);
				if (internalAddItem({ .containerItem = inbox }, item, INDEX_ANYWHERE, FLAG_NOLIMIT) != RETURNVALUE_NOERROR)
				{
					item.reset();
					break;
				}

				tmpAmount -= stackCount;
			}
		} else {
			int32_t subType;
			if (it.charges != 0) {
				subType = it.charges;
			} else {
				subType = -1;
			}

			for (uint16_t i = 0; i < amount; ++i) {
				auto item = Item::CreateItem(it.getID(), subType);
				if (internalAddItem({ .containerItem = inbox }, item, INDEX_ANYWHERE, FLAG_NOLIMIT) != RETURNVALUE_NOERROR)
				{
					item.reset();
					break;
				}
			}
		}

		if (sellerPlayer) {
			sellerPlayer->bankBalance += totalPrice;
		}

		player->onReceiveMail();
	}

	const int32_t marketOfferDuration = g_config.GetNumber(ConfigManager::MARKET_OFFER_DURATION);

	offer.amount -= amount;

	player->sendMarketEnter();
	offer.timestamp += marketOfferDuration;
	player->sendMarketAcceptOffer(offer);
}

void Game::parsePlayerExtendedOpcode(const uint32_t playerId, const uint8_t opcode, const std::string& buffer)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	for (const auto creatureEvent : player->getCreatureEvents(CREATURE_EVENT_EXTENDED_OPCODE)) {
		creatureEvent->executeExtendedOpcode(player, opcode, buffer);
	}
}

std::vector<ItemPtr> Game::getMarketItemList(const uint16_t wareId, const uint16_t sufficientCount, const PlayerConstPtr& player)
{
	uint16_t count = 0;
	std::list<ContainerPtr> containers{ player->getInbox() };

	if (player->depotChests)
	{
		for (const auto& val : *player->depotChests | std::views::values) 
		{
			if (not val->empty())
				containers.push_front(val);
		}
	}

	std::vector<ItemPtr> itemList;
	do {
		auto container = containers.front();
		containers.pop_front();

		for (const auto item : container->getItemList()) {
			const auto containerItem = item->getContainer();
			if (containerItem && !containerItem->empty()) {
				containers.push_back(containerItem);
				continue;
			}

			const ItemType& itemType = Item::items[item->getID()];
			if (itemType.wareId != wareId) {
				continue;
			}

			if (containerItem && (!itemType.isContainer() || containerItem->capacity() != itemType.maxItems)) {
				continue;
			}

			if (!item->hasMarketAttributes()) {
				continue;
			}

			itemList.push_back(item);

			count += Item::countByType(item, -1);
			if (count >= sufficientCount) {
				return itemList;
			}
		}
	} while (!containers.empty());
	return {};
}

void Game::forceAddCondition(const uint32_t creatureId, ConditionHandle condition)
{
	const auto creature = getCreatureByID(creatureId);
	if (!creature)
		return; // ConditionHandle auto-releases

	creature->addCondition(std::move(condition), true);
}

void Game::forceRemoveCondition(const uint32_t creatureId, ConditionType_t type)
{
	const auto creature = getCreatureByID(creatureId);
	if (!creature) {
		return;
	}

	creature->removeCondition(type, true);
}

void Game::sendOfflineTrainingDialog(const PlayerPtr& player) const
{
	if (!player) {
		return;
	}

	if (!player->hasModalWindowOpen(offlineTrainingWindow.id)) {
		player->sendModalWindow(offlineTrainingWindow);
	}
}

void Game::playerAnswerModalWindow(const uint32_t playerId, const uint32_t modalWindowId, const uint8_t button, const uint8_t choice)
{
	const auto player = getPlayerByID(playerId);
	if (!player) {
		return;
	}

	if (!player->hasModalWindowOpen(modalWindowId)) {
		return;
	}

	player->onModalWindowHandled(modalWindowId);

	if (player->isAccountManager()) 
	{
		if (player->getAccount() == 1) 
		{
			g_game.onAccountManagerInput(player, modalWindowId, button, choice);
		}
		else
		{
			g_game.onPrivateAccountManagerInput(player, modalWindowId, button, choice);
		}
		return;
	}

	// offline training, hard-coded
	if (modalWindowId == std::numeric_limits<uint32_t>::max()) {
		if (button == offlineTrainingWindow.defaultEnterButton) {
			if (choice == SKILL_SWORD || choice == SKILL_AXE || choice == SKILL_CLUB || choice == SKILL_DISTANCE || choice == SKILL_MAGLEVEL) {
				const auto bedItem = player->getBedItem();
				if (bedItem && bedItem->sleep(player)) {
					player->setOfflineTrainingSkill(choice);
					return;
				}
			}
		} else {
			player->sendTextMessage(MESSAGE_EVENT_ADVANCE, "Offline training aborted.");
		}

		player->setBedItem(nullptr);
	} else {
		for (auto creatureEvent : player->getCreatureEvents(CREATURE_EVENT_MODALWINDOW)) {
			creatureEvent->executeModalWindow(player, modalWindowId, button, choice);
		}
	}
}

void Game::addPlayer(PlayerPtr player)
{
	const std::string& lowercase_name = asLowerCaseString(player->getName());
	mappedPlayerNames[lowercase_name] = player;
	mappedPlayerGuids[player->getGUID()] = player;
	wildcardTree.insert(lowercase_name);
	players[player->getID()] = player;
}

void Game::removePlayer(const PlayerPtr& player)
{
	const std::string& lowercase_name = asLowerCaseString(player->getName());
	mappedPlayerNames.erase(lowercase_name);
	mappedPlayerGuids.erase(player->getGUID());
	wildcardTree.remove(lowercase_name);
	players.erase(player->getID());
}

void Game::addNpc(const NpcPtr& npc)
{
	npcs[npc->getID()] = npc;
}

void Game::removeNpc(const NpcPtr& npc)
{
	npcs.erase(npc->getID());
}

void Game::addMonster(MonsterPtr monster)
{
	monsters[monster->getID()] = monster;
}

void Game::removeMonster(const MonsterPtr& monster)
{
	monsters.erase(monster->getID());
}

void Game::internalRemoveItems(const std::vector<ItemPtr>& itemList, uint32_t amount, const bool stackable)
{
	if (stackable) {
		for (const auto item : itemList) {
			if (item->getItemCount() > amount) {
				internalRemoveItem(item, amount);
				break;
			} else {
				amount -= item->getItemCount();
				internalRemoveItem(item);
			}
		}
	} else {
		for (const auto item : itemList) {
			internalRemoveItem(item);
		}
	}
}

BedItemPtr Game::getBedBySleeper(const uint32_t guid) const
{
	const auto it = bedSleepersMap.find(guid);
	if (it == bedSleepersMap.end()) {
		return nullptr;
	}
	return it->second;
}

void Game::setBedSleeper(const BedItemPtr& bed, const uint32_t guid)
{
	bedSleepersMap[guid] = bed;
}

void Game::removeBedSleeper(const uint32_t guid)
{
	if (auto it = bedSleepersMap.find(guid); it != bedSleepersMap.end()) {
		bedSleepersMap.erase(it);
	}
}

ItemPtr Game::getUniqueItem(const uint16_t uniqueId)
{
	const auto it = uniqueItems.find(uniqueId);
	if (it == uniqueItems.end()) {
		return nullptr;
	}
	return it->second;
}

bool Game::addUniqueItem(const uint16_t uniqueId, const ItemPtr& item)
{
	const auto result = uniqueItems.emplace(uniqueId, item);
	if (!result.second) {
		std::cout << "Duplicate unique id: " << uniqueId << std::endl;
	}
	return result.second;
}

void Game::removeUniqueItem(const uint16_t uniqueId)
{
	if (auto it = uniqueItems.find(uniqueId); it != uniqueItems.end()) {
		uniqueItems.erase(it);
	}
}

bool Game::reload(const ReloadTypes_t reloadType)
{
    switch (reloadType)
    {
        case RELOAD_TYPE_AUGMENTS:
            BlackTek::Augments::reload();
            return true;

        case RELOAD_TYPE_CHAT:
            return g_chat->load();

        case RELOAD_TYPE_CONFIG:
            return g_config.Reload();

        case RELOAD_TYPE_EVENTS:
            return g_events->load();

        case RELOAD_TYPE_ITEMS:
            return Item::items.reload();

        case RELOAD_TYPE_MONSTERS:
            return g_monsters.reload();

        case RELOAD_TYPE_MOUNTS:
            return mounts.reload();

        case RELOAD_TYPE_NPCS:
            Npcs::reload();
            return true;

        case RELOAD_TYPE_QUESTS:
            return quests.reload();

        case RELOAD_TYPE_RAIDS:
            return raids.reload() and raids.startup();

        case RELOAD_TYPE_ZONES:
            Zones::ZoneManager::Reload();
            return true;

        case RELOAD_TYPE_ALL:
        {
            g_config.Reload();
            Npcs::reload();
            raids.reload() and raids.startup();
            Item::items.reload();
            quests.reload();
            mounts.reload();
            g_events->load();
            g_chat->load();
            BlackTek::Augments::reload();
            Zones::ZoneManager::Reload();
            [[fallthrough]];
        }

        case RELOAD_TYPE_ACTIONS:
        case RELOAD_TYPE_MOVEMENTS:
        case RELOAD_TYPE_SCRIPTS:
        case RELOAD_TYPE_WEAPONS:
        case RELOAD_TYPE_SPELLS:
        case RELOAD_TYPE_TALKACTIONS:
        case RELOAD_TYPE_CREATURESCRIPTS:
        case RELOAD_TYPE_GLOBALEVENTS:
        {
            g_itemEvents->clear(true);
            g_creatureEvents->clear(true);
            g_talkActions->clear(true);
            g_globalEvents->clear(true);
            g_spells->clear(true);
            g_storeManager.clear();
            g_monsters.BeginReload();
			if (lua_State* L = g_scripts->getScriptInterface().getLuaState())
			{
				lua_getglobal(L, "EventCallback");
				if (lua_istable(L, -1))
				{
					lua_getfield(L, -1, "clear");
					if (lua_isfunction(L, -1))
					{
						lua_pushvalue(L, -2);
						if (lua_pcall(L, 1, 0, 0) != 0)
						{
							BlackTek::Console::Warn("Game::reload ~ EventCallback:clear() failed: {}", lua_tostring(L, -1));
							lua_pop(L, 1);
						}
					}
					else
					{
						lua_pop(L, 1);
					}
				}
				lua_pop(L, 1);
			}
			g_scripts->getScriptInterface().reInitState();
			g_scripts->loadScripts("scripts/lib", true, true);
			g_scripts->loadScripts("scripts", false, true);

            for (CreatureEvent* invalidEvent : g_creatureEvents->getInvalidEvents())
            {
                for (const auto& player : players | std::views::values)
                {
                    player->purgeCreatureEvent(invalidEvent);
                }
                for (const auto& monster : monsters | std::views::values)
                {
                    monster->purgeCreatureEvent(invalidEvent);
                }
                for (const auto& npc : npcs | std::views::values)
                {
                    npc->purgeCreatureEvent(invalidEvent);
                }
            }
            g_creatureEvents->removeInvalidEvents();

            if (not g_monsters.reload())
            {
                BlackTek::Console::Error("Game::reload ~ Failed to reload monsters.");
                std::terminate();
            }
            return true;
        }

        default:
            BlackTek::Console::Warn("Game::reload ~ Unknown reload type: {}", static_cast<int>(reloadType));
            return false;
    }
}

void Game::resetDamageTracking(const uint32_t monsterId)
{
	rewardBossTracking.erase(monsterId);
}
