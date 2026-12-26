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

#include "luascript.h"

#include "otpch.h"

#include "augments.h"
#include "chat.h"
#include "configmanager.h"
#include "creaturecontainer.h"
#include "damagemodifier.h"
#include "databasemanager.h"
#include "databasetasks.h"
#include "events.h"
#include "game.h"
#include "globalevent.h"
#include "iologindata.h"
#include "iomapserialize.h"
#include "itemevents.h"
#include "lua_monster_api.h"
#include "luavariant.h"
#include "matrixarea.h"
#include "metrics.h"
#include "metrics_format.h"
#include "monster.h"
#include "player.h"
#include "protocolstatus.h"
#include "scheduler.h"
#include "script.h"
#include "spells.h"
#include "storewindow.h"
#include "zones.h"

#include <algorithm>
#include <boost/range/adaptor/reversed.hpp>
#include <fmt/format.h>
#include <fstream>
#include <limits>
#include <unordered_map>

using BlackTek::Augment;
using BlackTek::DamageModifier;
using BlackTek::GameModel;

extern Chat* g_chat;
extern Game g_game;
extern Monsters g_monsters;
extern ConfigManager g_config;
extern Vocations g_vocations;
extern Spells* g_spells;
extern Events* g_events;
extern TalkActions* g_talkActions;
extern CreatureEvents* g_creatureEvents;
extern GlobalEvents* g_globalEvents;
extern Scripts* g_scripts;

ScriptEnvironment::DBResultMap ScriptEnvironment::tempResults;
uint32_t ScriptEnvironment::lastResultId = 0;

std::multimap<ScriptEnvironment*, ItemPtr> ScriptEnvironment::tempItems;
gtl::flat_hash_map<const Item*, ScriptEnvironment*> ScriptEnvironment::tempItemOwners;

LuaEnvironment g_luaEnvironment;

ScriptEnvironment::ScriptEnvironment()
{
	resetEnv();
}

ScriptEnvironment::~ScriptEnvironment()
{
	resetEnv();
}

void ScriptEnvironment::resetEnv()
{
	scriptId = 0;
	callbackId = 0;
	timerEvent = false;
	interface = nullptr;
	curNpc.reset();
	localMap.clear();
	reverseMap.clear();

	for (const uint32_t resultId : ownedResults)
	{
		tempResults.erase(resultId);
	}
	ownedResults.clear();

	auto pair = tempItems.equal_range(this);
	auto it = pair.first;
	while (it != pair.second) {
		auto item = it->second;
		if (item and item->isScriptDetached())
		{
			// g_game.ReleaseItem(item);
		}
		if (item)
			tempItemOwners.erase(item.get());

		it = tempItems.erase(it);
	}
}

bool ScriptEnvironment::setCallbackId(int32_t callbackId, LuaScriptInterface* scriptInterface)
{
	if (this->callbackId != 0) {
		//nested callbacks are not allowed
		if (interface) {
			reportErrorFunc(interface->getLuaState(), "Nested callbacks!");
		}
		return false;
	}

	this->callbackId = callbackId;
	interface = scriptInterface;
	return true;
}

void ScriptEnvironment::getEventInfo(int32_t& scriptId, LuaScriptInterface*& scriptInterface, int32_t& callbackId, bool& timerEvent) const
{
	scriptId = this->scriptId;
	scriptInterface = interface;
	callbackId = this->callbackId;
	timerEvent = this->timerEvent;
}

uint32_t ScriptEnvironment::addItem(const ItemPtr& item)
{
	if (not item or item->isRemoved())
	{
		return 0;
	}

	if (item->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID))
	{
		return item->getUniqueId();
	}

	if (auto it = reverseMap.find(item.get()); it != reverseMap.end())
		return it->second;

	localMap[++lastUID] = item;
	reverseMap[item.get()] = lastUID;
	return lastUID;
}

void ScriptEnvironment::insertItem(uint32_t uid, const ItemPtr& item)
{
	auto result = localMap.emplace(uid, item);

	if (not result.second)
		BlackTek::Console::Error("ScriptEnvironment::insertItem: uid {} already taken.", uid);

	else
		reverseMap[item.get()] = uid;
}

GameModel ScriptEnvironment::getGameModelByUID(const uint32_t uid)
{
	if (uid >= 0x10000000) {
		return GameModel{g_game.getCreatureByID(uid), nullptr};
	}

	if (uid <= std::numeric_limits<uint16_t>::max()) {
		auto item = g_game.getUniqueItem(uid);
		if (item && !item->isRemoved()) {
			return GameModel{nullptr, item};
		}
		return {};
	}

	if (const auto it = localMap.find(uid); it != localMap.end()) {
		auto item = it->second;
		if (!item->isRemoved()) {
			return GameModel{nullptr, item};
		}
	}
	return {};
}

ItemPtr ScriptEnvironment::getItemByUID(const uint32_t uid)
{
	if (uid >= 0x10000000)
	{
		return nullptr;
	}

	if (uid <= std::numeric_limits<uint16_t>::max())
	{
		auto item = g_game.getUniqueItem(uid);
		if (item and not item->isRemoved())
		{
			return item;
		}
		return nullptr;
	}

	if (const auto it = localMap.find(uid); it != localMap.end())
	{
		auto item = it->second;
		if (not item->isRemoved())
		{
			return item;
		}
	}
	return nullptr;
}

ContainerPtr ScriptEnvironment::getContainerByUID(const uint32_t uid)
{
	const auto item = getItemByUID(uid);
	if (not item)
	{
		return nullptr;
	}
	return item->getContainer();
}

void ScriptEnvironment::removeItemByUID(const uint32_t uid)
{
	if (uid <= std::numeric_limits<uint16_t>::max()) {
		g_game.removeUniqueItem(uid);
		return;
	}

	if (auto it = localMap.find(uid); it != localMap.end()) {
		reverseMap.erase(it->second.get());
		localMap.erase(it);
	}
}

void ScriptEnvironment::addTempItem(const ItemPtr& item)
{
	tempItems.emplace(this, item);
	tempItemOwners[item.get()] = this;
}

void ScriptEnvironment::removeTempItem(const ItemPtr& item)
{
	auto ownerIt = tempItemOwners.find(item.get());
	if (ownerIt == tempItemOwners.end())
		return;

	auto* owner = ownerIt->second;
	auto [first, last] = tempItems.equal_range(owner);
	auto it = std::find_if(first, last, [&item](const auto& pair) { return pair.second == item; });

	if (it != last)
		tempItems.erase(it);

	tempItemOwners.erase(ownerIt);
}

uint32_t ScriptEnvironment::addResult(const DBResult_ptr& res, ScriptEnvironment* owner /*= nullptr*/)
{
	if (++lastResultId == 0)
	{
		++lastResultId;
	}
	tempResults[lastResultId] = res;
	if (owner)
	{
		owner->ownedResults.push_back(lastResultId);
	}
	return lastResultId;
}

bool ScriptEnvironment::removeResult(uint32_t id)
{
	auto it = tempResults.find(id);
	if (it == tempResults.end()) {
		return false;
	}

	tempResults.erase(it);
	return true;
}

DBResult_ptr ScriptEnvironment::getResultByID(uint32_t id)
{
	auto it = tempResults.find(id);
	if (it == tempResults.end()) {
		return nullptr;
	}
	return it->second;
}

std::string LuaScriptInterface::getErrorDesc(ErrorCode_t code)
{
	switch (code) {
		case LUA_ERROR_PLAYER_NOT_FOUND: return "Player not found";
		case LUA_ERROR_CREATURE_NOT_FOUND: return "Creature not found";
		case LUA_ERROR_ITEM_NOT_FOUND: return "Item not found";
		case LUA_ERROR_GAME_MODEL_NOT_FOUND: return "Game object not found";
		case LUA_ERROR_TILE_NOT_FOUND: return "Tile not found";
		case LUA_ERROR_HOUSE_NOT_FOUND: return "House not found";
		case LUA_ERROR_COMBAT_NOT_FOUND: return "Combat not found";
		case LUA_ERROR_CONDITION_NOT_FOUND: return "Condition not found";
		case LUA_ERROR_AREA_NOT_FOUND: return "Area not found";
		case LUA_ERROR_CONTAINER_NOT_FOUND: return "Container not found";
		case LUA_ERROR_VARIANT_NOT_FOUND: return "Variant not found";
		case LUA_ERROR_VARIANT_UNKNOWN: return "Unknown variant type";
		case LUA_ERROR_SPELL_NOT_FOUND: return "Spell not found";
		default: return "Bad error code";
	}
}

ScriptEnvironment LuaScriptInterface::scriptEnv[16];
int32_t LuaScriptInterface::scriptEnvIndex = -1;

LuaScriptInterface::LuaScriptInterface(std::string interfaceName) : interfaceName(std::move(interfaceName))
{
	if (!g_luaEnvironment.getLuaState()) {
		g_luaEnvironment.initState();
	}
}

LuaScriptInterface::~LuaScriptInterface()
{
	closeState();
}

bool LuaScriptInterface::reInitState()
{
	g_luaEnvironment.clearCombatObjects(this);
	g_luaEnvironment.clearAreaObjects(this);

	closeState();
	return initState();
}

/// Same as lua_pcall, but adds stack trace to error strings in called function.
int LuaScriptInterface::protectedCall(lua_State* L, int nargs, int nresults)
{
	int error_index = lua_gettop(L) - nargs;
	lua_pushcfunction(L, luaErrorHandler);
	lua_insert(L, error_index);

	int ret = lua_pcall(L, nargs, nresults, error_index);
	lua_remove(L, error_index);
	return ret;
}

int32_t LuaScriptInterface::loadFile(const std::string& file, NpcPtr npc /* = std::nullopt*/)
{
	//loads file as a chunk at stack top
	int ret = luaL_loadfile(luaState, file.c_str());
	if (ret != 0) {
		lastLuaError = popString(luaState);
		return -1;
	}

	//check that it is loaded as a function
	if (!isFunction(luaState, -1)) {
		lua_pop(luaState, 1);
		return -1;
	}

	loadingFile = file;

	if (!reserveScriptEnv()) {
		lua_pop(luaState, 1);
		return -1;
	}

	ScriptEnvironment* env = getScriptEnv();
	env->setScriptId(EVENT_ID_LOADING, this);
	env->setNpc(npc);

	//execute it
	ret = protectedCall(luaState, 0, 0);
	if (ret != 0) {
		reportError(nullptr, popString(luaState));
		resetScriptEnv();
		return -1;
	}

	resetScriptEnv();
	return 0;
}

int32_t LuaScriptInterface::getEvent(std::string_view eventName)
{
	//get our events table
	lua_rawgeti(luaState, LUA_REGISTRYINDEX, eventTableRef);
	if (!isTable(luaState, -1)) {
		lua_pop(luaState, 1);
		return -1;
	}

	//get current event function pointer
	lua_getglobal(luaState, eventName.data());
	if (!isFunction(luaState, -1)) {
		lua_pop(luaState, 2);
		return -1;
	}

	//save in our events table
	lua_pushvalue(luaState, -1);
	lua_rawseti(luaState, -3, runningEventId);
	lua_pop(luaState, 2);

	//reset global value of this event
	lua_pushnil(luaState);
	lua_setglobal(luaState, eventName.data());

	cacheFiles[runningEventId] = fmt::format("{:s}:{:s}", loadingFile, eventName);
	return runningEventId++;
}

int32_t LuaScriptInterface::getEvent()
{
	//check if function is on the stack
	if (!isFunction(luaState, -1)) {
		return -1;
	}

	//get our events table
	lua_rawgeti(luaState, LUA_REGISTRYINDEX, eventTableRef);
	if (!isTable(luaState, -1)) {
		lua_pop(luaState, 1);
		return -1;
	}

	//save in our events table
	lua_pushvalue(luaState, -2);
	lua_rawseti(luaState, -2, runningEventId);
	lua_pop(luaState, 2);

	cacheFiles[runningEventId] = loadingFile + ":callback";
	return runningEventId++;
}

int32_t LuaScriptInterface::getMetaEvent(const std::string& globalName, const std::string& eventName)
{
	//get our events table
	lua_rawgeti(luaState, LUA_REGISTRYINDEX, eventTableRef);
	if (!isTable(luaState, -1)) {
		lua_pop(luaState, 1);
		return -1;
	}

	//get current event function pointer
	lua_getglobal(luaState, globalName.c_str());
	lua_getfield(luaState, -1, eventName.c_str());
	if (!isFunction(luaState, -1)) {
		lua_pop(luaState, 3);
		return -1;
	}

	//save in our events table
	lua_pushvalue(luaState, -1);
	lua_rawseti(luaState, -4, runningEventId);
	lua_pop(luaState, 1);

	//reset global value of this event
	lua_pushnil(luaState);
	lua_setfield(luaState, -2, eventName.c_str());
	lua_pop(luaState, 2);

	cacheFiles[runningEventId] = loadingFile + ":" + globalName + "@" + eventName;
	return runningEventId++;
}

const std::string& LuaScriptInterface::getFileById(int32_t scriptId)
{
	if (scriptId == EVENT_ID_LOADING) {
		return loadingFile;
	}

	auto it = cacheFiles.find(scriptId);
	if (it == cacheFiles.end()) {
		static const std::string& unk = "(Unknown scriptfile)";
		return unk;
	}
	return it->second;
}

std::string LuaScriptInterface::getStackTrace(lua_State* L, const std::string& error_desc)
{
	luaL_traceback(L, L, error_desc.c_str(), 1);
	return popString(L);
}

void LuaScriptInterface::reportError(const char* function, const std::string& error_desc, lua_State* L /*= nullptr*/, bool stack_trace /*= false*/)
{
	int32_t scriptId;
	int32_t callbackId;
	bool timerEvent;
	LuaScriptInterface* scriptInterface;
	getScriptEnv()->getEventInfo(scriptId, scriptInterface, callbackId, timerEvent);

	std::string message = "Lua Script Error: ";

	if (scriptInterface)
	{
		message += fmt::format("[{}] ", scriptInterface->getInterfaceName());

		if (timerEvent)
			message += "in a timer event called from: ";

		if (callbackId)
			message += fmt::format("in callback: {} ", scriptInterface->getFileById(callbackId));

		message += fmt::format("{} ", scriptInterface->getFileById(scriptId));
	}

	if (function)
		message += fmt::format("{}(). ", function);

	message += (L and stack_trace) ? getStackTrace(L, error_desc) : error_desc;

	BlackTek::Console::Script::Error("{}", message);
}

bool LuaScriptInterface::pushFunction(int32_t functionId) const
{
	lua_rawgeti(luaState, LUA_REGISTRYINDEX, eventTableRef);
	if (!isTable(luaState, -1)) {
		return false;
	}

	lua_rawgeti(luaState, -1, functionId);
	lua_replace(luaState, -2);
	return isFunction(luaState, -1);
}

bool LuaScriptInterface::initState()
{
	luaState = g_luaEnvironment.getLuaState();
	if (!luaState) {
		return false;
	}

	lua_newtable(luaState);
	eventTableRef = luaL_ref(luaState, LUA_REGISTRYINDEX);
	runningEventId = EVENT_ID_USER;
	return true;
}

bool LuaScriptInterface::closeState()
{
	if (!g_luaEnvironment.getLuaState() || !luaState) {
		return false;
	}

	cacheFiles.clear();
	if (eventTableRef != -1) {
		luaL_unref(luaState, LUA_REGISTRYINDEX, eventTableRef);
		eventTableRef = -1;
	}

	luaState = nullptr;
	return true;
}

int LuaScriptInterface::luaErrorHandler(lua_State* L)
{
	const std::string& errorMessage = popString(L);
	pushString(L, LuaScriptInterface::getStackTrace(L, errorMessage));
	return 1;
}

bool LuaScriptInterface::callFunction(int params) const
{
	bool result = false;
	int size = lua_gettop(luaState);
	if (protectedCall(luaState, params, 1) != 0) {
		LuaScriptInterface::reportError(nullptr, LuaScriptInterface::getString(luaState, -1));
	} else {
		result = LuaScriptInterface::getBoolean(luaState, -1);
	}

	lua_pop(luaState, 1);
	if ((lua_gettop(luaState) + params + 1) != size) {
		LuaScriptInterface::reportError(nullptr, "Stack size changed!");
	}

	resetScriptEnv();
	return result;
}

void LuaScriptInterface::callVoidFunction(int params) const
{
	int size = lua_gettop(luaState);
	if (protectedCall(luaState, params, 0) != 0) {
		LuaScriptInterface::reportError(nullptr, LuaScriptInterface::popString(luaState));
	}

	if ((lua_gettop(luaState) + params + 1) != size) {
		LuaScriptInterface::reportError(nullptr, "Stack size changed!");
	}

	resetScriptEnv();
}

void LuaScriptInterface::pushVariant(lua_State* L, const LuaVariant& var)
{
	lua_createtable(L, 0, 2);
	setField(L, "type", var.type());
	switch (var.type()) {
		case VARIANT_NUMBER:{
			setField(L, "number", var.getNumber());
			break;
		}
		case VARIANT_STRING: {
			setField(L, "string", var.getString());
			break;
		}
		case VARIANT_TARGETPOSITION: {
			pushPosition(L, var.getTargetPosition());
			lua_setfield(L, -2, "pos");
			break;
		}
		case VARIANT_POSITION: {
			pushPosition(L, var.getPosition());
			lua_setfield(L, -2, "pos");
			break;
		}
		default:
			break;
	}
	setMetatable(L, -1, "Variant");
}

void LuaScriptInterface::pushItem(lua_State* L, const ItemPtr& item)
{
	if (not item)
	{
		lua_createtable(L, 0, 4);
		setField(L, "uid", 0);
		setField(L, "itemid", 0);
		setField(L, "actionid", 0);
		setField(L, "type", 0);
		return;
	}

	pushSharedPtr(L, item);
	setItemMetatable(L, -1, item);
}

void LuaScriptInterface::pushGameModel(lua_State* L, const GameModel& thing)
{
	if (thing.creature)
	{
		pushSharedPtr(L, thing.creature);
		setCreatureMetatable(L, -1, thing.creature);
	}
	else if (thing.item)
	{
		pushSharedPtr(L, thing.item);
		setItemMetatable(L, -1, thing.item);
	}
	else
	{
		lua_createtable(L, 0, 4);
		setField(L, "uid", 0);
		setField(L, "itemid", 0);
		setField(L, "actionid", 0);
		setField(L, "type", 0);
	}
}

void LuaScriptInterface::pushItemLocation(lua_State* L, const BlackTek::ItemLocation& location, const ItemPtr& locationOwner)
{
	if (locationOwner and locationOwner->isScriptDetached())
	{
		pushBoolean(L, true);
	}
	else if (location.player)
	{
		pushSharedPtr(L, location.player);
		setCreatureMetatable(L, -1, location.player);
	}
	else if (location.containerItem)
	{
		pushSharedPtr(L, location.containerItem);
		setItemMetatable(L, -1, location.containerItem);
	}
	else if (location.tile)
	{
		pushSharedPtr(L, location.tile);
		setMetatable(L, -1, "Tile");
	}
	else
	{
		lua_pushnil(L);
	}
}

void LuaScriptInterface::pushString(lua_State* L, std::string_view value)
{
	lua_pushlstring(L, value.data(), value.length());
}

void LuaScriptInterface::pushCallback(lua_State* L, int32_t callback)
{
	lua_rawgeti(L, LUA_REGISTRYINDEX, callback);
}

std::string LuaScriptInterface::popString(lua_State* L)
{
	if (lua_gettop(L) == 0) {
		return std::string();
	}

	std::string str(getString(L, -1));
	lua_pop(L, 1);
	return str;
}

int32_t LuaScriptInterface::popCallback(lua_State* L)
{
	return luaL_ref(L, LUA_REGISTRYINDEX);
}

// Metatables
void LuaScriptInterface::setMetatable(lua_State* L, int32_t index, const std::string& name)
{
	luaL_getmetatable(L, name.c_str());
	lua_setmetatable(L, index - 1);
}

void LuaScriptInterface::setWeakMetatable(lua_State* L, int32_t index, const std::string& name)
{
	static std::set<std::string> weakObjectTypes;
	const std::string& weakName = name + "_weak";

	auto result = weakObjectTypes.emplace(name);
	if (result.second) {
		luaL_getmetatable(L, name.c_str());
		int childMetatable = lua_gettop(L);

		luaL_newmetatable(L, weakName.c_str());
		int metatable = lua_gettop(L);

		static const std::vector<std::string> methodKeys = {"__index", "__metatable", "__eq"};
		for (const std::string& metaKey : methodKeys) {
			lua_getfield(L, childMetatable, metaKey.c_str());
			lua_setfield(L, metatable, metaKey.c_str());
		}

		static const std::vector<int> methodIndexes = {'h', 'p', 't'};
		for (int metaIndex : methodIndexes) {
			lua_rawgeti(L, childMetatable, metaIndex);
			lua_rawseti(L, metatable, metaIndex);
		}

		lua_pushnil(L);
		lua_setfield(L, metatable, "__gc");

		lua_remove(L, childMetatable);
	} else {
		luaL_getmetatable(L, weakName.c_str());
	}
	lua_setmetatable(L, index - 1);
}

void LuaScriptInterface::setItemMetatable(lua_State* L, int32_t index, const ItemConstPtr& item)
{
	const int32_t absIndex = lua_absindex(L, index);
	if (item->getContainer()) {
		luaL_getmetatable(L, "Container");
	} else if (item->getTeleport()) {
		luaL_getmetatable(L, "Teleport");
	} else {
		luaL_getmetatable(L, "Item");
	}
	lua_setmetatable(L, absIndex);
}

void LuaScriptInterface::setCreatureMetatable(lua_State* L, int32_t index, const CreatureConstPtr& creature)
{
	if (creature->getPlayer()) {
		luaL_getmetatable(L, "Player");
	} else if (creature->getMonster()) {
		luaL_getmetatable(L, "Monster");
	} else {
		luaL_getmetatable(L, "Npc");
	}
	lua_setmetatable(L, index - 1);
}

// Get
std::string LuaScriptInterface::getString(lua_State* L, int32_t arg)
{
	size_t len;
	const char* c_str = lua_tolstring(L, arg, &len);
	if (!c_str || len == 0) {
		return std::string();
	}
	return std::string(c_str, len);
}

std::string LuaScriptInterface::getString(lua_State* L, int32_t arg, const std::string& fallback)
{
	size_t len;
	const char* c_str = lua_tolstring(L, arg, &len);
	if (!c_str || len == 0) {
		return fallback;
	}
	return std::string(c_str, len);
}

Position LuaScriptInterface::getPosition(lua_State* L, int32_t arg, int32_t& stackpos)
{
	Position position;
	position.x = getField<uint16_t>(L, arg, "x");
	position.y = getField<uint16_t>(L, arg, "y");
	position.z = getField<uint8_t>(L, arg, "z");

	lua_getfield(L, arg, "stackpos");
	if (lua_isnil(L, -1) == 1) {
		stackpos = 0;
	} else {
		stackpos = getNumber<int32_t>(L, -1);
	}

	lua_pop(L, 4);
	return position;
}

Position LuaScriptInterface::getPosition(lua_State* L, int32_t arg)
{
	Position position;
	position.x = getField<uint16_t>(L, arg, "x");
	position.y = getField<uint16_t>(L, arg, "y");
	position.z = getField<uint8_t>(L, arg, "z");

	lua_pop(L, 3);
	return position;
}

Outfit_t LuaScriptInterface::getOutfit(lua_State* L, int32_t arg)
{
	Outfit_t outfit;
	outfit.lookMount = getField<uint16_t>(L, arg, "lookMount");
	outfit.lookAddons = getField<uint8_t>(L, arg, "lookAddons");

	outfit.lookFeet = getField<uint8_t>(L, arg, "lookFeet");
	outfit.lookLegs = getField<uint8_t>(L, arg, "lookLegs");
	outfit.lookBody = getField<uint8_t>(L, arg, "lookBody");
	outfit.lookHead = getField<uint8_t>(L, arg, "lookHead");

	outfit.lookTypeEx = getField<uint16_t>(L, arg, "lookTypeEx");
	outfit.lookType = getField<uint16_t>(L, arg, "lookType");

	lua_pop(L, 8);
	return outfit;
}

Outfit LuaScriptInterface::getOutfitClass(lua_State* L, int32_t arg)
{
	uint16_t lookType = getField<uint16_t>(L, arg, "lookType");
	std::string name = getFieldString(L, arg, "name");

	lua_getfield(L, arg, "premium");
	const bool premium = getBoolean(L, -1, false);

	lua_getfield(L, arg, "locked");
	bool locked = false;
	if (not lua_isnil(L, -1))
	{
		locked = getBoolean(L, -1, false);
	}
	else
	{
		lua_getfield(L, arg, "unlocked");
		if (not lua_isnil(L, -1))
		{
			locked = not getBoolean(L, -1, true);
		}
		lua_pop(L, 1);
	}

	lua_pop(L, 4);
	return Outfit(std::move(name), lookType, premium, locked);
}

static LuaVariant getVariant(lua_State* L, int32_t arg)
{
	LuaVariant var;
	switch (LuaScriptInterface::getField<LuaVariantType_t>(L, arg, "type")) {
		case VARIANT_NUMBER: {
			var.setNumber(LuaScriptInterface::getField<uint32_t>(L, arg, "number"));
			lua_pop(L, 2);
			break;
		}

		case VARIANT_STRING: {
			var.setString(LuaScriptInterface::getFieldString(L, arg, "string"));
			lua_pop(L, 2);
			break;
		}

		case VARIANT_POSITION: {
			lua_getfield(L, arg, "pos");
			var.setPosition(LuaScriptInterface::getPosition(L, lua_gettop(L)));
			lua_pop(L, 2);
			break;
		}

		case VARIANT_TARGETPOSITION: {
			lua_getfield(L, arg, "pos");
			var.setTargetPosition(LuaScriptInterface::getPosition(L, lua_gettop(L)));
			lua_pop(L, 2);
			break;
		}

		default: {
			var = {};
			lua_pop(L, 1);
			break;
		}
	}
	return var;
}

InstantSpell* LuaScriptInterface::getInstantSpell(lua_State* L, int32_t arg)
{
	InstantSpell* spell = g_spells->getInstantSpellByName(getFieldString(L, arg, "name"));
	lua_pop(L, 1);
	return spell;
}

GameModel LuaScriptInterface::getGameModel(lua_State* L, int32_t arg)
{
	GameModel thing;
	if (lua_getmetatable(L, arg) != 0) {
		lua_rawgeti(L, -1, 't');
		switch(getNumber<uint32_t>(L, -1)) {
			case LuaData_Item:
			case LuaData_Container:
				thing.item = getSharedPtr<Item>(L, arg);
				break;
			case LuaData_Teleport:
				thing.item = getSharedPtr<Item>(L, arg);
				break;
			case LuaData_Player:
				thing.creature = getSharedPtr<Player>(L, arg);
				break;
			case LuaData_Monster:
				thing.creature = getSharedPtr<Monster>(L, arg);
				break;
			case LuaData_Npc:
				thing.creature = getSharedPtr<Npc>(L, arg);
				break;
			default:
				break;
		}
		lua_pop(L, 2);
	} else {
		thing = getScriptEnv()->getGameModelByUID(getNumber<uint32_t>(L, arg));
	}
	return thing;
}

CreaturePtr LuaScriptInterface::getCreature(lua_State* L, int32_t arg)
{
	if (isUserdata(L, arg)) {
		switch (getUserdataType(L, arg))
		{
			case LuaData_Player:
			case LuaData_Monster:
			case LuaData_Npc:
				return getSharedPtr<Creature>(L, arg);
			default:
				return nullptr;
		}
	}
	return g_game.getCreatureByID(getNumber<uint32_t>(L, arg));
}

PlayerPtr LuaScriptInterface::getPlayer(lua_State* L, int32_t arg)
{
	if (isUserdata(L, arg)) {
		if (getUserdataType(L, arg) == LuaData_Player)
		{
			return getSharedPtr<Player>(L, arg);
		}
		return nullptr;
	}
	return g_game.getPlayerByID(getNumber<uint32_t>(L, arg));
}

std::string LuaScriptInterface::getFieldString(lua_State* L, int32_t arg, const std::string& key)
{
	lua_getfield(L, arg, key.c_str());
	return getString(L, -1);
}

LuaDataType LuaScriptInterface::getUserdataType(lua_State* L, int32_t arg)
{
	if (lua_getmetatable(L, arg) == 0) {
		return LuaData_Unknown;
	}
	lua_rawgeti(L, -1, 't');

	LuaDataType type = getNumber<LuaDataType>(L, -1);
	lua_pop(L, 2);

	return type;
}

// Push
void LuaScriptInterface::pushBoolean(lua_State* L, bool value)
{
	lua_pushboolean(L, value ? 1 : 0);
}

void LuaScriptInterface::pushInstantSpell(lua_State* L, const InstantSpell& spell)
{
	lua_createtable(L, 0, 7);

	setField(L, "name", spell.getName());
	setField(L, "words", spell.getWords());
	setField(L, "level", spell.getLevel());
	setField(L, "mlevel", spell.getMagicLevel());
	setField(L, "mana", spell.getMana());
	setField(L, "manapercent", spell.getManaPercent());
	setField(L, "params", spell.getHasParam());

	setMetatable(L, -1, "Spell");
}

void LuaScriptInterface::pushSpell(lua_State* L, const Spell& spell)
{
	lua_createtable(L, 0, 10);

	setField(L, "name", spell.getName());
	setField(L, "level", spell.getLevel());
	setField(L, "mlevel", spell.getMagicLevel());
	setField(L, "mana", spell.getMana());
	setField(L, "manapercent", spell.getManaPercent());
	setField(L, "aggressive", spell.getAggressive());
	setField(L, "needTarget", spell.getNeedTarget());
	setField(L, "needWeapon", spell.getNeedWeapon());
	setField(L, "selfTarget", spell.getSelfTarget());
	setField(L, "range", spell.getRange());

	setMetatable(L, -1, "Spell");
}

void LuaScriptInterface::pushPosition(lua_State* L, const Position& position, int32_t stackpos/* = 0*/)
{
	lua_createtable(L, 0, 4);

	setField(L, "x", position.x);
	setField(L, "y", position.y);
	setField(L, "z", static_cast<uint16_t>(position.z));
	setField(L, "stackpos", stackpos);

	setMetatable(L, -1, "Position");
}

void LuaScriptInterface::pushOutfit(lua_State* L, const Outfit_t& outfit)
{
	lua_createtable(L, 0, 8);
	setField(L, "lookType", outfit.lookType);
	setField(L, "lookTypeEx", outfit.lookTypeEx);
	setField(L, "lookHead", static_cast<uint16_t>(outfit.lookHead));
	setField(L, "lookBody", static_cast<uint16_t>(outfit.lookBody));
	setField(L, "lookLegs", static_cast<uint16_t>(outfit.lookLegs));
	setField(L, "lookFeet", static_cast<uint16_t>(outfit.lookFeet));
	setField(L, "lookAddons", static_cast<uint16_t>(outfit.lookAddons));
	setField(L, "lookMount", outfit.lookMount);
}

void LuaScriptInterface::pushOutfit(lua_State* L, const Outfit* outfit)
{
	lua_createtable(L, 0, 4);
	setField(L, "lookType", outfit->lookType);
	setField(L, "name", outfit->name);
	setField(L, "premium", outfit->premium);
	setField(L, "locked", outfit->locked);
	setMetatable(L, -1, "Outfit");
}

void LuaScriptInterface::pushMount(lua_State* L, const Mount* mount)
{
	lua_createtable(L, 0, 5);
	setField(L, "name", mount->name);
	setField(L, "speed", mount->speed);
	setField(L, "clientId", mount->clientId);
	setField(L, "id", static_cast<uint16_t>(mount->id));
	setField(L, "premium", mount->premium);
}

void LuaScriptInterface::pushLoot(lua_State* L, const std::vector<LootBlock>& lootList)
{
	lua_createtable(L, lootList.size(), 0);

	int index = 0;
	for (const auto& lootBlock : lootList) {
		lua_createtable(L, 0, 7);

		setField(L, "itemId", lootBlock.id);
		setField(L, "chance", lootBlock.chance);
		setField(L, "subType", lootBlock.subType);
		setField(L, "minCount", lootBlock.countmin);
		setField(L, "maxCount", lootBlock.countmax);
		setField(L, "actionId", lootBlock.actionId);
		setField(L, "text", lootBlock.text);

		pushLoot(L, lootBlock.childLoot);
		lua_setfield(L, -2, "childLoot");

		lua_rawseti(L, -2, ++index);
	}
}

namespace
{
    constexpr std::pair<const char*, BlackTek::Console::ChannelType> LOG_CHANNEL_KEYS[] = {
        { "system",   BlackTek::Console::ChannelType::System },
        { "net",      BlackTek::Console::ChannelType::Network },
        { "db",       BlackTek::Console::ChannelType::Database },
        { "script",   BlackTek::Console::ChannelType::Script },
        { "map",      BlackTek::Console::ChannelType::Map },
        { "player",   BlackTek::Console::ChannelType::Player },
        { "admin",    BlackTek::Console::ChannelType::Admin },
        { "security", BlackTek::Console::ChannelType::Security },
    };

    void logToChannel(lua_State* L, BlackTek::Console::ChannelType channel, BlackTek::Console::LogLevel level, int argIndex)
    {
        std::string text = LuaScriptInterface::getString(L, argIndex);

        if (channel == BlackTek::Console::ChannelType::Script)
        {
            luaL_where(L, 1);
            std::string where = LuaScriptInterface::getString(L, -1);
            lua_pop(L, 1);

            if (not where.empty())
                text = where + text;
        }

        BlackTek::Console::LuaLog(channel, level, text);
    }
}

#define registerEnum(value) { std::string enumName = #value; registerGlobalVariable(enumName.substr(enumName.find_last_of(':') + 1), value); }
#define registerEnumIn(tableName, value) { std::string enumName = #value; registerVariable(tableName, enumName.substr(enumName.find_last_of(':') + 1), value); }

#define registerEnumClass(value) { \
    std::string enumName = #value; \
    size_t pos = enumName.find_last_of(':'); \
    if (pos != std::string::npos && pos > 0) { \
        size_t prevPos = enumName.find_last_of(':', pos - 1); \
        enumName = enumName.substr(prevPos != std::string::npos ? prevPos + 1 : 0); \
        std::replace(enumName.begin(), enumName.end(), ':', '_'); \
    } \
    registerGlobalVariable(enumName, \
        static_cast<std::underlying_type_t<decltype(value)>>(value)); \
}

#define registerEmbeddedEnumClass(value) { \
    std::string enumName = #value; \
    std::replace(enumName.begin(), enumName.end(), ':', '_'); \
    std::string clean; \
    clean.reserve(enumName.size()); \
    for (size_t i = 0; i < enumName.size(); ++i) { \
        if (enumName[i] == '_' && i + 1 < enumName.size() && enumName[i+1] == '_') continue; \
        clean += enumName[i]; \
    } \
    registerGlobalVariable(clean, \
        static_cast<std::underlying_type_t<decltype(value)>>(value)); \
}

void LuaScriptInterface::registerFunctions()
{
	//doPlayerAddItem(uid, itemid, <optional: default: 1> count/subtype)
	//doPlayerAddItem(cid, itemid, <optional: default: 1> count, <optional: default: 1> canDropOnMap, <optional: default: 1>subtype)
	//Returns uid of the created item
	lua_register(luaState, "doPlayerAddItem", LuaScriptInterface::luaDoPlayerAddItem);

	//isValidUID(uid)
	lua_register(luaState, "isValidUID", LuaScriptInterface::luaIsValidUID);

	//isDepot(uid)
	lua_register(luaState, "isDepot", LuaScriptInterface::luaIsDepot);

	//isMovable(uid)
	lua_register(luaState, "isMovable", LuaScriptInterface::luaIsMoveable);

	//doAddContainerItem(uid, itemid, <optional> count/subtype)

	//getDepotId(uid)
	lua_register(luaState, "getDepotId", LuaScriptInterface::luaGetDepotId);

	//getWorldTime()
	lua_register(luaState, "getWorldTime", LuaScriptInterface::luaGetWorldTime);

	//getWorldLight()
	lua_register(luaState, "getWorldLight", LuaScriptInterface::luaGetWorldLight);

	//setWorldLight(level, color)
	lua_register(luaState, "setWorldLight", LuaScriptInterface::luaSetWorldLight);

	//getWorldUpTime()
	lua_register(luaState, "getWorldUpTime", LuaScriptInterface::luaGetWorldUpTime);

	// getSubTypeName(subType)
	lua_register(luaState, "getSubTypeName", LuaScriptInterface::luaGetSubTypeName);

	//createCombatArea( {area}, <optional> {extArea} )
	lua_register(luaState, "createCombatArea", LuaScriptInterface::luaCreateCombatArea);

	//doAreaCombat(cid, type, pos, area, min, max, effect[, origin = ORIGIN_SPELL[, blockArmor = false[, blockShield = false[, ignoreResistances = false]]]])
	lua_register(luaState, "doAreaCombat", LuaScriptInterface::luaDoAreaCombat);

	//doTargetCombat(cid, target, type, min, max, effect[, origin = ORIGIN_SPELL[, blockArmor = false[, blockShield = false[, ignoreResistances = false]]]])
	lua_register(luaState, "doTargetCombat", LuaScriptInterface::luaDoTargetCombat);

	//doChallengeCreature(cid, target[, force = false])
	lua_register(luaState, "doChallengeCreature", LuaScriptInterface::luaDoChallengeCreature);

	//addEvent(callback, delay, ...)
	lua_register(luaState, "addEvent", LuaScriptInterface::luaAddEvent);

	//stopEvent(eventid)
	lua_register(luaState, "stopEvent", LuaScriptInterface::luaStopEvent);

	//saveServer()
	lua_register(luaState, "saveServer", LuaScriptInterface::luaSaveServer);

	//cleanMap()
	lua_register(luaState, "cleanMap", LuaScriptInterface::luaCleanMap);

	//debugPrint(text)
	lua_register(luaState, "debugPrint", LuaScriptInterface::luaDebugPrint);

	//isInWar(cid, target)
	lua_register(luaState, "isInWar", LuaScriptInterface::luaIsInWar);

	//getWaypointPosition(name)
	lua_register(luaState, "getWaypointPositionByName", LuaScriptInterface::luaGetWaypointPositionByName);

	//sendChannelMessage(channelId, type, message)
	lua_register(luaState, "sendChannelMessage", LuaScriptInterface::luaSendChannelMessage);

	//sendGuildChannelMessage(guildId, type, message)
	lua_register(luaState, "sendGuildChannelMessage", LuaScriptInterface::luaSendGuildChannelMessage);

	//isScriptsInterface()
	lua_register(luaState, "isScriptsInterface", LuaScriptInterface::luaIsScriptsInterface);

#ifndef LUAJIT_VERSION
	//bit operations for Lua, based on bitlib project release 24
	//bit.bnot, bit.band, bit.bor, bit.bxor, bit.lshift, bit.rshift
	luaL_register(luaState, "bit", LuaScriptInterface::luaBitReg);
	lua_pop(luaState, 1);
#endif

	//configManager table
	luaL_register(luaState, "configManager", LuaScriptInterface::luaConfigManagerTable);
	lua_pop(luaState, 1);

	//db table
	luaL_register(luaState, "db", LuaScriptInterface::luaDatabaseTable);
	lua_pop(luaState, 1);

	//result table
	luaL_register(luaState, "result", LuaScriptInterface::luaResultTable);
	lua_pop(luaState, 1);

	registerTable("log");
	for (const auto& [luaKey, channel] : LOG_CHANNEL_KEYS)
	{
		registerLogChannel(luaKey, channel);
	}
	registerMethod("log", "stats", LuaScriptInterface::luaLogStats);
	registerMethod("log", "tail",  LuaScriptInterface::luaLogTail);

	/* New functions */
	//registerClass(className, baseClass, newFunction)
	//registerTable(tableName)
	//registerMethod(className, functionName, function)
	//registerMetaMethod(className, functionName, function)
	//registerGlobalMethod(functionName, function)
	//registerVariable(tableName, name, value)
	//registerGlobalVariable(name, value)
	//registerEnum(value)
	//registerEnumIn(tableName, value)

	// Enums
	registerEnum(ACCOUNT_TYPE_NORMAL)
	registerEnum(ACCOUNT_TYPE_TUTOR)
	registerEnum(ACCOUNT_TYPE_SENIORTUTOR)
	registerEnum(ACCOUNT_TYPE_GAMEMASTER)
	registerEnum(ACCOUNT_TYPE_COMMUNITYMANAGER)
	registerEnum(ACCOUNT_TYPE_GOD)

	registerEnum(AMMO_NONE)
	registerEnum(AMMO_BOLT)
	registerEnum(AMMO_ARROW)
	registerEnum(AMMO_SPEAR)
	registerEnum(AMMO_THROWINGSTAR)
	registerEnum(AMMO_THROWINGKNIFE)
	registerEnum(AMMO_STONE)
	registerEnum(AMMO_SNOWBALL)

	registerEnum(BUG_CATEGORY_MAP)
	registerEnum(BUG_CATEGORY_TYPO)
	registerEnum(BUG_CATEGORY_TECHNICAL)
	registerEnum(BUG_CATEGORY_OTHER)

	registerEnum(DIRECTION_NORTH)
	registerEnum(DIRECTION_EAST)
	registerEnum(DIRECTION_SOUTH)
	registerEnum(DIRECTION_WEST)
	registerEnum(DIRECTION_SOUTHWEST)
	registerEnum(DIRECTION_SOUTHEAST)
	registerEnum(DIRECTION_NORTHWEST)
	registerEnum(DIRECTION_NORTHEAST)

	registerEnum(CONDITION_NONE)
	registerEnum(CONDITION_POISON)
	registerEnum(CONDITION_FIRE)
	registerEnum(CONDITION_ENERGY)
	registerEnum(CONDITION_BLEEDING)
	registerEnum(CONDITION_HASTE)
	registerEnum(CONDITION_PARALYZE)
	registerEnum(CONDITION_OUTFIT)
	registerEnum(CONDITION_INVISIBLE)
	registerEnum(CONDITION_LIGHT)
	registerEnum(CONDITION_MANASHIELD)
	registerEnum(CONDITION_INFIGHT)
	registerEnum(CONDITION_DRUNK)
	registerEnum(CONDITION_EXHAUST_WEAPON)
	registerEnum(CONDITION_REGENERATION)
	registerEnum(CONDITION_SOUL)
	registerEnum(CONDITION_DROWN)
	registerEnum(CONDITION_MUTED)
	registerEnum(CONDITION_CHANNELMUTEDTICKS)
	registerEnum(CONDITION_YELLTICKS)
	registerEnum(CONDITION_ATTRIBUTES)
	registerEnum(CONDITION_FREEZING)
	registerEnum(CONDITION_DAZZLED)
	registerEnum(CONDITION_CURSED)
	registerEnum(CONDITION_EXHAUST_COMBAT)
	registerEnum(CONDITION_EXHAUST_HEAL)
	registerEnum(CONDITION_PACIFIED)
	registerEnum(CONDITION_SPELLCOOLDOWN)
	registerEnum(CONDITION_SPELLGROUPCOOLDOWN)

	registerEnum(CONDITIONID_DEFAULT)
	registerEnum(CONDITIONID_COMBAT)
	registerEnum(CONDITIONID_HEAD)
	registerEnum(CONDITIONID_NECKLACE)
	registerEnum(CONDITIONID_BACKPACK)
	registerEnum(CONDITIONID_ARMOR)
	registerEnum(CONDITIONID_RIGHT)
	registerEnum(CONDITIONID_LEFT)
	registerEnum(CONDITIONID_LEGS)
	registerEnum(CONDITIONID_FEET)
	registerEnum(CONDITIONID_RING)
	registerEnum(CONDITIONID_AMMO)

	registerEnum(CONDITION_PARAM_OWNER)
	registerEnum(CONDITION_PARAM_TICKS)
	registerEnum(CONDITION_PARAM_DRUNKENNESS)
	registerEnum(CONDITION_PARAM_HEALTHGAIN)
	registerEnum(CONDITION_PARAM_HEALTHTICKS)
	registerEnum(CONDITION_PARAM_MANAGAIN)
	registerEnum(CONDITION_PARAM_MANATICKS)
	registerEnum(CONDITION_PARAM_DELAYED)
	registerEnum(CONDITION_PARAM_SPEED)
	registerEnum(CONDITION_PARAM_LIGHT_LEVEL)
	registerEnum(CONDITION_PARAM_LIGHT_COLOR)
	registerEnum(CONDITION_PARAM_SOULGAIN)
	registerEnum(CONDITION_PARAM_SOULTICKS)
	registerEnum(CONDITION_PARAM_MINVALUE)
	registerEnum(CONDITION_PARAM_MAXVALUE)
	registerEnum(CONDITION_PARAM_STARTVALUE)
	registerEnum(CONDITION_PARAM_TICKINTERVAL)
	registerEnum(CONDITION_PARAM_FORCEUPDATE)
	registerEnum(CONDITION_PARAM_SKILL_MELEE)
	registerEnum(CONDITION_PARAM_SKILL_FIST)
	registerEnum(CONDITION_PARAM_SKILL_CLUB)
	registerEnum(CONDITION_PARAM_SKILL_SWORD)
	registerEnum(CONDITION_PARAM_SKILL_AXE)
	registerEnum(CONDITION_PARAM_SKILL_DISTANCE)
	registerEnum(CONDITION_PARAM_SKILL_SHIELD)
	registerEnum(CONDITION_PARAM_SKILL_FISHING)
	registerEnum(CONDITION_PARAM_STAT_MAXHITPOINTS)
	registerEnum(CONDITION_PARAM_STAT_MAXMANAPOINTS)
	registerEnum(CONDITION_PARAM_STAT_MAGICPOINTS)
	registerEnum(CONDITION_PARAM_STAT_MAXHITPOINTSPERCENT)
	registerEnum(CONDITION_PARAM_STAT_MAXMANAPOINTSPERCENT)
	registerEnum(CONDITION_PARAM_STAT_MAGICPOINTSPERCENT)
	registerEnum(CONDITION_PARAM_PERIODICDAMAGE)
	registerEnum(CONDITION_PARAM_SKILL_MELEEPERCENT)
	registerEnum(CONDITION_PARAM_SKILL_FISTPERCENT)
	registerEnum(CONDITION_PARAM_SKILL_CLUBPERCENT)
	registerEnum(CONDITION_PARAM_SKILL_SWORDPERCENT)
	registerEnum(CONDITION_PARAM_SKILL_AXEPERCENT)
	registerEnum(CONDITION_PARAM_SKILL_DISTANCEPERCENT)
	registerEnum(CONDITION_PARAM_SKILL_SHIELDPERCENT)
	registerEnum(CONDITION_PARAM_SKILL_FISHINGPERCENT)
	registerEnum(CONDITION_PARAM_BUFF_SPELL)
	registerEnum(CONDITION_PARAM_SUBID)
	registerEnum(CONDITION_PARAM_FIELD)
	registerEnum(CONDITION_PARAM_DISABLE_DEFENSE)
	registerEnum(CONDITION_PARAM_SPECIALSKILL_CRITICALHITCHANCE)
	registerEnum(CONDITION_PARAM_SPECIALSKILL_CRITICALHITAMOUNT)
	registerEnum(CONDITION_PARAM_SPECIALSKILL_LIFELEECHCHANCE)
	registerEnum(CONDITION_PARAM_SPECIALSKILL_LIFELEECHAMOUNT)
	registerEnum(CONDITION_PARAM_SPECIALSKILL_MANALEECHCHANCE)
	registerEnum(CONDITION_PARAM_SPECIALSKILL_MANALEECHAMOUNT)
	registerEnum(CONDITION_PARAM_AGGRESSIVE)

	registerEnum(CONST_ME_NONE)
	registerEnum(CONST_ME_DRAWBLOOD)
	registerEnum(CONST_ME_LOSEENERGY)
	registerEnum(CONST_ME_POFF)
	registerEnum(CONST_ME_BLOCKHIT)
	registerEnum(CONST_ME_EXPLOSIONAREA)
	registerEnum(CONST_ME_EXPLOSIONHIT)
	registerEnum(CONST_ME_FIREAREA)
	registerEnum(CONST_ME_YELLOW_RINGS)
	registerEnum(CONST_ME_GREEN_RINGS)
	registerEnum(CONST_ME_HITAREA)
	registerEnum(CONST_ME_TELEPORT)
	registerEnum(CONST_ME_ENERGYHIT)
	registerEnum(CONST_ME_MAGIC_BLUE)
	registerEnum(CONST_ME_MAGIC_RED)
	registerEnum(CONST_ME_MAGIC_GREEN)
	registerEnum(CONST_ME_HITBYFIRE)
	registerEnum(CONST_ME_HITBYPOISON)
	registerEnum(CONST_ME_MORTAREA)
	registerEnum(CONST_ME_SOUND_GREEN)
	registerEnum(CONST_ME_SOUND_RED)
	registerEnum(CONST_ME_POISONAREA)
	registerEnum(CONST_ME_SOUND_YELLOW)
	registerEnum(CONST_ME_SOUND_PURPLE)
	registerEnum(CONST_ME_SOUND_BLUE)
	registerEnum(CONST_ME_SOUND_WHITE)
	registerEnum(CONST_ME_BUBBLES)
	registerEnum(CONST_ME_CRAPS)
	registerEnum(CONST_ME_GIFT_WRAPS)
	registerEnum(CONST_ME_FIREWORK_YELLOW)
	registerEnum(CONST_ME_FIREWORK_RED)
	registerEnum(CONST_ME_FIREWORK_BLUE)
	registerEnum(CONST_ME_STUN)
	registerEnum(CONST_ME_SLEEP)
	registerEnum(CONST_ME_WATERCREATURE)
	registerEnum(CONST_ME_GROUNDSHAKER)
	registerEnum(CONST_ME_HEARTS)
	registerEnum(CONST_ME_FIREATTACK)
	registerEnum(CONST_ME_ENERGYAREA)
	registerEnum(CONST_ME_SMALLCLOUDS)
	registerEnum(CONST_ME_HOLYDAMAGE)
	registerEnum(CONST_ME_BIGCLOUDS)
	registerEnum(CONST_ME_ICEAREA)
	registerEnum(CONST_ME_ICETORNADO)
	registerEnum(CONST_ME_ICEATTACK)
	registerEnum(CONST_ME_STONES)
	registerEnum(CONST_ME_SMALLPLANTS)
	registerEnum(CONST_ME_CARNIPHILA)
	registerEnum(CONST_ME_PURPLEENERGY)
	registerEnum(CONST_ME_YELLOWENERGY)
	registerEnum(CONST_ME_HOLYAREA)
	registerEnum(CONST_ME_BIGPLANTS)
	registerEnum(CONST_ME_CAKE)
	registerEnum(CONST_ME_GIANTICE)
	registerEnum(CONST_ME_WATERSPLASH)
	registerEnum(CONST_ME_PLANTATTACK)
	registerEnum(CONST_ME_TUTORIALARROW)
	registerEnum(CONST_ME_TUTORIALSQUARE)
	registerEnum(CONST_ME_MIRRORHORIZONTAL)
	registerEnum(CONST_ME_MIRRORVERTICAL)
	registerEnum(CONST_ME_SKULLHORIZONTAL)
	registerEnum(CONST_ME_SKULLVERTICAL)
	registerEnum(CONST_ME_ASSASSIN)
	registerEnum(CONST_ME_STEPSHORIZONTAL)
	registerEnum(CONST_ME_BLOODYSTEPS)
	registerEnum(CONST_ME_STEPSVERTICAL)
	registerEnum(CONST_ME_YALAHARIGHOST)
	registerEnum(CONST_ME_BATS)
	registerEnum(CONST_ME_SMOKE)
	registerEnum(CONST_ME_INSECTS)
	registerEnum(CONST_ME_DRAGONHEAD)
	registerEnum(CONST_ME_ORCSHAMAN)
	registerEnum(CONST_ME_ORCSHAMAN_FIRE)
	registerEnum(CONST_ME_THUNDER)
	registerEnum(CONST_ME_FERUMBRAS)
	registerEnum(CONST_ME_CONFETTI_HORIZONTAL)
	registerEnum(CONST_ME_CONFETTI_VERTICAL)
	registerEnum(CONST_ME_BLACKSMOKE)
	registerEnum(CONST_ME_REDSMOKE)
	registerEnum(CONST_ME_YELLOWSMOKE)
	registerEnum(CONST_ME_GREENSMOKE)
	registerEnum(CONST_ME_PURPLESMOKE)
	registerEnum(CONST_ME_EARLY_THUNDER)
	registerEnum(CONST_ME_RAGIAZ_BONECAPSULE)
	registerEnum(CONST_ME_CRITICAL_DAMAGE)
	registerEnum(CONST_ME_PLUNGING_FISH)

	registerEnum(CONST_ANI_NONE)
	registerEnum(CONST_ANI_SPEAR)
	registerEnum(CONST_ANI_BOLT)
	registerEnum(CONST_ANI_ARROW)
	registerEnum(CONST_ANI_FIRE)
	registerEnum(CONST_ANI_ENERGY)
	registerEnum(CONST_ANI_POISONARROW)
	registerEnum(CONST_ANI_BURSTARROW)
	registerEnum(CONST_ANI_THROWINGSTAR)
	registerEnum(CONST_ANI_THROWINGKNIFE)
	registerEnum(CONST_ANI_SMALLSTONE)
	registerEnum(CONST_ANI_DEATH)
	registerEnum(CONST_ANI_LARGEROCK)
	registerEnum(CONST_ANI_SNOWBALL)
	registerEnum(CONST_ANI_POWERBOLT)
	registerEnum(CONST_ANI_POISON)
	registerEnum(CONST_ANI_INFERNALBOLT)
	registerEnum(CONST_ANI_HUNTINGSPEAR)
	registerEnum(CONST_ANI_ENCHANTEDSPEAR)
	registerEnum(CONST_ANI_REDSTAR)
	registerEnum(CONST_ANI_GREENSTAR)
	registerEnum(CONST_ANI_ROYALSPEAR)
	registerEnum(CONST_ANI_SNIPERARROW)
	registerEnum(CONST_ANI_ONYXARROW)
	registerEnum(CONST_ANI_PIERCINGBOLT)
	registerEnum(CONST_ANI_WHIRLWINDSWORD)
	registerEnum(CONST_ANI_WHIRLWINDAXE)
	registerEnum(CONST_ANI_WHIRLWINDCLUB)
	registerEnum(CONST_ANI_ETHEREALSPEAR)
	registerEnum(CONST_ANI_ICE)
	registerEnum(CONST_ANI_EARTH)
	registerEnum(CONST_ANI_HOLY)
	registerEnum(CONST_ANI_SUDDENDEATH)
	registerEnum(CONST_ANI_FLASHARROW)
	registerEnum(CONST_ANI_FLAMMINGARROW)
	registerEnum(CONST_ANI_SHIVERARROW)
	registerEnum(CONST_ANI_ENERGYBALL)
	registerEnum(CONST_ANI_SMALLICE)
	registerEnum(CONST_ANI_SMALLHOLY)
	registerEnum(CONST_ANI_SMALLEARTH)
	registerEnum(CONST_ANI_EARTHARROW)
	registerEnum(CONST_ANI_EXPLOSION)
	registerEnum(CONST_ANI_CAKE)
	registerEnum(CONST_ANI_TARSALARROW)
	registerEnum(CONST_ANI_VORTEXBOLT)
	registerEnum(CONST_ANI_PRISMATICBOLT)
	registerEnum(CONST_ANI_CRYSTALLINEARROW)
	registerEnum(CONST_ANI_DRILLBOLT)
	registerEnum(CONST_ANI_ENVENOMEDARROW)
	registerEnum(CONST_ANI_GLOOTHSPEAR)
	registerEnum(CONST_ANI_SIMPLEARROW)
	registerEnum(CONST_ANI_WEAPONTYPE)

	registerEnum(CONST_PROP_BLOCKSOLID)
	registerEnum(CONST_PROP_HASHEIGHT)
	registerEnum(CONST_PROP_BLOCKPROJECTILE)
	registerEnum(CONST_PROP_BLOCKPATH)
	registerEnum(CONST_PROP_ISVERTICAL)
	registerEnum(CONST_PROP_ISHORIZONTAL)
	registerEnum(CONST_PROP_MOVEABLE)
	registerEnum(CONST_PROP_IMMOVABLEBLOCKSOLID)
	registerEnum(CONST_PROP_IMMOVABLEBLOCKPATH)
	registerEnum(CONST_PROP_IMMOVABLENOFIELDBLOCKPATH)
	registerEnum(CONST_PROP_NOFIELDBLOCKPATH)
	registerEnum(CONST_PROP_SUPPORTHANGABLE)

	registerEnum(CONST_SLOT_FIRST)
	registerEnum(CONST_SLOT_HEAD)
	registerEnum(CONST_SLOT_NECKLACE)
	registerEnum(CONST_SLOT_BACKPACK)
	registerEnum(CONST_SLOT_ARMOR)
	registerEnum(CONST_SLOT_RIGHT)
	registerEnum(CONST_SLOT_LEFT)
	registerEnum(CONST_SLOT_LEGS)
	registerEnum(CONST_SLOT_FEET)
	registerEnum(CONST_SLOT_RING)
	registerEnum(CONST_SLOT_AMMO)
	registerEnum(CONST_SLOT_LAST)

	registerEnum(CREATURE_EVENT_NONE)
	registerEnum(CREATURE_EVENT_LOGIN)
	registerEnum(CREATURE_EVENT_LOGOUT)
	registerEnum(CREATURE_EVENT_PREPAREDEATH)
	registerEnum(CREATURE_EVENT_DEATH)
	registerEnum(CREATURE_EVENT_KILL)
	registerEnum(CREATURE_EVENT_ADVANCE)
	registerEnum(CREATURE_EVENT_MODALWINDOW)
	registerEnum(CREATURE_EVENT_TEXTEDIT)
	registerEnum(CREATURE_EVENT_HEALTHCHANGE)
	registerEnum(CREATURE_EVENT_MANACHANGE)
	registerEnum(CREATURE_EVENT_EXTENDED_OPCODE)

	registerEnum(GAME_STATE_STARTUP)
	registerEnum(GAME_STATE_INIT)
	registerEnum(GAME_STATE_NORMAL)
	registerEnum(GAME_STATE_CLOSED)
	registerEnum(GAME_STATE_SHUTDOWN)
	registerEnum(GAME_STATE_CLOSING)
	registerEnum(GAME_STATE_MAINTAIN)

	registerEnum(MESSAGE_STATUS_CONSOLE_BLUE)
	registerEnum(MESSAGE_STATUS_CONSOLE_RED)
	registerEnum(MESSAGE_STATUS_DEFAULT)
	registerEnum(MESSAGE_STATUS_WARNING)
	registerEnum(MESSAGE_EVENT_ADVANCE)
	registerEnum(MESSAGE_STATUS_SMALL)
	registerEnum(MESSAGE_INFO_DESCR)
	registerEnum(MESSAGE_DAMAGE_DEALT)
	registerEnum(MESSAGE_DAMAGE_RECEIVED)
	registerEnum(MESSAGE_HEALED)
	registerEnum(MESSAGE_EXPERIENCE)
	registerEnum(MESSAGE_DAMAGE_OTHERS)
	registerEnum(MESSAGE_HEALED_OTHERS)
	registerEnum(MESSAGE_EXPERIENCE_OTHERS)
	registerEnum(MESSAGE_EVENT_DEFAULT)
	registerEnum(MESSAGE_GUILD)
	registerEnum(MESSAGE_PARTY_MANAGEMENT)
	registerEnum(MESSAGE_PARTY)
	registerEnum(MESSAGE_EVENT_ORANGE)
	registerEnum(MESSAGE_STATUS_CONSOLE_ORANGE)
	registerEnum(MESSAGE_LOOT)

	registerEnum(CREATURETYPE_PLAYER)
	registerEnum(CREATURETYPE_MONSTER)
	registerEnum(CREATURETYPE_NPC)
	registerEnum(CREATURETYPE_SUMMON_OWN)
	registerEnum(CREATURETYPE_SUMMON_HOSTILE)
	registerEnum(CREATURETYPE_SUMMON_GUILD)
	registerEnum(CREATURETYPE_SUMMON_PARTY)
	registerEnum(CREATURETYPE_BOSS)
	registerEnum(CREATURETYPE_SUMMON_HOSTILE)
	registerEnum(CREATURETYPE_ATTACKABLE)
	registerEnum(CREATURETYPE_SUMMON_ALL)

	registerEnum(CLIENTOS_LINUX)
	registerEnum(CLIENTOS_WINDOWS)
	registerEnum(CLIENTOS_FLASH)
	registerEnum(CLIENTOS_OTCLIENT_LINUX)
	registerEnum(CLIENTOS_OTCLIENT_WINDOWS)
	registerEnum(CLIENTOS_OTCLIENT_MAC)

	registerEnum(FIGHTMODE_ATTACK)
	registerEnum(FIGHTMODE_BALANCED)
	registerEnum(FIGHTMODE_DEFENSE)

	registerEnum(ITEM_ATTRIBUTE_NONE)
	registerEnum(ITEM_ATTRIBUTE_ACTIONID)
	registerEnum(ITEM_ATTRIBUTE_UNIQUEID)
	registerEnum(ITEM_ATTRIBUTE_DESCRIPTION)
	registerEnum(ITEM_ATTRIBUTE_TEXT)
	registerEnum(ITEM_ATTRIBUTE_DATE)
	registerEnum(ITEM_ATTRIBUTE_WRITER)
	registerEnum(ITEM_ATTRIBUTE_NAME)
	registerEnum(ITEM_ATTRIBUTE_ARTICLE)
	registerEnum(ITEM_ATTRIBUTE_PLURALNAME)
	registerEnum(ITEM_ATTRIBUTE_WEIGHT)
	registerEnum(ITEM_ATTRIBUTE_ATTACK)
	registerEnum(ITEM_ATTRIBUTE_ATTACK_SPEED)
	registerEnum(ITEM_ATTRIBUTE_CLASSIFICATION)
	registerEnum(ITEM_ATTRIBUTE_TIER)
	registerEnum(ITEM_ATTRIBUTE_REWARDID)
	registerEnum(ITEM_ATTRIBUTE_DEFENSE)
	registerEnum(ITEM_ATTRIBUTE_EXTRADEFENSE)
	registerEnum(ITEM_ATTRIBUTE_ARMOR)
	registerEnum(ITEM_ATTRIBUTE_HITCHANCE)
	registerEnum(ITEM_ATTRIBUTE_SHOOTRANGE)
	registerEnum(ITEM_ATTRIBUTE_OWNER)
	registerEnum(ITEM_ATTRIBUTE_DURATION)
	registerEnum(ITEM_ATTRIBUTE_DECAYSTATE)
	registerEnum(ITEM_ATTRIBUTE_CORPSEOWNER)
	registerEnum(ITEM_ATTRIBUTE_CHARGES)
	registerEnum(ITEM_ATTRIBUTE_FLUIDTYPE)
	registerEnum(ITEM_ATTRIBUTE_DOORID)
	registerEnum(ITEM_ATTRIBUTE_DECAYTO)
	registerEnum(ITEM_ATTRIBUTE_WRAPID)
	registerEnum(ITEM_ATTRIBUTE_STOREITEM)
	registerEnum(ITEM_ATTRIBUTE_ATTACK_SPEED)

	registerEnum(ITEM_TYPE_DEPOT)
	registerEnum(ITEM_TYPE_MAILBOX)
	registerEnum(ITEM_TYPE_TRASHHOLDER)
	registerEnum(ITEM_TYPE_CONTAINER)
	registerEnum(ITEM_TYPE_DOOR)
	registerEnum(ITEM_TYPE_MAGICFIELD)
	registerEnum(ITEM_TYPE_TELEPORT)
	registerEnum(ITEM_TYPE_BED)
	registerEnum(ITEM_TYPE_KEY)
	registerEnum(ITEM_TYPE_RUNE)

	registerEnum(ITEM_GROUP_GROUND)
	registerEnum(ITEM_GROUP_CONTAINER)
	registerEnum(ITEM_GROUP_WEAPON)
	registerEnum(ITEM_GROUP_AMMUNITION)
	registerEnum(ITEM_GROUP_ARMOR)
	registerEnum(ITEM_GROUP_CHARGES)
	registerEnum(ITEM_GROUP_TELEPORT)
	registerEnum(ITEM_GROUP_MAGICFIELD)
	registerEnum(ITEM_GROUP_WRITEABLE)
	registerEnum(ITEM_GROUP_KEY)
	registerEnum(ITEM_GROUP_SPLASH)
	registerEnum(ITEM_GROUP_FLUID)
	registerEnum(ITEM_GROUP_DOOR)
	registerEnum(ITEM_GROUP_DEPRECATED)

	registerEnum(ITEM_BROWSEFIELD)
	registerEnum(ITEM_BAG)
	registerEnum(ITEM_SHOPPING_BAG)
	registerEnum(ITEM_GOLD_COIN)
	registerEnum(ITEM_PLATINUM_COIN)
	registerEnum(ITEM_CRYSTAL_COIN)
	registerEnum(ITEM_AMULETOFLOSS)
	registerEnum(ITEM_PARCEL)
	registerEnum(ITEM_LABEL)
	registerEnum(ITEM_FIREFIELD_PVP_FULL)
	registerEnum(ITEM_FIREFIELD_PVP_MEDIUM)
	registerEnum(ITEM_FIREFIELD_PVP_SMALL)
	registerEnum(ITEM_FIREFIELD_PERSISTENT_FULL)
	registerEnum(ITEM_FIREFIELD_PERSISTENT_MEDIUM)
	registerEnum(ITEM_FIREFIELD_PERSISTENT_SMALL)
	registerEnum(ITEM_FIREFIELD_NOPVP)
	registerEnum(ITEM_POISONFIELD_PVP)
	registerEnum(ITEM_POISONFIELD_PERSISTENT)
	registerEnum(ITEM_POISONFIELD_NOPVP)
	registerEnum(ITEM_ENERGYFIELD_PVP)
	registerEnum(ITEM_ENERGYFIELD_PERSISTENT)
	registerEnum(ITEM_ENERGYFIELD_NOPVP)
	registerEnum(ITEM_MAGICWALL)
	registerEnum(ITEM_MAGICWALL_PERSISTENT)
	registerEnum(ITEM_MAGICWALL_SAFE)
	registerEnum(ITEM_WILDGROWTH)
	registerEnum(ITEM_WILDGROWTH_PERSISTENT)
	registerEnum(ITEM_WILDGROWTH_SAFE)

	registerEnum(ITEM_REWARD_CONTAINER)

	registerEnum(WIELDINFO_NONE)
	registerEnum(WIELDINFO_LEVEL)
	registerEnum(WIELDINFO_MAGLV)
	registerEnum(WIELDINFO_VOCREQ)
	registerEnum(WIELDINFO_PREMIUM)

	registerEnum(PlayerFlag_CannotUseCombat)
	registerEnum(PlayerFlag_CannotAttackPlayer)
	registerEnum(PlayerFlag_CannotAttackMonster)
	registerEnum(PlayerFlag_CannotBeAttacked)
	registerEnum(PlayerFlag_CanConvinceAll)
	registerEnum(PlayerFlag_CanSummonAll)
	registerEnum(PlayerFlag_CanIllusionAll)
	registerEnum(PlayerFlag_CanSenseInvisibility)
	registerEnum(PlayerFlag_IgnoredByMonsters)
	registerEnum(PlayerFlag_NotGainInFight)
	registerEnum(PlayerFlag_HasInfiniteMana)
	registerEnum(PlayerFlag_HasInfiniteSoul)
	registerEnum(PlayerFlag_HasNoExhaustion)
	registerEnum(PlayerFlag_CannotUseSpells)
	registerEnum(PlayerFlag_CannotPickupItem)
	registerEnum(PlayerFlag_CanAlwaysLogin)
	registerEnum(PlayerFlag_CanBroadcast)
	registerEnum(PlayerFlag_CanEditHouses)
	registerEnum(PlayerFlag_CannotBeBanned)
	registerEnum(PlayerFlag_CannotBePushed)
	registerEnum(PlayerFlag_HasInfiniteCapacity)
	registerEnum(PlayerFlag_CanPushAllCreatures)
	registerEnum(PlayerFlag_CanTalkRedPrivate)
	registerEnum(PlayerFlag_CanTalkRedChannel)
	registerEnum(PlayerFlag_TalkOrangeHelpChannel)
	registerEnum(PlayerFlag_NotGainExperience)
	registerEnum(PlayerFlag_NotGainMana)
	registerEnum(PlayerFlag_NotGainHealth)
	registerEnum(PlayerFlag_NotGainSkill)
	registerEnum(PlayerFlag_SetMaxSpeed)
	registerEnum(PlayerFlag_SpecialVIP)
	registerEnum(PlayerFlag_NotGenerateLoot)
	registerEnum(PlayerFlag_IgnoreProtectionZone)
	registerEnum(PlayerFlag_IgnoreSpellCheck)
	registerEnum(PlayerFlag_IgnoreWeaponCheck)
	registerEnum(PlayerFlag_CannotBeMuted)
	registerEnum(PlayerFlag_IsAlwaysPremium)

	registerEnum(PLAYERSEX_FEMALE)
	registerEnum(PLAYERSEX_MALE)

	registerEnum(REPORT_REASON_NAMEINAPPROPRIATE)
	registerEnum(REPORT_REASON_NAMEPOORFORMATTED)
	registerEnum(REPORT_REASON_NAMEADVERTISING)
	registerEnum(REPORT_REASON_NAMEUNFITTING)
	registerEnum(REPORT_REASON_NAMERULEVIOLATION)
	registerEnum(REPORT_REASON_INSULTINGSTATEMENT)
	registerEnum(REPORT_REASON_SPAMMING)
	registerEnum(REPORT_REASON_ADVERTISINGSTATEMENT)
	registerEnum(REPORT_REASON_UNFITTINGSTATEMENT)
	registerEnum(REPORT_REASON_LANGUAGESTATEMENT)
	registerEnum(REPORT_REASON_DISCLOSURE)
	registerEnum(REPORT_REASON_RULEVIOLATION)
	registerEnum(REPORT_REASON_STATEMENT_BUGABUSE)
	registerEnum(REPORT_REASON_UNOFFICIALSOFTWARE)
	registerEnum(REPORT_REASON_PRETENDING)
	registerEnum(REPORT_REASON_HARASSINGOWNERS)
	registerEnum(REPORT_REASON_FALSEINFO)
	registerEnum(REPORT_REASON_ACCOUNTSHARING)
	registerEnum(REPORT_REASON_STEALINGDATA)
	registerEnum(REPORT_REASON_SERVICEATTACKING)
	registerEnum(REPORT_REASON_SERVICEAGREEMENT)

	registerEnum(REPORT_TYPE_NAME)
	registerEnum(REPORT_TYPE_STATEMENT)
	registerEnum(REPORT_TYPE_BOT)

	registerEnum(VOCATION_NONE)

	registerEnum(SKILL_FIST)
	registerEnum(SKILL_CLUB)
	registerEnum(SKILL_SWORD)
	registerEnum(SKILL_AXE)
	registerEnum(SKILL_DISTANCE)
	registerEnum(SKILL_SHIELD)
	registerEnum(SKILL_FISHING)
	registerEnum(SKILL_MAGLEVEL)
	registerEnum(SKILL_LEVEL)

	registerEnum(SPECIALSKILL_CRITICALHITCHANCE)
	registerEnum(SPECIALSKILL_CRITICALHITAMOUNT)
	registerEnum(SPECIALSKILL_LIFELEECHCHANCE)
	registerEnum(SPECIALSKILL_LIFELEECHAMOUNT)
	registerEnum(SPECIALSKILL_MANALEECHCHANCE)
	registerEnum(SPECIALSKILL_MANALEECHAMOUNT)

	registerEnum(SKULL_NONE)
	registerEnum(SKULL_YELLOW)
	registerEnum(SKULL_GREEN)
	registerEnum(SKULL_WHITE)
	registerEnum(SKULL_RED)
	registerEnum(SKULL_BLACK)
	registerEnum(SKULL_ORANGE)

	registerEnum(TALKTYPE_SAY)
	registerEnum(TALKTYPE_WHISPER)
	registerEnum(TALKTYPE_YELL)
	registerEnum(TALKTYPE_PRIVATE_FROM)
	registerEnum(TALKTYPE_PRIVATE_TO)
	registerEnum(TALKTYPE_CHANNEL_Y)
	registerEnum(TALKTYPE_CHANNEL_O)
	registerEnum(TALKTYPE_PRIVATE_NP)
	registerEnum(TALKTYPE_PRIVATE_PN)
	registerEnum(TALKTYPE_BROADCAST)
	registerEnum(TALKTYPE_CHANNEL_R1)
	registerEnum(TALKTYPE_PRIVATE_RED_FROM)
	registerEnum(TALKTYPE_PRIVATE_RED_TO)
	registerEnum(TALKTYPE_MONSTER_SAY)
	registerEnum(TALKTYPE_MONSTER_YELL)

	registerEnum(TEXTCOLOR_BLUE)
	registerEnum(TEXTCOLOR_LIGHTGREEN)
	registerEnum(TEXTCOLOR_LIGHTBLUE)
	registerEnum(TEXTCOLOR_MAYABLUE)
	registerEnum(TEXTCOLOR_DARKRED)
	registerEnum(TEXTCOLOR_LIGHTGREY)
	registerEnum(TEXTCOLOR_SKYBLUE)
	registerEnum(TEXTCOLOR_PURPLE)
	registerEnum(TEXTCOLOR_ELECTRICPURPLE)
	registerEnum(TEXTCOLOR_RED)
	registerEnum(TEXTCOLOR_PASTELRED)
	registerEnum(TEXTCOLOR_ORANGE)
	registerEnum(TEXTCOLOR_YELLOW)
	registerEnum(TEXTCOLOR_WHITE_EXP)
	registerEnum(TEXTCOLOR_NONE)

	registerEnum(TILESTATE_NONE)
	registerEnum(TILESTATE_FLOORCHANGE)
	registerEnum(TILESTATE_FLOORCHANGE_DOWN)
	registerEnum(TILESTATE_FLOORCHANGE_NORTH)
	registerEnum(TILESTATE_FLOORCHANGE_SOUTH)
	registerEnum(TILESTATE_FLOORCHANGE_EAST)
	registerEnum(TILESTATE_FLOORCHANGE_WEST)
	registerEnum(TILESTATE_TELEPORT)
	registerEnum(TILESTATE_MAGICFIELD)
	registerEnum(TILESTATE_MAILBOX)
	registerEnum(TILESTATE_TRASHHOLDER)
	registerEnum(TILESTATE_BED)
	registerEnum(TILESTATE_DEPOT)
	registerEnum(TILESTATE_BLOCKSOLID)
	registerEnum(TILESTATE_BLOCKPATH)
	registerEnum(TILESTATE_IMMOVABLEBLOCKSOLID)
	registerEnum(TILESTATE_IMMOVABLEBLOCKPATH)
	registerEnum(TILESTATE_IMMOVABLENOFIELDBLOCKPATH)
	registerEnum(TILESTATE_NOFIELDBLOCKPATH)
	registerEnum(TILESTATE_FLOORCHANGE_SOUTH_ALT)
	registerEnum(TILESTATE_FLOORCHANGE_EAST_ALT)
	registerEnum(TILESTATE_SUPPORTS_HANGABLE)

	registerEnum(WEAPON_NONE)
	registerEnum(WEAPON_SWORD)
	registerEnum(WEAPON_CLUB)
	registerEnum(WEAPON_AXE)
	registerEnum(WEAPON_SHIELD)
	registerEnum(WEAPON_DISTANCE)
	registerEnum(WEAPON_WAND)
	registerEnum(WEAPON_AMMO)
	registerEnum(WEAPON_QUIVER);

	registerEnum(WORLD_TYPE_NO_PVP)
	registerEnum(WORLD_TYPE_PVP)
	registerEnum(WORLD_TYPE_PVP_ENFORCED)

	// Use with container:addItem, container:addItemEx and possibly other functions.
	registerEnum(FLAG_NOLIMIT)
	registerEnum(FLAG_IGNOREBLOCKITEM)
	registerEnum(FLAG_IGNOREBLOCKCREATURE)
	registerEnum(FLAG_CHILDISOWNER)
	registerEnum(FLAG_PATHFINDING)
	registerEnum(FLAG_IGNOREFIELDDAMAGE)
	registerEnum(FLAG_IGNORENOTMOVEABLE)
	registerEnum(FLAG_IGNOREAUTOSTACK)

	// Use with itemType:getSlotPosition
	registerEnum(SLOTP_WHEREEVER)
	registerEnum(SLOTP_HEAD)
	registerEnum(SLOTP_NECKLACE)
	registerEnum(SLOTP_BACKPACK)
	registerEnum(SLOTP_ARMOR)
	registerEnum(SLOTP_RIGHT)
	registerEnum(SLOTP_LEFT)
	registerEnum(SLOTP_LEGS)
	registerEnum(SLOTP_FEET)
	registerEnum(SLOTP_RING)
	registerEnum(SLOTP_AMMO)
	registerEnum(SLOTP_DEPOT)
	registerEnum(SLOTP_TWO_HAND)

	// Use with house:getAccessList, house:setAccessList
	registerEnum(GUEST_LIST)
	registerEnum(SUBOWNER_LIST)

	// Use with npc:setSpeechBubble
	registerEnum(SPEECHBUBBLE_NONE)
	registerEnum(SPEECHBUBBLE_NORMAL)
	registerEnum(SPEECHBUBBLE_TRADE)
	registerEnum(SPEECHBUBBLE_QUEST)
	registerEnum(SPEECHBUBBLE_QUESTTRADER)

	// Use with player:addMapMark
	registerEnum(MAPMARK_TICK)
	registerEnum(MAPMARK_QUESTION)
	registerEnum(MAPMARK_EXCLAMATION)
	registerEnum(MAPMARK_STAR)
	registerEnum(MAPMARK_CROSS)
	registerEnum(MAPMARK_TEMPLE)
	registerEnum(MAPMARK_KISS)
	registerEnum(MAPMARK_SHOVEL)
	registerEnum(MAPMARK_SWORD)
	registerEnum(MAPMARK_FLAG)
	registerEnum(MAPMARK_LOCK)
	registerEnum(MAPMARK_BAG)
	registerEnum(MAPMARK_SKULL)
	registerEnum(MAPMARK_DOLLAR)
	registerEnum(MAPMARK_REDNORTH)
	registerEnum(MAPMARK_REDSOUTH)
	registerEnum(MAPMARK_REDEAST)
	registerEnum(MAPMARK_REDWEST)
	registerEnum(MAPMARK_GREENNORTH)
	registerEnum(MAPMARK_GREENSOUTH)

	// Use with Game.getReturnMessage
	registerEnum(RETURNVALUE_NOERROR)
	registerEnum(RETURNVALUE_NOTPOSSIBLE)
	registerEnum(RETURNVALUE_NOTENOUGHROOM)
	registerEnum(RETURNVALUE_PLAYERISPZLOCKED)
	registerEnum(RETURNVALUE_PLAYERISNOTINVITED)
	registerEnum(RETURNVALUE_CANNOTTHROW)
	registerEnum(RETURNVALUE_THEREISNOWAY)
	registerEnum(RETURNVALUE_DESTINATIONOUTOFREACH)
	registerEnum(RETURNVALUE_CREATUREBLOCK)
	registerEnum(RETURNVALUE_NOTMOVEABLE)
	registerEnum(RETURNVALUE_DROPTWOHANDEDITEM)
	registerEnum(RETURNVALUE_BOTHHANDSNEEDTOBEFREE)
	registerEnum(RETURNVALUE_CANONLYUSEONEWEAPON)
	registerEnum(RETURNVALUE_NEEDEXCHANGE)
	registerEnum(RETURNVALUE_CANNOTBEDRESSED)
	registerEnum(RETURNVALUE_PUTTHISOBJECTINYOURHAND)
	registerEnum(RETURNVALUE_PUTTHISOBJECTINBOTHHANDS)
	registerEnum(RETURNVALUE_TOOFARAWAY)
	registerEnum(RETURNVALUE_FIRSTGODOWNSTAIRS)
	registerEnum(RETURNVALUE_FIRSTGOUPSTAIRS)
	registerEnum(RETURNVALUE_CONTAINERNOTENOUGHROOM)
	registerEnum(RETURNVALUE_NOTENOUGHCAPACITY)
	registerEnum(RETURNVALUE_CANNOTPICKUP)
	registerEnum(RETURNVALUE_THISISIMPOSSIBLE)
	registerEnum(RETURNVALUE_DEPOTISFULL)
	registerEnum(RETURNVALUE_CREATUREDOESNOTEXIST)
	registerEnum(RETURNVALUE_CANNOTUSETHISOBJECT)
	registerEnum(RETURNVALUE_PLAYERWITHTHISNAMEISNOTONLINE)
	registerEnum(RETURNVALUE_NOTREQUIREDLEVELTOUSERUNE)
	registerEnum(RETURNVALUE_YOUAREALREADYTRADING)
	registerEnum(RETURNVALUE_THISPLAYERISALREADYTRADING)
	registerEnum(RETURNVALUE_YOUMAYNOTLOGOUTDURINGAFIGHT)
	registerEnum(RETURNVALUE_DIRECTPLAYERSHOOT)
	registerEnum(RETURNVALUE_NOTENOUGHLEVEL)
	registerEnum(RETURNVALUE_NOTENOUGHMAGICLEVEL)
	registerEnum(RETURNVALUE_NOTENOUGHMANA)
	registerEnum(RETURNVALUE_NOTENOUGHSOUL)
	registerEnum(RETURNVALUE_YOUAREEXHAUSTED)
	registerEnum(RETURNVALUE_YOUCANNOTUSEOBJECTSTHATFAST)
	registerEnum(RETURNVALUE_PLAYERISNOTREACHABLE)
	registerEnum(RETURNVALUE_CANONLYUSETHISRUNEONCREATURES)
	registerEnum(RETURNVALUE_ACTIONNOTPERMITTEDINPROTECTIONZONE)
	registerEnum(RETURNVALUE_YOUMAYNOTATTACKTHISPLAYER)
	registerEnum(RETURNVALUE_YOUMAYNOTATTACKAPERSONINPROTECTIONZONE)
	registerEnum(RETURNVALUE_YOUMAYNOTATTACKAPERSONWHILEINPROTECTIONZONE)
	registerEnum(RETURNVALUE_YOUMAYNOTATTACKTHISCREATURE)
	registerEnum(RETURNVALUE_YOUCANONLYUSEITONCREATURES)
	registerEnum(RETURNVALUE_CREATUREISNOTREACHABLE)
	registerEnum(RETURNVALUE_TURNSECUREMODETOATTACKUNMARKEDPLAYERS)
	registerEnum(RETURNVALUE_YOUNEEDPREMIUMACCOUNT)
	registerEnum(RETURNVALUE_YOUNEEDTOLEARNTHISSPELL)
	registerEnum(RETURNVALUE_YOURVOCATIONCANNOTUSETHISSPELL)
	registerEnum(RETURNVALUE_YOUNEEDAWEAPONTOUSETHISSPELL)
	registerEnum(RETURNVALUE_PLAYERISPZLOCKEDLEAVEPVPZONE)
	registerEnum(RETURNVALUE_PLAYERISPZLOCKEDENTERPVPZONE)
	registerEnum(RETURNVALUE_ACTIONNOTPERMITTEDINANOPVPZONE)
	registerEnum(RETURNVALUE_YOUCANNOTLOGOUTHERE)
	registerEnum(RETURNVALUE_YOUNEEDAMAGICITEMTOCASTSPELL)
	registerEnum(RETURNVALUE_CANNOTCONJUREITEMHERE)
	registerEnum(RETURNVALUE_YOUNEEDTOSPLITYOURSPEARS)
	registerEnum(RETURNVALUE_NAMEISTOOAMBIGUOUS)
	registerEnum(RETURNVALUE_CANONLYUSEONESHIELD)
	registerEnum(RETURNVALUE_NOPARTYMEMBERSINRANGE)
	registerEnum(RETURNVALUE_YOUARENOTTHEOWNER)
	registerEnum(RETURNVALUE_TRADEPLAYERFARAWAY)
	registerEnum(RETURNVALUE_YOUDONTOWNTHISHOUSE)
	registerEnum(RETURNVALUE_TRADEPLAYERALREADYOWNSAHOUSE)
	registerEnum(RETURNVALUE_TRADEPLAYERHIGHESTBIDDER)
	registerEnum(RETURNVALUE_YOUCANNOTTRADETHISHOUSE)
	registerEnum(RETURNVALUE_YOUDONTHAVEREQUIREDPROFESSION)
	registerEnum(RETURNVALUE_YOUCANNOTUSETHISBED)

	registerEnum(RELOAD_TYPE_ALL)
	registerEnum(RELOAD_TYPE_ACTIONS)
	registerEnum(RELOAD_TYPE_AUGMENTS)
	registerEnum(RELOAD_TYPE_CHAT)
	registerEnum(RELOAD_TYPE_CONFIG)
	registerEnum(RELOAD_TYPE_CREATURESCRIPTS)
	registerEnum(RELOAD_TYPE_EVENTS)
	registerEnum(RELOAD_TYPE_GLOBAL)
	registerEnum(RELOAD_TYPE_GLOBALEVENTS)
	registerEnum(RELOAD_TYPE_ITEMS)
	registerEnum(RELOAD_TYPE_MONSTERS)
	registerEnum(RELOAD_TYPE_MOUNTS)
	registerEnum(RELOAD_TYPE_MOVEMENTS)
	registerEnum(RELOAD_TYPE_NPCS)
	registerEnum(RELOAD_TYPE_QUESTS)
	registerEnum(RELOAD_TYPE_RAIDS)
	registerEnum(RELOAD_TYPE_SCRIPTS)
	registerEnum(RELOAD_TYPE_SPELLS)
	registerEnum(RELOAD_TYPE_TALKACTIONS)
	registerEnum(RELOAD_TYPE_WEAPONS)
	registerEnum(RELOAD_TYPE_ZONES)

	registerEnum(ZONE_PROTECTION)
	registerEnum(ZONE_NOPVP)
	registerEnum(ZONE_PVP)
	registerEnum(ZONE_NOLOGOUT)
	registerEnum(ZONE_NORMAL)

	registerEnum(MAX_LOOTCHANCE)

	registerEnum(SPELL_INSTANT)
	registerEnum(SPELL_RUNE)

	registerEnum(MONSTERS_EVENT_APPEAR)
	registerEnum(MONSTERS_EVENT_DISAPPEAR)
	registerEnum(MONSTERS_EVENT_MOVE)
	registerEnum(MONSTERS_EVENT_SAY)

	registerEnum(DECAYING_FALSE)
	registerEnum(DECAYING_TRUE)
	registerEnum(DECAYING_PENDING)
	
	// Discord webhook enums
	registerEnum(DiscordMessageType::MESSAGE_NORMAL);
	registerEnum(DiscordMessageType::MESSAGE_ERROR);
	registerEnum(DiscordMessageType::MESSAGE_LOG);
	registerEnum(DiscordMessageType::MESSAGE_INFO);

	// Attack Modifiers
	registerGlobalVariable("ATTACK_MODIFIER_NONE",         std::to_underlying(BlackTek::DamageModifier::AttackType::None));
	registerGlobalVariable("ATTACK_MODIFIER_FIRST",        std::to_underlying(BlackTek::DamageModifier::AttackType::First));
	registerGlobalVariable("ATTACK_MODIFIER_LIFESTEAL",    std::to_underlying(BlackTek::DamageModifier::AttackType::Lifesteal));
	registerGlobalVariable("ATTACK_MODIFIER_MANASTEAL",    std::to_underlying(BlackTek::DamageModifier::AttackType::Manasteal));
	registerGlobalVariable("ATTACK_MODIFIER_STAMINASTEAL", std::to_underlying(BlackTek::DamageModifier::AttackType::Staminasteal));
	registerGlobalVariable("ATTACK_MODIFIER_SOULSTEAL",    std::to_underlying(BlackTek::DamageModifier::AttackType::Soulsteal));
	registerGlobalVariable("ATTACK_MODIFIER_CRITICAL",     std::to_underlying(BlackTek::DamageModifier::AttackType::Critical));
	registerGlobalVariable("ATTACK_MODIFIER_PIERCING",     std::to_underlying(BlackTek::DamageModifier::AttackType::Piercing));
	registerGlobalVariable("ATTACK_MODIFIER_CONVERSION",   std::to_underlying(BlackTek::DamageModifier::AttackType::Conversion));
	registerGlobalVariable("ATTACK_MODIFIER_REGENERATION",  std::to_underlying(BlackTek::DamageModifier::AttackType::Regeneration));
	registerGlobalVariable("ATTACK_MODIFIER_ATTUNEMENT",    std::to_underlying(BlackTek::DamageModifier::AttackType::Attunement));
	registerGlobalVariable("ATTACK_MODIFIER_VIGOR",         std::to_underlying(BlackTek::DamageModifier::AttackType::Vigor));
	registerGlobalVariable("ATTACK_MODIFIER_TRANSCENDENCE", std::to_underlying(BlackTek::DamageModifier::AttackType::Transcendence));
	registerGlobalVariable("ATTACK_MODIFIER_LAST",         std::to_underlying(BlackTek::DamageModifier::AttackType::Last));

	// Defense Modifiers
	registerGlobalVariable("DEFENSE_MODIFIER_NONE",      std::to_underlying(BlackTek::DamageModifier::DefenseType::None));
	registerGlobalVariable("DEFENSE_MODIFIER_FIRST",     std::to_underlying(BlackTek::DamageModifier::DefenseType::First));
	registerGlobalVariable("DEFENSE_MODIFIER_ABSORB",    std::to_underlying(BlackTek::DamageModifier::DefenseType::Absorb));
	registerGlobalVariable("DEFENSE_MODIFIER_RESTORE",   std::to_underlying(BlackTek::DamageModifier::DefenseType::Restore));
	registerGlobalVariable("DEFENSE_MODIFIER_REPLENISH", std::to_underlying(BlackTek::DamageModifier::DefenseType::Replenish));
	registerGlobalVariable("DEFENSE_MODIFIER_REVIVE",    std::to_underlying(BlackTek::DamageModifier::DefenseType::Revive));
	registerGlobalVariable("DEFENSE_MODIFIER_REFLECT",   std::to_underlying(BlackTek::DamageModifier::DefenseType::Reflect));
	registerGlobalVariable("DEFENSE_MODIFIER_DEFLECT",   std::to_underlying(BlackTek::DamageModifier::DefenseType::Deflect));
	registerGlobalVariable("DEFENSE_MODIFIER_RICOCHET",  std::to_underlying(BlackTek::DamageModifier::DefenseType::Ricochet));
	registerGlobalVariable("DEFENSE_MODIFIER_RESIST",    std::to_underlying(BlackTek::DamageModifier::DefenseType::Resist));
	registerGlobalVariable("DEFENSE_MODIFIER_REFORM",    std::to_underlying(BlackTek::DamageModifier::DefenseType::Reform));
	registerGlobalVariable("DEFENSE_MODIFIER_WEAKNESS",  std::to_underlying(BlackTek::DamageModifier::DefenseType::Weakness));
	registerGlobalVariable("DEFENSE_MODIFIER_LAST",      std::to_underlying(BlackTek::DamageModifier::DefenseType::Last));

	registerEnumClass(Components::Stats::StatModifierType::None)
	registerEnumClass(Components::Stats::StatModifierType::Add)
	registerEnumClass(Components::Stats::StatModifierType::Subtract)
	registerEnumClass(Components::Stats::StatModifierType::Divide)
	registerEnumClass(Components::Stats::StatModifierType::Multiply)

	// _G
	registerGlobalVariable("INDEX_ANYWHERE", INDEX_ANYWHERE);
	registerGlobalBoolean("VIRTUAL_PARENT", true);

	registerGlobalMethod("isType", LuaScriptInterface::luaIsType);
	registerGlobalMethod("rawgetmetatable", LuaScriptInterface::luaRawGetMetatable);

	// configKeys
	registerTable("configKeys");

	registerEnumIn("configKeys", ConfigManager::ALLOW_CHANGEOUTFIT);
	registerEnumIn("configKeys", ConfigManager::ONE_PLAYER_ON_ACCOUNT);
	registerEnumIn("configKeys", ConfigManager::AIMBOT_HOTKEY_ENABLED);
	registerEnumIn("configKeys", ConfigManager::REMOVE_RUNE_CHARGES);
	registerEnumIn("configKeys", ConfigManager::REMOVE_WEAPON_AMMO);
	registerEnumIn("configKeys", ConfigManager::REMOVE_WEAPON_CHARGES);
	registerEnumIn("configKeys", ConfigManager::REMOVE_POTION_CHARGES);
	registerEnumIn("configKeys", ConfigManager::EXPERIENCE_FROM_PLAYERS);
	registerEnumIn("configKeys", ConfigManager::FREE_PREMIUM);
	registerEnumIn("configKeys", ConfigManager::REPLACE_KICK_ON_LOGIN);
	registerEnumIn("configKeys", ConfigManager::ALLOW_CLONES);
	registerEnumIn("configKeys", ConfigManager::BIND_ONLY_GLOBAL_ADDRESS);
	registerEnumIn("configKeys", ConfigManager::OPTIMIZE_DATABASE);
	registerEnumIn("configKeys", ConfigManager::MARKET_PREMIUM);
	registerEnumIn("configKeys", ConfigManager::EMOTE_SPELLS);
	registerEnumIn("configKeys", ConfigManager::STAMINA_SYSTEM);
	registerEnumIn("configKeys", ConfigManager::WARN_UNSAFE_SCRIPTS);
	registerEnumIn("configKeys", ConfigManager::CONVERT_UNSAFE_SCRIPTS);
	registerEnumIn("configKeys", ConfigManager::CLASSIC_EQUIPMENT_SLOTS);
	registerEnumIn("configKeys", ConfigManager::CLASSIC_ATTACK_SPEED);
	registerEnumIn("configKeys", ConfigManager::SERVER_SAVE_NOTIFY_MESSAGE);
	registerEnumIn("configKeys", ConfigManager::SERVER_SAVE_NOTIFY_DURATION);
	registerEnumIn("configKeys", ConfigManager::SERVER_SAVE_CLEAN_MAP);
	registerEnumIn("configKeys", ConfigManager::SERVER_SAVE_CLOSE);
	registerEnumIn("configKeys", ConfigManager::SERVER_SAVE_SHUTDOWN);
	registerEnumIn("configKeys", ConfigManager::ONLINE_OFFLINE_CHARLIST);
	registerEnumIn("configKeys", ConfigManager::LUA_ITEM_DESC);
	registerEnumIn("configKeys", ConfigManager::CHECK_DUPLICATE_STORAGE_KEYS);

	registerEnumIn("configKeys", ConfigManager::MAP_NAME);
	registerEnumIn("configKeys", ConfigManager::HOUSE_RENT_PERIOD);
	registerEnumIn("configKeys", ConfigManager::SERVER_NAME);
	registerEnumIn("configKeys", ConfigManager::OWNER_NAME);
	registerEnumIn("configKeys", ConfigManager::OWNER_EMAIL);
	registerEnumIn("configKeys", ConfigManager::URL);
	registerEnumIn("configKeys", ConfigManager::LOCATION);
	registerEnumIn("configKeys", ConfigManager::IP);
	registerEnumIn("configKeys", ConfigManager::MOTD);
	registerEnumIn("configKeys", ConfigManager::WORLD_TYPE);
	registerEnumIn("configKeys", ConfigManager::MYSQL_HOST);
	registerEnumIn("configKeys", ConfigManager::MYSQL_USER);
	registerEnumIn("configKeys", ConfigManager::MYSQL_PASS);
	registerEnumIn("configKeys", ConfigManager::MYSQL_DB);
	registerEnumIn("configKeys", ConfigManager::MYSQL_SOCK);
	registerEnumIn("configKeys", ConfigManager::DEFAULT_PRIORITY);
	registerEnumIn("configKeys", ConfigManager::MAP_AUTHOR);
	registerEnumIn("configKeys", ConfigManager::ASSETS_DAT_PATH);
	registerEnumIn("configKeys", ConfigManager::AUGMENT_CRITICAL_ANIMATION);
	registerEnumIn("configKeys", ConfigManager::ACCOUNT_MANAGER_AUTH);
	registerEnumIn("configKeys", ConfigManager::ENABLE_ACCOUNT_MANAGER);
	registerEnumIn("configKeys", ConfigManager::ENABLE_NO_PASS_LOGIN);
	registerEnumIn("configKeys", ConfigManager::ACCOUNT_MANAGER_POS_X);
	registerEnumIn("configKeys", ConfigManager::ACCOUNT_MANAGER_POS_Y);
	registerEnumIn("configKeys", ConfigManager::ACCOUNT_MANAGER_POS_Z);
	registerEnumIn("configKeys", ConfigManager::HEALTH_REGEN_NOTIFICATION);
	registerEnumIn("configKeys", ConfigManager::MANA_REGEN_NOTIFICATION);
    registerEnumIn("configKeys", ConfigManager::AUTO_OPEN_CONTAINERS);


	registerEnumIn("configKeys", ConfigManager::SQL_PORT);
	registerEnumIn("configKeys", ConfigManager::MAX_PLAYERS);
	registerEnumIn("configKeys", ConfigManager::PZ_LOCKED);
	registerEnumIn("configKeys", ConfigManager::DEFAULT_DESPAWNRANGE);
	registerEnumIn("configKeys", ConfigManager::DEFAULT_DESPAWNRADIUS);
	registerEnumIn("configKeys", ConfigManager::DEFAULT_WALKTOSPAWNRADIUS);
	registerEnumIn("configKeys", ConfigManager::REMOVE_ON_DESPAWN);
	registerEnumIn("configKeys", ConfigManager::LAZY_MONSTER_LOOT);
	registerEnumIn("configKeys", ConfigManager::DEFAULT_ALPHA_SYSTEM);
	registerEnumIn("configKeys", ConfigManager::PATHFINDING_MIN_GRANTS_PER_TICK);
	registerEnumIn("configKeys", ConfigManager::PATHFINDING_MAX_GRANTS_PER_TICK);
	registerEnumIn("configKeys", ConfigManager::PATHFINDING_TICK_BUDGET_US);
	registerEnumIn("configKeys", ConfigManager::PATHFINDING_MAX_ATTACKING_BURST);
	registerEnumIn("configKeys", ConfigManager::PATHFINDING_DISTANT_RECALC_TOLERANCE);
	registerEnumIn("configKeys", ConfigManager::RATE_EXPERIENCE);
	registerEnumIn("configKeys", ConfigManager::RATE_SKILL);
	registerEnumIn("configKeys", ConfigManager::RATE_LOOT);
	registerEnumIn("configKeys", ConfigManager::RATE_MAGIC);
	registerEnumIn("configKeys", ConfigManager::RATE_SPAWN);
	registerEnumIn("configKeys", ConfigManager::HOUSE_PRICE);
	registerEnumIn("configKeys", ConfigManager::KILLS_TO_RED);
	registerEnumIn("configKeys", ConfigManager::KILLS_TO_BLACK);
	registerEnumIn("configKeys", ConfigManager::MAX_MESSAGEBUFFER);
	registerEnumIn("configKeys", ConfigManager::ACTIONS_DELAY_INTERVAL);
	registerEnumIn("configKeys", ConfigManager::EX_ACTIONS_DELAY_INTERVAL);
	registerEnumIn("configKeys", ConfigManager::KICK_AFTER_MINUTES);
	registerEnumIn("configKeys", ConfigManager::PROTECTION_LEVEL);
	registerEnumIn("configKeys", ConfigManager::DEATH_LOSE_PERCENT);
	registerEnumIn("configKeys", ConfigManager::STATUSQUERY_TIMEOUT);
	registerEnumIn("configKeys", ConfigManager::FRAG_TIME);
	registerEnumIn("configKeys", ConfigManager::WHITE_SKULL_TIME);
	registerEnumIn("configKeys", ConfigManager::GAME_PORT);
	registerEnumIn("configKeys", ConfigManager::LOGIN_PORT);
	registerEnumIn("configKeys", ConfigManager::STATUS_PORT);
	registerEnumIn("configKeys", ConfigManager::STAIRHOP_DELAY);
	registerEnumIn("configKeys", ConfigManager::MARKET_OFFER_DURATION);
	registerEnumIn("configKeys", ConfigManager::CHECK_EXPIRED_MARKET_OFFERS_EACH_MINUTES);
	registerEnumIn("configKeys", ConfigManager::MAX_MARKET_OFFERS_AT_A_TIME_PER_PLAYER);
	registerEnumIn("configKeys", ConfigManager::EXP_FROM_PLAYERS_LEVEL_RANGE);
	registerEnumIn("configKeys", ConfigManager::MAX_PACKETS_PER_SECOND);
	registerEnumIn("configKeys", ConfigManager::PLAYER_CONSOLE_LOGS);
	registerEnumIn("configKeys", ConfigManager::BED_OFFLINE_TRAINING);	
	registerEnumIn("configKeys", ConfigManager::HOUSE_DOOR_SHOW_PRICE);
	registerEnumIn("configKeys", ConfigManager::AUGMENT_SLOT_PROTECTION);
	registerEnumIn("configKeys", ConfigManager::AUGMENT_STAMINA_RULE);

	registerEnumIn("configKeys", ConfigManager::REWARD_BASE_RATE);
	registerEnumIn("configKeys", ConfigManager::REWARD_RATE_DAMAGE_DONE);
	registerEnumIn("configKeys", ConfigManager::REWARD_RATE_DAMAGE_TAKEN);
	registerEnumIn("configKeys", ConfigManager::REWARD_RATE_HEALING_DONE);

	// os
	registerMethod("os", "mtime", luaSystemTime);

	// table
	registerMethod("table", "create", luaTableCreate);
	registerMethod("table", "pack", luaTablePack);

	// DB Insert
	registerClass("DBInsert", "", luaDBInsertCreate);
	registerMetaMethod("DBInsert", "__gc", luaDBInsertDelete);

	registerMethod("DBInsert", "addRow", luaDBInsertAddRow);
	registerMethod("DBInsert", "execute", luaDBInsertExecute);

	// DB Transaction
	registerClass("DBTransaction", "", luaDBTransactionCreate);
	registerMetaMethod("DBTransaction", "__eq", luaUserdataCompare);
	registerMetaMethod("DBTransaction", "__gc", luaDBTransactionDelete);

	registerMethod("DBTransaction", "begin", luaDBTransactionBegin);
	registerMethod("DBTransaction", "commit", luaDBTransactionCommit);
	registerMethod("DBTransaction", "rollback", luaDBTransactionDelete);

	// Game
	registerTable("Game");

	registerMethod("Game", "getSpectators", luaGameGetSpectators);
	registerMethod("Game", "getPlayers", luaGameGetPlayers);
	registerMethod("Game", "getNpcs", luaGameGetNpcs);
	registerMethod("Game", "getMonsters", luaGameGetMonsters);
	registerMethod("Game", "loadMap", luaGameLoadMap);

	registerMethod("Game", "getExperienceStage", luaGameGetExperienceStage);
	registerMethod("Game", "getExperienceForLevel", luaGameGetExperienceForLevel);
	registerMethod("Game", "getMonsterCount", luaGameGetMonsterCount);
	registerMethod("Game", "getPlayerCount", luaGameGetPlayerCount);
	registerMethod("Game", "getNpcCount", luaGameGetNpcCount);
	registerMethod("Game", "getMonsterTypes", luaGameGetMonsterTypes);
	registerMethod("Game", "getCurrencyItems", luaGameGetCurrencyItems);

	registerMethod("Game", "getTowns", luaGameGetTowns);
	registerMethod("Game", "getHouses", luaGameGetHouses);
	registerMethod("Game", "getOutfits", luaGameGetOutfits);
	registerMethod("Game", "getMounts", luaGameGetMounts);
	registerMethod("Game", "getVocations", luaGameGetVocations);

	registerMethod("Game", "getGameState", luaGameGetGameState);
	registerMethod("Game", "setGameState", luaGameSetGameState);

	registerMethod("Game", "getWorldType", luaGameGetWorldType);
	registerMethod("Game", "setWorldType", luaGameSetWorldType);

	registerMethod("Game", "getItemAttributeByName", luaGameGetItemAttributeByName);
	registerMethod("Game", "getReturnMessage", luaGameGetReturnMessage);

	registerMethod("Game", "createItem", luaGameCreateItem);
	registerMethod("Game", "createContainer", luaGameCreateContainer);
	registerMethod("Game", "createMonster", luaGameCreateMonster);
	registerMethod("Game", "createNpc", luaGameCreateNpc);
	registerMethod("Game", "createTile", luaGameCreateTile);
	registerMethod("Game", "createMonsterType", luaGameCreateMonsterType);

	registerMethod("Game", "startRaid", luaGameStartRaid);

	registerMethod("Game", "getClientVersion", luaGameGetClientVersion);

	registerMethod("Game", "reload", luaGameReload);

	registerMethod("Game", "getAccountStorageValue", luaGameGetAccountStorageValue);
	registerMethod("Game", "setAccountStorageValue", luaGameSetAccountStorageValue);
	registerMethod("Game", "saveAccountStorageValues", luaGameSaveAccountStorageValues);

	registerMethod("Game", "sendDiscordMessage", luaGameSendDiscordWebhook);

	registerTable("CombatMetrics");

	registerMethod("CombatMetrics", "query", luaCombatMetricsQuery);
	registerMethod("CombatMetrics", "query_events", luaCombatMetricsQueryEvents);
	registerMethod("CombatMetrics", "query_modifiers", luaCombatMetricsQueryModifiers);
	registerMethod("CombatMetrics", "query_conditions", luaCombatMetricsQueryConditions);
	registerMethod("CombatMetrics", "query_condition_events", luaCombatMetricsQueryConditionEvents);
	registerMethod("CombatMetrics", "query_formula_usage", luaCombatMetricsQueryFormulaUsage);
	registerMethod("CombatMetrics", "reset", luaCombatMetricsReset);
	registerMethod("CombatMetrics", "export", luaCombatMetricsExport);

	// Variant
	registerClass("Variant", "", luaVariantCreate);

	registerMethod("Variant", "getNumber", luaVariantGetNumber);
	registerMethod("Variant", "getString", luaVariantGetString);
	registerMethod("Variant", "getPosition", luaVariantGetPosition);
	registerMethod("Variant", "getType", luaVariantGetType);

	// Position
	registerClass("Position", "", luaPositionCreate);
	registerMetaMethod("Position", "__add", luaPositionAdd);
	registerMetaMethod("Position", "__sub", luaPositionSub);
	registerMetaMethod("Position", "__eq", luaPositionCompare);

	registerMethod("Position", "getDistance", luaPositionGetDistance);
	registerMethod("Position", "isSightClear", luaPositionIsSightClear);

	registerMethod("Position", "sendMagicEffect", luaPositionSendMagicEffect);
	registerMethod("Position", "sendDistanceEffect", luaPositionSendDistanceEffect);

	// Tile
	registerClass("Tile", "", luaTileCreate);
	registerMetaMethod("Tile", "__eq", luaUserdataCompare);
	registerMetaMethod("Tile", "__gc", destroySharedUserData<Tile>);

	registerMethod("Tile", "remove", luaTileRemove);

	registerMethod("Tile", "getPosition", luaTileGetPosition);
	registerMethod("Tile", "getGround", luaTileGetGround);
	registerMethod("Tile", "getThing", luaTileGetThing);
	registerMethod("Tile", "getThingCount", luaTileGetThingCount);
	registerMethod("Tile", "getTopVisibleThing", luaTileGetTopVisibleThing);

	registerMethod("Tile", "getTopTopItem", luaTileGetTopTopItem);
	registerMethod("Tile", "getTopDownItem", luaTileGetTopDownItem);
	registerMethod("Tile", "getFieldItem", luaTileGetFieldItem);

	registerMethod("Tile", "getItemById", luaTileGetItemById);
	registerMethod("Tile", "getItemByType", luaTileGetItemByType);
	registerMethod("Tile", "getItemByTopOrder", luaTileGetItemByTopOrder);
	registerMethod("Tile", "getItemCountById", luaTileGetItemCountById);

	registerMethod("Tile", "getBottomCreature", luaTileGetBottomCreature);
	registerMethod("Tile", "getTopCreature", luaTileGetTopCreature);
	registerMethod("Tile", "getBottomVisibleCreature", luaTileGetBottomVisibleCreature);
	registerMethod("Tile", "getTopVisibleCreature", luaTileGetTopVisibleCreature);

	registerMethod("Tile", "getItems", luaTileGetItems);
	registerMethod("Tile", "getItemCount", luaTileGetItemCount);
	registerMethod("Tile", "getDownItemCount", luaTileGetDownItemCount);
	registerMethod("Tile", "getTopItemCount", luaTileGetTopItemCount);

	registerMethod("Tile", "getCreatures", luaTileGetCreatures);
	registerMethod("Tile", "getCreatureCount", luaTileGetCreatureCount);

	registerMethod("Tile", "getThingIndex", luaTileGetThingIndex);

	registerMethod("Tile", "hasProperty", luaTileHasProperty);
	registerMethod("Tile", "hasFlag", luaTileHasFlag);
	registerMethod("Tile", "queryAdd", luaTileQueryAdd);

	registerMethod("Tile", "addItem", luaTileAddItem);
	registerMethod("Tile", "addItemEx", luaTileAddItemEx);

	registerMethod("Tile", "getHouse", luaTileGetHouse);

	// NetworkMessage
	registerClass("NetworkMessage", "", luaNetworkMessageCreate);
	registerMetaMethod("NetworkMessage", "__eq", luaUserdataCompare);
	registerMetaMethod("NetworkMessage", "__gc", luaNetworkMessageDelete);
	registerMethod("NetworkMessage", "delete", luaNetworkMessageDelete);

	registerMethod("NetworkMessage", "getByte", luaNetworkMessageGetByte);
	registerMethod("NetworkMessage", "getU16", luaNetworkMessageGetU16);
	registerMethod("NetworkMessage", "getU32", luaNetworkMessageGetU32);
	registerMethod("NetworkMessage", "getU64", luaNetworkMessageGetU64);
	registerMethod("NetworkMessage", "getString", luaNetworkMessageGetString);
	registerMethod("NetworkMessage", "getPosition", luaNetworkMessageGetPosition);

	registerMethod("NetworkMessage", "addByte", luaNetworkMessageAddByte);
	registerMethod("NetworkMessage", "addU16", luaNetworkMessageAddU16);
	registerMethod("NetworkMessage", "addU32", luaNetworkMessageAddU32);
	registerMethod("NetworkMessage", "addU64", luaNetworkMessageAddU64);
	registerMethod("NetworkMessage", "addString", luaNetworkMessageAddString);
	registerMethod("NetworkMessage", "addPosition", luaNetworkMessageAddPosition);
	registerMethod("NetworkMessage", "addDouble", luaNetworkMessageAddDouble);
	registerMethod("NetworkMessage", "addItem", luaNetworkMessageAddItem);
	registerMethod("NetworkMessage", "addItemId", luaNetworkMessageAddItemId);

	registerMethod("NetworkMessage", "reset", luaNetworkMessageReset);
	registerMethod("NetworkMessage", "seek", luaNetworkMessageSeek);
	registerMethod("NetworkMessage", "tell", luaNetworkMessageTell);
	registerMethod("NetworkMessage", "len", luaNetworkMessageLength);
	registerMethod("NetworkMessage", "skipBytes", luaNetworkMessageSkipBytes);
	registerMethod("NetworkMessage", "sendToPlayer", luaNetworkMessageSendToPlayer);

	// ModalWindow
	registerClass("ModalWindow", "", luaModalWindowCreate);
	registerMetaMethod("ModalWindow", "__eq", luaUserdataCompare);
	registerMetaMethod("ModalWindow", "__gc", luaModalWindowDelete);
	registerMethod("ModalWindow", "delete", luaModalWindowDelete);

	registerMethod("ModalWindow", "getId", luaModalWindowGetId);
	registerMethod("ModalWindow", "getTitle", luaModalWindowGetTitle);
	registerMethod("ModalWindow", "getMessage", luaModalWindowGetMessage);

	registerMethod("ModalWindow", "setTitle", luaModalWindowSetTitle);
	registerMethod("ModalWindow", "setMessage", luaModalWindowSetMessage);

	registerMethod("ModalWindow", "getButtonCount", luaModalWindowGetButtonCount);
	registerMethod("ModalWindow", "getChoiceCount", luaModalWindowGetChoiceCount);

	registerMethod("ModalWindow", "addButton", luaModalWindowAddButton);
	registerMethod("ModalWindow", "addChoice", luaModalWindowAddChoice);

	registerMethod("ModalWindow", "getDefaultEnterButton", luaModalWindowGetDefaultEnterButton);
	registerMethod("ModalWindow", "setDefaultEnterButton", luaModalWindowSetDefaultEnterButton);

	registerMethod("ModalWindow", "getDefaultEscapeButton", luaModalWindowGetDefaultEscapeButton);
	registerMethod("ModalWindow", "setDefaultEscapeButton", luaModalWindowSetDefaultEscapeButton);

	registerMethod("ModalWindow", "hasPriority", luaModalWindowHasPriority);
	registerMethod("ModalWindow", "setPriority", luaModalWindowSetPriority);

	registerMethod("ModalWindow", "sendToPlayer", luaModalWindowSendToPlayer);

	// StoreWindow
	registerClass("StoreWindow", "", luaStoreWindowCreate);
	registerMetaMethod("StoreWindow", "__eq", luaUserdataCompare);
	registerMetaMethod("StoreWindow", "__gc", luaStoreWindowDelete);
	registerMethod("StoreWindow", "accountType",  luaStoreWindowAccountType);
	registerMethod("StoreWindow", "coins",        luaStoreWindowCoins);
	registerMethod("StoreWindow", "setCoins",     luaStoreWindowSetCoins);
	registerMethod("StoreWindow", "onOpen",       luaStoreWindowOnOpen);
	registerMethod("StoreWindow", "category",     luaStoreWindowCategory);
	registerMethod("StoreWindow", "register",     luaStoreWindowRegister);

	// StoreCategory (not directly constructable from Lua)
	registerClass("StoreCategory", "", nullptr);
	registerMetaMethod("StoreCategory", "__eq", luaUserdataCompare);
	registerMethod("StoreCategory", "product",     luaStoreCategoryProduct);
	registerMethod("StoreCategory", "onPurchase",  luaStoreCategoryOnPurchase);
	registerMethod("StoreCategory", "canPurchase", luaStoreCategoryCanPurchase);

	// Item
	registerClass("Item", "", luaItemCreate);
	registerMetaMethod("Item", "__eq", luaUserdataCompare);
	registerMetaMethod("Item", "__gc", destroySharedUserData<Item>);

	registerMethod("Item", "isItem", luaItemIsItem);

	registerMethod("Item", "getParent", luaItemGetParent);
	registerMethod("Item", "getTopParent", luaItemGetTopParent);

	registerMethod("Item", "getId", luaItemGetId);

	registerMethod("Item", "clone", luaItemClone);
	registerMethod("Item", "split", luaItemSplit);
	registerMethod("Item", "remove", luaItemRemove);

	registerMethod("Item", "getUniqueId", luaItemGetUniqueId);
	registerMethod("Item", "getActionId", luaItemGetActionId);
	registerMethod("Item", "setActionId", luaItemSetActionId);

	registerMethod("Item", "getCount", luaItemGetCount);
	registerMethod("Item", "getCharges", luaItemGetCharges);
	registerMethod("Item", "getFluidType", luaItemGetFluidType);
	registerMethod("Item", "getWeight", luaItemGetWeight);
	registerMethod("Item", "getWorth", luaItemGetWorth);

	registerMethod("Item", "getSubType", luaItemGetSubType);

	registerMethod("Item", "getName", luaItemGetName);
	registerMethod("Item", "getPluralName", luaItemGetPluralName);
	registerMethod("Item", "getArticle", luaItemGetArticle);

	registerMethod("Item", "getPosition", luaItemGetPosition);
	registerMethod("Item", "getTile", luaItemGetTile);

	registerMethod("Item", "hasAttribute", luaItemHasAttribute);
	registerMethod("Item", "getAttribute", luaItemGetAttribute);
	registerMethod("Item", "setAttribute", luaItemSetAttribute);
	registerMethod("Item", "removeAttribute", luaItemRemoveAttribute);
	registerMethod("Item", "getCustomAttribute", luaItemGetCustomAttribute);
	registerMethod("Item", "setCustomAttribute", luaItemSetCustomAttribute);
	registerMethod("Item", "removeCustomAttribute", luaItemRemoveCustomAttribute);

	registerMethod("Item", "moveTo", luaItemMoveTo);
	registerMethod("Item", "transform", luaItemTransform);
	registerMethod("Item", "decay", luaItemDecay);

	registerMethod("Item", "getDescription", luaItemGetDescription);
	registerMethod("Item", "getSpecialDescription", luaItemGetSpecialDescription);

	registerMethod("Item", "hasProperty", luaItemHasProperty);
	registerMethod("Item", "isLoadedFromMap", luaItemIsLoadedFromMap);

	registerMethod("Item", "setStoreItem", luaItemSetStoreItem);
	registerMethod("Item", "isStoreItem", luaItemIsStoreItem);

	registerMethod("Item", "addAugment", luaItemAddAugment);
	registerMethod("Item", "removeAugment", luaItemRemoveAugment);
	registerMethod("Item", "isAugmented", luaItemIsAugmented);
	registerMethod("Item", "hasAugment", luaItemHasAugment);
	registerMethod("Item", "getAugments", luaItemGetAugments);

	registerMethod("Item", "giveSkill", luaItemGiveCustomSkill);
	registerMethod("Item", "addSkill", luaItemAddCustomSkill);
	registerMethod("Item", "subtractSkill", luaItemSubtractCustomSkill);
	registerMethod("Item", "addBonusSkill", luaItemAddBonusCustomSkill);
	registerMethod("Item", "subtractBonusSkill", luaItemSubtractBonusSkill);
	registerMethod("Item", "clearBonusSkill", luaItemClearBonusSkill);
	registerMethod("Item", "removeSkill", luaItemRemoveCustomSkill);
	registerMethod("Item", "hasSkill", luaItemHasCustomSkill);
	registerMethod("Item", "canSkill", luaItemCanGainSkillLevels);
	registerMethod("Item", "getSkill", luaItemGetCustomSkillLevel);
	registerMethod("Item", "skill", luaItemGetCustomSkillUserData);

	registerMethod("Item", "giveStat", luaItemGiveStat);
	registerMethod("Item", "removeStat", luaItemRemoveStat);
	registerMethod("Item", "increaseStat", luaItemIncreaseStat);
	registerMethod("Item", "decreaseStat", luaItemDecreaseStat);
	registerMethod("Item", "hasStat", luaItemHasStat);
	registerMethod("Item", "getStat", luaItemGetStat);
	registerMethod("Item", "getStats", luaItemGetStats);

	// DamageModifier
	registerClass("DamageModifier", "", luaDamageModifierCreate);
	registerMetaMethod("DamageModifier", "__eq", luaUserdataCompare);
	registerMetaMethod("DamageModifier", "__gc", destroySharedUserData<DamageModifier>);
	registerMethod("DamageModifier", "setType", luaDamageModifierSetType);
	registerMethod("DamageModifier", "setStance", luaDamageModifierSetStance);
	registerMethod("DamageModifier", "setValue", luaDamageModifierSetValue);
	registerMethod("DamageModifier", "setChance", luaDamageModifierSetChance);
	registerMethod("DamageModifier", "setFactor", luaDamageModifierSetRateFactor);
	registerMethod("DamageModifier", "setCombat", luaDamageModifierSetCombatFilter);
	registerMethod("DamageModifier", "setOrigin", luaDamageModifierSetOriginFilter);
	registerMethod("DamageModifier", "setCreatureType", luaDamageModifierSetCreatureTypeFilter);
	registerMethod("DamageModifier", "setRace", luaDamageModifierSetRaceFilter);
	registerMethod("DamageModifier", "setCreatureName", luaDamageModifierSetCreatureName);
	registerMethod("DamageModifier", "getType", luaDamageModifierGetType);
	registerMethod("DamageModifier", "getStance", luaDamageModifierGetStance);
	registerMethod("DamageModifier", "getChance", luaDamageModifierGetChance);
	registerMethod("DamageModifier", "getValue", luaDamageModifierGetValue);
	registerMethod("DamageModifier", "getFactor", luaDamageModifierGetFactor);
	registerMethod("DamageModifier", "getCombat", luaDamageModifierGetCombatType);
	registerMethod("DamageModifier", "getOrigin", luaDamageModifierGetOriginType);
	registerMethod("DamageModifier", "getCreatureType", luaDamageModifierGetCreatureType);
	registerMethod("DamageModifier", "getRace", luaDamageModifierGetRaceType);
	registerMethod("DamageModifier", "getCreatureName", luaDamageModifierGetCreatureName);
	registerMethod("DamageModifier", "getConversion", luaDamageModifierGetConversionType);
	registerMethod("DamageModifier", "isPercent", luaDamageModifierIsPercent);


	// Augment
	registerClass("Augment", "", luaAugmentCreate);
	registerMetaMethod("Augment", "__eq", luaUserdataCompare);
	registerMetaMethod("Augment", "__gc", destroySharedUserData<Augment>);
	registerMethod("Augment", "register", luaAugmentRegister);
	registerMethod("Augment", "setName", luaAugmentSetName);
	registerMethod("Augment", "setDescription", luaAugmentSetDescription);
	registerMethod("Augment", "getName", luaAugmentGetName);
	registerMethod("Augment", "getDescription", luaAugmentGetDescription);
	registerMethod("Augment", "addDamageModifier", luaAugmentAddDamageModifier);
	registerMethod("Augment", "removeDamageModifier", luaAugmentRemoveDamageModifier);
	registerMethod("Augment", "getAttackModifiers", luaAugmentGetAttackModifiers);
	registerMethod("Augment", "getDefenseModifiers", luaAugmentGetDefenseModifiers);

	// Container
	registerClass("Container", "Item", luaContainerCreate);
	registerMetaMethod("Container", "__eq", luaUserdataCompare);
	registerMetaMethod("Container", "__gc", destroySharedUserData<Item>);

	registerMethod("Container", "getSize", luaContainerGetSize);
	registerMethod("Container", "getCapacity", luaContainerGetCapacity);
	registerMethod("Container", "getEmptySlots", luaContainerGetEmptySlots);
	registerMethod("Container", "getContentDescription", luaContainerGetContentDescription);
	registerMethod("Container", "getItems", luaContainerGetItems);
	registerMethod("Container", "getItemHoldingCount", luaContainerGetItemHoldingCount);
	registerMethod("Container", "getItemCountById", luaContainerGetItemCountById);

	registerMethod("Container", "getItem", luaContainerGetItem);
	registerMethod("Container", "hasItem", luaContainerHasItem);
	registerMethod("Container", "addItem", luaContainerAddItem);
	registerMethod("Container", "addItemEx", luaContainerAddItemEx);
	registerMethod("Container", "getCorpseOwner", luaContainerGetCorpseOwner);

	// Teleport
	registerClass("Teleport", "Item", luaTeleportCreate);
	registerMetaMethod("Teleport", "__eq", luaUserdataCompare);
	registerMetaMethod("Teleport", "__gc", destroySharedUserData<Item>);

	registerMethod("Teleport", "getDestination", luaTeleportGetDestination);
	registerMethod("Teleport", "setDestination", luaTeleportSetDestination);

	// Creature
	registerClass("Creature", "", luaCreatureCreate);
	registerMetaMethod("Creature", "__eq", luaUserdataCompare);
	registerMetaMethod("Creature", "__gc", destroySharedUserData<Creature>);

	registerMethod("Creature", "getEvents", luaCreatureGetEvents);
	registerMethod("Creature", "registerEvent", luaCreatureRegisterEvent);
	registerMethod("Creature", "unregisterEvent", luaCreatureUnregisterEvent);

	registerMethod("Creature", "isRemoved", luaCreatureIsRemoved);
	registerMethod("Creature", "isCreature", luaCreatureIsCreature);
	registerMethod("Creature", "isInGhostMode", luaCreatureIsInGhostMode);
	registerMethod("Creature", "isHealthHidden", luaCreatureIsHealthHidden);
	registerMethod("Creature", "isMovementBlocked", luaCreatureIsMovementBlocked);
	registerMethod("Creature", "isImmune", luaCreatureIsImmune);

	registerMethod("Creature", "canSee", luaCreatureCanSee);
	registerMethod("Creature", "canSeeCreature", luaCreatureCanSeeCreature);
	registerMethod("Creature", "canSeeGhostMode", luaCreatureCanSeeGhostMode);
	registerMethod("Creature", "canSeeInvisibility", luaCreatureCanSeeInvisibility);

	registerMethod("Creature", "getParent", luaCreatureGetParent);

	registerMethod("Creature", "getId", luaCreatureGetId);
	registerMethod("Creature", "getName", luaCreatureGetName);

	registerMethod("Creature", "getTarget", luaCreatureGetTarget);
	registerMethod("Creature", "setTarget", luaCreatureSetTarget);

	registerMethod("Creature", "getFollowCreature", luaCreatureGetFollowCreature);
	registerMethod("Creature", "setFollowCreature", luaCreatureSetFollowCreature);

	registerMethod("Creature", "getMaster", luaCreatureGetMaster);
	registerMethod("Creature", "setMaster", luaCreatureSetMaster);

	registerMethod("Creature", "getLight", luaCreatureGetLight);
	registerMethod("Creature", "setLight", luaCreatureSetLight);

	registerMethod("Creature", "getSpeed", luaCreatureGetSpeed);
	registerMethod("Creature", "getBaseSpeed", luaCreatureGetBaseSpeed);
	registerMethod("Creature", "changeSpeed", luaCreatureChangeSpeed);

	registerMethod("Creature", "setDropLoot", luaCreatureSetDropLoot);
	registerMethod("Creature", "setSkillLoss", luaCreatureSetSkillLoss);

	registerMethod("Creature", "getPosition", luaCreatureGetPosition);
	registerMethod("Creature", "getTile", luaCreatureGetTile);
	registerMethod("Creature", "getDirection", luaCreatureGetDirection);
	registerMethod("Creature", "setDirection", luaCreatureSetDirection);

	registerMethod("Creature", "getHealth", luaCreatureGetHealth);
	registerMethod("Creature", "setHealth", luaCreatureSetHealth);
	registerMethod("Creature", "addHealth", luaCreatureAddHealth);
	registerMethod("Creature", "getMaxHealth", luaCreatureGetMaxHealth);
	registerMethod("Creature", "setMaxHealth", luaCreatureSetMaxHealth);
	registerMethod("Creature", "setHiddenHealth", luaCreatureSetHiddenHealth);
	registerMethod("Creature", "setMovementBlocked", luaCreatureSetMovementBlocked);

	registerMethod("Creature", "getSkull", luaCreatureGetSkull);
	registerMethod("Creature", "setSkull", luaCreatureSetSkull);

	registerMethod("Creature", "getOutfit", luaCreatureGetOutfit);
	registerMethod("Creature", "setOutfit", luaCreatureSetOutfit);

	registerMethod("Creature", "getCondition", luaCreatureGetCondition);
	registerMethod("Creature", "addCondition", luaCreatureAddCondition);
	registerMethod("Creature", "removeCondition", luaCreatureRemoveCondition);
	registerMethod("Creature", "hasCondition", luaCreatureHasCondition);

	registerMethod("Creature", "remove", luaCreatureRemove);
	registerMethod("Creature", "teleportTo", luaCreatureTeleportTo);
	registerMethod("Creature", "say", luaCreatureSay);

	registerMethod("Creature", "getDamageMap", luaCreatureGetDamageMap);

	registerMethod("Creature", "getSummons", luaCreatureGetSummons);

	registerMethod("Creature", "getDescription", luaCreatureGetDescription);

	registerMethod("Creature", "getPathTo", luaCreatureGetPathTo);
	registerMethod("Creature", "move", luaCreatureMove);

	registerMethod("Creature", "getZone", luaCreatureGetZone);

	registerMethod("Creature", "giveSkill", luaCreatureGiveCustomSkill);
	registerMethod("Creature", "addSkill", luaCreatureAddCustomSkill);
	registerMethod("Creature", "subtractSkill", luaCreatureSubtractCustomSkill);
	registerMethod("Creature", "addBonusSkill", luaCreatureAddBonusCustomSkill);
	registerMethod("Creature", "subtractBonusSkill", luaCreatureSubtractBonusSkill);
	registerMethod("Creature", "clearBonusSkill", luaCreatureClearBonusSkill);
	registerMethod("Creature", "removeSkill", luaCreatureRemoveCustomSkill);
	registerMethod("Creature", "hasSkill", luaCreatureHasCustomSkill);
	registerMethod("Creature", "canSkill", luaCreatureCanGainSkillLevels);
	registerMethod("Creature", "getSkill", luaCreatureGetCustomSkillLevel);
	registerMethod("Creature", "skill", luaCreatureGetCustomSkillUserData);

	registerMethod("Creature", "giveStat", luaCreatureGiveStat);
	registerMethod("Creature", "removeStat", luaCreatureRemoveStat);
	registerMethod("Creature", "increaseStat", luaCreatureIncreaseStat);
	registerMethod("Creature", "decreaseStat", luaCreatureDecreaseStat);
	registerMethod("Creature", "hasStat", luaCreatureHasStat);
	registerMethod("Creature", "getStat", luaCreatureGetStat);
	registerMethod("Creature", "getStats", luaCreatureGetStats);

	// Stat
	registerClass("Stat", "", luaStatCreate);
	registerMetaMethod("Stat", "__eq", luaUserdataCompare);
	registerMetaMethod("Stat", "__gc", destroySharedUserData<StandardStat>);
	registerMethod("Stat", "id", luaStatId);
	registerMethod("Stat", "max", luaStatMax);
	registerMethod("Stat", "value", luaStatValue);
	registerMethod("Stat", "baseMax", luaStatBaseMax);
	registerMethod("Stat", "increase", luaStatIncrease);
	registerMethod("Stat", "decrease", luaStatDecrease);
	registerMethod("Stat", "increaseMax", luaStatMaxIncrease);
	registerMethod("Stat", "decreaseMax", luaStatMaxDecrease);
	registerMethod("Stat", "addModifier", luaStatAddModifier);
	registerMethod("Stat", "removeModifier", luaStatRemoveModifier);

	registerClass("StatModifier", "", luaStatModifierCreate);
	registerMetaMethod("StatModifier", "__eq", luaUserdataCompare);
	registerMetaMethod("StatModifier", "__gc", destroySharedUserData<StandardStatMod>);
	registerMethod("StatModifier", "type", luaStatModifierType);
	registerMethod("StatModifier", "value", luaStatModifierValue);

	// Player
	registerClass("Player", "Creature", luaPlayerCreate);
	registerMetaMethod("Player", "__eq", luaUserdataCompare);
	registerMetaMethod("Player", "__gc", destroySharedUserData<Player>);

	registerMethod("Player", "isPlayer", luaPlayerIsPlayer);

	registerMethod("Player", "getGuid", luaPlayerGetGuid);
	registerMethod("Player", "getIp", luaPlayerGetIp);
	registerMethod("Player", "getAccountId", luaPlayerGetAccountId);
	registerMethod("Player", "getLastLoginSaved", luaPlayerGetLastLoginSaved);
	registerMethod("Player", "getLastLogout", luaPlayerGetLastLogout);

	registerMethod("Player", "getAccountType", luaPlayerGetAccountType);
	registerMethod("Player", "setAccountType", luaPlayerSetAccountType);

	registerMethod("Player", "getCapacity", luaPlayerGetCapacity);
	registerMethod("Player", "setCapacity", luaPlayerSetCapacity);

	registerMethod("Player", "getFreeCapacity", luaPlayerGetFreeCapacity);
	registerMethod("Player", "getDepotItemCount", luaPlayerGetDepotItemCount);

	registerMethod("Player", "getDepotChest", luaPlayerGetDepotChest);
	registerMethod("Player", "getInbox", luaPlayerGetInbox);
	registerMethod("Player", "getRewardChest", luaPlayerGetRewardChest);

	registerMethod("Player", "getSkullTime", luaPlayerGetSkullTime);
	registerMethod("Player", "setSkullTime", luaPlayerSetSkullTime);
	registerMethod("Player", "getDeathPenalty", luaPlayerGetDeathPenalty);

	registerMethod("Player", "getExperience", luaPlayerGetExperience);
	registerMethod("Player", "addExperience", luaPlayerAddExperience);
	registerMethod("Player", "removeExperience", luaPlayerRemoveExperience);
	registerMethod("Player", "getLevel", luaPlayerGetLevel);

	registerMethod("Player", "getMagicLevel", luaPlayerGetMagicLevel);
	registerMethod("Player", "getBaseMagicLevel", luaPlayerGetBaseMagicLevel);
	registerMethod("Player", "getMana", luaPlayerGetMana);
	registerMethod("Player", "addMana", luaPlayerAddMana);
	registerMethod("Player", "getMaxMana", luaPlayerGetMaxMana);
	registerMethod("Player", "setMaxMana", luaPlayerSetMaxMana);
	registerMethod("Player", "getManaSpent", luaPlayerGetManaSpent);
	registerMethod("Player", "addManaSpent", luaPlayerAddManaSpent);
	registerMethod("Player", "removeManaSpent", luaPlayerRemoveManaSpent);

	registerMethod("Player", "getBaseMaxHealth", luaPlayerGetBaseMaxHealth);
	registerMethod("Player", "getBaseMaxMana", luaPlayerGetBaseMaxMana);

	registerMethod("Player", "getSkillLevel", luaPlayerGetSkillLevel);
	registerMethod("Player", "getEffectiveSkillLevel", luaPlayerGetEffectiveSkillLevel);
	registerMethod("Player", "getSkillPercent", luaPlayerGetSkillPercent);
	registerMethod("Player", "getSkillTries", luaPlayerGetSkillTries);
	registerMethod("Player", "addSkillTries", luaPlayerAddSkillTries);
	registerMethod("Player", "removeSkillTries", luaPlayerRemoveSkillTries);
	registerMethod("Player", "getSpecialSkill", luaPlayerGetSpecialSkill);
	registerMethod("Player", "addSpecialSkill", luaPlayerAddSpecialSkill);

	registerMethod("Player", "addOfflineTrainingTime", luaPlayerAddOfflineTrainingTime);
	registerMethod("Player", "getOfflineTrainingTime", luaPlayerGetOfflineTrainingTime);
	registerMethod("Player", "removeOfflineTrainingTime", luaPlayerRemoveOfflineTrainingTime);

	registerMethod("Player", "addOfflineTrainingTries", luaPlayerAddOfflineTrainingTries);

	registerMethod("Player", "getOfflineTrainingSkill", luaPlayerGetOfflineTrainingSkill);
	registerMethod("Player", "setOfflineTrainingSkill", luaPlayerSetOfflineTrainingSkill);

	registerMethod("Player", "getItemCount", luaPlayerGetItemCount);
	registerMethod("Player", "getItemById", luaPlayerGetItemById);

	registerMethod("Player", "getVocation", luaPlayerGetVocation);
	registerMethod("Player", "setVocation", luaPlayerSetVocation);

	registerMethod("Player", "getSex", luaPlayerGetSex);
	registerMethod("Player", "setSex", luaPlayerSetSex);

	registerMethod("Player", "getTown", luaPlayerGetTown);
	registerMethod("Player", "setTown", luaPlayerSetTown);

	registerMethod("Player", "getGuild", luaPlayerGetGuild);
	registerMethod("Player", "setGuild", luaPlayerSetGuild);

	registerMethod("Player", "getGuildLevel", luaPlayerGetGuildLevel);
	registerMethod("Player", "setGuildLevel", luaPlayerSetGuildLevel);

	registerMethod("Player", "getGuildNick", luaPlayerGetGuildNick);
	registerMethod("Player", "setGuildNick", luaPlayerSetGuildNick);

	registerMethod("Player", "getGroup", luaPlayerGetGroup);
	registerMethod("Player", "setGroup", luaPlayerSetGroup);

	registerMethod("Player", "getStamina", luaPlayerGetStamina);
	registerMethod("Player", "setStamina", luaPlayerSetStamina);

	registerMethod("Player", "getSoul", luaPlayerGetSoul);
	registerMethod("Player", "addSoul", luaPlayerAddSoul);
	registerMethod("Player", "getMaxSoul", luaPlayerGetMaxSoul);

	registerMethod("Player", "getBankBalance", luaPlayerGetBankBalance);
	registerMethod("Player", "setBankBalance", luaPlayerSetBankBalance);

	registerMethod("Player", "getStorageValue", luaPlayerGetStorageValue);
	registerMethod("Player", "setStorageValue", luaPlayerSetStorageValue);

	registerMethod("Player", "addItem", luaPlayerAddItem);
	registerMethod("Player", "addItemEx", luaPlayerAddItemEx);
	registerMethod("Player", "removeItem", luaPlayerRemoveItem);

	registerMethod("Player", "getMoney", luaPlayerGetMoney);
	registerMethod("Player", "addMoney", luaPlayerAddMoney);
	registerMethod("Player", "removeMoney", luaPlayerRemoveMoney);

	registerMethod("Player", "showTextDialog", luaPlayerShowTextDialog);

	registerMethod("Player", "sendTextMessage", luaPlayerSendTextMessage);
	registerMethod("Player", "sendChannelMessage", luaPlayerSendChannelMessage);
	registerMethod("Player", "sendPrivateMessage", luaPlayerSendPrivateMessage);
	registerMethod("Player", "refreshWorldView", luaPlayerRefreshWorldView);
	registerMethod("Player", "channelSay", luaPlayerChannelSay);
	registerMethod("Player", "openChannel", luaPlayerOpenChannel);

	registerMethod("Player", "getSlotItem", luaPlayerGetSlotItem);

	registerMethod("Player", "getParty", luaPlayerGetParty);

	registerMethod("Player", "addOutfit", luaPlayerAddOutfit);
	registerMethod("Player", "addOutfitAddon", luaPlayerAddOutfitAddon);
	registerMethod("Player", "removeOutfit", luaPlayerRemoveOutfit);
	registerMethod("Player", "removeOutfitAddon", luaPlayerRemoveOutfitAddon);
	registerMethod("Player", "hasOutfit", luaPlayerHasOutfit);
	registerMethod("Player", "canWearOutfit", luaPlayerCanWearOutfit);
	registerMethod("Player", "sendOutfitWindow", luaPlayerSendOutfitWindow);
	registerMethod("Player", "forgetModalWindow", luaPlayerForgetModalWindow);

	registerMethod("Player", "addMount", luaPlayerAddMount);
	registerMethod("Player", "removeMount", luaPlayerRemoveMount);
	registerMethod("Player", "hasMount", luaPlayerHasMount);

	registerMethod("Player", "getPremiumEndsAt", luaPlayerGetPremiumEndsAt);
	registerMethod("Player", "setPremiumEndsAt", luaPlayerSetPremiumEndsAt);

	registerMethod("Player", "hasBlessing", luaPlayerHasBlessing);
	registerMethod("Player", "addBlessing", luaPlayerAddBlessing);
	registerMethod("Player", "removeBlessing", luaPlayerRemoveBlessing);

	registerMethod("Player", "canLearnSpell", luaPlayerCanLearnSpell);
	registerMethod("Player", "learnSpell", luaPlayerLearnSpell);
	registerMethod("Player", "forgetSpell", luaPlayerForgetSpell);
	registerMethod("Player", "hasLearnedSpell", luaPlayerHasLearnedSpell);

	registerMethod("Player", "sendTutorial", luaPlayerSendTutorial);
	registerMethod("Player", "addMapMark", luaPlayerAddMapMark);

	registerMethod("Player", "save", luaPlayerSave);
	registerMethod("Player", "popupFYI", luaPlayerPopupFYI);

	registerMethod("Player", "isPzLocked", luaPlayerIsPzLocked);

	registerMethod("Player", "getClient", luaPlayerGetClient);

	registerMethod("Player", "getHouse", luaPlayerGetHouse);
	registerMethod("Player", "sendHouseWindow", luaPlayerSendHouseWindow);
	registerMethod("Player", "setEditHouse", luaPlayerSetEditHouse);

	registerMethod("Player", "setGhostMode", luaPlayerSetGhostMode);

	registerMethod("Player", "getContainerId", luaPlayerGetContainerId);
	registerMethod("Player", "getContainerById", luaPlayerGetContainerById);
	registerMethod("Player", "getContainerIndex", luaPlayerGetContainerIndex);

	registerMethod("Player", "getInstantSpells", luaPlayerGetInstantSpells);
	registerMethod("Player", "canCast", luaPlayerCanCast);

	registerMethod("Player", "hasChaseMode", luaPlayerHasChaseMode);
	registerMethod("Player", "hasSecureMode", luaPlayerHasSecureMode);
	registerMethod("Player", "getFightMode", luaPlayerGetFightMode);

	registerMethod("Player", "getStoreInbox", luaPlayerGetStoreInbox);
	registerMethod("Player", "isNearDepotBox", luaPlayerIsNearDepotBox);

	registerMethod("Player", "getIdleTime", luaPlayerGetIdleTime);
	registerMethod("Player", "resetIdleTime", luaPlayerResetIdleTime);

	registerMethod("Player", "sendCreatureSquare", luaPlayerSendCreatureSquare);
	registerMethod("Player", "getEquipment", luaPlayerGetEquipment);

	registerMethod("Player", "addAugment", luaPlayerAddAugment);
	registerMethod("Player", "removeAugment", luaPlayerRemoveAugment);
	registerMethod("Player", "isAugmented", luaPlayerIsAugmented);
	registerMethod("Player", "hasAugment", luaPlayerHasAugment);
	registerMethod("Player", "getAugments", luaPlayerGetAugments);

	// Monster
	registerClass("Monster", "Creature", luaMonsterCreate);
	registerMetaMethod("Monster", "__eq", luaUserdataCompare);
	registerMetaMethod("Monster", "__gc", destroySharedUserData<Monster>);

	registerMethod("Monster", "getId", luaMonsterGetId);
	registerMethod("Monster", "isMonster", luaMonsterIsMonster);

	registerMethod("Monster", "getType", luaMonsterGetType);

	registerMethod("Monster", "rename", luaMonsterRename);

	registerMethod("Monster", "getSpawnPosition", luaMonsterGetSpawnPosition);
	registerMethod("Monster", "isInSpawnRange", luaMonsterIsInSpawnRange);

	registerMethod("Monster", "isTarget", luaMonsterIsTarget);
	registerMethod("Monster", "isOpponent", luaMonsterIsOpponent);
	registerMethod("Monster", "isFriend", luaMonsterIsFriend);

	registerMethod("Monster", "isIdle", luaMonsterIsIdle);
	registerMethod("Monster", "setIdle", luaMonsterSetIdle);
	registerMethod("Monster", "addTarget", luaMonsterAddTarget);
	registerMethod("Monster", "removeTarget", luaMonsterRemoveTarget);
	registerMethod("Monster", "getTargetList", luaMonsterGetTargetList);
	registerMethod("Monster", "getTargetCount", luaMonsterGetTargetCount);
	registerMethod("Monster", "selectTarget", luaMonsterSelectTarget);
	registerMethod("Monster", "searchTarget", luaMonsterSearchTarget);
	registerMethod("Monster", "getFriendList", luaMonsterGetFriendList);
	registerMethod("Monster", "getFriendCount", luaMonsterGetFriendCount);

	registerMethod("Monster", "isWalkingToSpawn", luaMonsterIsWalkingToSpawn);
	registerMethod("Monster", "walkToSpawn", luaMonsterWalkToSpawn);
	registerMethod("Monster", "getBehaviorFlag", luaMonsterGetBehaviorFlag);
	registerMethod("Monster", "setBehaviorFlag", luaMonsterSetBehaviorFlag);
	registerMethod("Monster", "isAlpha", luaMonsterIsAlpha);
	registerMethod("Monster", "setAlpha", luaMonsterSetAlpha);
	registerMethod("Monster", "getAlpha", luaMonsterGetAlpha);
	registerMethod("Monster", "isPlayingDead", luaMonsterIsPlayingDead);

	// Npc
	registerClass("Npc", "Creature", luaNpcCreate);
	registerMetaMethod("Npc", "__eq", luaUserdataCompare);
	registerMetaMethod("Npc", "__gc", destroySharedUserData<Npc>);

	registerMethod("Npc", "isNpc", luaNpcIsNpc);

	registerMethod("Npc", "setMasterPos", luaNpcSetMasterPos);

	registerMethod("Npc", "getSpeechBubble", luaNpcGetSpeechBubble);
	registerMethod("Npc", "setSpeechBubble", luaNpcSetSpeechBubble);

	registerMethod("Npc", "getSpectators", luaNpcGetSpectators);

	// Guild
	registerClass("Guild", "", luaGuildCreate);
	registerMetaMethod("Guild", "__eq", luaUserdataCompare);
	registerMetaMethod("Guild", "__gc", destroySharedUserData<Guild>);

	registerMethod("Guild", "getId", luaGuildGetId);
	registerMethod("Guild", "getName", luaGuildGetName);
	registerMethod("Guild", "getMembersOnline", luaGuildGetMembersOnline);

	registerMethod("Guild", "addRank", luaGuildAddRank);
	registerMethod("Guild", "getRankById", luaGuildGetRankById);
	registerMethod("Guild", "getRankByLevel", luaGuildGetRankByLevel);

	registerMethod("Guild", "getMotd", luaGuildGetMotd);
	registerMethod("Guild", "setMotd", luaGuildSetMotd);

	// Group
	registerClass("Group", "", luaGroupCreate);
	registerMetaMethod("Group", "__eq", luaUserdataCompare);

	registerMethod("Group", "getId", luaGroupGetId);
	registerMethod("Group", "getName", luaGroupGetName);
	registerMethod("Group", "getFlags", luaGroupGetFlags);
	registerMethod("Group", "getAccess", luaGroupGetAccess);
	registerMethod("Group", "getMaxDepotItems", luaGroupGetMaxDepotItems);
	registerMethod("Group", "getMaxVipEntries", luaGroupGetMaxVipEntries);
	registerMethod("Group", "hasFlag", luaGroupHasFlag);

	// Vocation
	registerClass("Vocation", "", luaVocationCreate);
	registerMetaMethod("Vocation", "__eq", luaUserdataCompare);

	registerMethod("Vocation", "getId", luaVocationGetId);
	registerMethod("Vocation", "getClientId", luaVocationGetClientId);
	registerMethod("Vocation", "getName", luaVocationGetName);
	registerMethod("Vocation", "getDescription", luaVocationGetDescription);

	registerMethod("Vocation", "getRequiredSkillTries", luaVocationGetRequiredSkillTries);
	registerMethod("Vocation", "getRequiredManaSpent", luaVocationGetRequiredManaSpent);

	registerMethod("Vocation", "getCapacityGain", luaVocationGetCapacityGain);

	registerMethod("Vocation", "getHealthGain", luaVocationGetHealthGain);
	registerMethod("Vocation", "getHealthGainTicks", luaVocationGetHealthGainTicks);
	registerMethod("Vocation", "getHealthGainAmount", luaVocationGetHealthGainAmount);

	registerMethod("Vocation", "getManaGain", luaVocationGetManaGain);
	registerMethod("Vocation", "getManaGainTicks", luaVocationGetManaGainTicks);
	registerMethod("Vocation", "getManaGainAmount", luaVocationGetManaGainAmount);

	registerMethod("Vocation", "getMaxSoul", luaVocationGetMaxSoul);
	registerMethod("Vocation", "getSoulGainTicks", luaVocationGetSoulGainTicks);

	registerMethod("Vocation", "getAttackSpeed", luaVocationGetAttackSpeed);
	registerMethod("Vocation", "getBaseSpeed", luaVocationGetBaseSpeed);

	registerMethod("Vocation", "getDemotion", luaVocationGetDemotion);
	registerMethod("Vocation", "getPromotion", luaVocationGetPromotion);

	registerMethod("Vocation", "allowsPvp", luaVocationAllowsPvp);

	// Town
	registerClass("Town", "", luaTownCreate);
	registerMetaMethod("Town", "__eq", luaUserdataCompare);

	registerMethod("Town", "getId", luaTownGetId);
	registerMethod("Town", "getName", luaTownGetName);
	registerMethod("Town", "getTemplePosition", luaTownGetTemplePosition);

	// House
	registerClass("House", "", luaHouseCreate);
	registerMetaMethod("House", "__eq", luaUserdataCompare);

	registerMethod("House", "getId", luaHouseGetId);
	registerMethod("House", "getName", luaHouseGetName);
	registerMethod("House", "getTown", luaHouseGetTown);
	registerMethod("House", "getExitPosition", luaHouseGetExitPosition);
	registerMethod("House", "getRent", luaHouseGetRent);
	registerMethod("House", "setRent", luaHouseSetRent);

	registerMethod("House", "getPaidUntil", luaHouseGetPaidUntil);
	registerMethod("House", "setPaidUntil", luaHouseSetPaidUntil);

	registerMethod("House", "getPayRentWarnings", luaHouseGetPayRentWarnings);
	registerMethod("House", "setPayRentWarnings", luaHouseSetPayRentWarnings);

	registerMethod("House", "getOwnerGuid", luaHouseGetOwnerGuid);
	registerMethod("House", "setOwnerGuid", luaHouseSetOwnerGuid);
	registerMethod("House", "startTrade", luaHouseStartTrade);

	registerMethod("House", "getBeds", luaHouseGetBeds);
	registerMethod("House", "getBedCount", luaHouseGetBedCount);

	registerMethod("House", "getDoors", luaHouseGetDoors);
	registerMethod("House", "getDoorCount", luaHouseGetDoorCount);
	registerMethod("House", "getDoorIdByPosition", luaHouseGetDoorIdByPosition);

	registerMethod("House", "getTiles", luaHouseGetTiles);
	registerMethod("House", "getItems", luaHouseGetItems);
	registerMethod("House", "getTileCount", luaHouseGetTileCount);

	registerMethod("House", "canEditAccessList", luaHouseCanEditAccessList);
	registerMethod("House", "getAccessList", luaHouseGetAccessList);
	registerMethod("House", "setAccessList", luaHouseSetAccessList);

	registerMethod("House", "kickPlayer", luaHouseKickPlayer);

	registerMethod("House", "save", luaHouseSave);

	registerClass("Zone", "", luaZoneCreate);
	registerMetaMethod("Zone", "__eq", luaZoneEq);
	registerMetaMethod("Zone", "__gc", luaZoneDelete);

	registerMethod("Zone", "getId", luaZoneGetId);
	registerMethod("Zone", "getName", luaZoneGetName);
	registerMethod("Zone", "getStartPosition", luaZoneStartPosition);
	registerMethod("Zone", "startPosition", luaZoneStartPosition);
	registerMethod("Zone", "getPositions", luaZoneGetPositions);
	registerMethod("Zone", "addPosition", luaZoneAddPosition);
	registerMethod("Zone", "setPositions", luaZoneSetPositions);
	registerMethod("Zone", "getRange", luaZoneGetRange);
	registerMethod("Zone", "setRange", luaZoneSetRange);

	registerMethod("Zone", "hasFlag", luaZoneHasFlag);
	registerMethod("Zone", "setFlag", luaZoneSetFlag);
	registerMethod("Zone", "clearFlag", luaZoneClearFlag);
	registerMethod("Zone", "getFlags", luaZoneGetFlags);
	registerMethod("Zone", "setFlags", luaZoneSetFlags);

	{
		lua_getglobal(luaState, "Zone");
		lua_newtable(luaState);

		using ZF = Zones::ZoneFlag;
		const auto setZFField = [this](const char* name, ZF val)
		{
			lua_pushinteger(luaState, static_cast<lua_Integer>(static_cast<uint32_t>(val)));
			lua_setfield(luaState, -2, name);
		};
		setZFField("None",            ZF::None);
		setZFField("Protection",      ZF::Protection);
		setZFField("NoPvp",           ZF::NoPvp);
		setZFField("Pvp",             ZF::Pvp);
		setZFField("NoLogout",        ZF::NoLogout);
		setZFField("NoExperience",    ZF::NoExperience);
		setZFField("NoTrading",       ZF::NoTrading);
		setZFField("NoTransaction",   ZF::NoTransaction);
		setZFField("NoParty",         ZF::NoParty);
		setZFField("NoDrop",          ZF::NoDrop);
		setZFField("NoDeath",         ZF::NoDeath);
		setZFField("NoDeathPenalty",  ZF::NoDeathPenalty);
		setZFField("NoEquipmentLoss", ZF::NoEquipmentLoss);
		setZFField("NoSummons",       ZF::NoSummons);
		setZFField("Ghost",           ZF::Ghost);
		setZFField("NoPathfinding",   ZF::NoPathfinding);
		setZFField("NoWalk",          ZF::NoWalk);
		setZFField("NoMonsters",      ZF::NoMonsters);
		setZFField("NoNpcs",          ZF::NoNpcs);

		lua_setfield(luaState, -2, "Flag");
		lua_pop(luaState, 1);
	}

	registerMethod("Zone", "setSpawnType", luaZoneSpawnType);
	registerMethod("Zone", "getSpawnType", luaZoneSpawnType);
	registerMethod("Zone", "setPolicy", luaZonePolicy);
	registerMethod("Zone", "getPolicy", luaZonePolicy);
	registerMethod("Zone", "addMonster", luaZoneAddMonster);
	registerMethod("Zone", "addNpc", luaZoneAddNpc);
	registerMethod("Zone", "setBossMaster", luaZoneSetBossMaster);
	registerMethod("Zone", "addMinion", luaZoneAddMinion);
	registerMethod("Zone", "minionBehavior", luaZoneMinionBehavior);
	registerMethod("Zone", "trigger", luaZoneTrigger);
	registerMethod("Zone", "getCreatureList", luaZoneGetCreatureList);
	registerMethod("Zone", "getActiveCreatures", luaZoneGetActiveCreatures);

	registerMethod("Zone", "passive", luaZonePassive);
	registerMethod("Zone", "forced", luaZoneForced);
	registerMethod("Zone", "positional", luaZonePositional);
	registerMethod("Zone", "instant", luaZoneInstant);
	registerMethod("Zone", "rebootable", luaZoneRebootable);
	registerMethod("Zone", "resumable", luaZoneResumable);
	registerMethod("Zone", "degradable", luaZoneDegradable);
	registerMethod("Zone", "timed", luaZoneTimed);

	registerMethod("Zone", "cooldown", luaZoneCooldown);
	registerMethod("Zone", "spawnMultiplier", luaZoneSpawnMultiplier);
	registerMethod("Zone", "expMultiplier", luaZoneExpMultiplier);
	registerMethod("Zone", "lootMultiplier", luaZoneLootMultiplier);
	registerMethod("Zone", "skillMultiplier", luaZoneSkillMultiplier);
	registerMethod("Zone", "weekdays", luaZoneWeekdays);

	registerMethod("Zone", "register", luaZoneRegister);
	registerMethod("Zone", "isActive", luaZoneIsActive);
	registerMethod("Zone", "isPaused", luaZoneIsPaused);
	registerMethod("Zone", "activate", luaZoneActivate);
	registerMethod("Zone", "deactivate", luaZoneDeactivate);
	registerMethod("Zone", "pause", luaZonePause);
	registerMethod("Zone", "unpause", luaZoneUnpause);
	registerMethod("Zone", "remove", luaZoneRemove);

	registerTable("Zones");

	registerMethod("Zones", "create", luaZonesCreate);
	registerMethod("Zones", "get", luaZonesGet);
	registerMethod("Zones", "getByName", luaZonesGetByName);
	registerMethod("Zones", "remove", luaZonesRemove);
	registerMethod("Zones", "removeByName", luaZonesRemoveByName);
	registerMethod("Zones", "getAll", luaZonesGetAll);
	registerMethod("Zones", "getCount", luaZonesGetCount);
	registerMethod("Zones", "getByPosition", luaZonesGetByPosition);
	registerMethod("Zones", "hasWorldFlag", luaZonesHasWorldFlag);
	registerMethod("Zones", "getWorldFlags", luaZonesGetWorldFlags);
	registerMethod("Zones", "getZoneType", luaZonesGetZoneType);

	// ItemType
	registerClass("ItemType", "", luaItemTypeCreate);
	registerMetaMethod("ItemType", "__eq", luaUserdataCompare);

	registerMethod("ItemType", "isCorpse", luaItemTypeIsCorpse);
	registerMethod("ItemType", "isDoor", luaItemTypeIsDoor);
	registerMethod("ItemType", "isContainer", luaItemTypeIsContainer);
	registerMethod("ItemType", "isFluidContainer", luaItemTypeIsFluidContainer);
	registerMethod("ItemType", "isMovable", luaItemTypeIsMovable);
	registerMethod("ItemType", "isRune", luaItemTypeIsRune);
	registerMethod("ItemType", "isStackable", luaItemTypeIsStackable);
	registerMethod("ItemType", "isReadable", luaItemTypeIsReadable);
	registerMethod("ItemType", "isWritable", luaItemTypeIsWritable);
	registerMethod("ItemType", "isBlocking", luaItemTypeIsBlocking);
	registerMethod("ItemType", "isGroundTile", luaItemTypeIsGroundTile);
	registerMethod("ItemType", "isMagicField", luaItemTypeIsMagicField);
	registerMethod("ItemType", "isUseable", luaItemTypeIsUseable);
	registerMethod("ItemType", "isPickupable", luaItemTypeIsPickupable);
	registerMethod("ItemType", "isRotatable", luaItemTypeIsRotatable);

	registerMethod("ItemType", "getType", luaItemTypeGetType);
	registerMethod("ItemType", "getGroup", luaItemTypeGetGroup);
	registerMethod("ItemType", "getId", luaItemTypeGetId);
	registerMethod("ItemType", "getClientId", luaItemTypeGetClientId);
	registerMethod("ItemType", "getName", luaItemTypeGetName);
	registerMethod("ItemType", "getPluralName", luaItemTypeGetPluralName);
	registerMethod("ItemType", "getRotateTo", luaItemTypeGetRotateTo);
	registerMethod("ItemType", "getArticle", luaItemTypeGetArticle);
	registerMethod("ItemType", "getDescription", luaItemTypeGetDescription);
	registerMethod("ItemType", "getSlotPosition", luaItemTypeGetSlotPosition);

	registerMethod("ItemType", "getCharges", luaItemTypeGetCharges);
	registerMethod("ItemType", "getFluidSource", luaItemTypeGetFluidSource);
	registerMethod("ItemType", "getCapacity", luaItemTypeGetCapacity);
	registerMethod("ItemType", "getWeight", luaItemTypeGetWeight);
	registerMethod("ItemType", "getWorth", luaItemTypeGetWorth);

	registerMethod("ItemType", "getHitChance", luaItemTypeGetHitChance);
	registerMethod("ItemType", "getShootRange", luaItemTypeGetShootRange);

	registerMethod("ItemType", "getAttack", luaItemTypeGetAttack);
	registerMethod("ItemType", "getAttackSpeed", luaItemTypeGetAttackSpeed);
	registerMethod("ItemType", "getClassification", luaItemTypeGetClassification);
	registerMethod("ItemType", "getTier", luaItemTypeGetTier);
	registerMethod("ItemType", "getDefense", luaItemTypeGetDefense);
	registerMethod("ItemType", "getExtraDefense", luaItemTypeGetExtraDefense);
	registerMethod("ItemType", "getArmor", luaItemTypeGetArmor);
	registerMethod("ItemType", "getWeaponType", luaItemTypeGetWeaponType);

	registerMethod("ItemType", "getElementType", luaItemTypeGetElementType);
	registerMethod("ItemType", "getElementDamage", luaItemTypeGetElementDamage);

	registerMethod("ItemType", "getTransformEquipId", luaItemTypeGetTransformEquipId);
	registerMethod("ItemType", "getTransformDeEquipId", luaItemTypeGetTransformDeEquipId);
	registerMethod("ItemType", "getDestroyId", luaItemTypeGetDestroyId);
	registerMethod("ItemType", "getDecayId", luaItemTypeGetDecayId);
	registerMethod("ItemType", "getRequiredLevel", luaItemTypeGetRequiredLevel);
	registerMethod("ItemType", "getAmmoType", luaItemTypeGetAmmoType);
	registerMethod("ItemType", "getShootType", luaItemTypeGetShootType);
	registerMethod("ItemType", "getCorpseType", luaItemTypeGetCorpseType);

	registerMethod("ItemType", "getAbilities", luaItemTypeGetAbilities);

	registerMethod("ItemType", "hasShowAttributes", luaItemTypeHasShowAttributes);
	registerMethod("ItemType", "hasShowCount", luaItemTypeHasShowCount);
	registerMethod("ItemType", "hasShowCharges", luaItemTypeHasShowCharges);
	registerMethod("ItemType", "hasShowDuration", luaItemTypeHasShowDuration);
	registerMethod("ItemType", "hasAllowDistRead", luaItemTypeHasAllowDistRead);
	registerMethod("ItemType", "getWieldInfo", luaItemTypeGetWieldInfo);
	registerMethod("ItemType", "getDuration", luaItemTypeGetDuration);
	registerMethod("ItemType", "getLevelDoor", luaItemTypeGetLevelDoor);
	registerMethod("ItemType", "getVocationString", luaItemTypeGetVocationString);
	registerMethod("ItemType", "getMinReqLevel", luaItemTypeGetMinReqLevel);
	registerMethod("ItemType", "getMinReqMagicLevel", luaItemTypeGetMinReqMagicLevel);

	registerMethod("ItemType", "hasSubType", luaItemTypeHasSubType);

	registerMethod("ItemType", "isStoreItem", luaItemTypeIsStoreItem);

	// Combat
	registerClass("Combat", "", luaCombatCreate);
	registerMetaMethod("Combat", "__eq", luaUserdataCompare);
	registerMetaMethod("Combat", "__gc", luaCombatDelete);
	registerMethod("Combat", "delete", luaCombatDelete);

	// Config flag methods — setter/getter pairs via upvalue closures
	{
		using Config = BlackTek::Combat::Config;
		registerMethodClosure("Combat", "setTrueDamage",      luaCombatSetConfigFlag, static_cast<int>(Config::TrueDamage));
		registerMethodClosure("Combat", "isTrueDamage",       luaCombatGetConfigFlag, static_cast<int>(Config::TrueDamage));
		registerMethodClosure("Combat", "setBlockedByArmor",  luaCombatSetConfigFlag, static_cast<int>(Config::BlockedByArmor));
		registerMethodClosure("Combat", "isBlockedByArmor",   luaCombatGetConfigFlag, static_cast<int>(Config::BlockedByArmor));
		registerMethodClosure("Combat", "setBlockedByShield", luaCombatSetConfigFlag, static_cast<int>(Config::BlockedByDefense));
		registerMethodClosure("Combat", "isBlockedByShield",  luaCombatGetConfigFlag, static_cast<int>(Config::BlockedByDefense));
		registerMethodClosure("Combat", "setTopTargetOnly",   luaCombatSetConfigFlag, static_cast<int>(Config::TopTargetOnly));
		registerMethodClosure("Combat", "isTopTargetOnly",    luaCombatGetConfigFlag, static_cast<int>(Config::TopTargetOnly));
		registerMethodClosure("Combat", "setSelfOnly",        luaCombatSetConfigFlag, static_cast<int>(Config::SelfOnly));
		registerMethodClosure("Combat", "isSelfOnly",         luaCombatGetConfigFlag, static_cast<int>(Config::SelfOnly));
		registerMethodClosure("Combat", "setFriendlyParty",   luaCombatSetConfigFlag, static_cast<int>(Config::FriendlyParty));
		registerMethodClosure("Combat", "isFriendlyParty",    luaCombatGetConfigFlag, static_cast<int>(Config::FriendlyParty));
		registerMethodClosure("Combat", "setEnemyParty",      luaCombatSetConfigFlag, static_cast<int>(Config::EnemyParty));
		registerMethodClosure("Combat", "isEnemyParty",       luaCombatGetConfigFlag, static_cast<int>(Config::EnemyParty));
		registerMethodClosure("Combat", "setFraggedOnly",     luaCombatSetConfigFlag, static_cast<int>(Config::FraggedOnly));
		registerMethodClosure("Combat", "isFraggedOnly",      luaCombatGetConfigFlag, static_cast<int>(Config::FraggedOnly));
		registerMethodClosure("Combat", "setMultiLevel",      luaCombatSetConfigFlag, static_cast<int>(Config::MultiLevel));
		registerMethodClosure("Combat", "isMultiLevel",       luaCombatGetConfigFlag, static_cast<int>(Config::MultiLevel));
		registerMethodClosure("Combat", "setIgnoreGround",    luaCombatSetConfigFlag, static_cast<int>(Config::IgnoreGround));
		registerMethodClosure("Combat", "isIgnoreGround",     luaCombatGetConfigFlag, static_cast<int>(Config::IgnoreGround));
		registerMethodClosure("Combat", "setAggressive",      luaCombatSetConfigFlag, static_cast<int>(Config::Aggressive));
		registerMethodClosure("Combat", "isAggressive",       luaCombatGetConfigFlag, static_cast<int>(Config::Aggressive));
		registerMethodClosure("Combat", "setIsUtility",       luaCombatSetConfigFlag, static_cast<int>(Config::IsUtility));
		registerMethodClosure("Combat", "isUtility",          luaCombatGetConfigFlag, static_cast<int>(Config::IsUtility));
		registerMethodClosure("Combat", "setIgnoreBarriers",  luaCombatSetConfigFlag, static_cast<int>(Config::IgnoreBarriers));
		registerMethodClosure("Combat", "isIgnoreBarriers",   luaCombatGetConfigFlag, static_cast<int>(Config::IgnoreBarriers));
		registerMethodClosure("Combat", "setUseCharges",      luaCombatSetConfigFlag, static_cast<int>(Config::UseCharges));
		registerMethodClosure("Combat", "usesCharges",        luaCombatGetConfigFlag, static_cast<int>(Config::UseCharges));
	}

	// Property methods — damage type, visual effects, item creation
	registerMethod("Combat", "setDamageType",     luaCombatSetDamageType);
	registerMethod("Combat", "getDamageType",     luaCombatGetDamageType);
	registerMethod("Combat", "setImpactEffect",   luaCombatSetImpactEffect);
	registerMethod("Combat", "getImpactEffect",   luaCombatGetImpactEffect);
	registerMethod("Combat", "setDistanceEffect", luaCombatSetDistanceEffect);
	registerMethod("Combat", "getDistanceEffect", luaCombatGetDistanceEffect);
	registerMethod("Combat", "setCreatedItem",    luaCombatSetCreatedItem);
	registerMethod("Combat", "getCreatedItem",    luaCombatGetCreatedItem);

	registerMethod("Combat", "setMinMaxFormula", luaCombatSetFormula);

	registerMethod("Combat", "setArea", luaCombatSetArea);
	registerMethod("Combat", "addCondition", luaCombatAddCondition);
	registerMethod("Combat", "clearConditions", luaCombatClearConditions);
	registerMethod("Combat", "setOrigin", luaCombatSetOrigin);

	registerMethod("Combat", "execute", luaCombatExecute);

	registerMethod("Combat", "setSituationFormulas",  luaCombatSetSituationFormulas);
	registerMethod("Combat", "setDamage",             luaCombatSetDamage);
	registerMethod("Combat", "registerFormula",       luaCombatRegisterFormula);
	registerMethod("Combat", "getAreaPositions",      luaCombatGetAreaPositions);

	{
		lua_getglobal(luaState, "Combat");
		lua_newtable(luaState);
		lua_pushinteger(luaState, 0); lua_setfield(luaState, -2, "PvP");
		lua_pushinteger(luaState, 1); lua_setfield(luaState, -2, "PvM");
		lua_pushinteger(luaState, 2); lua_setfield(luaState, -2, "MvP");
		lua_pushinteger(luaState, 3); lua_setfield(luaState, -2, "MvM");
		lua_setfield(luaState, -2, "Situation");
		lua_pop(luaState, 1);
	}

	{
		lua_getglobal(luaState, "Combat");
		lua_newtable(luaState);
		using FS = BlackTek::FormulaStage;
		auto setFSField = [this](const char* name, FS val) {
			lua_pushinteger(luaState, std::to_underlying(val));
			lua_setfield(luaState, -2, name);
		};
		setFSField("Output",     FS::Output);
		setFSField("Defense",    FS::Defense);
		setFSField("Armor",      FS::Armor);
		setFSField("Resolution", FS::Resolution);
		lua_setfield(luaState, -2, "FormulaStage");
		lua_pop(luaState, 1);
	}

	{
		lua_getglobal(luaState, "Combat");

		lua_newtable(luaState);
		lua_pushinteger(luaState, std::to_underlying(BlackTek::Combat::BindSource::Caster)); lua_setfield(luaState, -2, "Caster");
		lua_pushinteger(luaState, std::to_underlying(BlackTek::Combat::BindSource::Target)); lua_setfield(luaState, -2, "Target");
		lua_setfield(luaState, -2, "BindSource");

		lua_newtable(luaState);
		using BK = BlackTek::Combat::BindKey;
		auto setBKField = [this](const char* name, BK val) {
			lua_pushinteger(luaState, std::to_underlying(val));
			lua_setfield(luaState, -2, name);
		};
		setBKField("Level",        BK::Level);
		setBKField("MagicLevel",   BK::MagicLevel);
		setBKField("SkillLevel",   BK::SkillLevel);
		setBKField("Attack",       BK::Attack);
		setBKField("Defense",      BK::Defense);
		setBKField("WeaponAttack", BK::WeaponAttack);
		setBKField("WeaponDefense",BK::WeaponDefense);
		setBKField("WeaponSkill",  BK::WeaponSkill);
		setBKField("Health",       BK::Health);
		setBKField("MaxHealth",    BK::MaxHealth);
		setBKField("Mana",         BK::Mana);
		setBKField("MaxMana",      BK::MaxMana);
		setBKField("Soul",         BK::Soul);
		setBKField("MaxSoul",      BK::MaxSoul);
		setBKField("Stamina",      BK::Stamina);
		lua_setfield(luaState, -2, "BindKey");

		lua_pop(luaState, 1);
	}

	luaL_newmetatable(luaState, "FormulaNode");
	lua_newtable(luaState);
	lua_pushcfunction(luaState, luaFormulaNodeBind);      lua_setfield(luaState, -2, "bind");
	lua_pushcfunction(luaState, luaFormulaNodeBindSkill); lua_setfield(luaState, -2, "bindSkill");
	lua_pushcfunction(luaState, luaFormulaNodeOutput);    lua_setfield(luaState, -2, "output");
	lua_pushcfunction(luaState, luaFormulaNodeResistance);lua_setfield(luaState, -2, "resistance");
	lua_pushcfunction(luaState, luaFormulaNodeConst);     lua_setfield(luaState, -2, "const");
	lua_pushcfunction(luaState, luaFormulaNodeRandom);    lua_setfield(luaState, -2, "random");
	lua_pushcfunction(luaState, luaFormulaNodeMin);       lua_setfield(luaState, -2, "min");
	lua_pushcfunction(luaState, luaFormulaNodeMax);       lua_setfield(luaState, -2, "max");
	lua_pushcfunction(luaState, luaFormulaNodeFloor);     lua_setfield(luaState, -2, "floor");
	lua_pushcfunction(luaState, luaFormulaNodeCeil);      lua_setfield(luaState, -2, "ceil");
	lua_setfield(luaState, -2, "__index");
	lua_pushcfunction(luaState, luaFormulaNodeAdd); lua_setfield(luaState, -2, "__add");
	lua_pushcfunction(luaState, luaFormulaNodeSub); lua_setfield(luaState, -2, "__sub");
	lua_pushcfunction(luaState, luaFormulaNodeMul); lua_setfield(luaState, -2, "__mul");
	lua_pushcfunction(luaState, luaFormulaNodeDiv); lua_setfield(luaState, -2, "__div");
	lua_pushcfunction(luaState, luaFormulaNodeUnm); lua_setfield(luaState, -2, "__unm");
	lua_pushcfunction(luaState, luaFormulaNodePow); lua_setfield(luaState, -2, "__pow");
	lua_pushcfunction(luaState, luaFormulaNodeGC);  lua_setfield(luaState, -2, "__gc");
	lua_pop(luaState, 1);

	lua_newtable(luaState);
	lua_pushcfunction(luaState, luaFormulaNodeBind);      lua_setfield(luaState, -2, "bind");
	lua_pushcfunction(luaState, luaFormulaNodeBindSkill); lua_setfield(luaState, -2, "bindSkill");
	lua_pushcfunction(luaState, luaFormulaNodeOutput);    lua_setfield(luaState, -2, "output");
	lua_pushcfunction(luaState, luaFormulaNodeResistance);lua_setfield(luaState, -2, "resistance");
	lua_pushcfunction(luaState, luaFormulaNodeConst);     lua_setfield(luaState, -2, "const");
	lua_pushcfunction(luaState, luaFormulaNodeRandom);    lua_setfield(luaState, -2, "random");
	lua_pushcfunction(luaState, luaFormulaNodeMin);       lua_setfield(luaState, -2, "min");
	lua_pushcfunction(luaState, luaFormulaNodeMax);       lua_setfield(luaState, -2, "max");
	lua_pushcfunction(luaState, luaFormulaNodeFloor);     lua_setfield(luaState, -2, "floor");
	lua_pushcfunction(luaState, luaFormulaNodeCeil);      lua_setfield(luaState, -2, "ceil");
	lua_setglobal(luaState, "FormulaNode");

	{
		lua_getglobal(luaState, "Combat");
		lua_newtable(luaState);

		using Origin = BlackTek::Combat::Origin;
		const auto setOriginField = [this](const char* name, Origin val)
		{
			lua_pushinteger(luaState, std::to_underlying(val));
			lua_setfield(luaState, -2, name);
		};
		setOriginField("None",         Origin::None);
		setOriginField("Condition",    Origin::Condition);
		setOriginField("Spell",        Origin::Spell);
		setOriginField("Melee",        Origin::Melee);
		setOriginField("Ranged",       Origin::Ranged);
		setOriginField("Fist",         Origin::Fist);
		setOriginField("Sword",        Origin::Sword);
		setOriginField("Axe",          Origin::Axe);
		setOriginField("Club",         Origin::Club);
		setOriginField("Wand",         Origin::Wand);
		setOriginField("Rod",          Origin::Rod);
		setOriginField("Bow",          Origin::Bow);
		setOriginField("Crossbow",     Origin::Crossbow);
		setOriginField("Throwable",    Origin::Throwable);
		setOriginField("Augment",      Origin::Augment);
		setOriginField("Absorb",       Origin::Absorb);
		setOriginField("Restore",      Origin::Restore);
		setOriginField("Replenish",    Origin::Replenish);
		setOriginField("Revive",       Origin::Revive);
		setOriginField("Reflect",      Origin::Reflect);
		setOriginField("Deflect",      Origin::Deflect);
		setOriginField("Ricochet",     Origin::Ricochet);
		setOriginField("Piercing",     Origin::Piercing);
		setOriginField("LifeSteal",    Origin::LifeSteal);
		setOriginField("ManaSteal",    Origin::ManaSteal);
		setOriginField("StaminaSteal", Origin::StaminaSteal);
		setOriginField("SoulSteal",    Origin::SoulSteal);

		lua_setfield(luaState, -2, "Origin");
		lua_pop(luaState, 1);
	}

	{
		lua_getglobal(luaState, "Combat");
		lua_newtable(luaState);

		const auto setDmgField = [this](const char* name, CombatType_t val)
		{
			lua_pushinteger(luaState, static_cast<lua_Integer>(val));
			lua_setfield(luaState, -2, name);
		};
		setDmgField("None",      COMBAT_NONE);
		setDmgField("Physical",  COMBAT_PHYSICALDAMAGE);
		setDmgField("Energy",    COMBAT_ENERGYDAMAGE);
		setDmgField("Earth",     COMBAT_EARTHDAMAGE);
		setDmgField("Fire",      COMBAT_FIREDAMAGE);
		setDmgField("Undefined", COMBAT_UNDEFINEDDAMAGE);
		setDmgField("LifeDrain", COMBAT_LIFEDRAIN);
		setDmgField("ManaDrain", COMBAT_MANADRAIN);
		setDmgField("Healing",   COMBAT_HEALING);
		setDmgField("Drown",     COMBAT_DROWNDAMAGE);
		setDmgField("Ice",       COMBAT_ICEDAMAGE);
		setDmgField("Holy",      COMBAT_HOLYDAMAGE);
		setDmgField("Death",     COMBAT_DEATHDAMAGE);

		lua_setfield(luaState, -2, "DamageType");
		lua_pop(luaState, 1);
	}

	// Condition
	registerClass("Condition", "", luaConditionCreate);
	registerMetaMethod("Condition", "__eq", luaUserdataCompare);
	registerMetaMethod("Condition", "__gc", luaConditionDelete);

	registerMethod("Condition", "getId", luaConditionGetId);
	registerMethod("Condition", "getSubId", luaConditionGetSubId);
	registerMethod("Condition", "getType", luaConditionGetType);
	registerMethod("Condition", "getIcons", luaConditionGetIcons);
	registerMethod("Condition", "getEndTime", luaConditionGetEndTime);

	registerMethod("Condition", "clone", luaConditionClone);

	registerMethod("Condition", "getTicks", luaConditionGetTicks);
	registerMethod("Condition", "setTicks", luaConditionSetTicks);

	registerMethod("Condition", "setParameter", luaConditionSetParameter);
	registerMethod("Condition", "getParameter", luaConditionGetParameter);

	registerMethod("Condition", "setFormula", luaConditionSetFormula);
	registerMethod("Condition", "setOutfit", luaConditionSetOutfit);

	registerMethod("Condition", "addDamage", luaConditionAddDamage);

	// Outfit
	registerClass("Outfit", "", luaOutfitCreate);
	registerMetaMethod("Outfit", "__eq", luaOutfitCompare);

	// MonsterType
	registerClass("MonsterType", "", luaMonsterTypeCreate);
	registerMetaMethod("MonsterType", "__eq", luaUserdataCompare);

	registerMethod("MonsterType", "isAttackable", luaMonsterTypeIsAttackable);
	registerMethod("MonsterType", "isRewardBoss", luaMonsterTypeIsRewardBoss);
	registerMethod("MonsterType", "isChallengeable", luaMonsterTypeIsChallengeable);
	registerMethod("MonsterType", "isConvinceable", luaMonsterTypeIsConvinceable);
	registerMethod("MonsterType", "isSummonable", luaMonsterTypeIsSummonable);
	registerMethod("MonsterType", "isIgnoringSpawnBlock", luaMonsterTypeIsIgnoringSpawnBlock);
	registerMethod("MonsterType", "isIllusionable", luaMonsterTypeIsIllusionable);
	registerMethod("MonsterType", "isHostile", luaMonsterTypeIsHostile);
	registerMethod("MonsterType", "isPushable", luaMonsterTypeIsPushable);
	registerMethod("MonsterType", "isHealthHidden", luaMonsterTypeIsHealthHidden);
	registerMethod("MonsterType", "isBoss", luaMonsterTypeIsBoss);

	registerMethod("MonsterType", "canPushItems", luaMonsterTypeCanPushItems);
	registerMethod("MonsterType", "canPushCreatures", luaMonsterTypeCanPushCreatures);

	registerMethod("MonsterType", "canWalkOnEnergy", luaMonsterTypeCanWalkOnEnergy);
	registerMethod("MonsterType", "canWalkOnFire", luaMonsterTypeCanWalkOnFire);
	registerMethod("MonsterType", "canWalkOnPoison", luaMonsterTypeCanWalkOnPoison);

	registerMethod("MonsterType", "name", luaMonsterTypeName);
	registerMethod("MonsterType", "nameDescription", luaMonsterTypeNameDescription);

	registerMethod("MonsterType", "health", luaMonsterTypeHealth);
	registerMethod("MonsterType", "maxHealth", luaMonsterTypeMaxHealth);
	registerMethod("MonsterType", "runHealth", luaMonsterTypeRunHealth);
	registerMethod("MonsterType", "experience", luaMonsterTypeExperience);
	registerMethod("MonsterType", "skull", luaMonsterTypeSkull);

	registerMethod("MonsterType", "combatImmunities", luaMonsterTypeCombatImmunities);
	registerMethod("MonsterType", "conditionImmunities", luaMonsterTypeConditionImmunities);

	registerMethod("MonsterType", "getAttackList", luaMonsterTypeGetAttackList);
	registerMethod("MonsterType", "addAttack", BlackTek::LuaMonster::AddAny<false>);
	registerMethod("MonsterType", "addAttackAbility", BlackTek::LuaMonster::AddAbility<false>);
	registerMethod("MonsterType", "addAttackField", BlackTek::LuaMonster::AddField<false>);
	registerMethod("MonsterType", "addAttackSpell", BlackTek::LuaMonster::AddSpell<false>);
	registerMethod("MonsterType", "addBasicAttack", BlackTek::LuaMonster::AddBasicAttack<Monsters::AutoAttackKind::Detect>);
	registerMethod("MonsterType", "addMeleeAttack", BlackTek::LuaMonster::AddBasicAttack<Monsters::AutoAttackKind::Melee>);
	registerMethod("MonsterType", "addRangedAttack", BlackTek::LuaMonster::AddBasicAttack<Monsters::AutoAttackKind::Ranged>);

	registerMethod("MonsterType", "getDefenseList", luaMonsterTypeGetDefenseList);
	registerMethod("MonsterType", "addDefense", BlackTek::LuaMonster::AddAny<true>);
	registerMethod("MonsterType", "addDefenseAbility", BlackTek::LuaMonster::AddAbility<true>);
	registerMethod("MonsterType", "addDefenseField", BlackTek::LuaMonster::AddField<true>);
	registerMethod("MonsterType", "addDefenseSpell", BlackTek::LuaMonster::AddSpell<true>);

	registerMethod("MonsterType", "getElementList", luaMonsterTypeGetElementList);
	registerMethod("MonsterType", "addElement", luaMonsterTypeAddElement);

	registerMethod("MonsterType", "getVoices", luaMonsterTypeGetVoices);
	registerMethod("MonsterType", "addVoice", luaMonsterTypeAddVoice);

	registerMethod("MonsterType", "getLoot", luaMonsterTypeGetLoot);
	registerMethod("MonsterType", "addLoot", luaMonsterTypeAddLoot);

	registerMethod("MonsterType", "getCreatureEvents", luaMonsterTypeGetCreatureEvents);
	registerMethod("MonsterType", "registerEvent", luaMonsterTypeRegisterEvent);

	registerMethod("MonsterType", "eventType", luaMonsterTypeEventType);
	registerMethod("MonsterType", "onAppear", luaMonsterTypeEventOnCallback);
	registerMethod("MonsterType", "onDisappear", luaMonsterTypeEventOnCallback);
	registerMethod("MonsterType", "onMove", luaMonsterTypeEventOnCallback);
	registerMethod("MonsterType", "onSay", luaMonsterTypeEventOnCallback);

	registerMethod("MonsterType", "getSummonList", luaMonsterTypeGetSummonList);
	registerMethod("MonsterType", "addSummon", luaMonsterTypeAddSummon);

	registerMethod("MonsterType", "maxSummons", luaMonsterTypeMaxSummons);

	registerMethod("MonsterType", "armor", luaMonsterTypeArmor);
	registerMethod("MonsterType", "defense", luaMonsterTypeDefense);
	registerMethod("MonsterType", "defenseChargeInterval", luaMonsterTypeDefenseChargeInterval);
	registerMethod("MonsterType", "defenseChargesCap", luaMonsterTypeDefenseChargesCap);
	registerMethod("MonsterType", "armorChargesCap", luaMonsterTypeArmorChargesCap);
	registerMethod("MonsterType", "defenseChargeCostMultiplier", luaMonsterTypeDefenseChargeCostMultiplier);
	registerMethod("MonsterType", "armorChargeCostMultiplier", luaMonsterTypeArmorChargeCostMultiplier);
	registerMethod("MonsterType", "outfit", luaMonsterTypeOutfit);
	registerMethod("MonsterType", "race", luaMonsterTypeRace);
	registerMethod("MonsterType", "corpseId", luaMonsterTypeCorpseId);
	registerMethod("MonsterType", "manaCost", luaMonsterTypeManaCost);
	registerMethod("MonsterType", "baseSpeed", luaMonsterTypeBaseSpeed);
	registerMethod("MonsterType", "light", luaMonsterTypeLight);

	registerMethod("MonsterType", "staticAttackChance", luaMonsterTypeStaticAttackChance);
	registerMethod("MonsterType", "targetDistance", luaMonsterTypeTargetDistance);
	registerMethod("MonsterType", "yellChance", luaMonsterTypeYellChance);
	registerMethod("MonsterType", "yellSpeedTicks", luaMonsterTypeYellSpeedTicks);
	registerMethod("MonsterType", "changeTargetChance", luaMonsterTypeChangeTargetChance);
	registerMethod("MonsterType", "changeTargetSpeed", luaMonsterTypeChangeTargetSpeed);
	registerMethod("MonsterType", "thinkLevel", luaMonsterTypeThinkLevel);
	registerMethod("MonsterType", "temperament", luaMonsterTypeTemperament);
	registerMethod("MonsterType", "vision", luaMonsterTypeVision);
	registerMethod("MonsterType", "territoryRange", luaMonsterTypeTerritoryRange);
	registerMethod("MonsterType", "searchType", luaMonsterTypeSearchType);
	registerMethod("MonsterType", "friends", luaMonsterTypeFriends);
	registerMethod("MonsterType", "addFriend", luaMonsterTypeAddFriend);
	registerMethod("MonsterType", "targetPriority", luaMonsterTypeTargetPriority);
	registerMethod("MonsterType", "behaviorFlag", luaMonsterTypeBehaviorFlag);
	registerMethod("MonsterType", "behaviorFlags", luaMonsterTypeBehaviorFlags);
	registerMethod("MonsterType", "isAlpha", luaMonsterTypeIsAlpha);

	// Loot
	registerClass("Loot", "", luaCreateLoot);
	registerMetaMethod("Loot", "__gc", luaDeleteLoot);
	registerMethod("Loot", "delete", luaDeleteLoot);

	registerMethod("Loot", "setId", luaLootSetId);
	registerMethod("Loot", "setMinCount", luaLootSetMinCount);
	registerMethod("Loot", "setMaxCount", luaLootSetMaxCount);
	registerMethod("Loot", "setSubType", luaLootSetSubType);
	registerMethod("Loot", "setChance", luaLootSetChance);
	registerMethod("Loot", "setActionId", luaLootSetActionId);
	registerMethod("Loot", "setDescription", luaLootSetDescription);
	registerMethod("Loot", "addChildLoot", luaLootAddChildLoot);

	// Skill (custom skills)
	registerClass("Skill", "", luaCreateCustomSkill);
	registerMetaMethod("Skill", "__gc", luaDeleteCustomSkill);
	registerMetaMethod("Skill", "__add", luaCustomSkillAddLevels);
	registerMetaMethod("Skill", "__sub", luaCustomSkillSubtractLevels);
	registerMethod("Skill", "level", luaCustomSkillGetLevel);
	registerMethod("Skill", "getLevel", luaCustomSkillGetLevel);
	registerMethod("Skill", "addLevels", luaCustomSkillAddLevels);
	registerMethod("Skill", "subtractLevels", luaCustomSkillSubtractLevels);
	registerMethod("Skill", "removeLevels", luaCustomSkillSubtractLevels);
	registerMethod("Skill", "clearLevels", luaCustomSkillClearLevels);
	registerMethod("Skill", "bonusLevel", luaCustomSkillGetBonusLevel);
	registerMethod("Skill", "addBonusLevels", luaCustomSkillAddBonusLevels);
	registerMethod("Skill", "subtractBonusLevels", luaCustomSkillSubtractBonusLevels);
	registerMethod("Skill", "removeBonusLevels", luaCustomSkillSubtractBonusLevels);
	registerMethod("Skill", "clearBonus", luaCustomSkillClearBonus);
	registerMethod("Skill", "points", luaCustomSkillGetPoints);
	registerMethod("Skill", "getPoints", luaCustomSkillGetPoints);
	registerMethod("Skill", "addPoints", luaCustomSkillAddPoints);
	registerMethod("Skill", "subtractPoints", luaCustomSkillSubtractPoints);
	registerMethod("Skill", "removePoints", luaCustomSkillSubtractPoints);
	registerMethod("Skill", "clearPoints", luaCustomSkillClearPoints);
	registerMethod("Skill", "pointsNeeded", luaCustomSkillGetPointsForLevel);
	registerMethod("Skill", "maxLevel", luaCustomSkillGetMaxLevel);
	registerMethod("Skill", "max", luaCustomSkillGetMaxLevel);
	registerMethod("Skill", "getMax", luaCustomSkillGetMaxLevel);
	registerMethod("Skill", "getMaxLevel", luaCustomSkillGetMaxLevel);
	registerMethod("Skill", "percent", luaCustomSkillGetPercentToLevel);
	registerMethod("Skill", "getPercent", luaCustomSkillGetPercentToLevel);

	{
		using namespace BlackTek::LuaMonster;

		registerClass("MonsterCondition", "");
		registerMetaMethod("MonsterCondition", "__gc", destroySharedUserData<ConditionRef>);
		registerMethod("MonsterCondition", "damage", NewDamageCondition);
		registerMethod("MonsterCondition", "speed", NewSpeedCondition);
		registerMethod("MonsterCondition", "outfit", NewOutfitCondition);
		registerMethod("MonsterCondition", "drunk", NewDrunkCondition);
		registerMethod("MonsterCondition", "invisible", NewInvisibleCondition);
		registerMethod("MonsterCondition", "kind", ConditionKind);

		registerClass("MonsterAbility", "", Construct<AbilityRef, AbilityBindings, 5>);
		registerMetaMethod("MonsterAbility", "__gc", destroySharedUserData<AbilityRef>);
		registerMethod("MonsterAbility", "damageType", DamageTypeAccessor<AbilityRef, &AbilityRef::damage_type>);
		registerMethod("MonsterAbility", "minimum", MemberAccessor<AbilityRef, &AbilityRef::minimum>);
		registerMethod("MonsterAbility", "maximum", MemberAccessor<AbilityRef, &AbilityRef::maximum>);
		registerMethod("MonsterAbility", "interval", MemberAccessor<AbilityRef, &AbilityRef::interval>);
		registerMethod("MonsterAbility", "chance", MemberAccessor<AbilityRef, &AbilityRef::chance>);
		registerMethod("MonsterAbility", "range", MemberAccessor<AbilityRef, &AbilityRef::range>);
		registerMethod("MonsterAbility", "radius", MemberAccessor<AbilityRef, &AbilityRef::radius>);
		registerMethod("MonsterAbility", "length", MemberAccessor<AbilityRef, &AbilityRef::length>);
		registerMethod("MonsterAbility", "spread", MemberAccessor<AbilityRef, &AbilityRef::spread>);
		registerMethod("MonsterAbility", "effect", MemberAccessor<AbilityRef, &AbilityRef::impact_effect>);
		registerMethod("MonsterAbility", "shootEffect", MemberAccessor<AbilityRef, &AbilityRef::shoot_effect>);
		registerMethod("MonsterAbility", "needsTarget", MemberAccessor<AbilityRef, &AbilityRef::needs_target>);
		registerMethod("MonsterAbility", "melee", MemberAccessor<AbilityRef, &AbilityRef::is_melee>);
		registerMethod("MonsterAbility", "condition", ConditionAccessor<AbilityRef>);

		registerClass("MonsterField", "", Construct<FieldRef, FieldBindings, 3>);
		registerMetaMethod("MonsterField", "__gc", destroySharedUserData<FieldRef>);
		registerMethod("MonsterField", "item", FieldItemAccessor<FieldRef>);
		registerMethod("MonsterField", "interval", MemberAccessor<FieldRef, &FieldRef::interval>);
		registerMethod("MonsterField", "chance", MemberAccessor<FieldRef, &FieldRef::chance>);
		registerMethod("MonsterField", "range", MemberAccessor<FieldRef, &FieldRef::range>);
		registerMethod("MonsterField", "radius", MemberAccessor<FieldRef, &FieldRef::radius>);
		registerMethod("MonsterField", "length", MemberAccessor<FieldRef, &FieldRef::length>);
		registerMethod("MonsterField", "spread", MemberAccessor<FieldRef, &FieldRef::spread>);
		registerMethod("MonsterField", "effect", MemberAccessor<FieldRef, &FieldRef::impact_effect>);
		registerMethod("MonsterField", "shootEffect", MemberAccessor<FieldRef, &FieldRef::shoot_effect>);
		registerMethod("MonsterField", "needsTarget", MemberAccessor<FieldRef, &FieldRef::needs_target>);

		registerClass("MonsterBasicAttack", "", Construct<BasicAttackRef, BasicAttackBindings, 5>);
		registerMetaMethod("MonsterBasicAttack", "__gc", destroySharedUserData<BasicAttackRef>);
		registerMethod("MonsterBasicAttack", "minimum", MemberAccessor<BasicAttackRef, &BasicAttackRef::minimum>);
		registerMethod("MonsterBasicAttack", "maximum", MemberAccessor<BasicAttackRef, &BasicAttackRef::maximum>);
		registerMethod("MonsterBasicAttack", "interval", MemberAccessor<BasicAttackRef, &BasicAttackRef::interval>);
		registerMethod("MonsterBasicAttack", "chance", MemberAccessor<BasicAttackRef, &BasicAttackRef::chance>);
		registerMethod("MonsterBasicAttack", "range", MemberAccessor<BasicAttackRef, &BasicAttackRef::range>);
		registerMethod("MonsterBasicAttack", "damageType", DamageTypeAccessor<BasicAttackRef, &BasicAttackRef::damage_type>);
		registerMethod("MonsterBasicAttack", "effect", MemberAccessor<BasicAttackRef, &BasicAttackRef::impact_effect>);
		registerMethod("MonsterBasicAttack", "shootEffect", MemberAccessor<BasicAttackRef, &BasicAttackRef::shoot_effect>);
		registerMethod("MonsterBasicAttack", "condition", ConditionAccessor<BasicAttackRef>);
		registerMethod("MonsterBasicAttack", "isRanged", BasicAttackIsRanged);

		registerClass("MonsterSpellCast", "", Construct<SpellRef, SpellBindings, 3>);
		registerMetaMethod("MonsterSpellCast", "__gc", destroySharedUserData<SpellRef>);
		registerMethod("MonsterSpellCast", "spell", MemberAccessor<SpellRef, &SpellRef::spell_name>);
		registerMethod("MonsterSpellCast", "script", MemberAccessor<SpellRef, &SpellRef::script_name>);
		registerMethod("MonsterSpellCast", "interval", MemberAccessor<SpellRef, &SpellRef::interval>);
		registerMethod("MonsterSpellCast", "chance", MemberAccessor<SpellRef, &SpellRef::chance>);
		registerMethod("MonsterSpellCast", "range", MemberAccessor<SpellRef, &SpellRef::range>);
		registerMethod("MonsterSpellCast", "minimum", MemberAccessor<SpellRef, &SpellRef::minimum>);
		registerMethod("MonsterSpellCast", "maximum", MemberAccessor<SpellRef, &SpellRef::maximum>);
		registerMethod("MonsterSpellCast", "needsTarget", MemberAccessor<SpellRef, &SpellRef::needs_target>);
		registerMethod("MonsterSpellCast", "needsDirection", MemberAccessor<SpellRef, &SpellRef::needs_direction>);
	}

	// Party
	registerClass("Party", "", luaPartyCreate);
	registerMetaMethod("Party", "__eq", luaUserdataCompare);
	registerMetaMethod("Party", "__gc", destroySharedUserData<Party>);

	registerMethod("Party", "disband", luaPartyDisband);

	registerMethod("Party", "getLeader", luaPartyGetLeader);
	registerMethod("Party", "setLeader", luaPartySetLeader);

	registerMethod("Party", "getMembers", luaPartyGetMembers);
	registerMethod("Party", "getMemberCount", luaPartyGetMemberCount);

	registerMethod("Party", "getInvitees", luaPartyGetInvitees);
	registerMethod("Party", "getInviteeCount", luaPartyGetInviteeCount);

	registerMethod("Party", "addInvite", luaPartyAddInvite);
	registerMethod("Party", "removeInvite", luaPartyRemoveInvite);

	registerMethod("Party", "addMember", luaPartyAddMember);
	registerMethod("Party", "removeMember", luaPartyRemoveMember);

	registerMethod("Party", "isSharedExperienceActive", luaPartyIsSharedExperienceActive);
	registerMethod("Party", "isSharedExperienceEnabled", luaPartyIsSharedExperienceEnabled);
	registerMethod("Party", "shareExperience", luaPartyShareExperience);
	registerMethod("Party", "setSharedExperience", luaPartySetSharedExperience);

	// Spells
	registerClass("Spell", "", luaSpellCreate);
	registerMetaMethod("Spell", "__eq", luaUserdataCompare);
	registerMetaMethod("Spell", "__gc", destroyOwnedUserData<Spell>);

	registerMethod("Spell", "onCastSpell", luaSpellOnCastSpell);
	registerMethod("Spell", "register", luaSpellRegister);
	registerMethod("Spell", "name", luaSpellName);
	registerMethod("Spell", "id", luaSpellId);
	registerMethod("Spell", "group", luaSpellGroup);
	registerMethod("Spell", "cooldown", luaSpellCooldown);
	registerMethod("Spell", "groupCooldown", luaSpellGroupCooldown);
	registerMethod("Spell", "level", luaSpellLevel);
	registerMethod("Spell", "magicLevel", luaSpellMagicLevel);
	registerMethod("Spell", "mana", luaSpellMana);
	registerMethod("Spell", "manaPercent", luaSpellManaPercent);
	registerMethod("Spell", "soul", luaSpellSoul);
	registerMethod("Spell", "range", luaSpellRange);
	registerMethod("Spell", "isPremium", luaSpellPremium);
	registerMethod("Spell", "isEnabled", luaSpellEnabled);
	registerMethod("Spell", "needTarget", luaSpellNeedTarget);
	registerMethod("Spell", "needWeapon", luaSpellNeedWeapon);
	registerMethod("Spell", "needLearn", luaSpellNeedLearn);
	registerMethod("Spell", "isSelfTarget", luaSpellSelfTarget);
	registerMethod("Spell", "isBlocking", luaSpellBlocking);
	registerMethod("Spell", "isAggressive", luaSpellAggressive);
	registerMethod("Spell", "isPzLock", luaSpellPzLock);
	registerMethod("Spell", "vocation", luaSpellVocation);

	// only for InstantSpell
	registerMethod("Spell", "words", luaSpellWords);
	registerMethod("Spell", "needDirection", luaSpellNeedDirection);
	registerMethod("Spell", "hasParams", luaSpellHasParams);
	registerMethod("Spell", "hasPlayerNameParam", luaSpellHasPlayerNameParam);
	registerMethod("Spell", "needCasterTargetOrDirection", luaSpellNeedCasterTargetOrDirection);
	registerMethod("Spell", "isBlockingWalls", luaSpellIsBlockingWalls);

	// only for RuneSpells
	registerMethod("Spell", "runeLevel", luaSpellRuneLevel);
	registerMethod("Spell", "runeMagicLevel", luaSpellRuneMagicLevel);
	registerMethod("Spell", "runeId", luaSpellRuneId);
	registerMethod("Spell", "charges", luaSpellCharges);
	registerMethod("Spell", "allowFarUse", luaSpellAllowFarUse);
	registerMethod("Spell", "blockWalls", luaSpellBlockWalls);
	registerMethod("Spell", "checkFloor", luaSpellCheckFloor);

	// TalkAction
	registerClass("TalkAction", "", luaCreateTalkaction);
	registerMetaMethod("TalkAction", "__gc", destroyOwnedUserData<TalkAction>);
	registerMethod("TalkAction", "onSay", luaTalkactionOnSay);
	registerMethod("TalkAction", "register", luaTalkactionRegister);
	registerMethod("TalkAction", "separator", luaTalkactionSeparator);
	registerMethod("TalkAction", "access", luaTalkactionAccess);
	registerMethod("TalkAction", "accountType", luaTalkactionAccountType);

	// CreatureEvent
	registerClass("CreatureEvent", "", luaCreateCreatureEvent);
	registerMetaMethod("CreatureEvent", "__gc", destroyOwnedUserData<CreatureEvent>);
	registerMethod("CreatureEvent", "type", luaCreatureEventType);
	registerMethod("CreatureEvent", "register", luaCreatureEventRegister);
	registerMethod("CreatureEvent", "onLogin", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onLogout", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onPrepareDeath", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onDeath", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onKill", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onAdvance", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onModalWindow", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onTextEdit", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onHealthChange", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onManaChange", luaCreatureEventOnCallback);
	registerMethod("CreatureEvent", "onExtendedOpcode", luaCreatureEventOnCallback);

	// GlobalEvent
	registerClass("GlobalEvent", "", luaCreateGlobalEvent);
	registerMetaMethod("GlobalEvent", "__gc", destroyOwnedUserData<GlobalEvent>);
	registerMethod("GlobalEvent", "type", luaGlobalEventType);
	registerMethod("GlobalEvent", "register", luaGlobalEventRegister);
	registerMethod("GlobalEvent", "time", luaGlobalEventTime);
	registerMethod("GlobalEvent", "interval", luaGlobalEventInterval);
	registerMethod("GlobalEvent", "onThink", luaGlobalEventOnCallback);
	registerMethod("GlobalEvent", "onTime", luaGlobalEventOnCallback);
	registerMethod("GlobalEvent", "onStartup", luaGlobalEventOnCallback);
	registerMethod("GlobalEvent", "onShutdown", luaGlobalEventOnCallback);
	registerMethod("GlobalEvent", "onRecord", luaGlobalEventOnCallback);
	registerMethod("GlobalEvent", "onSave", luaGlobalEventOnCallback);

	registerTable("RegisterType");
	registerVariable("RegisterType", "ItemId", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::ItemId)));
	registerVariable("RegisterType", "ActionId", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::ActionId)));
	registerVariable("RegisterType", "UniqueId", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::UniqueId)));
	registerVariable("RegisterType", "Position", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::Position)));
	registerVariable("RegisterType", "Sword", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::Sword)));
	registerVariable("RegisterType", "Club", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::Club)));
	registerVariable("RegisterType", "Axe", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::Axe)));
	registerVariable("RegisterType", "Shield", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::Shield)));
	registerVariable("RegisterType", "Distance", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::Distance)));
	registerVariable("RegisterType", "Wand", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::Wand)));
	registerVariable("RegisterType", "Ammo", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::Ammo)));
	registerVariable("RegisterType", "Any", static_cast<lua_Number>(std::to_underlying(ItemEvent::Register::Type::Any)));

	// ItemEvent
	registerClass("ItemEvent", "", luaCreateItemEvent);
	registerMethod("ItemEvent", "type", luaItemEventType);
	registerMethod("ItemEvent", "register", luaItemEventRegister);
	registerMethod("ItemEvent", "nativeFunction", luaItemEventNativeFunction);

	// keying
	registerMethod("ItemEvent", "id", luaItemEventItemId);
	registerMethod("ItemEvent", "aid", luaItemEventActionId);
	registerMethod("ItemEvent", "uid", luaItemEventUniqueId);
	registerMethod("ItemEvent", "position", luaItemEventPosition);

	// OnUse
	registerMethod("ItemEvent", "allowFarUse", luaItemEventAllowFarUse);
	registerMethod("ItemEvent", "blockWalls", luaItemEventBlockWalls);
	registerMethod("ItemEvent", "checkFloor", luaItemEventCheckFloor);

	// OnEquip/OnDeEquip
	registerMethod("ItemEvent", "level", luaItemEventLevel);
	registerMethod("ItemEvent", "magicLevel", luaItemEventMagLevel);
	registerMethod("ItemEvent", "slot", luaItemEventSlot);
	registerMethod("ItemEvent", "premium", luaItemEventPremium);
	registerMethod("ItemEvent", "vocation", luaItemEventVocation);
	registerMethod("ItemEvent", "tileItem", luaItemEventTileItem);

	// OnUseAsWeapon
	registerMethod("ItemEvent", "attack", luaItemEventAttack);
	registerMethod("ItemEvent", "defense", luaItemEventDefense);
	registerMethod("ItemEvent", "range", luaItemEventRange);
	registerMethod("ItemEvent", "element", luaItemEventElement);
	registerMethod("ItemEvent", "mana", luaItemEventMana);
	registerMethod("ItemEvent", "manaPercent", luaItemEventManaPercent);
	registerMethod("ItemEvent", "health", luaItemEventHealth);
	registerMethod("ItemEvent", "healthPercent", luaItemEventHealthPercent);
	registerMethod("ItemEvent", "soul", luaItemEventSoul);
	registerMethod("ItemEvent", "breakChance", luaItemEventBreakChance);
	registerMethod("ItemEvent", "hitChance", luaItemEventHitChance);
	registerMethod("ItemEvent", "maxHitChance", luaItemEventMaxHitChance);
	registerMethod("ItemEvent", "wieldUnproperly", luaItemEventWieldUnproperly);
	registerMethod("ItemEvent", "charges", luaItemEventCharges);
	registerMethod("ItemEvent", "duration", luaItemEventDuration);
	registerMethod("ItemEvent", "decayTo", luaItemEventDecayTo);
	registerMethod("ItemEvent", "transformEquipTo", luaItemEventTransformEquipTo);
	registerMethod("ItemEvent", "transformDeEquipTo", luaItemEventTransformDeEquipTo);
	registerMethod("ItemEvent", "ammoType", luaItemEventAmmoType);
	registerMethod("ItemEvent", "shootType", luaItemEventShootType);
	registerMethod("ItemEvent", "damage", luaItemEventWandDamage);
	registerMethod("ItemEvent", "action", luaItemEventAction);
	registerMethod("ItemEvent", "slotType", luaItemEventSlotType);
	registerMethod("ItemEvent", "extraElement", luaItemEventExtraElement);

	registerMethodClosure("ItemEvent", "onUse", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnUse));
	registerMethodClosure("ItemEvent", "onUseAsWeapon", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnUseAsWeapon));
	registerMethodClosure("ItemEvent", "onEquip", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnEquip));
	registerMethodClosure("ItemEvent", "onDeEquip", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnDeEquip));
	registerMethodClosure("ItemEvent", "onStepOn", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnStepOn));
	registerMethodClosure("ItemEvent", "onStepOff", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnStepOff));
	registerMethodClosure("ItemEvent", "onAddItem", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnAddItem));
	registerMethodClosure("ItemEvent", "onRemoveItem", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnRemoveItem));
	registerMethodClosure("ItemEvent", "onAttack", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnAttack));
	registerMethodClosure("ItemEvent", "onDefend", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnDefend));
	registerMethodClosure("ItemEvent", "onAugment", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnAugment));
	registerMethodClosure("ItemEvent", "onRemoveAugment", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnRemoveAugment));
	registerMethodClosure("ItemEvent", "onAttackMod", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnAttackMod));
	registerMethodClosure("ItemEvent", "onDefenseMod", luaItemEventOnCallback, static_cast<int>(BlackTek::ItemEvents::HookType::OnDefenseMod));

	// XML
	registerClass("XMLDocument", "", luaCreateXmlDocument);
	registerMetaMethod("XMLDocument", "__gc", luaDeleteXmlDocument);
	registerMethod("XMLDocument", "delete", luaDeleteXmlDocument);

	registerMethod("XMLDocument", "child", luaXmlDocumentChild);

	registerClass("XMLNode", "");
	registerMetaMethod("XMLNode", "__gc", luaDeleteXmlNode);
	registerMethod("XMLNode", "delete", luaDeleteXmlNode);

	registerMethod("XMLNode", "attribute", luaXmlNodeAttribute);
	registerMethod("XMLNode", "name", luaXmlNodeName);
	registerMethod("XMLNode", "firstChild", luaXmlNodeFirstChild);
	registerMethod("XMLNode", "nextSibling", luaXmlNodeNextSibling);
}

#undef registerEnum
#undef registerEnumIn

void LuaScriptInterface::registerClass(const std::string& className, const std::string& baseClass, lua_CFunction newFunction/* = nullptr*/) const
{
	// className = {}
	lua_newtable(luaState);
	lua_pushvalue(luaState, -1);
	lua_setglobal(luaState, className.c_str());
	int methods = lua_gettop(luaState);

	// methodsTable = {}
	lua_newtable(luaState);
	int methodsTable = lua_gettop(luaState);

	if (newFunction) {
		// className.__call = newFunction
		lua_pushcfunction(luaState, newFunction);
		lua_setfield(luaState, methodsTable, "__call");
	}

	uint32_t parents = 0;
	if (!baseClass.empty()) {
		lua_getglobal(luaState, baseClass.c_str());
		lua_rawgeti(luaState, -1, 'p');
		parents = getNumber<uint32_t>(luaState, -1) + 1;
		lua_pop(luaState, 1);
		lua_setfield(luaState, methodsTable, "__index");
	}

	// setmetatable(className, methodsTable)
	lua_setmetatable(luaState, methods);

	// className.metatable = {}
	luaL_newmetatable(luaState, className.c_str());
	int metatable = lua_gettop(luaState);

	// className.metatable.__metatable = className
	lua_pushvalue(luaState, methods);
	lua_setfield(luaState, metatable, "__metatable");

	// className.metatable.__index = className
	lua_pushvalue(luaState, methods);
	lua_setfield(luaState, metatable, "__index");

	// className.metatable['h'] = hash
	lua_pushinteger(luaState, std::hash<std::string>()(className));
	lua_rawseti(luaState, metatable, 'h');

	// className.metatable['p'] = parents
	lua_pushinteger(luaState, parents);
	lua_rawseti(luaState, metatable, 'p');

	// className.metatable['t'] = type
	if (className == "Item") {
		lua_pushinteger(luaState, LuaData_Item);
	} else if (className == "Container") {
		lua_pushinteger(luaState, LuaData_Container);
	} else if (className == "Teleport") {
		lua_pushinteger(luaState, LuaData_Teleport);
	} else if (className == "Player") {
		lua_pushinteger(luaState, LuaData_Player);
	} else if (className == "Monster") {
		lua_pushinteger(luaState, LuaData_Monster);
	} else if (className == "Npc") {
		lua_pushinteger(luaState, LuaData_Npc);
	} else if (className == "Tile") {
		lua_pushinteger(luaState, LuaData_Tile);
	} else {
		lua_pushinteger(luaState, LuaData_Unknown);
	}
	lua_rawseti(luaState, metatable, 't');

	// pop className, className.metatable
	lua_pop(luaState, 2);
}

void LuaScriptInterface::registerTable(const std::string& tableName) const
{
	// _G[tableName] = {}
	lua_newtable(luaState);
	lua_setglobal(luaState, tableName.c_str());
}

void LuaScriptInterface::registerMethod(const std::string& globalName, const std::string& methodName, lua_CFunction func) const
{
	// globalName.methodName = func
	lua_getglobal(luaState, globalName.c_str());
	lua_pushcfunction(luaState, func);
	lua_setfield(luaState, -2, methodName.c_str());

	// pop globalName
	lua_pop(luaState, 1);
}

void LuaScriptInterface::registerMethodClosure(const std::string& globalName, const std::string& methodName, lua_CFunction func, int upvalue) const
{
	// globalName.methodName = closure(func, upvalue)
	lua_getglobal(luaState, globalName.c_str());
	lua_pushinteger(luaState, static_cast<lua_Integer>(upvalue));
	lua_pushcclosure(luaState, func, 1);
	lua_setfield(luaState, -2, methodName.c_str());

	// pop globalName
	lua_pop(luaState, 1);
}

void LuaScriptInterface::registerMetaMethod(const std::string& className, const std::string& methodName, lua_CFunction func) const
{
	// className.metatable.methodName = func
	luaL_getmetatable(luaState, className.c_str());
	lua_pushcfunction(luaState, func);
	lua_setfield(luaState, -2, methodName.c_str());

	// pop className.metatable
	lua_pop(luaState, 1);
}

void LuaScriptInterface::registerLogChannel(const std::string& luaKey, BlackTek::Console::ChannelType channel) const
{
	// log[luaKey] = { __call = info-tier, warn = .., error = .., debug = .. }, channel bound as an upvalue
	lua_getglobal(luaState, "log");

	lua_newtable(luaState);

	lua_newtable(luaState);
	lua_pushinteger(luaState, static_cast<lua_Integer>(channel));
	lua_pushcclosure(luaState, luaLogChannelCall, 1);
	lua_setfield(luaState, -2, "__call");
	lua_setmetatable(luaState, -2);

	lua_pushinteger(luaState, static_cast<lua_Integer>(channel));
	lua_pushcclosure(luaState, luaLogChannelWarn, 1);
	lua_setfield(luaState, -2, "warn");

	lua_pushinteger(luaState, static_cast<lua_Integer>(channel));
	lua_pushcclosure(luaState, luaLogChannelError, 1);
	lua_setfield(luaState, -2, "error");

	lua_pushinteger(luaState, static_cast<lua_Integer>(channel));
	lua_pushcclosure(luaState, luaLogChannelDebug, 1);
	lua_setfield(luaState, -2, "debug");

	lua_setfield(luaState, -2, luaKey.c_str());

	// pop log
	lua_pop(luaState, 1);
}

void LuaScriptInterface::registerGlobalMethod(const std::string& functionName, lua_CFunction func) const
{
	// _G[functionName] = func
	lua_pushcfunction(luaState, func);
	lua_setglobal(luaState, functionName.c_str());
}

void LuaScriptInterface::registerVariable(const std::string& tableName, const std::string& name, lua_Number value) const
{
	// tableName.name = value
	lua_getglobal(luaState, tableName.c_str());
	setField(luaState, name.c_str(), value);

	// pop tableName
	lua_pop(luaState, 1);
}

void LuaScriptInterface::registerGlobalVariable(const std::string& name, lua_Number value) const
{
	// _G[name] = value
	lua_pushinteger(luaState, value);
	lua_setglobal(luaState, name.c_str());
}

void LuaScriptInterface::registerGlobalBoolean(const std::string& name, bool value) const
{
	// _G[name] = value
	pushBoolean(luaState, value);
	lua_setglobal(luaState, name.c_str());
}

int LuaScriptInterface::luaDoPlayerAddItem(lua_State* L)
{
	//doPlayerAddItem(cid, itemid, <optional: default: 1> count/subtype, <optional: default: 1> canDropOnMap)
	//doPlayerAddItem(cid, itemid, <optional: default: 1> count, <optional: default: 1> canDropOnMap, <optional: default: 1>subtype)
	auto player = getPlayer(L, 1);
	if (!player) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_PLAYER_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	uint16_t itemId = getNumber<uint16_t>(L, 2);
	int32_t count = getNumber<int32_t>(L, 3, 1);
	bool canDropOnMap = getBoolean(L, 4, true);
	uint16_t subType = getNumber<uint16_t>(L, 5, 1);

	const ItemType& it = Item::items[itemId];
	int32_t itemCount;

	auto parameters = lua_gettop(L);
	if (parameters > 4) {
		//subtype already supplied, count then is the amount
		itemCount = std::max<int32_t>(1, count);
	} else if (it.hasSubType()) {
		if (it.stackable) {
			itemCount = static_cast<int32_t>(std::ceil(static_cast<float>(count) / 100));
		} else {
			itemCount = 1;
		}
		subType = count;
	} else {
		itemCount = std::max<int32_t>(1, count);
	}

	while (itemCount > 0) {
		uint16_t stackCount = subType;
		if (it.stackable && stackCount > 100) {
			stackCount = 100;
		}

		auto newItem = Item::CreateItem(itemId, stackCount);
		if (!newItem) {
			reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		if (it.stackable) {
			subType -= stackCount;
		}

		ReturnValue ret = g_game.internalPlayerAddItem(player, newItem, canDropOnMap);
		if (ret != RETURNVALUE_NOERROR) {
			newItem.reset();
			pushBoolean(L, false);
			return 1;
		}

		if (--itemCount == 0) {
			const auto newItemLocation = newItem->getLocation();
			if (newItemLocation.tile or newItemLocation.player)
			{
				uint32_t uid = getScriptEnv()->addItem(newItem);
				lua_pushinteger(L, uid);
				return 1;
			} else {
				//stackable item stacked with existing object, newItem will be released
				pushBoolean(L, false);
				return 1;
			}
		}
	}

	pushBoolean(L, false);
	return 1;
}

int LuaScriptInterface::luaDebugPrint(lua_State* L)
{
	//debugPrint(text)
	reportErrorFunc(L, getString(L, -1));
	return 0;
}

int LuaScriptInterface::luaLogChannelCall(lua_State* L)
{
	// log.<channel>(message) -- via __call metamethod; arg 1 is the table itself
	auto channel = static_cast<BlackTek::Console::ChannelType>(lua_tointeger(L, lua_upvalueindex(1)));
	logToChannel(L, channel, BlackTek::Console::LogLevel::Info, 2);
	return 0;
}

int LuaScriptInterface::luaLogChannelWarn(lua_State* L)
{
	// log.<channel>.warn(message)
	auto channel = static_cast<BlackTek::Console::ChannelType>(lua_tointeger(L, lua_upvalueindex(1)));
	logToChannel(L, channel, BlackTek::Console::LogLevel::Warning, 1);
	return 0;
}

int LuaScriptInterface::luaLogChannelError(lua_State* L)
{
	// log.<channel>.error(message)
	auto channel = static_cast<BlackTek::Console::ChannelType>(lua_tointeger(L, lua_upvalueindex(1)));
	logToChannel(L, channel, BlackTek::Console::LogLevel::Error, 1);
	return 0;
}

int LuaScriptInterface::luaLogChannelDebug(lua_State* L)
{
	// log.<channel>.debug(message)
	auto channel = static_cast<BlackTek::Console::ChannelType>(lua_tointeger(L, lua_upvalueindex(1)));
	logToChannel(L, channel, BlackTek::Console::LogLevel::Debug, 1);
	return 0;
}

int LuaScriptInterface::luaLogStats(lua_State* L)
{
	// log.stats()
	lua_newtable(L);

	for (const auto& [luaKey, channel] : LOG_CHANNEL_KEYS)
	{
		auto stats = BlackTek::Console::GetChannelStats(channel);

		lua_newtable(L);
		setField(L, "written", stats.written);
		setField(L, "dropped", stats.dropped);

		lua_setfield(L, -2, luaKey);
	}

	return 1;
}

int LuaScriptInterface::luaLogTail(lua_State* L)
{
	// log.tail(channelName[, count])
	std::string channelName = getString(L, 1);
	uint16_t count = getNumber<uint16_t>(L, 2, 20);

	auto it = std::ranges::find_if(LOG_CHANNEL_KEYS, [&](const auto& entry) { return channelName == entry.first; });
	if (it == std::end(LOG_CHANNEL_KEYS))
	{
		lua_pushnil(L);
		return 1;
	}

	auto path = BlackTek::Console::GetChannelLogPath(it->second);
	if (not path)
	{
		lua_pushnil(L);
		return 1;
	}

	std::ifstream file(*path);
	if (not file.is_open())
	{
		pushString(L, std::string());
		return 1;
	}

	std::vector<std::string> lines;
	std::string line;
	while (std::getline(file, line))
	{
		lines.push_back(std::move(line));
	}

	size_t start = lines.size() > count ? lines.size() - count : 0;

	std::string result;
	for (size_t i = start; i < lines.size(); ++i)
	{
		result += lines[i];
		result += '\n';
	}

	pushString(L, result);
	return 1;
}

int LuaScriptInterface::luaGetWorldTime(lua_State* L)
{
	//getWorldTime()
	int16_t time = g_game.getWorldTime();
	lua_pushinteger(L, time);
	return 1;
}

int LuaScriptInterface::luaGetWorldLight(lua_State* L)
{
	//getWorldLight()
	LightInfo lightInfo = g_game.getWorldLightInfo();
	lua_pushinteger(L, lightInfo.level);
	lua_pushinteger(L, lightInfo.color);
	return 2;
}

int LuaScriptInterface::luaSetWorldLight(lua_State* L)
{
	//setWorldLight(level, color)
	if (g_config.GetBoolean(ConfigManager::DEFAULT_WORLD_LIGHT)) {
		pushBoolean(L, false);
		return 1;
	}

	LightInfo lightInfo;
	lightInfo.level = getNumber<uint8_t>(L, 1);
	lightInfo.color = getNumber<uint8_t>(L, 2);
	g_game.setWorldLightInfo(lightInfo);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaGetWorldUpTime(lua_State* L)
{
	//getWorldUpTime()
	uint64_t uptime = (OTSYS_TIME() - ProtocolStatus::start) / 1000;
	lua_pushinteger(L, uptime);
	return 1;
}

int LuaScriptInterface::luaGetSubTypeName(lua_State* L)
{
	// getSubTypeName(subType)
	int32_t subType = getNumber<int32_t>(L, 1);
	if (subType > 0) {
		pushString(L, Item::items[subType].name);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

bool LuaScriptInterface::getArea(lua_State* L, std::vector<uint32_t>& vec, uint32_t& rows)
{
	size_t columns = 0;
	lua_pushnil(L);
	for (rows = 0; lua_next(L, -2) != 0; ++rows) {
		if (!isTable(L, -1)) {
			return false;
		}

		const size_t rowBegin = vec.size();
		lua_pushnil(L);
		while (lua_next(L, -2) != 0) {
			if (!isNumber(L, -1)) {
				return false;
			}
			vec.push_back(getNumber<uint32_t>(L, -1));
			lua_pop(L, 1);
		}

		const size_t rowWidth = vec.size() - rowBegin;
		if (rowWidth == 0 or (rows != 0 and rowWidth != columns))
			return false;
		columns = rowWidth;

		lua_pop(L, 1);
	}

	lua_pop(L, 1);
	return (rows != 0);
}

int LuaScriptInterface::luaCreateCombatArea(lua_State* L)
{
	//createCombatArea( {area}, <optional> {extArea} )
	ScriptEnvironment* env = getScriptEnv();
	if (env->getScriptId() != EVENT_ID_LOADING) {
		reportErrorFunc(L, "This function can only be used while loading the script.");
		pushBoolean(L, false);
		return 1;
	}

	uint32_t areaId = g_luaEnvironment.createAreaObject(env->getScriptInterface());
	BlackTek::AreaCombat* area = g_luaEnvironment.getAreaObject(areaId);

	int parameters = lua_gettop(L);
	if (parameters >= 2) {
		uint32_t rowsExtArea;
		std::vector<uint32_t> vecExtArea;
		if (!isTable(L, 2) || !getArea(L, vecExtArea, rowsExtArea)) {
			reportErrorFunc(L, "Invalid extended area table.");
			pushBoolean(L, false);
			return 1;
		}
		area->setupExtArea(vecExtArea, rowsExtArea);
	}

	uint32_t rowsArea = 0;
	std::vector<uint32_t> vecArea;
	if (!isTable(L, 1) || !getArea(L, vecArea, rowsArea)) {
		reportErrorFunc(L, "Invalid area table.");
		pushBoolean(L, false);
		return 1;
	}

	area->setupArea(vecArea, rowsArea);
	lua_pushinteger(L, areaId);
	return 1;
}

int LuaScriptInterface::luaDoAreaCombat(lua_State* L)
{
	//doAreaCombat(cid, type, pos, area, min, max, effect[, origin = ORIGIN_SPELL[, blockArmor = false[, blockShield = false[, ignoreResistances = false]]]])
	const auto creature = getCreature(L, 1);
	if (not creature)
	{
		reportErrorFunc(L, "doAreaCombat requires a live caster.");
		pushBoolean(L, false);
		return 1;
	}

	const uint32_t areaId = getNumber<uint32_t>(L, 4);
	const auto* area = g_luaEnvironment.getAreaObject(areaId);
	if (areaId != 0 and not area)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_AREA_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}
	if (getBoolean(L, 11, false))
	{
		reportErrorFunc(L, "doAreaCombat: ignoreResistances is not supported by the current combat API.");
		pushBoolean(L, false);
		return 1;
	}

	using Combat = BlackTek::Combat;
	const auto combatType = getNumber<uint16_t>(L, 2);
	const int64_t amount = normal_random(getNumber<int32_t>(L, 5), getNumber<int32_t>(L, 6));
	auto strike = BlackTek::g_combat_registry.Create(combatType, static_cast<uint32_t>(std::abs(amount)));
	strike->SetImpactEffect(getNumber<uint8_t>(L, 7, CONST_ME_NONE));
	strike->setOrigin(getNumber<Combat::Origin>(L, 8, Combat::Origin::Spell));
	const bool isUtility = combatType == Combat::DamageType::Unknown or combatType == Combat::DamageType::Healing;
	strike->SetConfig(Combat::Config::Aggressive, not isUtility);
	strike->SetConfig(Combat::Config::IsUtility, isUtility);
	strike->SetConfig(Combat::Config::HealthTarget, combatType == Combat::DamageType::Healing);
	strike->SetConfig(Combat::Config::BlockedByArmor, getBoolean(L, 9, false));
	strike->SetConfig(Combat::Config::BlockedByDefense, getBoolean(L, 10, false));
	if (area)
		strike->setArea(std::make_unique<BlackTek::AreaCombat>(*area));
	strike->execute(creature, getPosition(L, 3));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDoTargetCombat(lua_State* L)
{
	// doTargetCombat(cid, target, type, min, max, effect[, origin = ORIGIN_SPELL[, blockArmor = false[, blockShield = false]]])
	auto creature = getCreature(L, 1);
	if (not creature and (not isNumber(L, 1) or getNumber<uint32_t>(L, 1) != 0))
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	auto target = getCreature(L, 2);
	if (not target)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	const uint16_t combatType = static_cast<uint16_t>(getNumber<CombatType_t>(L, 3));
	const int32_t minDmg      = getNumber<int32_t>(L, 4);
	const int32_t maxDmg      = getNumber<int32_t>(L, 5);
	const uint8_t effect      = getNumber<uint8_t>(L, 6, CONST_ME_NONE);
	const bool blockArmor     = getBoolean(L, 8, false);
	const bool blockShield    = getBoolean(L, 9, false);

	auto strike = BlackTek::g_combat_registry.Create(
		combatType,
		static_cast<uint32_t>(std::abs(normal_random(minDmg, maxDmg)))
	);
	strike->SetImpactEffect(effect);
	strike->setOrigin(getNumber<BlackTek::Combat::Origin>(L, 7, BlackTek::Combat::Origin::Spell));
	using DamageType = BlackTek::Combat::DamageType;
	const bool isUtility = combatType == DamageType::Unknown or combatType == DamageType::Healing;
	strike->SetConfig(BlackTek::Combat::Config::Aggressive, not isUtility);
	strike->SetConfig(BlackTek::Combat::Config::IsUtility, isUtility);
	strike->SetConfig(BlackTek::Combat::Config::HealthTarget, combatType == DamageType::Healing);
	if (blockArmor)
		strike->SetConfig(BlackTek::Combat::Config::BlockedByArmor);
	if (blockShield)
		strike->SetConfig(BlackTek::Combat::Config::BlockedByDefense);

	strike->strike_target(creature, target);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDoChallengeCreature(lua_State* L)
{
	//doChallengeCreature(cid, target[, force = false[, durationMs = 8000]])
	auto creature = getCreature(L, 1);
	if (!creature) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	auto target = getCreature(L, 2);
	if (!target) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	const bool force = getBoolean(L, 3, false);
	const uint32_t durationMs = getNumber<uint32_t>(L, 4, 8000);
	pushBoolean(L, target->challengeCreature(creature, force, durationMs));
	return 1;
}

int LuaScriptInterface::luaIsValidUID(lua_State* L)
{
	//isValidUID(uid)
	pushBoolean(L, static_cast<bool>(getScriptEnv()->getGameModelByUID(getNumber<uint32_t>(L, -1))));
	return 1;
}

int LuaScriptInterface::luaIsDepot(lua_State* L)
{
	//isDepot(uid)
	auto container = getScriptEnv()->getContainerByUID(getNumber<uint32_t>(L, -1));
	pushBoolean(L, container and container->isDepotLocker());
	return 1;
}

int LuaScriptInterface::luaIsMoveable(lua_State* L)
{
	//isMoveable(uid)
	//isMovable(uid)
	auto thing = getScriptEnv()->getGameModelByUID(getNumber<uint32_t>(L, -1));

	bool creatureIsPushable = false;
	if (thing.creature)
	{
		switch (thing.creature->getCreatureSubType())
		{
			case CreatureSubType::Player:
				creatureIsPushable = std::static_pointer_cast<Player>(thing.creature)->isPushable();
				break;
			case CreatureSubType::Monster:
				creatureIsPushable = std::static_pointer_cast<Monster>(thing.creature)->isPushable();
				break;
			case CreatureSubType::Npc:
				creatureIsPushable = std::static_pointer_cast<Npc>(thing.creature)->isPushable();
				break;
			default:
				break;
		}
	}

	pushBoolean(L, creatureIsPushable or (thing.item and thing.item->isPushable()));
	return 1;
}

int LuaScriptInterface::luaGetDepotId(lua_State* L)
{
	//getDepotId(uid)
	uint32_t uid = getNumber<uint32_t>(L, -1);

	auto container = getScriptEnv()->getContainerByUID(uid);
	if (!container) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CONTAINER_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	if (not container->isDepotLocker())
	{
		reportErrorFunc(L, "Depot not found");
		pushBoolean(L, false);
		return 1;
	}

	lua_pushinteger(L, container->getDepotId());
	return 1;
}

int LuaScriptInterface::luaAddEvent(lua_State* L)
{
	//addEvent(callback, delay, ...)
	int parameters = lua_gettop(L);
	if (parameters < 2) {
		reportErrorFunc(L, fmt::format("Not enough parameters: {:d}.", parameters));
		pushBoolean(L, false);
		return 1;
	}

	if (!isFunction(L, 1)) {
		reportErrorFunc(L, "callback parameter should be a function.");
		pushBoolean(L, false);
		return 1;
	}

	if (!isNumber(L, 2)) {
		reportErrorFunc(L, "delay parameter should be a number.");
		pushBoolean(L, false);
		return 1;
	}

	if (g_config.GetBoolean(ConfigManager::WARN_UNSAFE_SCRIPTS) || g_config.GetBoolean(ConfigManager::CONVERT_UNSAFE_SCRIPTS)) {
		std::vector<std::pair<int32_t, LuaDataType>> indexes;
		for (int i = 3; i <= parameters; ++i) {
			if (lua_getmetatable(L, i) == 0) {
				continue;
			}
			lua_rawgeti(L, -1, 't');

			LuaDataType type = getNumber<LuaDataType>(L, -1);
			if (type != LuaData_Unknown && type != LuaData_Tile) {
				indexes.push_back({i, type});
			}
			lua_pop(L, 2);
		}

		if (!indexes.empty()) {
			if (g_config.GetBoolean(ConfigManager::WARN_UNSAFE_SCRIPTS)) {
				bool plural = indexes.size() > 1;

				std::string warningString = "Argument";
				if (plural) {
					warningString += 's';
				}

				for (const auto& entry : indexes) {
					if (entry == indexes.front()) {
						warningString += ' ';
					} else if (entry == indexes.back()) {
						warningString += " and ";
					} else {
						warningString += ", ";
					}
					warningString += '#';
					warningString += std::to_string(entry.first);
				}

				if (plural) {
					warningString += " are unsafe";
				} else {
					warningString += " is unsafe";
				}

				reportErrorFunc(L, warningString);
			}

			if (g_config.GetBoolean(ConfigManager::CONVERT_UNSAFE_SCRIPTS)) {
				for (const auto& entry : indexes) {
					switch (entry.second) {
						case LuaData_Item:
						case LuaData_Container:
						case LuaData_Teleport: {
							lua_getglobal(L, "Item");
							lua_getfield(L, -1, "getUniqueId");
							break;
						}
						case LuaData_Player:
						case LuaData_Monster:
						case LuaData_Npc: {
							lua_getglobal(L, "Creature");
							lua_getfield(L, -1, "getId");
							break;
						}
						default:
							break;
					}
					lua_replace(L, -2);
					lua_pushvalue(L, entry.first);
					lua_call(L, 1, 1);
					lua_replace(L, entry.first);
				}
			}
		}
	}

	LuaTimerEventDesc eventDesc;
	eventDesc.parameters.reserve(parameters - 2); // safe to use -2 since we garanteed that there is at least two parameters
	for (int i = 0; i < parameters - 2; ++i) {
		eventDesc.parameters.push_back(luaL_ref(L, LUA_REGISTRYINDEX));
	}

	uint32_t delay = std::max<uint32_t>(100, getNumber<uint32_t>(L, 2));
	lua_pop(L, 1);

	eventDesc.function = luaL_ref(L, LUA_REGISTRYINDEX);
	eventDesc.scriptId = getScriptEnv()->getScriptId();

	auto& lastTimerEventId = g_luaEnvironment.lastEventTimerId;
	eventDesc.eventId = g_scheduler.addEvent(createSchedulerTask(delay, [=]() { g_luaEnvironment.executeTimerEvent(lastTimerEventId); }));

	g_luaEnvironment.timerEvents.emplace(lastTimerEventId, std::move(eventDesc));
	lua_pushinteger(L, lastTimerEventId++);
	return 1;
}

int LuaScriptInterface::luaStopEvent(lua_State* L)
{
	//stopEvent(eventid)
	uint32_t eventId = getNumber<uint32_t>(L, 1);

	auto& timerEvents = g_luaEnvironment.timerEvents;
	auto it = timerEvents.find(eventId);
	if (it == timerEvents.end()) {
		pushBoolean(L, false);
		return 1;
	}

	LuaTimerEventDesc timerEventDesc = std::move(it->second);
	timerEvents.erase(it);

	g_scheduler.stopEvent(timerEventDesc.eventId);
	luaL_unref(L, LUA_REGISTRYINDEX, timerEventDesc.function);

	for (auto parameter : timerEventDesc.parameters) {
		luaL_unref(L, LUA_REGISTRYINDEX, parameter);
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaSaveServer(lua_State* L)
{
	g_globalEvents->save();
	g_game.saveGameState();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCleanMap(lua_State* L)
{
	lua_pushinteger(L, g_game.map.clean());
	return 1;
}

int LuaScriptInterface::luaIsInWar(lua_State* L)
{
	//isInWar(cid, target)
	auto player = getPlayer(L, 1);
	if (!player) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_PLAYER_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	auto targetPlayer = getPlayer(L, 2);
	if (!targetPlayer) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_PLAYER_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	pushBoolean(L, player->isInWar(targetPlayer));
	return 1;
}

int LuaScriptInterface::luaGetWaypointPositionByName(lua_State* L)
{
	//getWaypointPositionByName(name)
	auto& waypoints = g_game.map.waypoints;

	if (const auto it = waypoints.find(getString(L, -1)); it != waypoints.end()) {
		pushPosition(L, it->second);
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int LuaScriptInterface::luaSendChannelMessage(lua_State* L)
{
	//sendChannelMessage(channelId, type, message)
	uint32_t channelId = getNumber<uint32_t>(L, 1);
	ChatChannel* channel = g_chat->getChannelById(channelId);
	if (!channel) {
		pushBoolean(L, false);
		return 1;
	}

	SpeakClasses type = getNumber<SpeakClasses>(L, 2);
	std::string message = getString(L, 3);
	channel->sendToAll(message, type);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaSendGuildChannelMessage(lua_State* L)
{
	//sendGuildChannelMessage(guildId, type, message)
	uint32_t guildId = getNumber<uint32_t>(L, 1);
	ChatChannel* channel = g_chat->getGuildChannelById(guildId);
	if (!channel) {
		pushBoolean(L, false);
		return 1;
	}

	SpeakClasses type = getNumber<SpeakClasses>(L, 2);
	std::string message = getString(L, 3);
	channel->sendToAll(message, type);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaIsScriptsInterface(lua_State* L)
{
	//isScriptsInterface()
	if (getScriptEnv()->getScriptInterface() == &g_scripts->getScriptInterface()) {
		pushBoolean(L, true);
	} else {
		reportErrorFunc(L, "EventCallback: can only be called inside (data/scripts/)");
		pushBoolean(L, false);
	}
	return 1;
}

std::string LuaScriptInterface::escapeString(const std::string& string)
{
	std::string s = string;
	replaceString(s, "\\", "\\\\");
	replaceString(s, "\"", "\\\"");
	replaceString(s, "'", "\\'");
	replaceString(s, "[[", "\\[[");
	return s;
}

#ifndef LUAJIT_VERSION
const luaL_Reg LuaScriptInterface::luaBitReg[] = {
	//{"tobit", LuaScriptInterface::luaBitToBit},
	{"bnot", LuaScriptInterface::luaBitNot},
	{"band", LuaScriptInterface::luaBitAnd},
	{"bor", LuaScriptInterface::luaBitOr},
	{"bxor", LuaScriptInterface::luaBitXor},
	{"lshift", LuaScriptInterface::luaBitLeftShift},
	{"rshift", LuaScriptInterface::luaBitRightShift},
	//{"arshift", LuaScriptInterface::luaBitArithmeticalRightShift},
	//{"rol", LuaScriptInterface::luaBitRotateLeft},
	//{"ror", LuaScriptInterface::luaBitRotateRight},
	//{"bswap", LuaScriptInterface::luaBitSwapEndian},
	//{"tohex", LuaScriptInterface::luaBitToHex},
	{nullptr, nullptr}
};

int LuaScriptInterface::luaBitNot(lua_State* L)
{
	lua_pushnumber(L, ~getNumber<uint32_t>(L, -1));
	return 1;
}

#define MULTIOP(name, op) \
int LuaScriptInterface::luaBit##name(lua_State* L) \
{ \
	int n = lua_gettop(L); \
	uint32_t w = getNumber<uint32_t>(L, -1); \
	for (int i = 1; i < n; ++i) \
		w op getNumber<uint32_t>(L, i); \
	lua_pushnumber(L, w); \
	return 1; \
}

MULTIOP(And, &= )
MULTIOP(Or, |= )
MULTIOP(Xor, ^= )

#define SHIFTOP(name, op) \
int LuaScriptInterface::luaBit##name(lua_State* L) \
{ \
	uint32_t n1 = getNumber<uint32_t>(L, 1), n2 = getNumber<uint32_t>(L, 2); \
	lua_pushnumber(L, (n1 op n2)); \
	return 1; \
}

SHIFTOP(LeftShift, << )
SHIFTOP(RightShift, >> )
#endif

const luaL_Reg LuaScriptInterface::luaConfigManagerTable[] = {
	{"getString", LuaScriptInterface::luaConfigManagerGetString},
	{"getNumber", LuaScriptInterface::luaConfigManagerGetNumber},
	{"getBoolean", LuaScriptInterface::luaConfigManagerGetBoolean},
	{nullptr, nullptr}
};

int LuaScriptInterface::luaConfigManagerGetString(lua_State* L)
{
	pushString(L, g_config.GetString(getNumber<ConfigManager::StringConfig>(L, -1)));
	return 1;
}
// may need a new one of these for ints, same for registerGlobal methods
int LuaScriptInterface::luaConfigManagerGetNumber(lua_State* L)
{
	lua_pushnumber(L, g_config.GetNumber(getNumber<ConfigManager::IntegerConfig>(L, -1)));
	return 1;
}

int LuaScriptInterface::luaConfigManagerGetBoolean(lua_State* L)
{
	pushBoolean(L, g_config.GetBoolean(getNumber<ConfigManager::BooleanConfig>(L, -1)));
	return 1;
}

const luaL_Reg LuaScriptInterface::luaDatabaseTable[] = {
	{"query", LuaScriptInterface::luaDatabaseExecute},
	{"asyncQuery", LuaScriptInterface::luaDatabaseAsyncExecute},
	{"storeQuery", LuaScriptInterface::luaDatabaseStoreQuery},
	{"asyncStoreQuery", LuaScriptInterface::luaDatabaseAsyncStoreQuery},
	{"escapeString", LuaScriptInterface::luaDatabaseEscapeString},
	{"escapeBlob", LuaScriptInterface::luaDatabaseEscapeBlob},
	{"lastInsertId", LuaScriptInterface::luaDatabaseLastInsertId},
	{"tableExists", LuaScriptInterface::luaDatabaseTableExists},
	{nullptr, nullptr}
};

int LuaScriptInterface::luaDatabaseExecute(lua_State* L)
{
	pushBoolean(L, Database::getInstance().executeQuery(getString(L, -1)));
	return 1;
}

int LuaScriptInterface::luaDatabaseAsyncExecute(lua_State* L)
{
	std::function<void(DBResult_ptr, bool)> callback;
	if (lua_gettop(L) > 1) {
		int32_t ref = luaL_ref(L, LUA_REGISTRYINDEX);
		auto scriptId = getScriptEnv()->getScriptId();
		callback = [ref, scriptId](DBResult_ptr, bool success) {
			lua_State* luaState = g_luaEnvironment.getLuaState();
			if (!luaState) {
				return;
			}

			if (!LuaScriptInterface::reserveScriptEnv()) {
				luaL_unref(luaState, LUA_REGISTRYINDEX, ref);
				return;
			}

			lua_rawgeti(luaState, LUA_REGISTRYINDEX, ref);
			pushBoolean(luaState, success);
			auto env = getScriptEnv();
			env->setScriptId(scriptId, &g_luaEnvironment);
			g_luaEnvironment.callFunction(1);

			luaL_unref(luaState, LUA_REGISTRYINDEX, ref);
		};
	}
	g_databaseTasks.addTask(getString(L, -1), callback);
	return 0;
}

int LuaScriptInterface::luaDatabaseStoreQuery(lua_State* L)
{
	if (DBResult_ptr res = Database::getInstance().storeQuery(getString(L, -1))) {
		lua_pushinteger(L, ScriptEnvironment::addResult(res, tryGetScriptEnv()));
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int LuaScriptInterface::luaDatabaseAsyncStoreQuery(lua_State* L)
{
	std::function<void(DBResult_ptr, bool)> callback;
	if (lua_gettop(L) > 1) {
		int32_t ref = luaL_ref(L, LUA_REGISTRYINDEX);
		auto scriptId = getScriptEnv()->getScriptId();
		callback = [ref, scriptId](const DBResult_ptr& result, bool) {
			lua_State* luaState = g_luaEnvironment.getLuaState();
			if (!luaState) {
				return;
			}

			if (!LuaScriptInterface::reserveScriptEnv()) {
				luaL_unref(luaState, LUA_REGISTRYINDEX, ref);
				return;
			}

			auto env = getScriptEnv();
			env->setScriptId(scriptId, &g_luaEnvironment);

			lua_rawgeti(luaState, LUA_REGISTRYINDEX, ref);
			if (result) {
				lua_pushinteger(luaState, ScriptEnvironment::addResult(result, env));
			} else {
				pushBoolean(luaState, false);
			}
			g_luaEnvironment.callFunction(1);

			luaL_unref(luaState, LUA_REGISTRYINDEX, ref);
		};
	}
	g_databaseTasks.addTask(getString(L, -1), callback, true);
	return 0;
}

int LuaScriptInterface::luaDatabaseEscapeString(lua_State* L)
{
	pushString(L, Database::getInstance().escapeString(getString(L, -1)));
	return 1;
}

int LuaScriptInterface::luaDatabaseEscapeBlob(lua_State* L)
{
	const std::string data = getString(L, 1);
	const double requestedLength = lua_tonumber(L, 2);
	const size_t maxLength = std::min<size_t>(data.size(), std::numeric_limits<uint32_t>::max());

	if (not (requestedLength >= 0.0 and requestedLength <= static_cast<double>(maxLength)))
	{
		reportErrorFunc(L, fmt::format("Argument 2 ({}) is outside the valid length range [0, {}] for the given string.", requestedLength, maxLength));
		pushBoolean(L, false);
		return 1;
	}

	pushString(L, Database::getInstance().escapeBlob(data.data(), static_cast<uint32_t>(requestedLength)));
	return 1;
}

int LuaScriptInterface::luaDatabaseLastInsertId(lua_State* L)
{
	lua_pushinteger(L, Database::getInstance().getLastInsertId());
	return 1;
}

int LuaScriptInterface::luaDatabaseTableExists(lua_State* L)
{
	pushBoolean(L, DatabaseManager::tableExists(getString(L, -1)));
	return 1;
}

const luaL_Reg LuaScriptInterface::luaResultTable[] = {
	{"getNumber", LuaScriptInterface::luaResultGetNumber},
	{"getString", LuaScriptInterface::luaResultGetString},
	{"getStream", LuaScriptInterface::luaResultGetStream},
	{"next", LuaScriptInterface::luaResultNext},
	{"free", LuaScriptInterface::luaResultFree},
	{nullptr, nullptr}
};

int LuaScriptInterface::luaResultGetNumber(lua_State* L)
{
	DBResult_ptr res = ScriptEnvironment::getResultByID(getNumber<uint32_t>(L, 1));
	if (!res) {
		pushBoolean(L, false);
		return 1;
	}

	const std::string& s = getString(L, 2);
	lua_pushinteger(L, res->getNumber<int64_t>(s));
	return 1;
}

int LuaScriptInterface::luaResultGetString(lua_State* L)
{
	DBResult_ptr res = ScriptEnvironment::getResultByID(getNumber<uint32_t>(L, 1));
	if (!res) {
		pushBoolean(L, false);
		return 1;
	}

	const std::string& s = getString(L, 2);
	pushString(L, res->getString(s));
	return 1;
}

int LuaScriptInterface::luaResultGetStream(lua_State* L)
{
	DBResult_ptr res = ScriptEnvironment::getResultByID(getNumber<uint32_t>(L, 1));
	if (!res) {
		pushBoolean(L, false);
		return 1;
	}

	auto stream = res->getString(getString(L, 2));
	lua_pushlstring(L, stream.data(), stream.size());
	lua_pushinteger(L, stream.size());
	return 2;
}

int LuaScriptInterface::luaResultNext(lua_State* L)
{
	DBResult_ptr res = ScriptEnvironment::getResultByID(getNumber<uint32_t>(L, -1));
	if (!res) {
		pushBoolean(L, false);
		return 1;
	}

	pushBoolean(L, res->next());
	return 1;
}

int LuaScriptInterface::luaResultFree(lua_State* L)
{
	pushBoolean(L, ScriptEnvironment::removeResult(getNumber<uint32_t>(L, -1)));
	return 1;
}

// Userdata
int LuaScriptInterface::luaUserdataCompare(lua_State* L)
{
	// userdataA == userdataB
	pushBoolean(L, getUserdata<void>(L, 1) == getUserdata<void>(L, 2));
	return 1;
}

// _G
int LuaScriptInterface::luaIsType(lua_State* L)
{
	// isType(derived, base)
	if (lua_gettop(L) < 2)
	{
		pushBoolean(L, false);
		return 1;
	}

	if (not lua_getmetatable(L, 1))
	{
		pushBoolean(L, false);
		return 1;
	}
	const int mtDerived = lua_gettop(L);

	if (not lua_getmetatable(L, 2))
	{
		lua_pop(L, 1);
		pushBoolean(L, false);
		return 1;
	}
	const int mtBase = lua_gettop(L);

	lua_rawgeti(L, mtDerived, 'p');
	const auto parentsDerived = getNumber<uint_fast8_t>(L, -1);
	lua_pop(L, 1);

	lua_rawgeti(L, mtBase, 'p');
	const auto parentsBase = getNumber<uint_fast8_t>(L, -1);
	lua_pop(L, 1);

	lua_rawgeti(L, mtBase, 'h');
	const auto hashBase = getNumber<size_t>(L, -1);
	lua_pop(L, 1);

	if (parentsDerived < parentsBase)
	{
		lua_pop(L, 2);
		pushBoolean(L, false);
		return 1;
	}

	for (uint_fast8_t i = parentsBase; i < parentsDerived; ++i)
	{
		lua_getfield(L, mtDerived, "__index");
		if (not lua_istable(L, -1))
		{
			lua_pop(L, 3);
			pushBoolean(L, false);
			return 1;
		}
		lua_replace(L, mtDerived);
	}

	lua_rawgeti(L, mtDerived, 'h');
	const auto hashDerived = getNumber<size_t>(L, -1);
	lua_pop(L, 3);

	pushBoolean(L, hashDerived != 0 and hashDerived == hashBase);
	return 1;
}

int LuaScriptInterface::luaRawGetMetatable(lua_State* L)
{
	// rawgetmetatable(metatableName)
	luaL_getmetatable(L, getString(L, 1).c_str());
	return 1;
}

// os
int LuaScriptInterface::luaSystemTime(lua_State* L)
{
	// os.mtime()
	lua_pushinteger(L, OTSYS_TIME_WALL());
	return 1;
}

// table
int LuaScriptInterface::luaTableCreate(lua_State* L)
{
	// table.create(arrayLength, keyLength)
	lua_createtable(L, getNumber<int32_t>(L, 1), getNumber<int32_t>(L, 2));
	return 1;
}

int LuaScriptInterface::luaTablePack(lua_State* L)
{
	// table.pack(...)
	int i;
	int n = lua_gettop(L); /* number of elements to pack */
	lua_createtable(L, n, 1); /* create result table */
	lua_insert(L, 1); /* put it at index 1 */
	for (i = n; i >= 1; i--) { /* assign elements */
		lua_rawseti(L, 1, i);
	}
	if (luaL_callmeta(L, -1, "__index") != 0) {
		lua_replace(L, -2);
	}
	lua_pushinteger(L, n);
	lua_setfield(L, 1, "n"); /* t.n = number of elements */
	return 1; /* return table */
}

// DB Insert
int LuaScriptInterface::luaDBInsertCreate(lua_State* L)
{
	// DBInsert(query)
	if (isString(L, 2)) {
		pushUserdata<DBInsert>(L, new DBInsert(getString(L, 2)));
		setMetatable(L, -1, "DBInsert");
	}
	else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaDBInsertDelete(lua_State* L)
{
	DBInsert** insertPtr = getRawUserdata<DBInsert>(L, 1);
	if (insertPtr && *insertPtr) {
		delete* insertPtr;
		*insertPtr = nullptr;
	}
	return 0;
}

int LuaScriptInterface::luaDBInsertAddRow(lua_State* L)
{
	// insert:addRow(row)
	DBInsert* insert = getUserdata<DBInsert>(L, 1);
	if (insert) {
		pushBoolean(L, insert->addRow(getString(L, 2)));
	}
	else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaDBInsertExecute(lua_State* L)
{
	// insert:execute()
	DBInsert* insert = getUserdata<DBInsert>(L, 1);
	if (insert) {
		pushBoolean(L, insert->execute());
	}
	else {
		lua_pushnil(L);
	}
	return 1;
}

// DB Transaction
int LuaScriptInterface::luaDBTransactionCreate(lua_State* L)
{
	// DBTransaction()
	pushUserdata<DBTransaction>(L, new DBTransaction);
	setMetatable(L, -1, "DBTransaction");
	return 1;
}

int LuaScriptInterface::luaDBTransactionBegin(lua_State* L)
{
	// transaction:begin()
	DBTransaction* transaction = getUserdata<DBTransaction>(L, 1);
	if (transaction) {
		pushBoolean(L, transaction->begin());
	}
	else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaDBTransactionCommit(lua_State* L)
{
	// transaction:commit()
	DBTransaction* transaction = getUserdata<DBTransaction>(L, 1);
	if (transaction) {
		pushBoolean(L, transaction->commit());
	}
	else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaDBTransactionDelete(lua_State* L)
{
	DBTransaction** transactionPtr = getRawUserdata<DBTransaction>(L, 1);
	if (transactionPtr && *transactionPtr) {
		delete* transactionPtr;
		*transactionPtr = nullptr;
	}
	return 0;
}

// Game
int LuaScriptInterface::luaGameGetSpectators(lua_State* L)
{
	// Game.getSpectators(position[, multifloor = false[, onlyPlayer = false[, minRangeX = 0[, maxRangeX = 0[, minRangeY = 0[, maxRangeY = 0]]]]]])
	const Position& position = getPosition(L, 1);
	bool multifloor = getBoolean(L, 2, false);
	bool onlyPlayers = getBoolean(L, 3, false);
	int32_t minRangeX = getNumber<int32_t>(L, 4, 0);
	int32_t maxRangeX = getNumber<int32_t>(L, 5, 0);
	int32_t minRangeY = getNumber<int32_t>(L, 6, 0);
	int32_t maxRangeY = getNumber<int32_t>(L, 7, 0);

	SpectatorVec spectators;
	g_game.map.getSpectators(spectators, position, multifloor, onlyPlayers, minRangeX, maxRangeX, minRangeY, maxRangeY);

	lua_createtable(L, spectators.size(), 0);

	int index = 0;
	for (const auto& creature : spectators) {
		pushSharedPtr(L, creature);
		setCreatureMetatable(L, -1, creature);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaGameGetPlayers(lua_State* L)
{
	// Game.getPlayers()
	lua_createtable(L, g_game.getPlayersOnline(), 0);

	int index = 0;
	for (const auto& val : g_game.getPlayers() | std::views::values) {
		pushSharedPtr(L, val);
		setMetatable(L, -1, "Player");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaGameGetNpcs(lua_State* L)
{
	// Game.getNpcs()
	lua_createtable(L, g_game.getNpcsOnline(), 0);

	int index = 0;
	for (const auto& val : g_game.getNpcs() | std::views::values) {
		pushSharedPtr(L, val);
		setMetatable(L, -1, "Npc");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaGameGetMonsters(lua_State* L)
{
	// Game.getMonsters()
	lua_createtable(L, g_game.getMonstersOnline(), 0);

	int index = 0;
	for (const auto& val : g_game.getMonsters() | std::views::values) {
		pushSharedPtr(L, val);
		setMetatable(L, -1, "Monster");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaGameLoadMap(lua_State* L)
{
	// Game.loadMap(path)
	const std::string& path = getString(L, 1);
	g_dispatcher.addTask(createTask([path]() {
		try {
			g_game.loadMap(path);
		} catch (const std::exception& e) {
			// FIXME: Should only catch some exceptions
			std::cout << "[Error - LuaScriptInterface::luaGameLoadMap] Failed to load map: "
				<< e.what() << std::endl;
		}
	}));
	return 0;
}

int LuaScriptInterface::luaGameGetExperienceStage(lua_State* L)
{
	// Game.getExperienceStage(level)
	float level = getNumber<float>(L, 1);
	lua_pushnumber(L, g_config.GetExperienceStage(level));
	return 1;
}

int LuaScriptInterface::luaGameGetExperienceForLevel(lua_State* L)
{
	// Game.getExperienceForLevel(level)
	const uint32_t level = getNumber<uint32_t>(L, 1);
	if (level == 0) {
		lua_pushinteger(L, 0);
	} else {
		lua_pushinteger(L, Player::getExpForLevel(level));
	}
	return 1;
}

int LuaScriptInterface::luaGameGetMonsterCount(lua_State* L)
{
	// Game.getMonsterCount()
	lua_pushinteger(L, g_game.getMonstersOnline());
	return 1;
}

int LuaScriptInterface::luaGameGetPlayerCount(lua_State* L)
{
	// Game.getPlayerCount()
	lua_pushinteger(L, g_game.getPlayersOnline());
	return 1;
}

int LuaScriptInterface::luaGameGetNpcCount(lua_State* L)
{
	// Game.getNpcCount()
	lua_pushinteger(L, g_game.getNpcsOnline());
	return 1;
}

int LuaScriptInterface::luaGameGetMonsterTypes(lua_State* L)
{
	// Game.getMonsterTypes()
	auto& type = g_monsters.monsters;
	lua_createtable(L, type.size(), 0);

	for (auto& mType : type) {
		pushUserdata<MonsterType>(L, &mType.second);
		setMetatable(L, -1, "MonsterType");
		lua_setfield(L, -2, mType.first.c_str());
	}
	return 1;
}

int LuaScriptInterface::luaGameGetCurrencyItems(lua_State* L)
{
	// Game.getCurrencyItems()
	const auto& currencyItems = Item::items.currencyItems;
	size_t size = currencyItems.size();
	lua_createtable(L, size, 0);

	for (const auto& val : currencyItems | std::views::values) {
		const ItemType& itemType = Item::items[val];
		pushUserdata<const ItemType>(L, &itemType);
		setMetatable(L, -1, "ItemType");
		lua_rawseti(L, -2, size--);
	}
	return 1;
}

int LuaScriptInterface::luaGameGetTowns(lua_State* L)
{
	// Game.getTowns()
	const auto& towns = g_game.map.towns.getTowns();
	lua_createtable(L, towns.size(), 0);

	int index = 0;
	for (auto val : towns | std::views::values) {
		pushUserdata<Town>(L, val);
		setMetatable(L, -1, "Town");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaGameGetHouses(lua_State* L)
{
	// Game.getHouses()
	const auto& houses = g_game.map.houses.getHouses();
	lua_createtable(L, houses.size(), 0);

	int index = 0;
	for (auto val : houses | std::views::values) {
		pushUserdata<House>(L, val);
		setMetatable(L, -1, "House");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}
int LuaScriptInterface::luaGameGetOutfits(lua_State* L)
{
	// Game.getOutfits(playerSex)
	if (!isNumber(L, 1)) {
		lua_pushnil(L);
		return 1;
	}

	PlayerSex_t playerSex = getNumber<PlayerSex_t>(L, 1);
	if (playerSex > PLAYERSEX_LAST) {
		lua_pushnil(L);
		return 1;
	}

	const auto& outfits = Outfits::getInstance().getOutfits(playerSex);
	lua_createtable(L, outfits.size(), 0);

	int index = 0;
	for (const auto& outfit : outfits) {
		pushOutfit(L, &outfit);
		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaGameGetMounts(lua_State* L)
{
	// Game.getMounts()
	const auto& mounts = g_game.mounts.getMounts();
	lua_createtable(L, mounts.size(), 0);
	int index = 0;
	for (const auto& mount : mounts) {
		pushMount(L, &mount);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaGameGetVocations(lua_State* L)
{
	// Game.getVocations()
	const auto& vocations = g_vocations.getVocations();
	lua_createtable(L, vocations.size(), 0);

	int index = 0;
	for (const auto& [id, vocation] : vocations) {
		pushUserdata<const Vocation>(L, &vocation);
		setMetatable(L, -1, "Vocation");
		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaGameGetGameState(lua_State* L)
{
	// Game.getGameState()
	lua_pushinteger(L, g_game.getGameState());
	return 1;
}

int LuaScriptInterface::luaGameSetGameState(lua_State* L)
{
	// Game.setGameState(state)
	GameState_t state = getNumber<GameState_t>(L, 1);
	g_game.setGameState(state);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaGameGetWorldType(lua_State* L)
{
	// Game.getWorldType()
	lua_pushinteger(L, g_game.getWorldType());
	return 1;
}

int LuaScriptInterface::luaGameSetWorldType(lua_State* L)
{
	// Game.setWorldType(type)
	WorldType_t type = getNumber<WorldType_t>(L, 1);
	g_game.setWorldType(type);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaGameGetReturnMessage(lua_State* L)
{
	// Game.getReturnMessage(value)
	ReturnValue value = getNumber<ReturnValue>(L, 1);
	pushString(L, getReturnMessage(value));
	return 1;
}

int LuaScriptInterface::luaGameGetItemAttributeByName(lua_State* L)
{
	// Game.getItemAttributeByName(name)
	lua_pushinteger(L, stringToItemAttribute(getString(L, 1)));
	return 1;
}

int LuaScriptInterface::luaGameCreateItem(lua_State* L)
{
	// Game.createItem(itemId[, count[, position]])
	uint16_t count = getNumber<uint16_t>(L, 2, 1);
	uint16_t id;
	if (isNumber(L, 1)) {
		id = getNumber<uint16_t>(L, 1);
	} else {
		id = Item::items.getItemIdByName(getString(L, 1));
		if (id == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	const ItemType& it = Item::items[id];
	if (it.stackable) {
		count = std::min<uint16_t>(count, 100);
	}

	auto item = Item::CreateItem(id, count);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) >= 3) {
		const Position& position = getPosition(L, 3);
		TilePtr tile = g_game.map.getTile(position);
		if (!tile) {
			item.reset();
			lua_pushnil(L);
			return 1;
		}

		g_game.internalAddItem({ .tile = tile }, item, INDEX_ANYWHERE, FLAG_NOLIMIT);
	} else {
		getScriptEnv()->addTempItem(item);
		item->setScriptDetached();
	}

	pushSharedPtr(L, item);
	setItemMetatable(L, -1, item);
	return 1;
}

int LuaScriptInterface::luaGameCreateContainer(lua_State* L)
{
	// Game.createContainer(itemId, size[, position])
	uint16_t size = getNumber<uint16_t>(L, 2);
	uint16_t id;
	if (isNumber(L, 1)) {
		id = getNumber<uint16_t>(L, 1);
	} else {
		id = Item::items.getItemIdByName(getString(L, 1));
		if (id == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	auto containerItem = Item::CreateContainerItem(id, size);
	if (not containerItem)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) >= 3) {
		const Position& position = getPosition(L, 3);
		TilePtr tile = g_game.map.getTile(position);
		if (!tile) {
			containerItem.reset();
			lua_pushnil(L);
			return 1;
		}

		g_game.internalAddItem({ .tile = tile }, containerItem, INDEX_ANYWHERE, FLAG_NOLIMIT);
	} else {
		getScriptEnv()->addTempItem(containerItem);
		containerItem->setScriptDetached();
	}

	pushSharedPtr(L, containerItem);
	setItemMetatable(L, -1, containerItem);
	return 1;
}

int LuaScriptInterface::luaGameCreateMonster(lua_State* L)
{
	// Game.createMonster(monsterName, position[, extended = false[, force = false[, magicEffect = CONST_ME_TELEPORT]]])
	auto monster = Monster::createMonster(getString(L, 1));
	if (!monster) {
		lua_pushnil(L);
		return 1;
	}

	const Position& position = getPosition(L, 2);
	bool extended = getBoolean(L, 3, false);
	bool force = getBoolean(L, 4, false);
	MagicEffectClasses magicEffect = getNumber<MagicEffectClasses>(L, 5, CONST_ME_TELEPORT);
	if (g_events->eventMonsterOnSpawn(monster, position, false, true) || force) {
		if (g_game.placeCreature(monster, position, extended, force, magicEffect)) {
			pushSharedPtr(L, monster);
			setMetatable(L, -1, "Monster");
		} else {
			lua_pushnil(L);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGameCreateNpc(lua_State* L)
{
	// Game.createNpc(npcName, position[, extended = false[, force = false[, magicEffect = CONST_ME_TELEPORT]]])
	auto npc = Npc::createNpc(getString(L, 1));
	if (!npc) {
		lua_pushnil(L);
		return 1;
	}

	const Position& position = getPosition(L, 2);
	bool extended = getBoolean(L, 3, false);
	bool force = getBoolean(L, 4, false);
	MagicEffectClasses magicEffect = getNumber<MagicEffectClasses>(L, 5, CONST_ME_TELEPORT);
	if (g_game.placeCreature(npc, position, extended, force, magicEffect)) {
		pushSharedPtr(L, npc);
		setMetatable(L, -1, "Npc");
	} else {
		npc.reset();
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGameCreateTile(lua_State* L)
{
	// Game.createTile(x, y, z[, isDynamic = false])
	// Game.createTile(position[, isDynamic = false])
	Position position;
	bool isDynamic;
	if (isTable(L, 1)) {
		position = getPosition(L, 1);
		isDynamic = getBoolean(L, 2, false);
	} else {
		position.x = getNumber<uint16_t>(L, 1);
		position.y = getNumber<uint16_t>(L, 2);
		position.z = getNumber<uint16_t>(L, 3);
		isDynamic = getBoolean(L, 4, false);
	}

	TilePtr tile = g_game.map.getTile(position);
	if (!tile) {
		tile = std::make_shared<Tile>(position.x, position.y, position.z);
		g_game.map.setTile(position, tile);
	}

	pushSharedPtr(L, tile);
	setMetatable(L, -1, "Tile");
	return 1;
}

int LuaScriptInterface::luaGameCreateMonsterType(lua_State* L)
{
	// Game.createMonsterType(name)
	if (getScriptEnv()->getScriptInterface() != &g_scripts->getScriptInterface()) {
		reportErrorFunc(L, "MonsterTypes can only be registered in the Scripts interface.");
		lua_pushnil(L);
		return 1;
	}

	const std::string& name = getString(L, 1);
	if (name.length() == 0) {
		lua_pushnil(L);
		return 1;
	}

	MonsterType* monsterType = g_monsters.getMonsterType(name, false);
	if (!monsterType) {
		const std::string lowerName = asLowerCaseString(name);
		monsterType = &g_monsters.monsters[lowerName];
		monsterType->name = name;
		monsterType->nameDescription = "a " + name;
		monsterType->registeredName = lowerName;
	} else {
		if (monsterType->load_epoch != g_monsters.GetReloadEpoch())
			monsterType->Reset(name);

		monsterType->InvalidateBrainSnapshot();
		monsterType->info.lootItems.clear();
		monsterType->info.arsenal = MonsterType::Arsenal{};
		monsterType->info.scripts.clear();
		monsterType->info.creatureAppearEvent = -1;
		monsterType->info.creatureDisappearEvent = -1;
		monsterType->info.creatureMoveEvent = -1;
		monsterType->info.creatureSayEvent = -1;
	}

	monsterType->load_epoch = g_monsters.GetReloadEpoch();

	pushUserdata<MonsterType>(L, monsterType);
	setMetatable(L, -1, "MonsterType");
	return 1;
}

int LuaScriptInterface::luaGameStartRaid(lua_State* L)
{
	// Game.startRaid(raidName)
	const std::string& raidName = getString(L, 1);

	const auto raid = g_game.raids.getRaidByName(raidName);
	if (!raid || !raid->isLoaded()) {
		lua_pushinteger(L, RETURNVALUE_NOSUCHRAIDEXISTS);
		return 1;
	}

	if (g_game.raids.getRunning()) {
		lua_pushinteger(L, RETURNVALUE_ANOTHERRAIDISALREADYEXECUTING);
		return 1;
	}

	g_game.raids.setRunning(raid);
	raid->startRaid();
	lua_pushinteger(L, RETURNVALUE_NOERROR);
	return 1;
}

int LuaScriptInterface::luaGameGetClientVersion(lua_State* L)
{
	// Game.getClientVersion()
	lua_createtable(L, 0, 3);
	setField(L, "min", CLIENT_VERSION_MIN);
	setField(L, "max", CLIENT_VERSION_MAX);
	setField(L, "string", static_cast<std::string>(CLIENT_VERSION_STR));
	return 1;
}

int LuaScriptInterface::luaGameReload(lua_State* L)
{
	// Game.reload(reloadType)
	ReloadTypes_t reloadType = getNumber<ReloadTypes_t>(L, 1);
	if (reloadType == RELOAD_TYPE_GLOBAL) {
		pushBoolean(L, g_luaEnvironment.loadFile("data/global.lua") == 0);
		pushBoolean(L, g_scripts->loadScripts("scripts/lib", true, true));
		lua_gc(g_luaEnvironment.getLuaState(), LUA_GCCOLLECT, 0);
		return 2;
	}
	pushBoolean(L, g_game.reload(reloadType));
	lua_gc(g_luaEnvironment.getLuaState(), LUA_GCCOLLECT, 0);
	return 1;
}

int LuaScriptInterface::luaGameGetAccountStorageValue(lua_State* L)
{
	// Game.getAccountStorageValue(accountId, key)
	uint32_t accountId = getNumber<uint32_t>(L, 1);
	uint32_t key = getNumber<uint32_t>(L, 2);

	lua_pushinteger(L, g_game.getAccountStorageValue(accountId, key));

	return 1;
}

int LuaScriptInterface::luaGameSetAccountStorageValue(lua_State* L)
{
	// Game.setAccountStorageValue(accountId, key, value)
	uint32_t accountId = getNumber<uint32_t>(L, 1);
	uint32_t key = getNumber<uint32_t>(L, 2);
	int32_t value = getNumber<int32_t>(L, 3);

	g_game.setAccountStorageValue(accountId, key, value);
	lua_pushboolean(L, true);

	return 1;
}

int LuaScriptInterface::luaGameSaveAccountStorageValues(lua_State* L)
{
	// Game.saveAccountStorageValues()
	lua_pushboolean(L, g_game.saveAccountStorageValues());

	return 1;
}

int LuaScriptInterface::luaGameSendDiscordWebhook(lua_State* L)
{
	// Game.sendDiscordMessage(token, message_type, message)

	std::string token;
	DiscordMessageType messageType = DiscordMessageType::MESSAGE_NORMAL;
	std::string msg;

	if (isString(L, 1))
		token = getString(L, 1);
	if (isNumber(L, 2))
		messageType = getNumber<DiscordMessageType>(L, 2);
	if (isString(L, 3))
		msg = getString(L, 3);

	std::string escapedMessage;
	for (const unsigned char ch : msg)
	{
		if (ch == '"' or ch == '\\')
		{
			escapedMessage += '\\';
			escapedMessage += static_cast<char>(ch);
		}
		else if (ch < 0x20)
		{
			constexpr char hexDigits[] = "0123456789abcdef";
			escapedMessage += "\\u00";
			escapedMessage += hexDigits[ch >> 4];
			escapedMessage += hexDigits[ch & 0x0F];
		}
		else
			escapedMessage += static_cast<char>(ch);
	}
	msg = std::move(escapedMessage);

	if (token.empty() or msg.empty() or not g_game.curl)
	{
		pushBoolean(L, false);
		return 1;
	}

	// "{\"content\": null,\"embeds\":[{\"title\": \"testing\",\"description\": \"tetsign\",\"color\": 4062976}],\"attachments\": []}"
	std::string field;
	using HeaderList = std::shared_ptr<curl_slist>;
	HeaderList headers(curl_slist_append(nullptr, "Content-Type: application/json"), curl_slist_free_all);
	if (not headers)
	{
		pushBoolean(L, false);
		return 1;
	}

	switch (messageType)
	{
		case DiscordMessageType::MESSAGE_NORMAL:
			field = R"({
				"content": null,
				"embeds" : [{
					"title": "~MESSAGE~",
					"description" : ")" + msg + R"(",
					"color" : 1815333
				}]
			})";
			break;
		case DiscordMessageType::MESSAGE_ERROR:
			field = R"({
				"content": null,
				"embeds" : [{
					"title": "~ERROR~",
					"description" : ")" + msg + R"(",
					"color" : 16711680
				}]
			})";
			break;
		case DiscordMessageType::MESSAGE_LOG:
			field = R"({
				"content": null,
				"embeds" : [{
					"title": "~LOG~",
					"description" : ")" + msg + R"(",
					"color" : 41727
				}]
			})";
			break;
		case DiscordMessageType::MESSAGE_INFO:
			field = R"({
				"content": null,
				"embeds" : [{
					"title": "~INFO~",
					"description" : ")" + msg + R"(",
					"color" : 16762880
				}]
			})";
			break;

		default:
			pushBoolean(L, false);
			return 1;
	}

	auto curl = g_game.curl;

	g_utility_boss.addTask(createTask([curl, token, field, headers]()
	{
		curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
		curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
		curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
		curl_easy_setopt(curl, CURLOPT_URL, token.data());
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, field.data());
		curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());

		auto response = curl_easy_perform(curl);
		curl_easy_setopt(curl, CURLOPT_HTTPHEADER, nullptr);

		if (response != CURLE_OK)
			BlackTek::Console::Error("Discord webhook curl failed: {}", curl_easy_strerror(response));
	}));

	pushBoolean(L, true);
	return 1;
}

// Variant
int LuaScriptInterface::luaVariantCreate(lua_State* L)
{
	// Variant(number or string or position or thing)
	LuaVariant variant;
	if (isUserdata(L, 2)) {
		if (auto thing = getGameModel(L, 2))
		{
			variant.setTargetPosition(thing.creature ? thing.creature->getPosition() : thing.item->getPosition());
		}
	} else if (isTable(L, 2)) {
		variant.setPosition(getPosition(L, 2));
	} else if (isNumber(L, 2)) {
		variant.setNumber(getNumber<uint32_t>(L, 2));
	} else if (isString(L, 2)) {
		variant.setString(getString(L, 2));
	}
	pushVariant(L, variant);
	return 1;
}

int LuaScriptInterface::luaVariantGetNumber(lua_State* L)
{
	// Variant:getNumber()
	const LuaVariant& variant = getVariant(L, 1);
	if (variant.isNumber()) {
		lua_pushinteger(L, variant.getNumber());
	} else {
		lua_pushinteger(L, 0);
	}
	return 1;
}

int LuaScriptInterface::luaVariantGetString(lua_State* L)
{
	// Variant:getString()
	const LuaVariant& variant = getVariant(L, 1);
	if (variant.isString()) {
		pushString(L, variant.getString());
	} else {
		pushString(L, std::string());
	}
	return 1;
}

int LuaScriptInterface::luaVariantGetPosition(lua_State* L)
{
	// Variant:getPosition()
	const LuaVariant& variant = getVariant(L, 1);
	if (variant.isPosition()) {
		pushPosition(L, variant.getPosition());
	}else if (variant.isTargetPosition()) {
		pushPosition(L, variant.getTargetPosition());
	} else {
		pushPosition(L, Position());
	}
	return 1;
}

int LuaScriptInterface::luaVariantGetType(lua_State* L)
{
	// Variant:getType()
	const LuaVariant& variant = getVariant(L, 1);
	lua_pushinteger(L, variant.type());
	return 1;
}

// Position
int LuaScriptInterface::luaPositionCreate(lua_State* L)
{
	// Position([x = 0[, y = 0[, z = 0[, stackpos = 0]]]])
	// Position([position])
	if (lua_gettop(L) <= 1) {
		pushPosition(L, Position());
		return 1;
	}

	int32_t stackpos;
	if (isTable(L, 2)) {
		const Position& position = getPosition(L, 2, stackpos);
		pushPosition(L, position, stackpos);
	} else {
		uint16_t x = getNumber<uint16_t>(L, 2, 0);
		uint16_t y = getNumber<uint16_t>(L, 3, 0);
		uint8_t z = getNumber<uint8_t>(L, 4, 0);
		stackpos = getNumber<int32_t>(L, 5, 0);

		pushPosition(L, Position(x, y, z), stackpos);
	}
	return 1;
}

int LuaScriptInterface::luaPositionAdd(lua_State* L)
{
	// positionValue = position + positionEx
	int32_t stackpos;
	const Position& position = getPosition(L, 1, stackpos);

	Position positionEx;
	if (stackpos == 0) {
		positionEx = getPosition(L, 2, stackpos);
	} else {
		positionEx = getPosition(L, 2);
	}

	pushPosition(L, position + positionEx, stackpos);
	return 1;
}

int LuaScriptInterface::luaPositionSub(lua_State* L)
{
	// positionValue = position - positionEx
	int32_t stackpos;
	const Position& position = getPosition(L, 1, stackpos);

	Position positionEx;
	if (stackpos == 0) {
		positionEx = getPosition(L, 2, stackpos);
	} else {
		positionEx = getPosition(L, 2);
	}

	pushPosition(L, position - positionEx, stackpos);
	return 1;
}

int LuaScriptInterface::luaPositionCompare(lua_State* L)
{
	// position == positionEx
	const Position& positionEx = getPosition(L, 2);
	const Position& position = getPosition(L, 1);
	pushBoolean(L, position == positionEx);
	return 1;
}

int LuaScriptInterface::luaPositionGetDistance(lua_State* L)
{
	// position:getDistance(positionEx)
	const Position& positionEx = getPosition(L, 2);
	const Position& position = getPosition(L, 1);
	lua_pushinteger(L, std::max<int32_t>(
		std::max<int32_t>(
			std::abs(Position::getDistanceX(position, positionEx)),
			std::abs(Position::getDistanceY(position, positionEx))
		),
		std::abs(Position::getDistanceZ(position, positionEx))
	));
	return 1;
}

int LuaScriptInterface::luaPositionIsSightClear(lua_State* L)
{
	// position:isSightClear(positionEx[, sameFloor = true])
	bool sameFloor = getBoolean(L, 3, true);
	const Position& positionEx = getPosition(L, 2);
	const Position& position = getPosition(L, 1);
	pushBoolean(L, g_game.isSightClear(position, positionEx, sameFloor));
	return 1;
}

int LuaScriptInterface::luaPositionSendMagicEffect(lua_State* L)
{
	// position:sendMagicEffect(magicEffect[, player = nullptr])
	SpectatorVec spectators;
	if (lua_gettop(L) >= 3) {
		if (const auto player = getPlayer(L, 3)) {
			spectators.emplace_back(player);
			spectators.partitionByType();
		}
	}

	MagicEffectClasses magicEffect = getNumber<MagicEffectClasses>(L, 2);
	if (magicEffect == CONST_ME_NONE) {
		pushBoolean(L, false);
		return 1;
	}
	const Position& position = getPosition(L, 1);
	if (!spectators.empty()) {
		Game::addMagicEffect(spectators, position, magicEffect);
	} else {
		g_game.addMagicEffect(position, magicEffect);
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPositionSendDistanceEffect(lua_State* L)
{
	// position:sendDistanceEffect(positionEx, distanceEffect[, player = nullptr])
	SpectatorVec spectators;
	if (lua_gettop(L) >= 4) {
		if (const auto player = getPlayer(L, 4)) {
			spectators.emplace_back(player);
			spectators.partitionByType();
		}
	}

	ShootType_t distanceEffect = getNumber<ShootType_t>(L, 3);
	const Position& positionEx = getPosition(L, 2);
	const Position& position = getPosition(L, 1);
	if (!spectators.empty()) {
		Game::addDistanceEffect(spectators, position, positionEx, distanceEffect);
	} else {
		g_game.addDistanceEffect(position, positionEx, distanceEffect);
	}

	pushBoolean(L, true);
	return 1;
}

// Tile
int LuaScriptInterface::luaTileCreate(lua_State* L)
{
	// Tile(x, y, z)
	// Tile(position)
	TilePtr tile;
	if (isTable(L, 2)) {
		tile = g_game.map.getTile(getPosition(L, 2));
	} else {
		uint8_t z = getNumber<uint8_t>(L, 4);
		uint16_t y = getNumber<uint16_t>(L, 3);
		uint16_t x = getNumber<uint16_t>(L, 2);
		tile = g_game.map.getTile(x, y, z);
	}

	if (tile) {
		pushSharedPtr(L, tile);
		setMetatable(L, -1, "Tile");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileDelete(lua_State* L) 
{
	if (auto& tile = getSharedPtr<Tile>(L, 1)) {
		tile.reset();
	}
	return 0;
}

int LuaScriptInterface::luaTileRemove(lua_State* L)
{
	// tile:remove()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	if (g_game.isTileInCleanList(tile)) {
		g_game.removeTileToClean(tile);
	}

	g_game.map.removeTile(tile->getPosition());
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaTileGetPosition(lua_State* L)
{
	// tile:getPosition()
	if (const auto tile = getSharedPtr<Tile>(L, 1)) {
		pushPosition(L, tile->getPosition());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetGround(lua_State* L)
{
	// tile:getGround()
	auto tile = getSharedPtr<Tile>(L, 1);
	if (tile && tile->getGround()) {
		pushSharedPtr(L, tile->getGround());
		setItemMetatable(L, -1, tile->getGround());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetThing(lua_State* L)
{
	// tile:getThing(index)
	int32_t index = getNumber<int32_t>(L, 2);
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	const auto thing = tile->getGameModelAt(index);
	if (!thing) {
		lua_pushnil(L);
		return 1;
	}

	if (thing.creature)
	{
		pushSharedPtr(L, thing.creature);
		setCreatureMetatable(L, -1, thing.creature);
	}
	else if (thing.item)
	{
		pushSharedPtr(L, thing.item);
		setItemMetatable(L, -1, thing.item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetThingCount(lua_State* L)
{
	// tile:getThingCount()
	if (const auto tile = getSharedPtr<Tile>(L, 1)) {
		lua_pushinteger(L, tile->getStackSize());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetTopVisibleThing(lua_State* L)
{
	// tile:getTopVisibleThing(creature)
	const auto creature = getCreature(L, 2);
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	const auto thing = tile->getTopVisibleGameModel(creature);
	if (!thing) {
		lua_pushnil(L);
		return 1;
	}

	if (thing.creature)
	{
		pushSharedPtr(L, thing.creature);
		setCreatureMetatable(L, -1, thing.creature);
	}
	else if (thing.item)
	{
		pushSharedPtr(L, thing.item);
		setItemMetatable(L, -1, thing.item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetTopTopItem(lua_State* L)
{
	// tile:getTopTopItem()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto item = tile->getTopTopItem()) {
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetTopDownItem(lua_State* L)
{
	// tile:getTopDownItem()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto item = tile->getTopDownItem()) {
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetFieldItem(lua_State* L)
{
	// tile:getFieldItem()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto item = tile->getFieldItem()) {
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetItemById(lua_State* L)
{
	// tile:getItemById(itemId[, subType = -1])
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}
	int32_t subType = getNumber<int32_t>(L, 3, -1);

	if (const auto item = g_game.findItemOfType({ .tile = tile }, itemId, false, subType))
	{
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetItemByType(lua_State* L)
{
	// tile:getItemByType(itemType)
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	bool found;

	ItemTypes_t itemType = getNumber<ItemTypes_t>(L, 2);
	switch (itemType) {
		case ITEM_TYPE_TELEPORT:
			found = tile->hasFlag(TILESTATE_TELEPORT);
			break;
		case ITEM_TYPE_MAGICFIELD:
			found = tile->hasFlag(TILESTATE_MAGICFIELD);
			break;
		case ITEM_TYPE_MAILBOX:
			found = tile->hasFlag(TILESTATE_MAILBOX);
			break;
		case ITEM_TYPE_TRASHHOLDER:
			found = tile->hasFlag(TILESTATE_TRASHHOLDER);
			break;
		case ITEM_TYPE_BED:
			found = tile->hasFlag(TILESTATE_BED);
			break;
		case ITEM_TYPE_DEPOT:
			found = tile->hasFlag(TILESTATE_DEPOT);
			break;
		default:
			found = true;
			break;
	}

	if (!found) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto item = tile->getGround()) {
		const ItemType& it = Item::items[item->getID()];
		if (it.type == itemType) {
			pushSharedPtr(L, item);
			setItemMetatable(L, -1, item);
			return 1;
		}
	}

	if (const TileItemsPtr items = tile->getItemList()) {
		for (const auto& item : *items) {
			const ItemType& it = Item::items[item->getID()];
			if (it.type == itemType) {
				pushSharedPtr(L, item);
				setItemMetatable(L, -1, item);
				return 1;
			}
		}
	}

	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaTileGetItemByTopOrder(lua_State* L)
{
	// tile:getItemByTopOrder(topOrder)
	TilePtr tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	int32_t topOrder = getNumber<int32_t>(L, 2);

	const auto item = tile->getItemByTopOrder(topOrder);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	pushSharedPtr(L, item);
	setItemMetatable(L, -1, item);
	return 1;
}

int LuaScriptInterface::luaTileGetItemCountById(lua_State* L)
{
	// tile:getItemCountById(itemId[, subType = -1])
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	int32_t subType = getNumber<int32_t>(L, 3, -1);

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	lua_pushinteger(L, tile->getItemTypeCount(itemId, subType));
	return 1;
}

int LuaScriptInterface::luaTileGetBottomCreature(lua_State* L)
{
	// tile:getBottomCreature()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	const auto creature = tile->getBottomCreature();
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	pushSharedPtr(L, creature);
	setCreatureMetatable(L, -1, creature);
	return 1;
}

int LuaScriptInterface::luaTileGetTopCreature(lua_State* L)
{
	// tile:getTopCreature()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	const auto creature = tile->getTopCreature();
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	pushSharedPtr(L, creature);
	setCreatureMetatable(L, -1, creature);
	return 1;
}

int LuaScriptInterface::luaTileGetBottomVisibleCreature(lua_State* L)
{
	// tile:getBottomVisibleCreature(creature)
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	const auto creature = getCreature(L, 2);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto visibleCreature = tile->getBottomVisibleCreature(creature)) {
		pushSharedPtr(L, visibleCreature);
		setCreatureMetatable(L, -1, visibleCreature);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetTopVisibleCreature(lua_State* L)
{
	// tile:getTopVisibleCreature(creature)
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	const auto creature = getCreature(L, 2);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto visibleCreature = tile->getTopVisibleCreature(creature)) {
		pushSharedPtr(L, visibleCreature);
		setCreatureMetatable(L, -1, visibleCreature);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetItems(lua_State* L)
{
	// tile:getItems()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	auto itemVector = tile->getItemList();
	if (!itemVector) {
		lua_pushnil(L);
		return 1;
	}

	lua_createtable(L, itemVector->size(), 0);

	int index = 0;
	for (const auto& item : *itemVector) {
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetItemCount(lua_State* L)
{
	// tile:getItemCount()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, tile->getItemCount());
	return 1;
}

int LuaScriptInterface::luaTileGetDownItemCount(lua_State* L)
{
	// tile:getDownItemCount()
	if (const auto tile = getSharedPtr<Tile>(L, 1)) {
		lua_pushinteger(L, tile->getDownItemCount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetTopItemCount(lua_State* L)
{
	// tile:getTopItemCount()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, tile->getTopItemCount());
	return 1;
}

int LuaScriptInterface::luaTileGetCreatures(lua_State* L)
{
	// tile:getCreatures()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	const auto creatureContainer = tile->getCreatures();
	if (not creatureContainer)
	{
		lua_pushnil(L);
		return 1;
	}

	lua_createtable(L, creatureContainer->size(), 0);

	int index = 0;
	for (const auto& creature : creatureContainer->getList())
	{
		pushSharedPtr(L, creature);
		setCreatureMetatable(L, -1, creature);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaTileGetCreatureCount(lua_State* L)
{
	// tile:getCreatureCount()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, tile->getCreatureCount());
	return 1;
}

int LuaScriptInterface::luaTileHasProperty(lua_State* L)
{
	// tile:hasProperty(property[, item])
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	ItemPtr item;
	if (lua_gettop(L) >= 3) {
		item = getSharedPtr<Item>(L, 3);
	} else {
		item = nullptr;
	}

	ITEMPROPERTY property = getNumber<ITEMPROPERTY>(L, 2);
	if (item) {
		pushBoolean(L, tile->hasProperty(item, property));
	} else {
		pushBoolean(L, tile->hasProperty(property));
	}
	return 1;
}

int LuaScriptInterface::luaTileGetThingIndex(lua_State* L)
{
	// tile:getThingIndex(thing)
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	const auto thing = getGameModel(L, 2);
	if (thing.creature)
	{
		lua_pushinteger(L, tile->getCreatureStackIndex(thing.creature));
	}
	else if (thing.item)
	{
		lua_pushinteger(L, tile->getItemStackIndex(thing.item));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileHasFlag(lua_State* L)
{
	// tile:hasFlag(flag)
	if (const auto tile = getSharedPtr<Tile>(L, 1)) {
		tileflags_t flag = getNumber<tileflags_t>(L, 2);
		pushBoolean(L, tile->hasFlag(flag));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileQueryAdd(lua_State* L)
{
	// tile:queryAdd(creature[, flags = 0])
	const auto tile = getSharedPtr<Tile>(L, 1);
	const auto creature = getCreature(L, 2);
	if (not tile or not creature)
	{
		lua_pushinteger(L, RETURNVALUE_NOTPOSSIBLE);
		return 1;
	}

	// This is a movement validation query, so never bypass entry restrictions.
	const auto flags = getNumber<uint32_t>(L, 3, 0) & ~static_cast<uint32_t>(FLAG_NOLIMIT);
	ReturnValue result = RETURNVALUE_NOTPOSSIBLE;
	if (const auto player = creature->getPlayer())
		result = tile->canEnter(player, flags);

	else if (const auto monster = creature->getMonster())
		result = tile->canEnter(monster, flags);

	else if (const auto npc = creature->getNpc())
		result = tile->canEnter(npc, flags);

	lua_pushinteger(L, result);
	return 1;
}

int LuaScriptInterface::luaTileAddItem(lua_State* L)
{
	// tile:addItem(itemId[, count/subType = 1[, flags = 0]])
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	uint32_t subType = getNumber<uint32_t>(L, 3, 1);

	auto item = Item::CreateItem(itemId, std::min<uint32_t>(subType, 100));
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t flags = getNumber<uint32_t>(L, 4, 0);
	ReturnValue ret = g_game.internalAddItem({ .tile = tile }, item, INDEX_ANYWHERE, flags);
	if (ret == RETURNVALUE_NOERROR) {
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
	} else {
		item.reset();
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTileAddItemEx(lua_State* L)
{
	// tile:addItemEx(item[, flags = 0])
	const auto item = getSharedPtr<Item>(L, 2);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	if (not item->isScriptDetached())
	{
		reportErrorFunc(L, "Item already has a parent");
		lua_pushnil(L);
		return 1;
	}

	uint32_t flags = getNumber<uint32_t>(L, 3, 0);
	ReturnValue ret = g_game.internalAddItem({ .tile = tile }, item, INDEX_ANYWHERE, flags);
	if (ret == RETURNVALUE_NOERROR) {
		ScriptEnvironment::removeTempItem(item);
	}
	lua_pushinteger(L, ret);
	return 1;
}

int LuaScriptInterface::luaTileGetHouse(lua_State* L)
{
	// tile:getHouse()
	const auto tile = getSharedPtr<Tile>(L, 1);
	if (!tile) {
		lua_pushnil(L);
		return 1;
	}

	if (tile->isHouseTile()) {
		pushUserdata<House>(L, tile->getHouse());
		setMetatable(L, -1, "House");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// NetworkMessage
int LuaScriptInterface::luaNetworkMessageCreate(lua_State* L)
{
	// NetworkMessage()
	pushUserdata<NetworkMessage>(L, new NetworkMessage);
	setMetatable(L, -1, "NetworkMessage");
	return 1;
}

int LuaScriptInterface::luaNetworkMessageDelete(lua_State* L)
{
	NetworkMessage** messagePtr = getRawUserdata<NetworkMessage>(L, 1);
	if (messagePtr && *messagePtr) {
		delete *messagePtr;
		*messagePtr = nullptr;
	}
	return 0;
}

int LuaScriptInterface::luaNetworkMessageGetByte(lua_State* L)
{
	// networkMessage:getByte()
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		lua_pushinteger(L, message->getByte());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageGetU16(lua_State* L)
{
	// networkMessage:getU16()
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		lua_pushinteger(L, message->get<uint16_t>());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageGetU32(lua_State* L)
{
	// networkMessage:getU32()
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		lua_pushinteger(L, message->get<uint32_t>());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageGetU64(lua_State* L)
{
	// networkMessage:getU64()
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		lua_pushinteger(L, message->get<uint64_t>());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageGetString(lua_State* L)
{
	// networkMessage:getString()
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		pushString(L, message->getString());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageGetPosition(lua_State* L)
{
	// networkMessage:getPosition()
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		pushPosition(L, message->getPosition());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageAddByte(lua_State* L)
{
	// networkMessage:addByte(number)
	uint8_t number = getNumber<uint8_t>(L, 2);
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->addByte(number);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageAddU16(lua_State* L)
{
	// networkMessage:addU16(number)
	uint16_t number = getNumber<uint16_t>(L, 2);
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->add<uint16_t>(number);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageAddU32(lua_State* L)
{
	// networkMessage:addU32(number)
	uint32_t number = getNumber<uint32_t>(L, 2);
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->add<uint32_t>(number);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageAddU64(lua_State* L)
{
	// networkMessage:addU64(number)
	uint64_t number = getNumber<uint64_t>(L, 2);
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->add<uint64_t>(number);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageAddString(lua_State* L)
{
	// networkMessage:addString(string)
	const std::string& string = getString(L, 2);
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->addString(string);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageAddPosition(lua_State* L)
{
	// networkMessage:addPosition(position)
	const Position& position = getPosition(L, 2);
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->addPosition(position);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageAddDouble(lua_State* L)
{
	// networkMessage:addDouble(number)
	double number = getNumber<double>(L, 2);
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->addDouble(number);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageAddItem(lua_State* L)
{
	// networkMessage:addItem(item)
	const auto item = getSharedPtr<Item>(L, 2);
	if (!item) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->addItem(item);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageAddItemId(lua_State* L)
{
	// networkMessage:addItemId(itemId)
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (!message) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	message->addItemId(itemId);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaNetworkMessageReset(lua_State* L)
{
	// networkMessage:reset()
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->reset();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageSeek(lua_State* L)
{
	// networkMessage:seek(position)
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message && isNumber(L, 2)) {
		pushBoolean(L, message->setBufferPosition(getNumber<uint16_t>(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageTell(lua_State* L)
{
	// networkMessage:tell()
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		lua_pushinteger(L, message->getBufferPosition() - message->INITIAL_BUFFER_POSITION);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageLength(lua_State* L)
{
	// networkMessage:len()
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		lua_pushinteger(L, message->getLength());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageSkipBytes(lua_State* L)
{
	// networkMessage:skipBytes(number)
	int16_t number = getNumber<int16_t>(L, 2);
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (message) {
		message->skipBytes(number);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNetworkMessageSendToPlayer(lua_State* L)
{
	// networkMessage:sendToPlayer(player)
	NetworkMessage* message = getUserdata<NetworkMessage>(L, 1);
	if (!message) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto player = getPlayer(L, 2)) {
		player->sendNetworkMessage(*message);
		pushBoolean(L, true);
	} else {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_PLAYER_NOT_FOUND));
		lua_pushnil(L);
	}
	return 1;
}

// ModalWindow
int LuaScriptInterface::luaModalWindowCreate(lua_State* L)
{
	// ModalWindow(id, title, message)
	const std::string& message = getString(L, 4);
	const std::string& title = getString(L, 3);
	uint32_t id = getNumber<uint32_t>(L, 2);

	pushUserdata<ModalWindow>(L, new ModalWindow(id, title, message));
	setMetatable(L, -1, "ModalWindow");
	return 1;
}

int LuaScriptInterface::luaModalWindowDelete(lua_State* L)
{
	ModalWindow** windowPtr = getRawUserdata<ModalWindow>(L, 1);
	if (windowPtr && *windowPtr) {
		delete *windowPtr;
		*windowPtr = nullptr;
	}
	return 0;
}

int LuaScriptInterface::luaModalWindowGetId(lua_State* L)
{
	// modalWindow:getId()
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		lua_pushinteger(L, window->id);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowGetTitle(lua_State* L)
{
	// modalWindow:getTitle()
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		pushString(L, window->title);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowGetMessage(lua_State* L)
{
	// modalWindow:getMessage()
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		pushString(L, window->message);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowSetTitle(lua_State* L)
{
	// modalWindow:setTitle(text)
	const std::string& text = getString(L, 2);
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		window->title = text;
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowSetMessage(lua_State* L)
{
	// modalWindow:setMessage(text)
	const std::string& text = getString(L, 2);
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		window->message = text;
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowGetButtonCount(lua_State* L)
{
	// modalWindow:getButtonCount()
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		lua_pushinteger(L, window->buttons.size());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowGetChoiceCount(lua_State* L)
{
	// modalWindow:getChoiceCount()
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		lua_pushinteger(L, window->choices.size());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowAddButton(lua_State* L)
{
	// modalWindow:addButton(id, text)
	const std::string& text = getString(L, 3);
	uint8_t id = getNumber<uint8_t>(L, 2);
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		window->buttons.emplace_back(text, id);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowAddChoice(lua_State* L)
{
	// modalWindow:addChoice(id, text)
	const std::string& text = getString(L, 3);
	uint8_t id = getNumber<uint8_t>(L, 2);
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		window->choices.emplace_back(text, id);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowGetDefaultEnterButton(lua_State* L)
{
	// modalWindow:getDefaultEnterButton()
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		lua_pushinteger(L, window->defaultEnterButton);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowSetDefaultEnterButton(lua_State* L)
{
	// modalWindow:setDefaultEnterButton(buttonId)
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		window->defaultEnterButton = getNumber<uint8_t>(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowGetDefaultEscapeButton(lua_State* L)
{
	// modalWindow:getDefaultEscapeButton()
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		lua_pushinteger(L, window->defaultEscapeButton);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowSetDefaultEscapeButton(lua_State* L)
{
	// modalWindow:setDefaultEscapeButton(buttonId)
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		window->defaultEscapeButton = getNumber<uint8_t>(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowHasPriority(lua_State* L)
{
	// modalWindow:hasPriority()
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		pushBoolean(L, window->priority);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowSetPriority(lua_State* L)
{
	// modalWindow:setPriority(priority)
	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		window->priority = getBoolean(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaModalWindowSendToPlayer(lua_State* L)
{
	// modalWindow:sendToPlayer(player)
	const auto player = getPlayer(L, 2);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	ModalWindow* window = getUserdata<ModalWindow>(L, 1);
	if (window) {
		if (!player->hasModalWindowOpen(window->id)) {
			player->sendModalWindow(*window);
		}
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// StoreWindow
int LuaScriptInterface::luaStoreWindowCreate(lua_State* L)
{
	// StoreWindow(title)
	auto title = getString(L, 2);
	auto window = std::make_shared<BlackTek::StoreWindow>(std::string{ title });
	window->fromLua = true;
	pushSharedPtr(L, window);
	setMetatable(L, -1, "StoreWindow");
	return 1;
}

int LuaScriptInterface::luaStoreWindowDelete(lua_State* L)
{
	auto& window = getSharedPtr<BlackTek::StoreWindow>(L, 1);
	std::destroy_at(std::addressof(window));
	return 0;
}

int LuaScriptInterface::luaStoreWindowAccountType(lua_State* L)
{
	// window:accountType(type)
	const auto window = getSharedPtr<BlackTek::StoreWindow>(L, 1);
	if (not window)
	{
		lua_pushnil(L);
		return 1;
	}
	window->setAccountType(static_cast<AccountType_t>(getNumber<uint8_t>(L, 2)));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaStoreWindowCoins(lua_State* L)
{
	// window:coins(balance, transferable)
	const auto window = getSharedPtr<BlackTek::StoreWindow>(L, 1);
	if (not window)
	{
		lua_pushnil(L);
		return 1;
	}
	window->setCoins(getNumber<uint32_t>(L, 2), getNumber<uint32_t>(L, 3));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaStoreWindowSetCoins(lua_State* L)
{
	// window:setCoins(balance, transferable)
	const auto window = getSharedPtr<BlackTek::StoreWindow>(L, 1);
	if (not window)
	{
		lua_pushnil(L);
		return 1;
	}
	window->setCoins(getNumber<uint32_t>(L, 2), getNumber<uint32_t>(L, 3));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaStoreWindowOnOpen(lua_State* L)
{
	// window:onOpen(callback)
	const auto window = getSharedPtr<BlackTek::StoreWindow>(L, 1);
	if (not window)
	{
		lua_pushnil(L);
		return 1;
	}
	auto* scriptInterface = getScriptEnv()->getScriptInterface();
	int32_t id = scriptInterface->getEvent();
	if (id == -1)
	{
		pushBoolean(L, false);
		return 1;
	}
	window->onOpenScriptId = id;
	window->scriptInterface = scriptInterface;
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaStoreWindowCategory(lua_State* L)
{
	// window:category(name, icon)
	const auto window = getSharedPtr<BlackTek::StoreWindow>(L, 1);
	if (not window)
	{
		lua_pushnil(L);
		return 1;
	}
	auto name = std::string{ getString(L, 2) };
	auto icon = std::string{ getString(L, 3) };
	auto* category = window->addCategory(name, icon);
	pushUserdata<BlackTek::StoreCategory>(L, category);
	setMetatable(L, -1, "StoreCategory");
	lua_pushvalue(L, 1);
	lua_setiuservalue(L, -2, 1);
	return 1;
}

int LuaScriptInterface::luaStoreWindowRegister(lua_State* L)
{
	// window:register()
	const auto window = getSharedPtr<BlackTek::StoreWindow>(L, 1);
	if (not window)
	{
		lua_pushnil(L);
		return 1;
	}
	pushBoolean(L, g_storeManager.registerWindow(window));
	return 1;
}

// StoreCategory
int LuaScriptInterface::luaStoreCategoryProduct(lua_State* L)
{
	// category:product(id, name, price, icon[, description])
	auto* category = getUserdata<BlackTek::StoreCategory>(L, 1);
	if (not category)
	{
		lua_pushnil(L);
		return 1;
	}
	auto id          = getNumber<uint32_t>(L, 2);
	auto name        = std::string{ getString(L, 3) };
	auto price       = getNumber<uint32_t>(L, 4);
	auto icon        = std::string{ getString(L, 5) };
	auto description = lua_gettop(L) >= 6 ? std::string{ getString(L, 6) } : std::string{};
	category->addProduct(id, name, price, icon, description);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaStoreCategoryOnPurchase(lua_State* L)
{
	// category:onPurchase(callback)
	auto* category = getUserdata<BlackTek::StoreCategory>(L, 1);
	if (not category)
	{
		lua_pushnil(L);
		return 1;
	}
	auto* scriptInterface = getScriptEnv()->getScriptInterface();
	int32_t id = scriptInterface->getEvent();
	if (id == -1)
	{
		pushBoolean(L, false);
		return 1;
	}
	category->onPurchaseScriptId = id;
	category->scriptInterface    = scriptInterface;
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaStoreCategoryCanPurchase(lua_State* L)
{
	// category:canPurchase(callback)
	auto* category = getUserdata<BlackTek::StoreCategory>(L, 1);
	if (not category)
	{
		lua_pushnil(L);
		return 1;
	}
	auto* scriptInterface = getScriptEnv()->getScriptInterface();
	int32_t id = scriptInterface->getEvent();
	if (id == -1)
	{
		pushBoolean(L, false);
		return 1;
	}
	category->canPurchaseScriptId = id;
	category->scriptInterface     = scriptInterface;
	pushBoolean(L, true);
	return 1;
}

// Item
int LuaScriptInterface::luaItemCreate(lua_State* L)
{
	// Item(uid)
	uint32_t id = getNumber<uint32_t>(L, 2);

	if (const auto item = getScriptEnv()->getItemByUID(id)) {
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemDelete(lua_State* L)
{
	if (auto& item = getSharedPtr<Item>(L, 1)) {
		item.reset();
	}
	return 0;
}

int LuaScriptInterface::luaItemIsItem(lua_State* L)
{
	// item:isItem()
	pushBoolean(L, getSharedPtr<const Item>(L, 1) != nullptr);
	return 1;
}

int LuaScriptInterface::luaItemGetParent(lua_State* L)
{
	// item:getParent()
	const auto item = getSharedPtr<Item>(L, 1);
	if (not item)
	{
		lua_pushnil(L);
		return 1;
	}

	if (item->isScriptDetached())
	{
		pushBoolean(L, true);
		return 1;
	}

	const auto location = item->getLocation();

	if (location.player)
	{
		pushSharedPtr(L, location.player);
		setCreatureMetatable(L, -1, location.player);
	}
	else if (location.containerItem)
	{
		pushSharedPtr(L, location.containerItem);
		setItemMetatable(L, -1, location.containerItem);
	}
	else if (location.tile)
	{
		pushSharedPtr(L, location.tile);
		setMetatable(L, -1, "Tile");
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetTopParent(lua_State* L)
{
	// item:getTopParent()
	const auto item = getSharedPtr<Item>(L, 1);
	if (not item)
	{
		lua_pushnil(L);
		return 1;
	}

	ItemPtr topContainerItem = item;

	while (auto owner = topContainerItem->getContainerParent())
	{
		topContainerItem = owner;
	}

	const bool nested = (topContainerItem != item);
	const auto topLocation = topContainerItem->getLocation();

	if (topLocation.player)
	{
		pushSharedPtr(L, topLocation.player);
		setCreatureMetatable(L, -1, topLocation.player);
	}
	else if (topLocation.tile)
	{
		pushSharedPtr(L, topLocation.tile);
		setMetatable(L, -1, "Tile");
	}
	else if (nested)
	{
		pushSharedPtr(L, topContainerItem);
		setItemMetatable(L, -1, topContainerItem);
	}
	else if (topContainerItem->isScriptDetached())
	{
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetId(lua_State* L)
{
	// item:getId()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		lua_pushinteger(L, item->getID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemClone(lua_State* L)
{
	// item:clone()
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	const auto clone = item->clone();
	if (!clone) {
		lua_pushnil(L);
		return 1;
	}

	getScriptEnv()->addTempItem(clone);
	clone->setScriptDetached();

	pushSharedPtr(L, clone);
	setItemMetatable(L, -1, clone);
	return 1;
}

int LuaScriptInterface::luaItemSplit(lua_State* L)
{
	// item:split([count = 1])
	auto& itemPtr = getSharedPtr<Item>(L, 1);
	if (!itemPtr) {
		lua_pushnil(L);
		return 1;
	}

	ItemPtr item = itemPtr;
	if (!item || !item->isStackable()) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t count = std::min<uint16_t>(getNumber<uint16_t>(L, 2, 1), item->getItemCount());
	uint16_t diff = item->getItemCount() - count;

	ItemPtr splitItem = item->clone();
	if (!splitItem) {
		lua_pushnil(L);
		return 1;
	}

	splitItem->setItemCount(count);

	ScriptEnvironment* env = getScriptEnv();
	uint32_t uid = env->addItem(item);

	ItemPtr newItem = g_game.transformItem(item, item->getID(), diff);
	if (item->isRemoved()) {
		env->removeItemByUID(uid);
	}

	if (newItem && newItem != item) {
		env->insertItem(uid, newItem);
	}

	const void* oldKey = item.get();
	itemPtr = newItem;
	updateSharedPtrCache(L, 1, oldKey, newItem.get());
	if (newItem)
	{
		setItemMetatable(L, 1, newItem);
	}

	splitItem->setScriptDetached();
	env->addTempItem(splitItem);

	pushSharedPtr(L, splitItem);
	setItemMetatable(L, -1, splitItem);
	return 1;
}

int LuaScriptInterface::luaItemRemove(lua_State* L)
{
	// item:remove([count = -1])
	const auto item = getSharedPtr<Item>(L, 1);
	if (item) {
		const int32_t count = getNumber<int32_t>(L, 2, -1);
		pushBoolean(L, g_game.internalRemoveItem(item, count) == RETURNVALUE_NOERROR);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetUniqueId(lua_State* L)
{
	// item:getUniqueId()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		uint32_t uniqueId = item->getUniqueId();
		if (uniqueId == 0) {
			uniqueId = getScriptEnv()->addItem(item);
		}
		lua_pushinteger(L, uniqueId);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetActionId(lua_State* L)
{
	// item:getActionId()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		lua_pushinteger(L, item->getActionId());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemSetActionId(lua_State* L)
{
	// item:setActionId(actionId)
	uint16_t actionId = getNumber<uint16_t>(L, 2);
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		item->setActionId(actionId);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetCount(lua_State* L)
{
	// item:getCount()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		lua_pushinteger(L, item->getItemCount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetCharges(lua_State* L)
{
	// item:getCharges()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		lua_pushinteger(L, item->getCharges());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetFluidType(lua_State* L)
{
	// item:getFluidType()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		lua_pushinteger(L, item->getFluidType());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetWeight(lua_State* L)
{
	// item:getWeight()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		lua_pushinteger(L, item->getWeight());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetWorth(lua_State* L)
{
	// item:getWorth()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		lua_pushinteger(L, item->getWorth());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetSubType(lua_State* L)
{
	// item:getSubType()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		lua_pushinteger(L, item->getSubType());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetName(lua_State* L)
{
	// item:getName()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		pushString(L, item->getName());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetPluralName(lua_State* L)
{
	// item:getPluralName()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		pushString(L, item->getPluralName());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetArticle(lua_State* L)
{
	// item:getArticle()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		pushString(L, item->getArticle());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetPosition(lua_State* L)
{
	// item:getPosition()
	if (const auto item = getSharedPtr<Item>(L, 1)) {
		pushPosition(L, item->getPosition());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetTile(lua_State* L)
{
	// item:getTile()
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto tile = item->getTile()) {
		pushSharedPtr(L, tile);
		setMetatable(L, -1, "Tile");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemHasAttribute(lua_State* L)
{
	// item:hasAttribute(key)
	const auto item = getUserdata<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	itemAttrTypes attribute;
	if (isNumber(L, 2)) {
		attribute = getNumber<itemAttrTypes>(L, 2);
	} else if (isString(L, 2)) {
		attribute = stringToItemAttribute(getString(L, 2));
	} else {
		attribute = ITEM_ATTRIBUTE_NONE;
	}

	pushBoolean(L, item->hasAttribute(attribute));
	return 1;
}

int LuaScriptInterface::luaItemGetAttribute(lua_State* L)
{
	// item:getAttribute(key)
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	itemAttrTypes attribute;
	if (isNumber(L, 2)) {
		attribute = getNumber<itemAttrTypes>(L, 2);
	} else if (isString(L, 2)) {
		attribute = stringToItemAttribute(getString(L, 2));
	} else {
		attribute = ITEM_ATTRIBUTE_NONE;
	}

	if (ItemAttributes::isIntAttrType(attribute)) {
		lua_pushinteger(L, item->getIntAttr(attribute));
	} else if (ItemAttributes::isStrAttrType(attribute)) {
		pushString(L, item->getStrAttr(attribute));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemSetAttribute(lua_State* L)
{
	// item:setAttribute(key, value)
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	itemAttrTypes attribute;
	if (isNumber(L, 2)) {
		attribute = getNumber<itemAttrTypes>(L, 2);
	} else if (isString(L, 2)) {
		attribute = stringToItemAttribute(getString(L, 2));
	} else {
		attribute = ITEM_ATTRIBUTE_NONE;
	}

	if (ItemAttributes::isIntAttrType(attribute)) {
		if (attribute == ITEM_ATTRIBUTE_UNIQUEID) {
			reportErrorFunc(L, "Attempt to set protected key \"uid\"");
			pushBoolean(L, false);
			return 1;
		}

		item->setIntAttr(attribute, getNumber<int32_t>(L, 3));
		pushBoolean(L, true);
	} else if (ItemAttributes::isStrAttrType(attribute)) {
		item->setStrAttr(attribute, getString(L, 3));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemRemoveAttribute(lua_State* L)
{
	// item:removeAttribute(key)
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	itemAttrTypes attribute;
	if (isNumber(L, 2)) {
		attribute = getNumber<itemAttrTypes>(L, 2);
	} else if (isString(L, 2)) {
		attribute = stringToItemAttribute(getString(L, 2));
	} else {
		attribute = ITEM_ATTRIBUTE_NONE;
	}

	bool ret = attribute != ITEM_ATTRIBUTE_UNIQUEID;
	if (ret) {
		item->removeAttribute(attribute);
	} else {
		reportErrorFunc(L, "Attempt to erase protected key \"uid\"");
	}
	pushBoolean(L, ret);
	return 1;
}

int LuaScriptInterface::luaItemGetCustomAttribute(lua_State* L) {
	// item:getCustomAttribute(key)
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	const ItemAttributes::CustomAttribute* attr;
	if (isNumber(L, 2)) {
		attr = item->getCustomAttribute(getNumber<int64_t>(L, 2));
	} else if (isString(L, 2)) {
		attr = item->getCustomAttribute(getString(L, 2));
	} else {
		lua_pushnil(L);
		return 1;
	}

	if (attr) {
		attr->pushToLua(L);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemSetCustomAttribute(lua_State* L) {
	// item:setCustomAttribute(key, value)
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	std::string key;
	if (isNumber(L, 2)) {
		key = std::to_string(getNumber<int64_t>(L, 2));
	} else if (isString(L, 2)) {
		key = getString(L, 2);
	} else {
		lua_pushnil(L);
		return 1;
	}

	ItemAttributes::CustomAttribute val;
	if (isNumber(L, 3)) {
		double tmp = getNumber<double>(L, 3);
		if (std::floor(tmp) < tmp) {
			val.set<double>(tmp);
		} else {
			val.set<int64_t>(tmp);
		}
	} else if (isString(L, 3)) {
		val.set<std::string>(getString(L, 3));
	} else if (isBoolean(L, 3)) {
		val.set<bool>(getBoolean(L, 3));
	} else {
		lua_pushnil(L);
		return 1;
	}

	item->setCustomAttribute(key, val);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemRemoveCustomAttribute(lua_State* L) {
	// item:removeCustomAttribute(key)
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	if (isNumber(L, 2)) {
		pushBoolean(L, item->removeCustomAttribute(getNumber<int64_t>(L, 2)));
	} else if (isString(L, 2)) {
		pushBoolean(L, item->removeCustomAttribute(getString(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemMoveTo(lua_State* L)
{
	// item:moveTo(position or cylinder[, flags])
	auto& itemPtr = getSharedPtr<Item>(L, 1);
	if (not itemPtr)
	{
		lua_pushnil(L);
		return 1;
	}

	ItemPtr item = itemPtr;
	if (not item or item->isRemoved())
	{
		lua_pushnil(L);
		return 1;
	}

	BlackTek::ItemLocation toLocation;
	if (isUserdata(L, 2))
	{
		switch (const LuaDataType type = getUserdataType(L, 2))
		{
			case LuaData_Container:
				toLocation.containerItem = getSharedPtr<Item>(L, 2);
				break;
			case LuaData_Player:
				toLocation.player = getSharedPtr<Player>(L, 2);
				break;
			case LuaData_Tile:
				toLocation.tile = getSharedPtr<Tile>(L, 2);
				break;
			default:
				break;
		}
	}
	else
	{
		toLocation.tile = g_game.map.getTile(getPosition(L, 2));
	}

	if (not toLocation)
	{
		lua_pushnil(L);
		return 1;
	}

	if (item->getLocation() == toLocation)
	{
		pushBoolean(L, true);
		return 1;
	}

	uint32_t flags = getNumber<uint32_t>(L, 3, FLAG_NOLIMIT | FLAG_IGNOREBLOCKITEM | FLAG_IGNOREBLOCKCREATURE | FLAG_IGNORENOTMOVEABLE);

	if (item->isScriptDetached())
	{
		pushBoolean(L, g_game.internalAddItem(toLocation, item, INDEX_ANYWHERE, flags) == RETURNVALUE_NOERROR);
	}
	else
	{
		ItemPtr moveItem = nullptr;
		ReturnValue ret = g_game.internalMoveItem(item->getLocation(), toLocation, INDEX_ANYWHERE, item, item->getItemCount(), std::ref(moveItem), flags);
		if (moveItem)
		{
			const void* oldKey = item.get();
			itemPtr = moveItem;
			updateSharedPtrCache(L, 1, oldKey, moveItem.get());
			setItemMetatable(L, 1, moveItem);
		}
		pushBoolean(L, ret == RETURNVALUE_NOERROR);
	}
	return 1;
}

int LuaScriptInterface::luaItemTransform(lua_State* L)
{
	// item:transform(itemId[, count/subType = -1])
	auto& itemPtr = getSharedPtr<Item>(L, 1);
	if (!itemPtr) {
		lua_pushnil(L);
		return 1;
	}

	ItemPtr item = itemPtr;
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	if (item->isAugmented()) {
		lua_pushboolean(L, false);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	int32_t subType = getNumber<int32_t>(L, 3, -1);
	if (item->getID() == itemId && (subType == -1 || subType == item->getSubType())) {
		pushBoolean(L, true);
		return 1;
	}

	const ItemType& it = Item::items[itemId];
	if (it.stackable) {
		subType = std::min<int32_t>(subType, 100);
	}

	ScriptEnvironment* env = getScriptEnv();
	uint32_t uid = env->addItem(item);

	const auto newItem = g_game.transformItem(item, itemId, subType);

	if (newItem && newItem != item) {
        env->removeItemByUID(uid);
		env->insertItem(uid, newItem);
	}

	const void* oldKey = item.get();
	itemPtr = newItem;
	updateSharedPtrCache(L, 1, oldKey, newItem.get());
	if (newItem)
	{
		setItemMetatable(L, 1, newItem);
	}
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemDecay(lua_State* L)
{
	// item:decay(decayId)
	if (const auto& item = getSharedPtr<Item>(L, 1)) {

		if (item->isAugmented()) {
			lua_pushboolean(L, false);
			return 1;
		}

		if (isNumber(L, 2)) {
			item->setDecayTo(getNumber<int32_t>(L, 2));
		}

		g_game.startDecay(item);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetDescription(lua_State* L)
{
	// item:getDescription(distance)
	if (const auto& item = getSharedPtr<Item>(L, 1)) {
		int32_t distance = getNumber<int32_t>(L, 2);
		pushString(L, item->getDescription(distance));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetSpecialDescription(lua_State* L)
{
	// item:getSpecialDescription()
	if (const auto& item = getSharedPtr<Item>(L, 1)) {
		pushString(L, item->getSpecialDescription());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemHasProperty(lua_State* L)
{
	// item:hasProperty(property)
	if (const auto& item = getSharedPtr<Item>(L, 1)) {
		auto property = getNumber<ITEMPROPERTY>(L, 2);
		pushBoolean(L, item->hasProperty(property));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemIsLoadedFromMap(lua_State* L)
{
	// item:isLoadedFromMap()
	if (const auto& item = getSharedPtr<Item>(L, 1)) {
		pushBoolean(L, item->isLoadedFromMap());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemSetStoreItem(lua_State* L)
{
	// item:setStoreItem(storeItem)
	const auto& item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	item->setStoreItem(getBoolean(L, 2, false));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemIsStoreItem(lua_State* L)
{
	// item:isStoreItem()
	if (const auto& item = getSharedPtr<Item>(L, 1)) {
		pushBoolean(L, item->isStoreItem());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemAddAugment(lua_State* L)
{
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	if (item->isStackable() || item->canDecay() || !item->canTransform() || !item->hasProperty(CONST_PROP_MOVEABLE)) {
		lua_pushboolean(L, false);
		return 1;
	}

	if (isString(L, 2)) {
		std::cout << getString(L, 2) << " \n";
		if (auto augment = BlackTek::Augments::GetAugment(getString(L, 2))) {
			lua_pushboolean(L, item->addAugment(augment));
		} else {
			lua_pushnil(L);
			reportError(__FUNCTION__, "Item::addAugment() argument not found as any name in augments loaded on startup! \n");
		}
	} else if (isUserdata(L, 2)) {
		if (auto augment = getSharedPtr<BlackTek::Augment>(L, 2)) {
			lua_pushboolean(L, item->addAugment(augment));
		} else {
			lua_pushnil(L);
			reportError(__FUNCTION__, "Item::addAugment() invalid userdata passed as argument! \n");
		}
	} else {
		reportError(__FUNCTION__, "Item::addAugment() passed invalid type, must be string or userdata! \n");
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemRemoveAugment(lua_State* L)
{
	const auto item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	if (isString(L, 2)) {
		const auto name = getString(L, 2);
		lua_pushboolean(L, item->removeAugment(name));
	} else if (isUserdata(L, 2)) {
		if (auto augment = getSharedPtr<BlackTek::Augment>(L, 2)) {
			lua_pushboolean(L, item->removeAugment(augment));
		} else {
			reportError(__FUNCTION__, "Item::removeAugment() invalid userdata type passed as argument! \n");
			lua_pushnil(L);
		}
	} else {
		reportError(__FUNCTION__, "Item::removeAugment() passed invalid type, must be string or userdata! \n");
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemIsAugmented(lua_State* L)
{
	const auto& item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}
	lua_pushboolean(L, item->isAugmented());
	return 1;
}

int LuaScriptInterface::luaItemHasAugment(lua_State* L)
{
	const auto& item = getSharedPtr<Item>(L, 1);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}
	
	if (isString(L, 2)) {
		const auto name = getString(L, 2);
		lua_pushboolean(L, item->hasAugment(name));
	} else if (isUserdata(L, 2)) {
		if (std::shared_ptr<BlackTek::Augment> augment = getSharedPtr<BlackTek::Augment>(L, 2)) {
			lua_pushboolean(L, item->hasAugment(augment));
		} else {
			reportError(__FUNCTION__, "Item::hasAugment() invalid userdata type passed as argument! \n");
			lua_pushnil(L);
		}
	} else {
		reportError(__FUNCTION__, "Item::hasAugment() passed invalid type, must be string or userdata! \n");
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemGetAugments(lua_State* L)
{
	const auto& item = getSharedPtr<Item>(L, 1);
	if (not item) 
	{
		lua_pushnil(L);
		return 1;
	}

	if (not item->isAugmented())
	{
        lua_createtable(L, 0, 0);
        return 1;
	}
    const auto& augments = item->getAugments();
	lua_createtable(L, augments->size(), 0);
	int index = 0;
	for (const auto& augment : *augments) {
		pushSharedPtr(L, augment);
		setMetatable(L, -1, "Augment");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaItemGiveCustomSkill(lua_State* L)
{
	// item:giveCustomSkill("skillname")
	// item:giveCustomSkill(CustomSkill)
	// returns bool
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2) and isUserdata(L, 3))
		{
			auto skill_name = getString(L, 2);
			if (auto& skill = getSharedPtr<CustomSkill>(L, 3))
			{
				pushBoolean(L, item->giveCustomSkill(skill_name, std::move(skill)));
			}
		}
		else if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);
			// Items might have predefined skills based on item type/ID
			if (auto skill = Item::items.getItemSkill(skill_name, item->getID()))
			{
				if (skill.has_value())
				{
					auto new_skill = Components::Skills::CustomSkill::make_skill(skill.value());
					pushBoolean(L, item->giveCustomSkill(skill_name, std::move(new_skill)));
					return 1;
				}
			}
			BlackTek::Console::Script::Warn("{}: no predefined skill named '{}' for item id {}", __FUNCTION__, skill_name, item->getID());
			reportErrorFunc(L, fmt::format("No predefined skill named '{}' for this item", skill_name));
			lua_pushnil(L);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			lua_pushnil(L);
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid item userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemAddCustomSkill(lua_State* L)
{
	// item:addSkill("SkillName", levels)
	// returns bool
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2) and isNumber(L, 3))
		{
			auto skill_name = getString(L, 2);
			auto levels_to_add = getNumber<uint16_t>(L, 3);
			if (auto skill = item->getCustomSkill(skill_name))
			{
				pushBoolean(L, skill->addLevels(levels_to_add));
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: item has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else if (not isString(L, 2))
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
		else if (not isNumber(L, 3))
		{
			BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
			reportErrorFunc(L, "levels argument must be a number");
			pushBoolean(L, false);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Error("{}: reached unreachable branch (string/number argument check invariant violated)", __FUNCTION__);
			pushBoolean(L, false);
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemSubtractCustomSkill(lua_State* L)
{
	// item:subtractSkill("SkillName", levels)
	// returns bool
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2) and isNumber(L, 3))
		{
			auto skill_name = getString(L, 2);
			auto levels_to_subtract = getNumber<uint16_t>(L, 3);

			if (auto skill = item->getCustomSkill(skill_name))
			{
				pushBoolean(L, skill->removeLevels(levels_to_subtract));
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: item has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else if (not isString(L, 2))
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
		else if (not isNumber(L, 3))
		{
			BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
			reportErrorFunc(L, "levels argument must be a number");
			pushBoolean(L, false);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Error("{}: reached unreachable branch (string/number argument check invariant violated)", __FUNCTION__);
			pushBoolean(L, false);
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemAddBonusCustomSkill(lua_State* L)
{
	// item:addBonusSkill("SkillName", levels)
	// returns bool
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2) and isNumber(L, 3))
		{
			auto skill_name = getString(L, 2);
			auto levels_to_add = getNumber<uint16_t>(L, 3);
			if (auto skill = item->getCustomSkill(skill_name))
			{
				pushBoolean(L, skill->addBonusLevels(levels_to_add));
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: item has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else if (not isString(L, 2))
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
		else if (not isNumber(L, 3))
		{
			BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
			reportErrorFunc(L, "levels argument must be a number");
			pushBoolean(L, false);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Error("{}: reached unreachable branch (string/number argument check invariant violated)", __FUNCTION__);
			pushBoolean(L, false);
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemSubtractBonusSkill(lua_State* L)
{
	// item:subtractBonusSkill("SkillName", levels)
	// returns bool
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2) and isNumber(L, 3))
		{
			auto skill_name = getString(L, 2);
			auto levels_to_remove = getNumber<uint16_t>(L, 3);

			if (auto skill = item->getCustomSkill(skill_name))
			{
				pushBoolean(L, skill->removeBonusLevels(levels_to_remove));
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: item has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else if (not isString(L, 2))
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
		else if (not isNumber(L, 3))
		{
			BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
			reportErrorFunc(L, "levels argument must be a number");
			pushBoolean(L, false);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Error("{}: reached unreachable branch (string/number argument check invariant violated)", __FUNCTION__);
			pushBoolean(L, false);
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemClearBonusSkill(lua_State* L)
{
	// item:clearBonusSkill("SkillName")
	// returns bool
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);

			if (auto skill = item->getCustomSkill(skill_name))
			{
				skill->setBonus(0);
				pushBoolean(L, true);
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: item has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemRemoveCustomSkill(lua_State* L)
{
	// item:removeSkill("SkillName")
	// returns bool
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);
			pushBoolean(L, item->removeCustomSkill(skill_name));
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemHasCustomSkill(lua_State* L)
{
	// item:hasSkill("SkillName")
	// returns bool
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);
			auto has_skill = (item->getCustomSkill(skill_name) != nullptr) ? true : false;
			pushBoolean(L, has_skill);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemCanGainSkillLevels(lua_State* L)
{
	// item:canSkill("SkillName")
	// returns bool
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);

			if (auto skill = item->getCustomSkill(skill_name))
			{
				auto can_skill = (skill->max() > skill->level()) ? true : false;
				pushBoolean(L, can_skill);
				return 1;
			}
			else
			{
				// item doesn't have that skill
				pushBoolean(L, false);
				return 1;
			}
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemGetCustomSkillLevel(lua_State* L)
{
	// item:getSkillLevel("SkillName", bonus = true)
	// returns number value
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);
			bool include_bonus = isBoolean(L, 3) ? (getBoolean(L, 3)) : true;

			if (auto skill = item->getCustomSkill(skill_name))
			{
				lua_pushinteger(L, skill->level(include_bonus));
			}
			else
			{
				// item doesn't have that skill
				lua_pushinteger(L, 0);
				return 1;
			}
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			lua_pushinteger(L, 0);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemGetCustomSkillUserData(lua_State* L)
{
	// item:getSkill("SkillName")
	// returns userdata
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);

			if (auto skill = item->getCustomSkill(skill_name))
			{
				pushSharedPtr(L, skill);
				setMetatable(L, -1, "Skill");
				return 1;
			}
			else
			{
				// item doesn't have that skill
				lua_pushnil(L);
				return 1;
			}
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			lua_pushnil(L);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaItemGiveStat(lua_State* L)
{
	// item:giveStat(id, max_points, <optional> current_points)
	// item:giveStat(id, stat)

	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		const auto& stat_id = getNumber<uint32_t>(L, 2);
		const auto& max_points = getNumber<uint32_t>(L, 3);
		uint32_t current_points = (lua_gettop(L) > 3 and isNumber(L, 4)) ? getNumber<uint32_t>(L, 4) : 0;

		pushBoolean(L, item->giveCustomStat(stat_id, max_points, current_points));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid item userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}
	// should be unreachable
	return 0;
}

// todo : possibly give option to return the removed stat for reuse to avoid deep copying in scripts.
int LuaScriptInterface::luaItemRemoveStat(lua_State* L)
{
	// item:removeStat(id)
	// -- returns bool

	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		pushBoolean(L, item->removeCustomStat(stat_id));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid item userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}
	// should be unreachable
	return 0;
}

int LuaScriptInterface::luaItemIncreaseStat(lua_State* L)
{
	// item:increaseStat(id, number)
	// -- returns bool

	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		const auto amount = getNumber<uint32_t>(L, 3);
		pushBoolean(L, item->increaseCustomStat(stat_id, amount));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid item userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	return 0;
}

int LuaScriptInterface::luaItemDecreaseStat(lua_State* L)
{
	// item:decreaseStat(id, number)
	// -- returns bool

	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		const auto amount = getNumber<uint32_t>(L, 3);
		pushBoolean(L, item->decreaseCustomStat(stat_id, amount));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid item userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	return 0;
}

int LuaScriptInterface::luaItemHasStat(lua_State* L)
{
	// item:hasStat(id)
	// -- returns bool

	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		pushBoolean(L, item->hasCustomStat(stat_id));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid item userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	return 0;
}

int LuaScriptInterface::luaItemGetStat(lua_State* L)
{
	// item:getStat(id)
	// -- returns Stat userdata or nil

	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		if (auto stat = item->getCustomStat(stat_id))
		{
			pushSharedPtr(L, stat);
			setMetatable(L, -1, "Stat");
		}
		else
		{
			lua_pushnil(L);
		}
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid item userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}
}

int LuaScriptInterface::luaItemGetStats(lua_State* L)
{
	// item:getStats()
	// -- returns false if there are none, or a table of all the stats the item has if any exist

	if (auto& item = getSharedPtr<Item>(L, 1))
	{

		if (not item->hasCustomStats())
		{
			pushBoolean(L, false);
			return 1;
		}

		const auto& stats = item->getCustomStats();

		lua_createtable(L, stats.size(), 0);

		int index = 0;
		for (const auto& stat : stats) {
			pushSharedPtr(L, stat.second);
			setMetatable(L, -1, "Stat");
			lua_rawseti(L, -2, ++index);
		}
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid item userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	return 0;
}

int LuaScriptInterface::luaAugmentRegister(lua_State* L)
{
	const auto& augment = getSharedPtr<BlackTek::Augment>(L, 1);
	if (not augment)
	{
		lua_pushnil(L);
		return 1;
	}

	if (BlackTek::Augments::GetAugment(augment->getName()))
	{
		// already registered
		lua_pushboolean(L, 0);
		return 1;
	}
	BlackTek::Augments::AddAugment(augment);
	lua_pushboolean(L, 1);
	return 1;
}

int LuaScriptInterface::luaAugmentCreate(lua_State* L)
{
	// Todo: change this to use tables for modifiers
	// Augment(name, description, modifier or table_of_modifiers)

	if (isString(L, 2)) {
		const auto name = getString(L, 2);

		if (const auto augment = BlackTek::Augments::GetAugment(name)) {
			pushSharedPtr(L, augment);
			setMetatable(L, -1, "Augment");
			return 1; // return early here because we found a global augment with this name
		}

		auto description = getString(L, 3);
		if (isUserdata(L, 4)) {
			if (auto modifier = getUserdata<DamageModifier>(L, 4)) {
				auto augment = BlackTek::Augment::MakeAugment(name, description);
				//augment->addModifier(modifier);
				pushSharedPtr(L, augment);
				setMetatable(L, -1, "Augment");
			} else {
				reportError(__FUNCTION__, "Invalid Userdata For Modifier Parameter used during Augment Creation \n");
				lua_pushnil(L);
			}
		} else if (isTable(L, 4)) {
			auto list = std::vector<std::shared_ptr<DamageModifier>>();
			list.reserve(24);

			// Iterate over the table at index 4
			lua_pushnil(L);  // First key for lua_next
			while (lua_next(L, 4) != 0) {
				// Check if the value is userdata and of type DamageModifier
				if (isUserdata(L, -1)) {
					if (auto modifier = getSharedPtr<DamageModifier>(L, -1)) {
						list.emplace_back(modifier);
					} else {
						reportError(__FUNCTION__, "Invalid userdata in table element\n");
					}
				} else {
					reportError(__FUNCTION__, "Non-userdata found in table element\n");
				}
				// Remove the value, keep the key for lua_next
				lua_pop(L, 1);
			}

			// Create augment with all modifiers
			// To-do : Add augments created this particular way to global table
			const auto augment = BlackTek::Augment::MakeAugment(name, description);
			for (auto& modifier : list) {
				//augment->addModifier(modifier);
			}
			pushSharedPtr(L, augment);
			setMetatable(L, -1, "Augment");
		} else {
			reportError(__FUNCTION__, "Invalid parameter for Augment Creation\n");
			lua_pushnil(L);
		}
	}
	
	
	return 1;
}

	
int LuaScriptInterface::luaAugmentSetName(lua_State* L)
{
	// Augment:setName(newName)
	const auto augment = getSharedPtr<BlackTek::Augment>(L, 1);
	if (!augment) {
		reportError(__FUNCTION__, "Invalid Augment userdata\n");
		return 0;
	}

	auto newName = getString(L, 2);
	//augment->setName(newName);
	return 0;
}

int LuaScriptInterface::luaAugmentSetDescription(lua_State* L)
{
	// Augment:getDescription(newDescription)
	const auto augment = getSharedPtr<BlackTek::Augment>(L, 1);
	if (!augment) {
		reportError(__FUNCTION__, "Invalid Augment userdata\n");
		return 0;
	}

	const auto newDescription = getString(L, 2);
	//augment->setDescription(newDescription);
	return 0;
}

int LuaScriptInterface::luaAugmentGetName(lua_State* L) {
	// Augment:getName()
	const auto augment = getSharedPtr<BlackTek::Augment>(L, 1); // Get augment object
	if (!augment) {
		reportError(__FUNCTION__, "Invalid Augment userdata\n");
		lua_pushnil(L);
		return 1;
	}

	const std::string name = augment->getName();
	pushString(L, name);
	return 1;
}

int LuaScriptInterface::luaAugmentGetDescription(lua_State* L) {
	// Augment:getDescription()
	const auto& augment = getSharedPtr<BlackTek::Augment>(L, 1);
	if (!augment) {
		reportError(__FUNCTION__, "Invalid Augment userdata\n");
		lua_pushnil(L);
		return 1;
	}

	const std::string description = augment->getDescription();
	pushString(L, description);
	return 1;
}

// To-do : The following methods that return 0 should all be converted to return something (boolean for most).
int LuaScriptInterface::luaAugmentAddDamageModifier(lua_State* L)
{
	// Augment:addDamageModifier(modifier)
	const auto augment = getSharedPtr<BlackTek::Augment>(L, 1);
	if (!augment) {
		reportError(__FUNCTION__, "Invalid Augment userdata\n");
		return 0;
	}

	auto modifier = getSharedPtr<DamageModifier>(L, 2);
	if (!modifier) {
		reportError(__FUNCTION__, "Invalid DamageModifier userdata\n");
		return 0;
	}

	//augment->addModifier(modifier);
	return 0;
}

int LuaScriptInterface::luaAugmentRemoveDamageModifier(lua_State* L)
{
	// Augment:RemoveDamageModifier(modifier)
	const auto augment = getSharedPtr<BlackTek::Augment>(L, 1);
	if (!augment) {
		reportError(__FUNCTION__, "Invalid Augment userdata\n");
		return 0;
	}

	auto modifier = getSharedPtr<DamageModifier>(L, 2);
	if (!modifier) {
		reportError(__FUNCTION__, "Invalid DamageModifier userdata\n");
		return 0;
	}

	//augment->removeModifier(modifier);
	return 0;
}

int LuaScriptInterface::luaAugmentGetAttackModifiers(lua_State* L) {
	// Augment:GetAttackModifiers([modType])
	const auto augment = getSharedPtr<BlackTek::Augment>(L, 1);
	if (!augment) {
		reportError(__FUNCTION__, "Invalid Augment userdata\n");
		lua_pushnil(L);
		return 1;
	}

	std::vector<std::shared_ptr<DamageModifier>> modifiers;

	//if (lua_gettop(L) > 1 && lua_isinteger(L, 2)) {
	//	const uint8_t modType = static_cast<uint8_t>(lua_tointeger(L, 2));
	//	modifiers = augment->getAttackModifiers(modType);
	//} else {
	//	modifiers = augment->getAttackModifiers();
	//}

	lua_newtable(L);
	int index = 1;
	for (const auto& modifier : modifiers) {
		pushSharedPtr(L, modifier);
		setMetatable(L, -1, "DamageModifier");
		lua_rawseti(L, -2, index++);
	}

	return 1;
}

int LuaScriptInterface::luaAugmentGetDefenseModifiers(lua_State* L) {
	// Augment:GetDefenseModifiers([modType])
	const auto augment = getSharedPtr<BlackTek::Augment>(L, 1);
	if (!augment) {
		reportError(__FUNCTION__, "Invalid Augment userdata\n");
		lua_pushnil(L);
		return 1;
	}

	std::vector<std::shared_ptr<DamageModifier>> modifiers;

	//if (lua_gettop(L) > 1 && lua_isinteger(L, 2)) {
	//	uint8_t modType = static_cast<uint8_t>(lua_tointeger(L, 2));
	//	modifiers = augment->getDefenseModifiers(modType);
	//} else {
	//	modifiers = augment->getDefenseModifiers();
	//}

	lua_newtable(L);
	int index = 1;
	for (const auto& modifier : modifiers) {
		pushSharedPtr(L, modifier);
		setMetatable(L, -1, "DamageModifier");
		lua_rawseti(L, -2, index++);
	}

	return 1;
}


void LuaScriptInterface::pushDamageModifier(lua_State* L, const std::shared_ptr<DamageModifier>& modifier) {
    if (modifier) {
        pushSharedPtr(L, modifier);
        setMetatable(L, -1, "DamageModifier");
    } else {
        lua_pushnil(L);
    }
}

// DamageModifier
int LuaScriptInterface::luaDamageModifierCreate(lua_State* L)
{
	auto modifier = std::make_shared<DamageModifier>();
	pushSharedPtr(L, modifier);
	setMetatable(L, -1, "DamageModifier");
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetType(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->setType(getNumber<uint8_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetStance(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->mod_stance = getNumber<uint8_t>(L, 2);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetChance(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->setChance(getNumber<uint8_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetValue(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->setValue(getNumber<uint16_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetRateFactor(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->setFactor(getNumber<uint8_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetCombatFilter(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->setCombatType(getNumber<uint16_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetOriginFilter(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->setOriginType(getNumber<uint8_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetRaceFilter(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->setRaceType(getNumber<uint8_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetCreatureTypeFilter(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->setCreatureType(getNumber<uint8_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierSetCreatureName(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	modifier->setCreatureName(getString(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetType(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->getType());
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetStance(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->getStance());
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetChance(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->getChance());
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetValue(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->getValue());
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetFactor(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->factor);
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetCombatType(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->getDamageType());
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetOriginType(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->getOriginType());
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetRaceType(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->getRaceType());
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetCreatureType(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->getCreatureType());
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetCreatureName(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	pushString(L, modifier->getMonsterName());
	return 1;
}

int LuaScriptInterface::luaDamageModifierGetConversionType(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	lua_pushinteger(L, modifier->getConversionType());
	return 1;
}

int LuaScriptInterface::luaDamageModifierIsPercent(lua_State* L)
{
	const auto modifier = getSharedPtr<DamageModifier>(L, 1);
	if (not modifier) { lua_pushnil(L); return 1; }
	pushBoolean(L, modifier->isPercent());
	return 1;
}

// Container
int LuaScriptInterface::luaContainerCreate(lua_State* L)
{
	// Container(uid)
	const uint32_t id = getNumber<uint32_t>(L, 2);

	if (const auto container = getScriptEnv()->getContainerByUID(id)) {
		const auto containerItem = container->getOwner();
		pushSharedPtr(L, containerItem);
		setItemMetatable(L, -1, containerItem);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaContainerDelete(lua_State* L)
{
	if (auto& item = getSharedPtr<Item>(L, 1))
	{
		item.reset();
	}
	return 0;
}

int LuaScriptInterface::luaContainerGetSize(lua_State* L)
{
	// container:getSize()
	const auto item = getSharedPtr<Item>(L, 1);
	if (const auto container = item ? item->getContainer() : nullptr)
	{
		lua_pushinteger(L, container->size());
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaContainerGetCapacity(lua_State* L)
{
	// container:getCapacity()
	const auto item = getSharedPtr<Item>(L, 1);
	if (const auto container = item ? item->getContainer() : nullptr)
	{
		lua_pushinteger(L, container->capacity());
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaContainerGetEmptySlots(lua_State* L)
{
	// container:getEmptySlots([recursive = false])
	const auto selfItem = getSharedPtr<Item>(L, 1);
	const auto container = selfItem ? selfItem->getContainer() : nullptr;
	if (!container) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t slots = container->capacity() - container->size();
	if (getBoolean(L, 2, false)) {
		for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
			if (const auto tmpContainer = (*it)->getContainer()) {
				slots += tmpContainer->capacity() - tmpContainer->size();
			}
		}
	}
	lua_pushinteger(L, slots);
	return 1;
}

int LuaScriptInterface::luaContainerGetItemHoldingCount(lua_State* L)
{
	// container:getItemHoldingCount()
	const auto item = getSharedPtr<Item>(L, 1);
	if (const auto container = item ? item->getContainer() : nullptr)
	{
		lua_pushinteger(L, container->getItemHoldingCount());
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaContainerGetItem(lua_State* L)
{
	// container:getItem(index)
	const auto selfItem = getSharedPtr<Item>(L, 1);
	const auto container = selfItem ? selfItem->getContainer() : nullptr;
	if (!container) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t index = getNumber<uint32_t>(L, 2);
	if (const auto item = container->getItemByIndex(index)) {
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaContainerHasItem(lua_State* L)
{
	// container:hasItem(item)
	const auto selfItem = getSharedPtr<Item>(L, 1);
	const auto container = selfItem ? selfItem->getContainer() : nullptr;
	const auto item = getSharedPtr<Item>(L, 2);
	if (container and item)
	{
		pushBoolean(L, container->isHoldingItem(item));
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaContainerAddItem(lua_State* L)
{
	const auto selfItem = getSharedPtr<Item>(L, 1);
	const auto container = selfItem ? selfItem->getContainer() : nullptr;
	if (!container) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	const ItemType& it = Item::items[itemId];
	int32_t itemCount = 1;
	int32_t subType = 1;
	uint32_t count = getNumber<uint32_t>(L, 3, 1);

	if (it.hasSubType()) {
		if (it.stackable) {
			itemCount = std::ceil(count / 100.f);
		}
		subType = count;
	} else {
		itemCount = std::max<int32_t>(1, count);
	}

	bool hasTable = itemCount > 1;
	if (hasTable) {
		lua_newtable(L);
	} else if (itemCount == 0) {
		lua_pushnil(L);
		return 1;
	}

	int32_t index = getNumber<int32_t>(L, 4, INDEX_ANYWHERE);
	uint32_t flags = getNumber<uint32_t>(L, 5, 0);

	for (int32_t i = 1; i <= itemCount; ++i) {
		const int32_t stackCount = std::min<int32_t>(subType, 100);
		auto item = Item::CreateItem(itemId, stackCount);
		if (!item) {
			reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
			if (!hasTable) {
				lua_pushnil(L);
			}
			return 1;
		}

		if (it.stackable) {
			subType -= stackCount;
		}
		ReturnValue ret = g_game.internalAddItem({ .containerItem = container->getOwner() }, item, index, flags);
		if (ret != RETURNVALUE_NOERROR) {
			item.reset();
			if (!hasTable) {
				lua_pushnil(L);
			}
			return 1;
		}

		if (hasTable) {
			lua_pushinteger(L, i);
			pushSharedPtr(L, item);
			setItemMetatable(L, -1, item);
			lua_settable(L, -3);
		} else {
			pushSharedPtr(L, item);
			setItemMetatable(L, -1, item);
		}
	}
	return 1;
}

int LuaScriptInterface::luaContainerAddItemEx(lua_State* L)
{
	const auto item = getSharedPtr<Item>(L, 2);
	if (!item) {
		lua_pushnil(L);
		return 1;
	}

	const auto selfItem = getSharedPtr<Item>(L, 1);
	const auto container = selfItem ? selfItem->getContainer() : nullptr;
	if (!container) {
		lua_pushnil(L);
		return 1;
	}

	if (not item->isScriptDetached())
	{
		reportErrorFunc(L, "Item already has a parent");
		lua_pushnil(L);
		return 1;
	}

	int32_t index = getNumber<int32_t>(L, 3, INDEX_ANYWHERE);
	uint32_t flags = getNumber<uint32_t>(L, 4, 0);
	ReturnValue ret = g_game.internalAddItem({ .containerItem = container->getOwner() }, item, index, flags);
	if (ret == RETURNVALUE_NOERROR) {
		ScriptEnvironment::removeTempItem(item);
	}
	lua_pushinteger(L, ret);
	return 1;
}

int LuaScriptInterface::luaContainerGetCorpseOwner(lua_State* L)
{
	// container:getCorpseOwner()
	const auto item = getSharedPtr<Item>(L, 1);
	if (const auto container = item ? item->getContainer() : nullptr)
	{
		lua_pushinteger(L, container->getOwner()->getCorpseOwner());
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaContainerGetItemCountById(lua_State* L)
{
	// container:getItemCountById(itemId[, subType = -1])
	const auto selfItem = getSharedPtr<Item>(L, 1);
	const auto container = selfItem ? selfItem->getContainer() : nullptr;
	if (!container) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	int32_t subType = getNumber<int32_t>(L, 3, -1);
	lua_pushinteger(L, container->getItemTypeCount(itemId, subType));
	return 1;
}

int LuaScriptInterface::luaContainerGetContentDescription(lua_State* L)
{
	// container:getContentDescription()
	const auto item = getSharedPtr<Item>(L, 1);
	if (const auto container = item ? item->getContainer() : nullptr)
	{
		pushString(L, container->getContentDescription());
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaContainerGetItems(lua_State* L)
{
	// container:getItems([recursive = false])
	const auto selfItem = getSharedPtr<Item>(L, 1);
	const auto container = selfItem ? selfItem->getContainer() : nullptr;
	if (!container) {
		lua_pushnil(L);
		return 1;
	}

	bool recursive = getBoolean(L, 2, false);

	int index = 0;
	if (recursive) {
		lua_newtable(L);
		for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
			const auto item = *it;
			pushSharedPtr(L, item);
			setItemMetatable(L, -1, item);
			lua_rawseti(L, -2, ++index);
		}
	} else {
		const auto& itemList = container->getItemList();
		lua_createtable(L, static_cast<int>(itemList.size()), 0);
		for (const auto& item : itemList) {
			pushSharedPtr(L, item);
			setItemMetatable(L, -1, item);
			lua_rawseti(L, -2, ++index);
		}
	}
	return 1;
}

// Teleport
int LuaScriptInterface::luaTeleportCreate(lua_State* L)
{
	// Teleport(uid)
	const uint32_t id = getNumber<uint32_t>(L, 2);

	if (const auto item = getScriptEnv()->getItemByUID(id); item && item->getTeleport()) {
		pushSharedPtr(L, item);
		setMetatable(L, -1, "Teleport");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTeleportDelete(lua_State* L)
{
	if (auto& teleport = getSharedPtr<Item>(L, 1))
	{
		teleport.reset();
	}
	return 0;
}

int LuaScriptInterface::luaTeleportGetDestination(lua_State* L)
{
	// teleport:getDestination()
	if (const auto teleport = getSharedPtr<Item>(L, 1))
	{
		pushPosition(L, teleport->getDestPos());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTeleportSetDestination(lua_State* L)
{
	// teleport:setDestination(position)
	if (const auto teleport = getSharedPtr<Item>(L, 1))
	{
		teleport->setDestPos(getPosition(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Creature
int LuaScriptInterface::luaCreatureCreate(lua_State* L)
{
	// Creature(id or name or userdata)
	CreaturePtr creature;
	if (isNumber(L, 2)) {
		creature = g_game.getCreatureByID(getNumber<uint32_t>(L, 2));
	} else if (isString(L, 2)) {
		creature = g_game.getCreatureByName(getString(L, 2));
	} else if (isUserdata(L, 2)) {
		if (const LuaDataType type = getUserdataType(L, 2); type != LuaData_Player && type != LuaData_Monster && type != LuaData_Npc) {
			lua_pushnil(L);
			return 1;
		}
		creature = getSharedPtr<Creature>(L, 2);
	} else {
		creature = nullptr;
	}

	if (creature) {
		pushSharedPtr(L, creature);
		setCreatureMetatable(L, -1, creature);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureDelete(lua_State* L)
{
	if (auto& creature = getSharedPtr<Creature>(L, 1)) {
		creature.reset();
	}
	return 0;
}

int LuaScriptInterface::luaCreatureGetEvents(lua_State* L)
{
	// creature:getEvents(type)
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const CreatureEventType_t eventType = getNumber<CreatureEventType_t>(L, 2);
	const auto& eventList = creature->getCreatureEvents(eventType);
	lua_createtable(L, eventList.size(), 0);

	int index = 0;
	for (const auto event : eventList) {
		pushString(L, event->getName());
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureRegisterEvent(lua_State* L)
{
	// creature:registerEvent(name)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		const std::string& name = getString(L, 2);
		pushBoolean(L, creature->registerCreatureEvent(name));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureUnregisterEvent(lua_State* L)
{
	// creature:unregisterEvent(name)
	const std::string& name = getString(L, 2);
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		pushBoolean(L, creature->unregisterCreatureEvent(name));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureIsRemoved(lua_State* L)
{
	// creature:isRemoved()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		pushBoolean(L, creature->isRemoved());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureIsCreature(lua_State* L)
{
	// creature:isCreature()
	pushBoolean(L, getSharedPtr<const Creature>(L, 1) != nullptr);
	return 1;
}

int LuaScriptInterface::luaCreatureIsInGhostMode(lua_State* L)
{
	// creature:isInGhostMode()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		pushBoolean(L, creature->isInGhostMode());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureIsHealthHidden(lua_State* L)
{
	// creature:isHealthHidden()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		pushBoolean(L, creature->isHealthHidden());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureIsMovementBlocked(lua_State* L)
{
	// creature:isMovementBlocked()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		pushBoolean(L, creature->isMovementBlocked());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureCanSee(lua_State* L)
{
	// creature:canSee(position)
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		const Position& position = getPosition(L, 2);
		pushBoolean(L, creature->canSee(position));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureCanSeeCreature(lua_State* L)
{
	// creature:canSeeCreature(creature)
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		const auto other_creature = getCreature(L, 2);
		if (!other_creature) {
			reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		pushBoolean(L, creature->canSeeCreature(other_creature));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureCanSeeGhostMode(lua_State* L)
{
	// creature:canSeeGhostMode(creature)
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		const auto otherCreature = getCreature(L, 2);
		if (!otherCreature) {
			reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		pushBoolean(L, creature->canSeeGhostMode(otherCreature));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureCanSeeInvisibility(lua_State* L)
{
	// creature:canSeeInvisibility()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		pushBoolean(L, creature->canSeeInvisibility());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetParent(lua_State* L)
{
	// creature:getParent()
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	TilePtr tile = creature->getTile();
	if (not tile)
	{
		lua_pushnil(L);
		return 1;
	}

	pushSharedPtr(L, tile);
	setMetatable(L, -1, "Tile");
	return 1;
}

int LuaScriptInterface::luaCreatureGetId(lua_State* L)
{
	// creature:getId()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		lua_pushinteger(L, creature->getID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetName(lua_State* L)
{
	// creature:getName()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		pushString(L, creature->getName());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetTarget(lua_State* L)
{
	// creature:getTarget()
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto target = creature->getAttackedCreature()) {
		pushSharedPtr(L, target);
		setCreatureMetatable(L, -1, target);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureSetTarget(lua_State* L)
{
	// creature:setTarget(target)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		pushBoolean(L, creature->setAttackedCreature(getCreature(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetFollowCreature(lua_State* L)
{
	// creature:getFollowCreature()
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto followCreature = creature->getFollowCreature()) {
		pushSharedPtr(L, followCreature);
		setCreatureMetatable(L, -1, followCreature);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureSetFollowCreature(lua_State* L)
{
	// creature:setFollowCreature(followedCreature)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		pushBoolean(L, creature->setFollowCreature(getCreature(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetMaster(lua_State* L)
{
	// creature:getMaster()
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const auto master = creature->getMaster();
	if (!master) {
		lua_pushnil(L);
		return 1;
	}

	pushSharedPtr(L, master);
	setCreatureMetatable(L, -1, master);
	return 1;
}

int LuaScriptInterface::luaCreatureSetMaster(lua_State* L)
{
	// creature:setMaster(master)
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, creature->setMaster(getCreature(L, 2)));

	// update summon icon
	g_game.notifySpectators(creature);
	return 1;
}

int LuaScriptInterface::luaCreatureGetLight(lua_State* L)
{
	// creature:getLight()
	const auto creature = getSharedPtr<const Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const LightInfo lightInfo = creature->getCreatureLight();
	lua_pushinteger(L, lightInfo.level);
	lua_pushinteger(L, lightInfo.color);
	return 2;
}

int LuaScriptInterface::luaCreatureSetLight(lua_State* L)
{
	// creature:setLight(color, level)
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	LightInfo light;
	light.color = getNumber<uint8_t>(L, 2);
	light.level = getNumber<uint8_t>(L, 3);
	creature->setCreatureLight(light);
	g_game.changeLight(creature);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCreatureGetSpeed(lua_State* L)
{
	// creature:getSpeed()
	if (const auto creature = getUserdata<const Creature>(L, 1)) {
		lua_pushinteger(L, creature->getSpeed());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetBaseSpeed(lua_State* L)
{
	// creature:getBaseSpeed()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		lua_pushinteger(L, creature->getBaseSpeed());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureChangeSpeed(lua_State* L)
{
	// creature:changeSpeed(delta)
	const auto creature = getCreature(L, 1);
	if (!creature) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	int32_t delta = getNumber<int32_t>(L, 2);
	g_game.changeSpeed(creature, delta);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCreatureSetDropLoot(lua_State* L)
{
	// creature:setDropLoot(doDrop)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		creature->setDropLoot(getBoolean(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureSetSkillLoss(lua_State* L)
{
	// creature:setSkillLoss(skillLoss)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		creature->setSkillLoss(getBoolean(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetPosition(lua_State* L)
{
	// creature:getPosition()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		pushPosition(L, creature->getPosition());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetTile(lua_State* L)
{
	// creature:getTile()
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto tile = creature->getTile()) {
		pushSharedPtr(L, tile);
		setMetatable(L, -1, "Tile");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetDirection(lua_State* L)
{
	// creature:getDirection()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		lua_pushinteger(L, creature->getDirection());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureSetDirection(lua_State* L)
{
	// creature:setDirection(direction)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		pushBoolean(L, g_game.internalCreatureTurn(creature, getNumber<Direction>(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetHealth(lua_State* L)
{
	// creature:getHealth()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		lua_pushinteger(L, creature->getHealth());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureSetHealth(lua_State* L)
{
	// creature:setHealth(health)
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	creature->health = std::min<int32_t>(getNumber<uint32_t>(L, 2), creature->healthMax);
	g_game.addCreatureHealth(creature);

	if (const auto player = creature->getPlayer()) {
		player->sendStats();
	}
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCreatureAddHealth(lua_State* L)
{
	// creature:addHealth(healthChange)
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const int32_t healthChange = getNumber<int32_t>(L, 2);
	if (healthChange >= 0)
	{
		auto heal = BlackTek::g_combat_registry.Create(
		    static_cast<uint16_t>(BlackTek::Combat::DamageType::Healing),
		    static_cast<uint32_t>(healthChange));
		heal->SetConfig(BlackTek::Combat::Config::HealthTarget);
		heal->SetConfig(BlackTek::Combat::Config::TrueDamage);
		heal->heal_target(creature, creature, true);
	}
	else
	{
		auto dmg = BlackTek::g_combat_registry.Create(
		    static_cast<uint16_t>(BlackTek::Combat::DamageType::Undefined),
		    static_cast<uint32_t>(-healthChange));
		dmg->SetConfig(BlackTek::Combat::Config::TrueDamage);
		dmg->strike_target(creature, creature, true);
	}
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCreatureGetMaxHealth(lua_State* L)
{
	// creature:getMaxHealth()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		lua_pushinteger(L, creature->getMaxHealth());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureSetMaxHealth(lua_State* L)
{
	// creature:setMaxHealth(maxHealth)
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	creature->healthMax = getNumber<uint32_t>(L, 2);
	creature->health = std::min<int32_t>(creature->health, creature->healthMax);
	g_game.addCreatureHealth(creature);

	if (const auto player = creature->getPlayer()) {
		player->sendStats();
	}
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCreatureSetHiddenHealth(lua_State* L)
{
	// creature:setHiddenHealth(hide)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		creature->setHiddenHealth(getBoolean(L, 2));
		g_game.addCreatureHealth(creature);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureSetMovementBlocked(lua_State* L)
{
	// creature:setMovementBlocked(state)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		creature->setMovementBlocked(getBoolean(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetSkull(lua_State* L)
{
	// creature:getSkull()
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		lua_pushinteger(L, creature->getSkull());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureSetSkull(lua_State* L)
{
	// creature:setSkull(skull)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		creature->setSkull(getNumber<Skulls_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetOutfit(lua_State* L)
{
	// creature:getOutfit()
	if (const auto creature = getSharedPtr<const Creature>(L, 1)) {
		pushOutfit(L, creature->getCurrentOutfit());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureSetOutfit(lua_State* L)
{
	// creature:setOutfit(outfit)
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		creature->defaultOutfit = getOutfit(L, 2);
		g_game.internalCreatureChangeOutfit(creature, creature->defaultOutfit);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetCondition(lua_State* L)
{
	// creature:getCondition(conditionType[, conditionId = CONDITIONID_COMBAT[, subId = 0]])
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	ConditionType_t conditionType = getNumber<ConditionType_t>(L, 2);
	ConditionId_t conditionId = getNumber<ConditionId_t>(L, 3, CONDITIONID_COMBAT);
	uint32_t subId = getNumber<uint32_t>(L, 4, 0);

	if (const auto condition = creature->getCondition(conditionType, conditionId, subId)) {
		pushUserdata<Condition>(L, condition);
		setWeakMetatable(L, -1, "Condition");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureAddCondition(lua_State* L)
{
	// creature:addCondition(condition[, force = false])
	const auto creature = getSharedPtr<Creature>(L, 1);
	Condition* condition = getUserdata<Condition>(L, 2);
	if (creature && condition) {
		const bool force = getBoolean(L, 3, false);
		pushBoolean(L, creature->addCondition(condition->clone(), force));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureRemoveCondition(lua_State* L)
{
	// creature:removeCondition(conditionType[, conditionId = CONDITIONID_COMBAT[, subId = 0[, force = false]]])
	// creature:removeCondition(condition[, force = false])
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	Condition* condition = nullptr;

	bool force = false;

	if (isUserdata(L, 2)) {
		condition = getUserdata<Condition>(L, 2);
		force = getBoolean(L, 3, false);
	} else {
		ConditionType_t conditionType = getNumber<ConditionType_t>(L, 2);
		ConditionId_t conditionId = getNumber<ConditionId_t>(L, 3, CONDITIONID_COMBAT);
		uint32_t subId = getNumber<uint32_t>(L, 4, 0);
		condition = creature->getCondition(conditionType, conditionId, subId);
		force = getBoolean(L, 5, false);
	}

	if (condition) {
		creature->removeCondition(condition, force);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureHasCondition(lua_State* L)
{
	// creature:hasCondition(conditionType[, subId = 0])
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const auto conditionType = getNumber<ConditionType_t>(L, 2);
	const uint32_t subId = getNumber<uint32_t>(L, 3, 0);
	pushBoolean(L, creature->hasCondition(conditionType, subId));
	return 1;
}

int LuaScriptInterface::luaCreatureIsImmune(lua_State* L)
{
	// creature:isImmune(condition or conditionType)
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (isNumber(L, 2)) {
		pushBoolean(L, creature->isImmune(getNumber<ConditionType_t>(L, 2)));
	} else if (Condition* condition = getUserdata<Condition>(L, 2)) {
		pushBoolean(L, creature->isImmune(condition->getType()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureRemove(lua_State* L)
{
	// creature:remove()
	auto creaturePtr = getSharedPtr<Creature>(L, 1);
	if (!creaturePtr) {
		lua_pushnil(L);
		return 1;
	}

	auto creature = creaturePtr;
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (auto player = creature->getPlayer()) {
		player->kickPlayer(true);
	} else {
		g_game.removeCreature(creature);
	}

	creaturePtr = nullptr;
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCreatureTeleportTo(lua_State* L)
{
	// creature:teleportTo(position[, pushMovement = false])
	bool pushMovement = getBoolean(L, 3) || false ;

	const Position& position = getPosition(L, 2);
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const Position oldPosition = creature->getPosition();
	if (g_game.internalTeleport(creature, position, pushMovement) != RETURNVALUE_NOERROR) {
		pushBoolean(L, false);
		return 1;
	}

	if (pushMovement) {
		if (oldPosition.x == position.x) {
			if (oldPosition.y < position.y) {
				g_game.internalCreatureTurn(creature, DIRECTION_SOUTH);
			} else {
				g_game.internalCreatureTurn(creature, DIRECTION_NORTH);
			}
		} else if (oldPosition.x > position.x) {
			g_game.internalCreatureTurn(creature, DIRECTION_WEST);
		} else if (oldPosition.x < position.x) {
			g_game.internalCreatureTurn(creature, DIRECTION_EAST);
		}
	}
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCreatureSay(lua_State* L)
{
	// creature:say(text[, type = TALKTYPE_MONSTER_SAY[, ghost = false[, target = nullptr[, position]]]])
	int parameters = lua_gettop(L);

	Position position;
	if (parameters >= 6) {
		position = getPosition(L, 6);
		if (!position.x || !position.y) {
			reportErrorFunc(L, "Invalid position specified.");
			pushBoolean(L, false);
			return 1;
		}
	}

	CreaturePtr target = nullptr;
	if (parameters >= 5) {
		target = getCreature(L, 5);
	}

	const bool ghost = getBoolean(L, 4, false);

	const SpeakClasses type = getNumber<SpeakClasses>(L, 3, TALKTYPE_MONSTER_SAY);
	const std::string& text = getString(L, 2);
	const CreaturePtr creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	SpectatorVec spectators;
	if (target) {
		spectators.emplace_back(target);
		spectators.partitionByType();
	}

	// Prevent infinity echo on event onHear
	const bool echo = getScriptEnv()->getScriptId() == g_events->getScriptId(EventInfoId::CREATURE_ONHEAR);

	if (position.x != 0) {
		pushBoolean(L, g_game.internalCreatureSay(creature, type, text, ghost, &spectators, &position, echo));
	} else {
		pushBoolean(L, g_game.internalCreatureSay(creature, type, text, ghost, &spectators, nullptr, echo));
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetDamageMap(lua_State* L)
{
	// creature:getDamageMap()
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const auto& dmgMap = creature->getDamageMap();
	lua_createtable(L, static_cast<int>(dmgMap.size()), 0);
	for (const auto& [index, value] : dmgMap)
	{
		lua_createtable(L, 0, 2);
		setField(L, "total", value.total);
		setField(L, "ticks", value.ticks);
		lua_rawseti(L, -2, index);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetSummons(lua_State* L)
{
	// creature:getSummons()
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	lua_createtable(L, creature->getSummonCount(), 0);

	int index = 0;
	for (const auto& summon : creature->getSummons()) {
		pushSharedPtr(L, summon);
		setCreatureMetatable(L, -1, summon);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetDescription(lua_State* L)
{
	// creature:getDescription(distance)
	int32_t distance = getNumber<int32_t>(L, 2);
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		pushString(L, creature->getDescription(distance));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetPathTo(lua_State* L)
{
	// creature:getPathTo(pos[, minTargetDist = 0[, maxTargetDist = 1[, fullPathSearch = true[, clearSight = true[, maxSearchDist = 0]]]]])
	const auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	const Position& position = getPosition(L, 2);

	FindPathParams fpp;
	fpp.minTargetDist = getNumber<int32_t>(L, 3, 0);
	fpp.maxTargetDist = getNumber<int32_t>(L, 4, 1);
	fpp.fullPathSearch = getBoolean(L, 5, fpp.fullPathSearch);
	fpp.clearSight = getBoolean(L, 6, fpp.clearSight);
	fpp.maxSearchDist = getNumber<int32_t>(L, 7, fpp.maxSearchDist);

	if (std::vector<Direction> dirList; creature->getPathTo(position, dirList, fpp)) {
		lua_newtable(L);

		int index = 0;
		for (auto it = dirList.rbegin(); it != dirList.rend(); ++it) {
			lua_pushinteger(L, *it);
			lua_rawseti(L, -2, ++index);
		}
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureMove(lua_State* L)
{
	// creature:move(direction)
	// creature:move(tile[, flags = 0])
	auto creature = getSharedPtr<Creature>(L, 1);
	if (!creature) {
		lua_pushnil(L);
		return 1;
	}

	if (isNumber(L, 2)) {
		const Direction direction = getNumber<Direction>(L, 2);
		if (direction > DIRECTION_LAST) {
			lua_pushnil(L);
			return 1;
		}
		lua_pushinteger(L, g_game.internalMoveCreature(creature, direction, FLAG_NOLIMIT));
	} else {
		const auto tile = getSharedPtr<Tile>(L, 2);
		if (!tile) {
			lua_pushnil(L);
			return 1;
		}
		lua_pushinteger(L, g_game.internalMoveCreature(creature, tile, getNumber<uint32_t>(L, 3)));
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetZone(lua_State* L)
{
	// creature:getZone()
	if (const auto creature = getSharedPtr<Creature>(L, 1)) {
		lua_pushinteger(L, creature->getZone());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Todo : Consider hard replacing boolean return values, with userdata
// This would change the style of scripting significantly, and effectively
// break all backwards compatibility, but it might be worth doing, for the "chaining" capabilities.
// Note, this may mean not getting to use const& as much, not sure.
// I think I can return userdata for true, and false for false...

int LuaScriptInterface::luaCreatureGiveCustomSkill(lua_State* L)
{
	// creature:giveCustomSkill("skillname", make_new = true)
	// creature:giveCustomSkill("skillname", CustomSkill)
	// returns bool
	
	auto make_new = (isBoolean(L, 3)) ? getBoolean(L, 3) : true;

	if (auto& creature = getSharedPtr<Creature>(L, 1)) 
	{
		if (isString(L, 2) and isUserdata(L, 3))
		{
			auto skill_name = getString(L, 2);
			if (auto& skill = getSharedPtr<CustomSkill>(L, 3))
			{
				pushBoolean(L, creature->giveCustomSkill(skill_name, std::move(skill)));
			}
		}
		else if (isString(L, 2) and make_new)
		{
			auto skill_name = getString(L, 2);
			if (const auto& player = creature->getPlayer())
			{
				if (auto skill = Vocations::getVocationSkill(skill_name, player->getVocation()->getId()))
				{
					// Todo : create creature methods which accept the optional<CustomSkill>
					if (skill.has_value())
					{
						auto new_skill = Components::Skills::CustomSkill::make_skill(skill.value());
						pushBoolean(L, player->giveCustomSkill(skill_name, std::move(new_skill)));
						return 1;
					}
				}

				// Skill name not found but "make_new" is true
				auto new_skill = Components::Skills::CustomSkill::make_skill();
				pushBoolean(L, player->giveCustomSkill(skill_name, std::move(new_skill)));
				return 1;
			}
			else if (const auto& npc = creature->getNpc())
			{
				if (auto skill = Npcs::getNpcSkill(skill_name, npc->getName()))
				{
					// Todo : create creature methods which accept the optional<std::shared_ptr<CustomSkill>>
					if (skill.has_value())
					{
						auto new_skill = Components::Skills::CustomSkill::make_skill(skill.value());
						pushBoolean(L, npc->giveCustomSkill(skill_name, std::move(new_skill)));
						return 1;
					}
				}
				// Skill name not found but "make_new" is true
				auto new_skill = Components::Skills::CustomSkill::make_skill();
				pushBoolean(L, npc->giveCustomSkill(skill_name, std::move(new_skill)));
				return 1;
			}
			else if (const auto& monster = creature->getMonster())
			{
				if (auto skill = Monsters::getMonsterSkill(skill_name, monster->getName()))
				{
					// Todo : create creature methods which accept the optional<std::shared_ptr<CustomSkill>>
					if (skill.has_value())
					{
						auto new_skill = Components::Skills::CustomSkill::make_skill(skill.value());
						pushBoolean(L, monster->giveCustomSkill(skill_name, std::move(new_skill)));
						return 1;
					}
				}
				// Skill name not found but "make_new" is true
				auto new_skill = Components::Skills::CustomSkill::make_skill();
				pushBoolean(L, monster->giveCustomSkill(skill_name, std::move(new_skill)));
				return 1;
			}
			BlackTek::Console::Script::Error("{}: creature is not a player, npc, or monster", __FUNCTION__);
			reportErrorFunc(L, "creature is not a player, npc, or monster");
			lua_pushnil(L);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			lua_pushnil(L);
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid creature userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureAddCustomSkill(lua_State* L)
{
	// creature:addSkill("SkillName")
	// returns bool
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2) and isNumber(L, 3))
		{
			auto skill_name = getString(L, 2);
			auto levels_to_add = getNumber<uint16_t>(L, 3);

			if (auto skill = creature->getCustomSkill(skill_name))
			{
				pushBoolean(L, skill->addLevels(levels_to_add));
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: creature has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else if (not isString(L, 2))
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
		else if (not isNumber(L, 3))
		{
			BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
			reportErrorFunc(L, "levels argument must be a number");
			pushBoolean(L, false);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Error("{}: reached unreachable branch (string/number argument check invariant violated)", __FUNCTION__);
			pushBoolean(L, false);
		}

	}
	return 1;
}

int LuaScriptInterface::luaCreatureSubtractCustomSkill(lua_State* L)
{
	// creature:subtractSkill("SkillName", levels)
	// returns bool
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2) and isNumber(L, 3))
		{
			auto skill_name = getString(L, 2);
			auto levels_to_remove = getNumber<uint16_t>(L, 3);

			if (auto skill = creature->getCustomSkill(skill_name))
			{
				pushBoolean(L, skill->removeLevels(levels_to_remove));
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: creature has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else if (not isString(L, 2))
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
		else if (not isNumber(L, 3))
		{
			BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
			reportErrorFunc(L, "levels argument must be a number");
			pushBoolean(L, false);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Error("{}: reached unreachable branch (string/number argument check invariant violated)", __FUNCTION__);
			pushBoolean(L, false);
		}
	}
	return 1;
}

int LuaScriptInterface::luaCreatureAddBonusCustomSkill(lua_State* L)
{
	// creature:addBonusSkill("SkillName")
	// returns bool
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2) and isNumber(L, 3))
		{
			auto skill_name = getString(L, 2);
			auto levels_to_add = getNumber<uint16_t>(L, 3);

			if (auto skill = creature->getCustomSkill(skill_name))
			{
				pushBoolean(L, skill->addBonusLevels(levels_to_add));
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: creature has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else if (not isString(L, 2))
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
		else if (not isNumber(L, 3))
		{
			BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
			reportErrorFunc(L, "levels argument must be a number");
			pushBoolean(L, false);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Error("{}: reached unreachable branch (string/number argument check invariant violated)", __FUNCTION__);
			pushBoolean(L, false);
		}

	}
	return 1;
}

int LuaScriptInterface::luaCreatureSubtractBonusSkill(lua_State* L)
{
	// creature:subtractBonusSkill("SkillName", levels)
	// returns bool
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2) and isNumber(L, 3))
		{
			auto skill_name = getString(L, 2);
			auto levels_to_remove = getNumber<uint16_t>(L, 3);

			if (auto skill = creature->getCustomSkill(skill_name))
			{
				pushBoolean(L, skill->removeBonusLevels(levels_to_remove));
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: creature has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else if (not isString(L, 2))
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
		else if (not isNumber(L, 3))
		{
			BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
			reportErrorFunc(L, "levels argument must be a number");
			pushBoolean(L, false);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Error("{}: reached unreachable branch (string/number argument check invariant violated)", __FUNCTION__);
			pushBoolean(L, false);
		}
	}
	return 1;
}

int LuaScriptInterface::luaCreatureClearBonusSkill(lua_State* L)
{
	// creature:clearBonusSkill("SkillName")
	// returns bool
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);

			if (auto skill = creature->getCustomSkill(skill_name))
			{
				skill->setBonus(0);
				pushBoolean(L, true);
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Debug("{}: creature has no custom skill named '{}'", __FUNCTION__, skill_name);
				pushBoolean(L, false);
				return 1;
			}
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaCreatureRemoveCustomSkill(lua_State* L)
{
	// creature:removeSkill("SkillName")
	// returns bool
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);
			pushBoolean(L, creature->removeCustomSkill(skill_name));
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
	}
	return 1;
}


int LuaScriptInterface::luaCreatureHasCustomSkill(lua_State* L)
{
	// creature:hasSkill("SkillName")
	// returns bool
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);
			auto has_skill = (creature->getCustomSkill(skill_name) != nullptr) ? true : false;
			pushBoolean(L, has_skill);
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaCreatureCanGainSkillLevels(lua_State* L)
{
	// creature:canSkill("SkillName")
	// returns bool
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);

			if (auto skill = creature->getCustomSkill(skill_name))
			{
				auto can_skill = (skill->max() > skill->level(false)) ? true : false;
				pushBoolean(L, can_skill);
				return 1;
			}
			else
			{
				// creature doesn't have that skill
				pushBoolean(L, false);
				return 1;
			}
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			pushBoolean(L, false);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetCustomSkillLevel(lua_State* L)
{
	// creature:getSkillLevel("SkillName", bonus = true)
	// returns number value
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);
			bool include_bonus = (lua_gettop(L) >=3 and isBoolean(L, 3)) ? getBoolean(L, 3) : true; // default to true

			if (auto skill = creature->getCustomSkill(skill_name))
			{
				lua_pushinteger(L, skill->level(include_bonus));
				return 1;
			}
			else
			{
				// creature doesn't have that skill
				lua_pushinteger(L, 0);
				return 1;
			}
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			lua_pushinteger(L, 0);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGetCustomSkillUserData(lua_State* L)
{
	// creature:getSkill("SkillName")
	// returns userdata (shared pointer)
	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		if (isString(L, 2))
		{
			auto skill_name = getString(L, 2);

			if (auto skill = creature->getCustomSkill(skill_name))
			{
				pushSharedPtr(L, skill);
				std::cout << "We found the creature skill \n";
				setMetatable(L, -1, "Skill");
				return 1;
			}
			else
			{
				// creature doesn't have that skill
				lua_pushnil(L);
				return 1;
			}
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: 'skillName' argument must be a string", __FUNCTION__);
			reportErrorFunc(L, "skillName argument must be a string");
			lua_pushnil(L);
			return 1;
		}
	}
	return 1;
}

int LuaScriptInterface::luaCreatureGiveStat(lua_State* L)
{
	// creature:giveStat(id, max_points, <optional> current_points)
	// creature:giveStat(id, stat)

	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		const auto max_points = getNumber<uint32_t>(L, 3);
		uint32_t current_points = (lua_gettop(L) > 3 and isNumber(L, 4)) ? getNumber<uint32_t>(L, 4) : 0;

		pushBoolean(L, creature->giveCustomStat(stat_id, max_points, current_points));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid creature userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}
	// should be unreachable
	return 0;
}

// todo : possibly give option to return the removed stat for reuse to avoid deep copying in scripts.
int LuaScriptInterface::luaCreatureRemoveStat(lua_State* L)
{
	// creature:removeStat(id)
	// -- returns bool

	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		pushBoolean(L, creature->removeCustomStat(stat_id));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid creature userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}
	// should be unreachable
	return 0;
}

int LuaScriptInterface::luaCreatureIncreaseStat(lua_State* L)
{
	// creature:increaseStat(id, number)
	// -- returns bool

	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		const auto amount = getNumber<uint32_t>(L, 3);
		pushBoolean(L, creature->increaseCustomStat(stat_id, amount));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid creature userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	return 0;
}

int LuaScriptInterface::luaCreatureDecreaseStat(lua_State* L)
{
	// creature:decreaseStat(id, number)
	// -- returns bool

	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		const auto amount = getNumber<uint32_t>(L, 3);
		pushBoolean(L, creature->decreaseCustomStat(stat_id, amount));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid creature userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	return 0;
}

int LuaScriptInterface::luaCreatureHasStat(lua_State* L)
{
	// creature:hasStat(id)
	// -- returns bool

	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		pushBoolean(L, creature->hasCustomStat(stat_id));
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid creature userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	return 0;
}

int LuaScriptInterface::luaCreatureGetStat(lua_State* L)
{
	// creature:getStat(id)
	// -- returns Stat userdata or nil

	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{
		const auto stat_id = getNumber<uint32_t>(L, 2);
		if (auto stat = creature->getCustomStat(stat_id))
		{
			pushSharedPtr(L, stat);
			setMetatable(L, -1, "Stat");
		}
		else
		{
			lua_pushnil(L);
		}
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid creature userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}
}

int LuaScriptInterface::luaCreatureGetStats(lua_State* L)
{
	// creature:getStats()
	// -- returns false if there are none, or a table of all the stats the creature has if any exist

	if (auto& creature = getSharedPtr<Creature>(L, 1))
	{

		if (not creature->hasCustomStats())
		{
			pushBoolean(L, false);
			return 1;
		}

		const auto& stats = creature->getCustomStats();

		lua_createtable(L, stats.size(), 0);

		int index = 0;
		for (const auto& stat : stats) {
			pushSharedPtr(L, stat.second);
			setMetatable(L, -1, "Stat");
			lua_rawseti(L, -2, ++index);
		}
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid creature userdata", __FUNCTION__);
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	return 0;
}

// todo : add support for raw table as param for consructor (this and all classes in lua I can)
int LuaScriptInterface::luaStatCreate(lua_State* L)
{
	// Stat(number: id, number: max_points, [number: current_points, bool: proportional_scaling ])
	// Stat(number: id, userdata: stat) -- this allows for handling deep copy in source instead of lua

	if (const auto& stat_id = getNumber<uint32_t>(L, 2))
	{
		if (const auto other_stat = (luaL_testudata(L, 3, "Stat") != nullptr) ? getSharedPtr<StandardStat>(L, 3) : std::shared_ptr<StandardStat>{})
		{
			const auto& stat = std::make_shared<StandardStat>(stat_id, other_stat.get()->current(), other_stat.get()->max());
			pushSharedPtr(L, stat);
			setMetatable(L, -1, "Stat");
			return 1;
		}
		else
		{
			const auto max_points = getNumber<uint32_t>(L, 3);
			if (not max_points)
			{
				BlackTek::Console::Script::Warn("{}: invalid or missing 'max_points' argument", __FUNCTION__);
				reportErrorFunc(L, "Stat(): invalid or missing 'max_points' argument");
				lua_pushnil(L);
				return 1;
			}

			const auto current_points = getNumber<uint32_t>(L, 4, max_points);
			const bool scale = getBoolean(L, 5, true);
			const auto& stat = std::make_shared<StandardStat>(stat_id, current_points, max_points, scale);
			pushSharedPtr(L, stat);
			setMetatable(L, -1, "Stat");
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid or missing 'id' argument", __FUNCTION__);
		reportErrorFunc(L, "Stat(): invalid or missing 'id' argument");
		lua_pushnil(L);
		return 1;
	}

	return 0;
}

int LuaScriptInterface::luaStatDestroy(lua_State* L)
{
	if (auto* obj_ptr = getSharedPtrPtr<StandardStat>(L, 1))
	{
		std::destroy_at(obj_ptr);
	}
	return 0;
}

int LuaScriptInterface::luaStatIncrease(lua_State* L)
{
	// stat:increase(number: amount)
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		if (const auto& amount = getNumber<uint32_t>(L, 2))
		{
			pushBoolean(L, stat->add(amount));
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: invalid or missing 'amount' argument", __FUNCTION__);
			reportErrorFunc(L, "Stat:increase(): invalid or missing 'amount' argument");
			lua_pushnil(L);
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:increase(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatDecrease(lua_State* L)
{
	// stat:decrease(number: amount)
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		if (const auto& amount = getNumber<uint32_t>(L, 2))
		{
			pushBoolean(L, stat->remove(amount));
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: invalid or missing 'amount' argument", __FUNCTION__);
			reportErrorFunc(L, "Stat:decrease(): invalid or missing 'amount' argument");
			lua_pushnil(L);
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:decrease(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatMaxIncrease(lua_State* L)
{
	// stat:increaseMax(number: amount, [bool: scale_curent_points = true])
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		if (const auto& amount = getNumber<uint32_t>(L, 2))
		{
			pushBoolean(L, stat->increaseMax(amount));
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: invalid or missing 'amount' argument", __FUNCTION__);
			reportErrorFunc(L, "Stat:increaseMax(): invalid or missing 'amount' argument");
			lua_pushnil(L);
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:increaseMax(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatMaxDecrease(lua_State* L)
{
	// stat:decreaseMax(number: amount, [bool: scale_current_points = true])
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		if (const auto& amount = getNumber<uint32_t>(L, 2))
		{
			pushBoolean(L, stat->decreaseMax(amount));
			return 1;
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: invalid or missing 'amount' argument", __FUNCTION__);
			reportErrorFunc(L, "Stat:decreaseMax(): invalid or missing 'amount' argument");
			lua_pushnil(L);
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:decreaseMax(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatMax(lua_State* L)
{
	// stat:max() -- returns max points
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		lua_pushinteger(L, stat->max());
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:max(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatValue(lua_State* L)
{
	// stat:value() -- returns current points
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		lua_pushinteger(L, stat->current());
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:value(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatAddModifier(lua_State* L)
{
	// stat:addModifier(modifier: mod)
	// stat:addModifier(enum: type, number: value)
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		if (const auto modifier = (luaL_testudata(L, 2, "StatModifier") != nullptr) ? getSharedPtr<StandardStatMod>(L, 2) : std::shared_ptr<StandardStatMod>{})
		{
			stat->addModifier(*modifier);
			pushBoolean(L, true);
			return 1;
		}
		else if (isNumber(L, 2))
		{
			const auto mod_type = static_cast<StatModifierType>(getNumber<uint32_t>(L, 2));
			if (isNumber(L, 3))
			{
				const auto amount = getNumber<uint32_t>(L, 3);
				stat->addModifier(mod_type, amount);
				pushBoolean(L, true);
				return 1;
			}
			else
			{
				BlackTek::Console::Script::Warn("{}: invalid or missing 'value' argument", __FUNCTION__);
				reportErrorFunc(L, "Stat:addModifier(): invalid or missing 'value' argument");
				lua_pushnil(L);
				return 1;
			}
		}
		else
		{
			BlackTek::Console::Script::Warn("{}: expected a StatModifier or (type, value) pair", __FUNCTION__);
			reportErrorFunc(L, "Stat:addModifier(): expected a StatModifier or (type, value) pair");
			lua_pushnil(L);
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:addModifier(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
}

int LuaScriptInterface::luaStatRemoveModifier(lua_State* L)
{
	// stat:removeModifier(modifier: mod)
	// stat:removeModifier(enum: type, number: value)
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		if (const auto modifier = (luaL_testudata(L, 2, "StatModifier") != nullptr) ? getSharedPtr<StandardStatMod>(L, 2) : std::shared_ptr<StandardStatMod>{})
		{
			pushBoolean(L, stat->removeModifier(*modifier));
			return 1;
		}
		else
		{
			if (const auto mod_number = getNumber<uint32_t>(L, 2))
			{
				auto mod_type = static_cast<StatModifierType>(mod_number);
				const auto amount = getNumber<uint32_t>(L, 3);

				if (not amount)
				{
					BlackTek::Console::Script::Warn("{}: invalid or missing 'value' argument", __FUNCTION__);
					reportErrorFunc(L, "Stat:removeModifier(): invalid or missing 'value' argument");
					lua_pushnil(L);
					return 1;
				}

				pushBoolean(L, stat->removeModifier(mod_type, amount));
				return 1;
			}

			BlackTek::Console::Script::Warn("{}: expected a StatModifier or (type, value) pair", __FUNCTION__);
			reportErrorFunc(L, "Stat:removeModifier(): expected a StatModifier or (type, value) pair");
			lua_pushnil(L);
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:removeModifier(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatId(lua_State* L)
{
	// stat:id() -- returns stat id
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		lua_pushinteger(L, stat->getId());
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:id(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatBaseMax(lua_State* L)
{
	// stat:baseMax() -- returns base max points (before modifiers)
	if (const auto& stat = getSharedPtr<StandardStat>(L, 1))
	{
		lua_pushinteger(L, stat->baseMax());
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid stat userdata", __FUNCTION__);
		reportErrorFunc(L, "Stat:baseMax(): invalid stat userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatModifierCreate(lua_State* L)
{
	// StatModifier(enum: type, number: value)
	if (const auto& mod_number = getNumber<uint32_t>(L, 2))
	{
		const auto mod_type = static_cast<StatModifierType>(mod_number);
		if (const auto amount = getNumber<uint32_t>(L, 3))
		{
			pushSharedPtr(L, std::make_shared<StandardStatMod>(mod_type, amount));
			setMetatable(L, -1, "StatModifier");
			return 1;
		}
		BlackTek::Console::Script::Warn("{}: invalid or missing 'value' argument", __FUNCTION__);
		reportErrorFunc(L, "StatModifier(): invalid or missing 'value' argument");
		lua_pushnil(L);
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid or missing 'type' argument", __FUNCTION__);
		reportErrorFunc(L, "StatModifier(): invalid or missing 'type' argument");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatModifierDestroy(lua_State* L)
{
	if (auto* obj_ptr = getSharedPtrPtr<StandardStatMod>(L, 1))
	{
		std::destroy_at(obj_ptr);
	}
	return 0;
}

int LuaScriptInterface::luaStatModifierType(lua_State* L)
{
	// statmodifier:type() -- returns enum value (number)
	// statmodifier:type(type) -- sets type
	if (const auto& modifier = getSharedPtr<StandardStatMod>(L, 1))
	{
		if (const auto& mod_number = getNumber<uint32_t>(L, 2))
		{
			auto mod_type = static_cast<StatModifierType>(mod_number);
			modifier->type_ = mod_type;
			pushBoolean(L, true);
			return 1;
		}
		BlackTek::Console::Script::Warn("{}: missing 'type' argument", __FUNCTION__);
		reportErrorFunc(L, "StatModifier:type(): missing 'type' argument");
		lua_pushnil(L);
		return 1;
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid statmodifier userdata", __FUNCTION__);
		reportErrorFunc(L, "StatModifier:type(): invalid statmodifier userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

int LuaScriptInterface::luaStatModifierValue(lua_State* L)
{
	// statmodifier:value() -- returns number
	// statmodifier:value(number) -- sets value
	if (const auto& modifier = getSharedPtr<StandardStatMod>(L, 1))
	{
		if (const auto& amount = getNumber<uint32_t>(L, 2))
		{
			modifier->value_ = amount;
			pushBoolean(L, true);
			return 1;
		}
	}
	else
	{
		BlackTek::Console::Script::Warn("{}: invalid statmodifier userdata", __FUNCTION__);
		reportErrorFunc(L, "StatModifier:value(): invalid statmodifier userdata");
		lua_pushnil(L);
		return 1;
	}
	return 0;
}

// Player
int LuaScriptInterface::luaPlayerCreate(lua_State* L)
{
	// Player(id or guid or name or userdata)
	PlayerPtr player;
	if (isNumber(L, 2)) {
		if (const uint32_t id = getNumber<uint32_t>(L, 2); id >= 0x10000000 && id <= Player::playerAutoID) {
			player = g_game.getPlayerByID(id);
		} else {
			player = g_game.getPlayerByGUID(id);
		}
	} else if (isString(L, 2)) {
		if (const ReturnValue ret = g_game.getPlayerByNameWildcard(getString(L, 2), player); ret != RETURNVALUE_NOERROR)
		{
			lua_pushnil(L);
			lua_pushinteger(L, ret);
			return 2;
		}
	} else if (isUserdata(L, 2)) {
		if (getUserdataType(L, 2) != LuaData_Player) {
			lua_pushnil(L);
			return 1;
		}
		player = getSharedPtr<Player>(L, 2);
	} else {
		player = nullptr;
	}

	if (player) {
		pushSharedPtr(L, player);
		setMetatable(L, -1, "Player");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerDelete(lua_State* L)
{
	if (auto& player = getSharedPtr<Player>(L, 1)) {
		player.reset();
	}
	return 0;
}

int LuaScriptInterface::luaPlayerIsPlayer(lua_State* L)
{
	// player:isPlayer()
	pushBoolean(L, getSharedPtr<const Player>(L, 1) != nullptr);
	return 1;
}

int LuaScriptInterface::luaPlayerGetGuid(lua_State* L)
{
	// player:getGuid()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getGUID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetIp(lua_State* L)
{
	// player:getIp()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getIP());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetAccountId(lua_State* L)
{
	// player:getAccountId()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getAccount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetLastLoginSaved(lua_State* L)
{
	// player:getLastLoginSaved()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getLastLoginSaved());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetLastLogout(lua_State* L)
{
	// player:getLastLogout()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getLastLogout());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetAccountType(lua_State* L)
{
	// player:getAccountType()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getAccountType());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetAccountType(lua_State* L)
{
	// player:setAccountType(accountType)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->accountType = getNumber<AccountType_t>(L, 2);
		IOLoginData::setAccountType(player->getAccount(), player->accountType);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetCapacity(lua_State* L)
{
	// player:getCapacity()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getCapacity());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetCapacity(lua_State* L)
{
	// player:setCapacity(capacity)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->capacity = getNumber<uint32_t>(L, 2);
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetFreeCapacity(lua_State* L)
{
	// player:getFreeCapacity()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getFreeCapacity());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetDepotItemCount(lua_State* L)
{
	// player:getDepotItemCount()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getDepotItemCount());
	}
	else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetDepotChest(lua_State* L)
{
	// player:getDepotChest(depotId[, autoCreate = false])
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const uint32_t depotId = getNumber<uint32_t>(L, 2);
	const bool autoCreate = getBoolean(L, 3, true);

	if (const auto depotChest = player->getDepotChest(depotId, autoCreate)) {
		const auto depotChestItem = depotChest->getOwner();
		pushSharedPtr(L, depotChestItem);
		setItemMetatable(L, -1, depotChestItem);
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetInbox(lua_State* L)
{
	// player:getInbox()
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto inbox = player->getInbox()) {
		const auto inboxItem = inbox->getOwner();
		pushSharedPtr(L, inboxItem);
		setItemMetatable(L, -1, inboxItem);
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetRewardChest(lua_State* L)
{
	// player:getRewardChest()
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto rewardChest = player->getRewardChest()) {
		const auto rewardChestItem = rewardChest->getOwner();
		pushSharedPtr(L, rewardChestItem);
		setItemMetatable(L, -1, rewardChestItem);
	}
	else {
		pushBoolean(L, false);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetSkullTime(lua_State* L)
{
	// player:getSkullTime()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getSkullTicks());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetSkullTime(lua_State* L)
{
	// player:setSkullTime(skullTime)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->setSkullTicks(getNumber<int64_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetDeathPenalty(lua_State* L)
{
	// player:getDeathPenalty()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushnumber(L, player->getLostPercent() * 100);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetExperience(lua_State* L)
{
	// player:getExperience()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getExperience());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddExperience(lua_State* L)
{
	// player:addExperience(experience[, sendText = false])
	const auto player = getSharedPtr<Player>(L, 1);
	if (player) {
		const uint64_t experience = getNumber<uint64_t>(L, 2);
		const bool sendText = getBoolean(L, 3, false);
		player->addExperience(nullptr, experience, sendText);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveExperience(lua_State* L)
{
	// player:removeExperience(experience[, sendText = false])
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const uint64_t experience = getNumber<uint64_t>(L, 2);
		const bool sendText = getBoolean(L, 3, false);
		player->removeExperience(experience, sendText);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetLevel(lua_State* L)
{
	// player:getLevel()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getLevel());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetMagicLevel(lua_State* L)
{
	// player:getMagicLevel()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getMagicLevel());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetBaseMagicLevel(lua_State* L)
{
	// player:getBaseMagicLevel()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getBaseMagicLevel());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetMana(lua_State* L)
{
	// player:getMana()
	if (const auto player = getSharedPtr<const Player>(L, 1)) {
		lua_pushinteger(L, player->getMana());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddMana(lua_State* L)
{
	// player:addMana(manaChange[, animationOnLoss = false])
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const int32_t manaChange = getNumber<int32_t>(L, 2);
	const bool animationOnLoss = getBoolean(L, 3, false);
	if (!animationOnLoss && manaChange < 0) {
		player->changeMana(manaChange);
	}
	else if (manaChange >= 0)
	{
		auto mana = BlackTek::g_combat_registry.Create(
		    static_cast<uint16_t>(BlackTek::Combat::DamageType::Healing),
		    static_cast<uint32_t>(manaChange));
		mana->SetConfig(BlackTek::Combat::Config::ManaTarget);
		mana->SetConfig(BlackTek::Combat::Config::TrueDamage);
		mana->setOrigin(BlackTek::Combat::Origin::None);
		mana->heal_target(player, player, true);
	}
	else
	{
		auto drain = BlackTek::g_combat_registry.Create(
		    static_cast<uint16_t>(BlackTek::Combat::DamageType::ManaDrain),
		    static_cast<uint32_t>(-manaChange));
		drain->SetConfig(BlackTek::Combat::Config::TrueDamage);
		drain->setOrigin(BlackTek::Combat::Origin::None);
		drain->strike_target(player, player, true);
	}
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerGetMaxMana(lua_State* L)
{
	// player:getMaxMana()
	if (const auto player = getSharedPtr<const Player>(L, 1)) {
		lua_pushinteger(L, player->getMaxMana());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetMaxMana(lua_State* L)
{
	// player:setMaxMana(maxMana)
	if (const auto player = getPlayer(L, 1)) {
		player->manaMax = getNumber<int32_t>(L, 2);
		player->mana = std::min<int32_t>(player->mana, player->manaMax);
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetManaSpent(lua_State* L)
{
	// player:getManaSpent()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getSpentMana());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddManaSpent(lua_State* L)
{
	// player:addManaSpent(amount)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->addManaSpent(getNumber<uint64_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveManaSpent(lua_State* L)
{
	// player:removeManaSpent(amount[, notify = true])
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->removeManaSpent(getNumber<uint64_t>(L, 2), getBoolean(L, 3, true));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetBaseMaxHealth(lua_State* L)
{
	// player:getBaseMaxHealth()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->healthMax);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetBaseMaxMana(lua_State* L)
{
	// player:getBaseMaxMana()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->manaMax);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetSkillLevel(lua_State* L)
{
	// player:getSkillLevel(skillType)
	const auto skillType = getNumber<skills_t>(L, 2);
	const auto player = getSharedPtr<Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->skills[skillType].level);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetEffectiveSkillLevel(lua_State* L)
{
	// player:getEffectiveSkillLevel(skillType)
	const auto skillType = getNumber<skills_t>(L, 2);
	const auto player = getSharedPtr<Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->getSkillLevel(skillType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetSkillPercent(lua_State* L)
{
	// player:getSkillPercent(skillType)
	const auto skillType = getNumber<skills_t>(L, 2);
	const auto player = getSharedPtr<Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->skills[skillType].percent);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetSkillTries(lua_State* L)
{
	// player:getSkillTries(skillType)
	const auto skillType = getNumber<skills_t>(L, 2);
	const auto player = getSharedPtr<Player>(L, 1);
	if (player && skillType <= SKILL_LAST) {
		lua_pushinteger(L, player->skills[skillType].tries);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddSkillTries(lua_State* L)
{
	// player:addSkillTries(skillType, tries)
	const auto player = getSharedPtr<Player>(L, 1);
	const auto skillType = getNumber<skills_t>(L, 2);
	if (player and static_cast<size_t>(skillType) <= SKILL_LAST)
	{
		const auto tries = getNumber<uint64_t>(L, 3);
		player->addSkillAdvance(skillType, tries);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveSkillTries(lua_State* L)
{
	// player:removeSkillTries(skillType, tries[, notify = true])
	const auto player = getSharedPtr<Player>(L, 1);
	const auto skillType = getNumber<skills_t>(L, 2);
	if (player and static_cast<size_t>(skillType) <= SKILL_LAST)
	{
		const uint64_t tries = getNumber<uint64_t>(L, 3);
		player->removeSkillTries(skillType, tries, getBoolean(L, 4, true));
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetSpecialSkill(lua_State* L)
{
	// player:getSpecialSkill(specialSkillType)
	const auto specialSkillType = getNumber<SpecialSkills_t>(L, 2);
	const auto player = getSharedPtr<Player>(L, 1);
	if (player && specialSkillType <= SPECIALSKILL_LAST) {
		lua_pushinteger(L, player->getSpecialSkill(specialSkillType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddSpecialSkill(lua_State* L)
{
	// player:addSpecialSkill(specialSkillType, value)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto specialSkillType = getNumber<SpecialSkills_t>(L, 2);
	if (specialSkillType > SPECIALSKILL_LAST) {
		lua_pushnil(L);
		return 1;
	}

	player->setVarSpecialSkill(specialSkillType, getNumber<int32_t>(L, 3));
	player->sendSkills();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerAddOfflineTrainingTime(lua_State* L)
{
	// player:addOfflineTrainingTime(time)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const int32_t time = getNumber<int32_t>(L, 2);
		player->addOfflineTrainingTime(time);
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetOfflineTrainingTime(lua_State* L)
{
	// player:getOfflineTrainingTime()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getOfflineTrainingTime());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveOfflineTrainingTime(lua_State* L)
{
	// player:removeOfflineTrainingTime(time)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const int32_t time = getNumber<int32_t>(L, 2);
		player->removeOfflineTrainingTime(time);
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddOfflineTrainingTries(lua_State* L)
{
	// player:addOfflineTrainingTries(skillType, tries)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const auto skillType = getNumber<skills_t>(L, 2);
		const uint64_t tries = getNumber<uint64_t>(L, 3);
		pushBoolean(L, player->addOfflineTrainingTries(skillType, tries));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetOfflineTrainingSkill(lua_State* L)
{
	// player:getOfflineTrainingSkill()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getOfflineTrainingSkill());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetOfflineTrainingSkill(lua_State* L)
{
	// player:setOfflineTrainingSkill(skillId)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const int32_t skillId = getNumber<int32_t>(L, 2);
		player->setOfflineTrainingSkill(skillId);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetItemCount(lua_State* L)
{
	// player:getItemCount(itemId[, subType = -1])
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	int32_t subType = getNumber<int32_t>(L, 3, -1);
	lua_pushinteger(L, player->getItemTypeCount(itemId, subType));
	return 1;
}

int LuaScriptInterface::luaPlayerGetItemById(lua_State* L)
{
	// player:getItemById(itemId, deepSearch[, subType = -1])
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}
	const bool deepSearch = getBoolean(L, 3);
	const int32_t subType = getNumber<int32_t>(L, 4, -1);

	if (const auto item = g_game.findItemOfType({ .player = player }, itemId, deepSearch, subType))
	{
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetVocation(lua_State* L)
{
	// player:getVocation()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		pushUserdata<Vocation>(L, player->getVocation());
		setMetatable(L, -1, "Vocation");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetVocation(lua_State* L)
{
	// player:setVocation(id or name or userdata)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Vocation* vocation;
	if (isNumber(L, 2)) {
		vocation = g_vocations.getVocation(getNumber<uint16_t>(L, 2));
	} else if (isString(L, 2)) {
		vocation = g_vocations.getVocation(g_vocations.getVocationId(getString(L, 2)));
	} else if (isUserdata(L, 2)) {
		vocation = getUserdata<Vocation>(L, 2);
	} else {
		vocation = nullptr;
	}

	if (!vocation) {
		pushBoolean(L, false);
		return 1;
	}

	player->setVocation(vocation->getId());
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerGetSex(lua_State* L)
{
	// player:getSex()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getSex());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetSex(lua_State* L)
{
	// player:setSex(newSex)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const PlayerSex_t newSex = getNumber<PlayerSex_t>(L, 2);
		player->setSex(newSex);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetTown(lua_State* L)
{
	// player:getTown()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		pushUserdata<Town>(L, player->getTown());
		setMetatable(L, -1, "Town");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetTown(lua_State* L)
{
	// player:setTown(town)
	const auto town = getUserdata<Town>(L, 2);
	if (!town) {
		pushBoolean(L, false);
		return 1;
	}

	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->setTown(town);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetGuild(lua_State* L)
{
	// player:getGuild()
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto guild = player->getGuild();
	if (!guild) {
		lua_pushnil(L);
		return 1;
	}

	pushSharedPtr(L, guild);
	setMetatable(L, -1, "Guild");
	return 1;
}

int LuaScriptInterface::luaPlayerSetGuild(lua_State* L)
{
	// player:setGuild(guild)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->setGuild(getSharedPtr<Guild>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerGetGuildLevel(lua_State* L)
{
	// player:getGuildLevel()
	if (const auto player = getSharedPtr<Player>(L, 1); player && player->getGuild()) {
		lua_pushinteger(L, player->getGuildRank()->level);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetGuildLevel(lua_State* L)
{
	// player:setGuildLevel(level)
	const auto level = getNumber<uint8_t>(L, 2);
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player || !player->getGuild()) {
		lua_pushnil(L);
		return 1;
	}

	const auto rank = player->getGuild()->getRankByLevel(level);
	if (!rank) {
		pushBoolean(L, false);
	} else {
		player->setGuildRank(rank);
		pushBoolean(L, true);
	}

	return 1;
}

int LuaScriptInterface::luaPlayerGetGuildNick(lua_State* L)
{
	// player:getGuildNick()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		pushString(L, player->getGuildNick());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetGuildNick(lua_State* L)
{
	// player:setGuildNick(nick)
	const std::string& nick = getString(L, 2);
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->setGuildNick(nick);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetGroup(lua_State* L)
{
	// player:getGroup()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		pushUserdata<Group>(L, player->getGroup());
		setMetatable(L, -1, "Group");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetGroup(lua_State* L)
{
	// player:setGroup(group)
	Group* group = getUserdata<Group>(L, 2);
	if (!group) {
		pushBoolean(L, false);
		return 1;
	}

	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->setGroup(group);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetStamina(lua_State* L)
{
	// player:getStamina()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getStaminaMinutes());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetStamina(lua_State* L)
{
	// player:setStamina(stamina)
	const uint16_t stamina = getNumber<uint16_t>(L, 2);
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->staminaMinutes = std::min<uint16_t>(2520, stamina);
		player->sendStats();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetSoul(lua_State* L)
{
	// player:getSoul()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getSoul());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddSoul(lua_State* L)
{
	// player:addSoul(soulChange)
	int32_t soulChange = getNumber<int32_t>(L, 2);
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->changeSoul(soulChange);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetMaxSoul(lua_State* L)
{
	// player:getMaxSoul()
	if (const auto player = getSharedPtr<Player>(L, 1); player && player->vocation) {
		lua_pushinteger(L, player->vocation->getSoulMax());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetBankBalance(lua_State* L)
{
	// player:getBankBalance()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getBankBalance());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetBankBalance(lua_State* L)
{
	// player:setBankBalance(bankBalance)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int64_t balance = getNumber<int64_t>(L, 2);
	if (balance < 0) {
		reportErrorFunc(L, "Invalid bank balance value.");
		lua_pushnil(L);
		return 1;
	}

	player->setBankBalance(balance);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerGetStorageValue(lua_State* L)
{
	// player:getStorageValue(key)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const uint32_t key = getNumber<uint32_t>(L, 2);
	if (int32_t value; player->getStorageValue(key, value)) {
		lua_pushinteger(L, value);
	} else {
		lua_pushinteger(L, -1);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetStorageValue(lua_State* L)
{
	// player:setStorageValue(key, value)
	const int32_t value = getNumber<int32_t>(L, 3);
	const uint32_t key = getNumber<uint32_t>(L, 2);
	const auto player = getSharedPtr<Player>(L, 1);
	if (IS_IN_KEYRANGE(key, RESERVED_RANGE)) {
		reportErrorFunc(L, fmt::format("Accessing reserved range: {:d}", key));
		pushBoolean(L, false);
		return 1;
	}

	if (player) {
		player->addStorageValue(key, value);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddItem(lua_State* L)
{
	// player:addItem(itemId[, count = 1[, canDropOnMap = true[, subType = 1[, slot = CONST_SLOT_WHEREEVER]]]])
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		pushBoolean(L, false);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	const int32_t count = getNumber<int32_t>(L, 3, 1);
	int32_t subType = getNumber<int32_t>(L, 5, 1);

	const ItemType& it = Item::items[itemId];

	int32_t itemCount = 1;
	int parameters = lua_gettop(L);
	if (parameters >= 5) {
		itemCount = std::max<int32_t>(1, count);
	} else if (it.hasSubType()) {
		if (it.stackable) {
			itemCount = std::ceil(count / 100.f);
		}

		subType = count;
	} else {
		itemCount = std::max<int32_t>(1, count);
	}

	const bool hasTable = itemCount > 1;
	if (hasTable) {
		lua_newtable(L);
	}
	else if (itemCount <= 0)
	{
		lua_pushnil(L);
		return 1;
	}

	bool canDropOnMap = getBoolean(L, 4, true);
	const auto slot = getNumber<slots_t>(L, 6, CONST_SLOT_WHEREEVER);
	for (int32_t i = 1; i <= itemCount; ++i) {
		int32_t stackCount = subType;
		if (it.stackable) {
			stackCount = std::min<int32_t>(stackCount, 100);
			subType -= stackCount;
		}

		auto item = Item::CreateItem(itemId, stackCount);
		if (!item) {
			if (!hasTable) {
				lua_pushnil(L);
			}
			return 1;
		}

		ReturnValue ret = g_game.internalPlayerAddItem(player, item, canDropOnMap, slot);
		if (ret != RETURNVALUE_NOERROR) {
			item.reset();
			if (!hasTable) {
				lua_pushnil(L);
			}
			return 1;
		}

		if (hasTable) {
			lua_pushinteger(L, i);
			pushSharedPtr(L, item);
			setItemMetatable(L, -1, item);
			lua_settable(L, -3);
		} else {
			pushSharedPtr(L, item);
			setItemMetatable(L, -1, item);
		}
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddItemEx(lua_State* L)
{
	// player:addItemEx(item[, canDropOnMap = true[, slot = CONST_SLOT_WHEREEVER]])
	const auto item = getSharedPtr<Item>(L, 2);
	if (!item) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (not item->isScriptDetached())
	{
		reportErrorFunc(L, "Item already has a parent");
		pushBoolean(L, false);
		return 1;
	}

	bool canDropOnMap = getBoolean(L, 3, false);
	ReturnValue returnValue;
	if (canDropOnMap) {
		const auto slot = getNumber<slots_t>(L, 4, CONST_SLOT_WHEREEVER);
		returnValue = g_game.internalPlayerAddItem(player, item, true, slot);
	} else {
		int32_t index = getNumber<int32_t>(L, 4, INDEX_ANYWHERE);
		uint32_t flags = getNumber<uint32_t>(L, 5, 0);
		returnValue = g_game.internalAddItem({ .player = player }, item, index, flags);
	}

	if (returnValue == RETURNVALUE_NOERROR) {
		ScriptEnvironment::removeTempItem(item);
	}
	lua_pushinteger(L, returnValue);
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveItem(lua_State* L)
{
	// player:removeItem(itemId, count[, subType = -1[, ignoreEquipped = false]])
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint16_t itemId;
	if (isNumber(L, 2)) {
		itemId = getNumber<uint16_t>(L, 2);
	} else {
		itemId = Item::items.getItemIdByName(getString(L, 2));
		if (itemId == 0) {
			lua_pushnil(L);
			return 1;
		}
	}

	const uint32_t count = getNumber<uint32_t>(L, 3);
	const int32_t subType = getNumber<int32_t>(L, 4, -1);
	const bool ignoreEquipped = getBoolean(L, 5, false);
	pushBoolean(L, player->removeItemOfType(itemId, count, subType, ignoreEquipped));
	return 1;
}

int LuaScriptInterface::luaPlayerGetMoney(lua_State* L)
{
	// player:getMoney()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getMoney());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddMoney(lua_State* L)
{
	// player:addMoney(money)
	uint64_t money = getNumber<uint64_t>(L, 2);
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		g_game.addMoney({ .player = player }, money);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveMoney(lua_State* L)
{
	// player:removeMoney(money)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const uint64_t money = getNumber<uint64_t>(L, 2);
		pushBoolean(L, g_game.removeMoney({ .player = player }, money));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerShowTextDialog(lua_State* L)
{
	// player:showTextDialog(id or name or userdata[, text[, canWrite[, length]]])
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int32_t length = getNumber<int32_t>(L, 5, -1);
	bool canWrite = getBoolean(L, 4, false);
	std::string text;

	int parameters = lua_gettop(L);
	if (parameters >= 3) {
		text = getString(L, 3);
	}

	ItemPtr item;
	bool createdTemporaryItem = false;
	if (isNumber(L, 2)) {
		item = Item::CreateItem(getNumber<uint16_t>(L, 2));
		createdTemporaryItem = true;
	} else if (isString(L, 2)) {
		item = Item::CreateItem(Item::items.getItemIdByName(getString(L, 2)));
		createdTemporaryItem = true;
	} else if (isUserdata(L, 2)) {
		if (getUserdataType(L, 2) != LuaData_Item) {
			pushBoolean(L, false);
			return 1;
		}

		item = getSharedPtr<Item>(L, 2);
	} else {
		item = nullptr;
	}

	if (!item) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_ITEM_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	if (length < 0) {
		length = Item::items[item->getID()].maxTextLen;
	}

	if (!text.empty()) {
		item->setText(text);
		length = std::max<int32_t>(text.size(), length);
	}
	if (createdTemporaryItem)
	{
		item->setInventoryOwner(player);
	}
	player->windowTextId++;
	player->writeItem = item;
	player->maxWriteLen = length;
	player->sendTextWindow(item, length, canWrite);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerSendTextMessage(lua_State* L)
{
	// player:sendTextMessage(type, text[, position, primaryValue = 0, primaryColor = TEXTCOLOR_NONE[, secondaryValue = 0, secondaryColor = TEXTCOLOR_NONE]])
	// player:sendTextMessage(type, text, channelId)

	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	int parameters = lua_gettop(L);

	TextMessage message(getNumber<MessageClasses>(L, 2), getString(L, 3));
	if (parameters == 4) {
		const uint16_t channelId = getNumber<uint16_t>(L, 4);
		const auto channel = g_chat->getChannel(player, channelId);
		if (!channel || !channel->hasUser(player)) {
			pushBoolean(L, false);
			return 1;
		}
		message.channelId = channelId;
	} else {
		if (parameters >= 6) {
			message.position = getPosition(L, 4);
			message.primary.value = getNumber<int32_t>(L, 5);
			message.primary.color = getNumber<TextColor_t>(L, 6);
		}

		if (parameters >= 8) {
			message.secondary.value = getNumber<int32_t>(L, 7);
			message.secondary.color = getNumber<TextColor_t>(L, 8);
		}
	}

	player->sendTextMessage(message);
	pushBoolean(L, true);

	return 1;
}

int LuaScriptInterface::luaPlayerRefreshWorldView(lua_State* L)
{
	// player:refreshWorldView()
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player)
	{
		lua_pushnil(L);
		return 1;
	}

	player->refreshWorldView();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerSendChannelMessage(lua_State* L)
{
	// player:sendChannelMessage(author, text, type, channelId)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const uint16_t channelId = getNumber<uint16_t>(L, 5);
	const auto type = getNumber<SpeakClasses>(L, 4);
	const std::string& text = getString(L, 3);
	const std::string& author = getString(L, 2);
	player->sendChannelMessage(author, text, type, channelId);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerSendPrivateMessage(lua_State* L)
{
	// player:sendPrivateMessage(speaker, text[, type])
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto speaker = getSharedPtr<const Player>(L, 2);
	const std::string& text = getString(L, 3);
	const auto type = getNumber<SpeakClasses>(L, 4, TALKTYPE_PRIVATE_FROM);
	player->sendPrivateMessage(speaker, type, text);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerChannelSay(lua_State* L)
{
	// player:channelSay(speaker, type, text, channelId)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto speaker = getCreature(L, 2);
	const auto type = getNumber<SpeakClasses>(L, 3);
	const std::string& text = getString(L, 4);
	const uint16_t channelId = getNumber<uint16_t>(L, 5);
	player->sendToChannel(speaker, type, text, channelId);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerOpenChannel(lua_State* L)
{
	// player:openChannel(channelId)
	uint16_t channelId = getNumber<uint16_t>(L, 2);
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		g_game.playerOpenChannel(player->getID(), channelId);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetSlotItem(lua_State* L)
{
	// player:getSlotItem(slot)
	auto player = getSharedPtr<Player>(L, 1);
	if (not player)
	{
		lua_pushnil(L);
		return 1;
	}

	const uint32_t slot = getNumber<uint32_t>(L, 2);
	if (const auto item = player->getInventoryItem(slot))
	{
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetParty(lua_State* L)
{
	// player:getParty()
	const auto player = getSharedPtr<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto party = player->getParty()) {
		pushSharedPtr(L, party);
		setMetatable(L, -1, "Party");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddOutfit(lua_State* L)
{
	// player:addOutfit(lookType)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->addOutfit(getNumber<uint16_t>(L, 2), 0);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddOutfitAddon(lua_State* L)
{
	// player:addOutfitAddon(lookType, addon)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const uint16_t lookType = getNumber<uint16_t>(L, 2);
		const uint8_t addon = getNumber<uint8_t>(L, 3);
		player->addOutfit(lookType, addon);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveOutfit(lua_State* L)
{
	// player:removeOutfit(lookType)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const uint16_t lookType = getNumber<uint16_t>(L, 2);
		pushBoolean(L, player->removeOutfit(lookType));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveOutfitAddon(lua_State* L)
{
	// player:removeOutfitAddon(lookType, addon)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const uint16_t lookType = getNumber<uint16_t>(L, 2);
		const uint8_t addon = getNumber<uint8_t>(L, 3);
		pushBoolean(L, player->removeOutfitAddon(lookType, addon));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerHasOutfit(lua_State* L)
{
	// player:hasOutfit(lookType[, addon = 0])
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const uint16_t lookType = getNumber<uint16_t>(L, 2);
		const uint8_t addon = getNumber<uint8_t>(L, 3, 0);
		pushBoolean(L, player->hasOutfit(lookType, addon));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerCanWearOutfit(lua_State* L)
{
	// player:canWearOutfit(lookType[, addon = 0])
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const uint16_t lookType = getNumber<uint16_t>(L, 2);
		const uint8_t addon = getNumber<uint8_t>(L, 3, 0);
		pushBoolean(L, player->canWear(lookType, addon));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerForgetModalWindow(lua_State* L)
{
	// player:forgetModalWindow(id) invalidates the pending reply without sending UI.
	const auto player = getSharedPtr<Player>(L, 1);
	if (not player)
	{
		lua_pushnil(L);
		return 1;
	}

	player->onModalWindowHandled(getNumber<uint32_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerSendOutfitWindow(lua_State* L)
{
	// player:sendOutfitWindow()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->sendOutfitWindow();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddMount(lua_State* L) {
	// player:addMount(mountId or mountName)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint8_t mountId;
	if (isNumber(L, 2)) {
		mountId = getNumber<uint8_t>(L, 2);
	} else {
		const auto mount = g_game.mounts.getMountByName(getString(L, 2));
		if (!mount) {
			lua_pushnil(L);
			return 1;
		}
		mountId = mount->id;
	}
	pushBoolean(L, player->tameMount(mountId));
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveMount(lua_State* L) {
	// player:removeMount(mountId or mountName)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	uint8_t mountId;
	if (isNumber(L, 2)) {
		mountId = getNumber<uint8_t>(L, 2);
	} else {
		const auto mount = g_game.mounts.getMountByName(getString(L, 2));
		if (!mount) {
			lua_pushnil(L);
			return 1;
		}
		mountId = mount->id;
	}
	pushBoolean(L, player->untameMount(mountId));
	return 1;
}

int LuaScriptInterface::luaPlayerHasMount(lua_State* L) {
	// player:hasMount(mountId or mountName)
	const auto player = getSharedPtr<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	Mount* mount = nullptr;
	if (isNumber(L, 2)) {
		mount = g_game.mounts.getMountByID(getNumber<uint8_t>(L, 2));
	} else {
		mount = g_game.mounts.getMountByName(getString(L, 2));
	}

	if (mount) {
		pushBoolean(L, player->hasMount(mount));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetPremiumEndsAt(lua_State* L)
{
	// player:getPremiumEndsAt()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->premiumEndsAt);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSetPremiumEndsAt(lua_State* L)
{
	// player:setPremiumEndsAt(timestamp)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const time_t timestamp = getNumber<time_t>(L, 2);

	player->setPremiumTime(timestamp);
	IOLoginData::updatePremiumTime(player->getAccount(), timestamp);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerHasBlessing(lua_State* L)
{
	// player:hasBlessing(blessing)
	const auto rawBlessing = getNumber<uint8_t>(L, 2);
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		if (rawBlessing == 0 or rawBlessing > 6)
		{
			pushBoolean(L, false);
		}
		else
		{
			pushBoolean(L, player->hasBlessing(rawBlessing - 1));
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddBlessing(lua_State* L)
{
	// player:addBlessing(blessing)
	const auto player = getSharedPtr<Player>(L, 1);
	if (not player)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto rawBlessing = getNumber<uint8_t>(L, 2);
	if (rawBlessing == 0 or rawBlessing > 6)
	{
		pushBoolean(L, false);
		return 1;
	}

	const uint8_t blessing = rawBlessing - 1;
	if (player->hasBlessing(blessing)) {
		pushBoolean(L, false);
		return 1;
	}

	player->addBlessing(blessing);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveBlessing(lua_State* L)
{
	// player:removeBlessing(blessing)
	const auto player = getSharedPtr<Player>(L, 1);
	if (not player)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto rawBlessing = getNumber<uint8_t>(L, 2);
	if (rawBlessing == 0 or rawBlessing > 6)
	{
		pushBoolean(L, false);
		return 1;
	}

	const uint8_t blessing = rawBlessing - 1;
	if (not player->hasBlessing(blessing))
	{
		pushBoolean(L, false);
		return 1;
	}

	player->removeBlessing(blessing);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerCanLearnSpell(lua_State* L)
{
	// player:canLearnSpell(spellName)
	const auto player = getSharedPtr<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const std::string& spellName = getString(L, 2);
	const auto spell = g_spells->getInstantSpellByName(spellName);
	if (!spell) {
		reportErrorFunc(L, "Spell \"" + spellName + "\" not found");
		pushBoolean(L, false);
		return 1;
	}

	if (player->hasFlag(PlayerFlag_IgnoreSpellCheck)) {
		pushBoolean(L, true);
		return 1;
	}

	const auto& vocMap = spell->getVocMap();
	if (!vocMap.contains(player->getVocationId())) {
		pushBoolean(L, false);
	} else if (player->getLevel() < spell->getLevel()) {
		pushBoolean(L, false);
	} else if (player->getMagicLevel() < spell->getMagicLevel()) {
		pushBoolean(L, false);
	} else {
		pushBoolean(L, true);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerLearnSpell(lua_State* L)
{
	// player:learnSpell(spellName)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const std::string& spellName = getString(L, 2);
		player->learnInstantSpell(spellName);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerForgetSpell(lua_State* L)
{
	// player:forgetSpell(spellName)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const std::string& spellName = getString(L, 2);
		player->forgetInstantSpell(spellName);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerHasLearnedSpell(lua_State* L)
{
	// player:hasLearnedSpell(spellName)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const std::string& spellName = getString(L, 2);
		pushBoolean(L, player->hasLearnedInstantSpell(spellName));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSendTutorial(lua_State* L)
{
	// player:sendTutorial(tutorialId)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const auto tutorialId = getNumber<uint8_t>(L, 2);
		player->sendTutorial(tutorialId);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddMapMark(lua_State* L)
{
	// player:addMapMark(position, type, description)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const auto& position = getPosition(L, 2);
		const auto type = getNumber<uint8_t>(L, 3);
		const auto& description = getString(L, 4);
		player->sendAddMarker(position, type, description);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSave(lua_State* L)
{
	// player:save()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		player->loginPosition = player->getPosition();
		pushBoolean(L, IOLoginData::savePlayer(player));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerPopupFYI(lua_State* L)
{
	// player:popupFYI(message)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		const auto& message = getString(L, 2);
		player->sendFYIBox(message);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerIsPzLocked(lua_State* L)
{
	// player:isPzLocked()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		pushBoolean(L, player->isPzLocked());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetClient(lua_State* L)
{
	// player:getClient()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_createtable(L, 0, 2);
		setField(L, "version", player->getProtocolVersion());
		setField(L, "os", player->getOperatingSystem());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetHouse(lua_State* L)
{
	// player:getHouse()
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto house = g_game.map.houses.getHouseByPlayerId(player->getGUID())) {
		pushUserdata<House>(L, house);
		setMetatable(L, -1, "House");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerSendHouseWindow(lua_State* L)
{
	// player:sendHouseWindow(house, listId)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto house = getUserdata<House>(L, 2);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	const auto listId = getNumber<uint32_t>(L, 3);
	player->sendHouseWindow(house, listId);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerSetEditHouse(lua_State* L)
{
	// player:setEditHouse(house, listId)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto house = getUserdata<House>(L, 2);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	const auto listId = getNumber<uint32_t>(L, 3);
	player->setEditHouse(house, listId);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerSetGhostMode(lua_State* L)
{
	// player:setGhostMode(enabled[, magicEffect = CONST_ME_TELEPORT])
	const auto& player = getSharedPtr<Player>(L, 1);
	if (not player)
	{
		lua_pushnil(L);
		return 1;
	}

	const bool enabled = getBoolean(L, 2);
	if (player->isInGhostMode() == enabled)
	{
		pushBoolean(L, true);
		return 1;
	}

	const auto magicEffect = getNumber<MagicEffectClasses>(L, 3, CONST_ME_TELEPORT);
	player->switchGhostMode();
	const auto tile = player->getTile();
	const auto& position = player->getPosition();
	const bool isInvisible = player->isInvisible();

	SpectatorVec spectators;
	g_game.map.getSpectators(spectators, position, true, true);

	auto players = spectators | std::views::filter([](const auto& spectator)
	{
		return spectator->getCreatureSubType() == CreatureSubType::Player;
	});

	for (auto& spectator : players)
	{
		auto spectatorPlayer = std::static_pointer_cast<Player>(spectator);

		if (spectatorPlayer != player and not spectatorPlayer->isAccessPlayer())
		{
			if (enabled)
			{
				spectatorPlayer->sendRemoveTileCreature(player, position, tile->getClientIndexOfCreature(spectatorPlayer, player));
			}
			else
			{
				spectatorPlayer->sendCreatureAppear(player, position, magicEffect);
			}
		}
		else
		{
			if (isInvisible)
			{
				continue;
			}

			spectatorPlayer->sendCreatureChangeVisible(player, !enabled);
		}
	}

	if (player->isInGhostMode())
	{
		for (const auto& val : g_game.getPlayers() | std::views::values) 
		{
			if (not val->isAccessPlayer())
				val->notifyStatusChange(player, VIPSTATUS_OFFLINE);
		}
		IOLoginData::updateOnlineStatus(player->getGUID(), false);
	}
	else
	{
		for (const auto& val : g_game.getPlayers() | std::views::values)
		{
			if (not val->isAccessPlayer())
				val->notifyStatusChange(player, VIPSTATUS_ONLINE);
		}
		IOLoginData::updateOnlineStatus(player->getGUID(), true);
	}
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerGetContainerId(lua_State* L)
{
	// player:getContainerId(container)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto containerItem = getSharedPtr<Item>(L, 2);
	if (const auto container = containerItem ? containerItem->getContainer() : nullptr)
	{
		lua_pushinteger(L, player->getContainerID(container));
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetContainerById(lua_State* L)
{
	// player:getContainerById(id)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto container = player->getContainerByID(getNumber<uint8_t>(L, 2))) {
		const auto containerItem = container->getOwner();
		pushSharedPtr(L, containerItem);
		setItemMetatable(L, -1, containerItem);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetContainerIndex(lua_State* L)
{
	// player:getContainerIndex(id)
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->getContainerIndex(getNumber<uint8_t>(L, 2)));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetInstantSpells(lua_State* L)
{
	// player:getInstantSpells()
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	std::vector<const InstantSpell*> spells;
	for (const auto& val : g_spells->getInstantSpells() | std::views::values) {
		if (val.canCast(player)) {
			spells.push_back(&val);
		}
	}

	lua_createtable(L, spells.size(), 0);

	int index = 0;
	for (const auto spell : spells) {
		pushInstantSpell(L, *spell);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerCanCast(lua_State* L)
{
	// player:canCast(spell)
	const auto player = getSharedPtr<Player>(L, 1);
	const auto spell = getInstantSpell(L, 2);
	if (player and spell)
	{
		pushBoolean(L, spell->canCast(player));
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerHasChaseMode(lua_State* L)
{
	// player:hasChaseMode()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		pushBoolean(L, player->chaseMode);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerHasSecureMode(lua_State* L)
{
	// player:hasSecureMode()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		pushBoolean(L, player->secureMode);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetFightMode(lua_State* L)
{
	// player:getFightMode()
	if (const auto player = getSharedPtr<Player>(L, 1)) {
		lua_pushinteger(L, player->fightMode);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetStoreInbox(lua_State* L)
{
	// player:getStoreInbox()
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto storeInbox = player->getStoreInbox();
	if (!storeInbox) {
		lua_pushnil(L);
		return 1;
	}

	const auto storeInboxItem = storeInbox->getOwner();
	pushSharedPtr(L, storeInboxItem);
	setItemMetatable(L, -1, storeInboxItem);
	return 1;
}

int LuaScriptInterface::luaPlayerIsNearDepotBox(lua_State* L)
{
	// player:isNearDepotBox()
	const auto player = getSharedPtr<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}
	pushBoolean(L, player->isNearDepotBox());
	return 1;
}
int LuaScriptInterface::luaPlayerGetIdleTime(lua_State* L)
{
	// player:getIdleTime()
	const auto player = getSharedPtr<const Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}
	lua_pushinteger(L, player->getIdleTime());
	return 1;
}

int LuaScriptInterface::luaPlayerResetIdleTime(lua_State* L)
{
	// player:resetIdleTime()
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	player->resetIdleTime();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerSendCreatureSquare(lua_State* L)
{
	// player:sendCreatureSquare(creature, color)
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}
	const auto creature = getCreature(L, 2);
	if (!creature) {
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}
	player->sendCreatureSquare(creature, getNumber<SquareColor_t>(L, 3));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaPlayerGetEquipment(lua_State* L)
{
	// player:getEquipment([validate = true])
	const auto& player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	auto validate = (isBoolean(L, 2)) ? getBoolean(L, 2) : true;
	std::vector<ItemPtr> equipment;
	player->getEquipment(equipment, validate);

	lua_newtable(L);
	int index = 1;
	for (const auto& item : equipment) {
		pushSharedPtr(L, item);
		setItemMetatable(L, -1, item);
		lua_rawseti(L, -2, index++);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerAddAugment(lua_State* L)
{
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (isString(L, 2)) {
		if (auto augment = BlackTek::Augments::GetAugment(getString(L, 2))) {
			lua_pushboolean(L, player->addAugment(augment));
		} else {
			lua_pushnil(L);
			reportError(__FUNCTION__, "Player::addAugment() argument not found as any name in augments loaded on startup! \n");
		}
	} else if (isUserdata(L, 2)) {
		if (std::shared_ptr augment = getSharedPtr<BlackTek::Augment>(L, 2)) {
			lua_pushboolean(L, player->addAugment(augment));
		} else {
			lua_pushnil(L);
			reportError(__FUNCTION__, "Player::addAugment() invalid userdata passed as argument! \n");
		}
	} else {
		reportError(__FUNCTION__, "Player::addAugment() passed invalid type, must be string or userdata! \n");
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerRemoveAugment(lua_State* L)
{
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	if (isString(L, 2)) {
		const auto name = getString(L, 2);
		lua_pushboolean(L, player->removeAugment(name));
	} else if (isUserdata(L, 2)) {
		if (std::shared_ptr<BlackTek::Augment> augment = getSharedPtr<BlackTek::Augment>(L, 2)) {
			lua_pushboolean(L, player->removeAugment(augment));
		} else {
			reportError(__FUNCTION__, "Player::removeAugment() invalid userdata type passed as argument! \n");
			lua_pushnil(L);
		}
	} else {
		reportError(__FUNCTION__, "Player::removeAugment() passed invalid type, must be string or userdata! \n");
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerIsAugmented(lua_State* L)
{
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}
	lua_pushboolean(L, player->isAugmented());
	return 1;
}

int LuaScriptInterface::luaPlayerHasAugment(lua_State* L)
{
	const auto player = getSharedPtr<Player>(L, 1);
	if (not player)
	{
		lua_pushnil(L);
		return 1;
	}

	if (isString(L, 2))
	{
		const auto name = getString(L, 2);
		const bool checkItems = getBoolean(L, 3, true);
		lua_pushboolean(L, player->hasAugment(name, checkItems));
	}
	else if (isUserdata(L, 2))
	{
		if (const auto& augment = getSharedPtr<BlackTek::Augment>(L, 2))
		{
			const bool checkItems = getBoolean(L, 3, true);
			lua_pushboolean(L, player->hasAugment(augment, checkItems));
		}
		else
		{
			lua_pushboolean(L, false);
		}
	}
	else
	{
		lua_pushboolean(L, false);
	}
	return 1;
}

int LuaScriptInterface::luaPlayerGetAugments(lua_State* L)
{
	const auto player = getSharedPtr<Player>(L, 1);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	const auto& augments = player->getPlayerAugments();
	
	lua_newtable(L);
	int index = 1;
	for (const auto& augment : augments) {
		pushSharedPtr(L, augment);
		setMetatable(L, -1, "Augment");
		lua_rawseti(L, -2, index++);
	}
	return 1;
}

// Monster
int LuaScriptInterface::luaMonsterCreate(lua_State* L)
{
	// Monster(id or userdata)
	MonsterPtr monster;
	if (isNumber(L, 2)) {
		monster = g_game.getMonsterByID(getNumber<uint32_t>(L, 2));
	} else if (isUserdata(L, 2)) {
		if (getUserdataType(L, 2) != LuaData_Monster) {
			lua_pushnil(L);
			return 1;
		}
		monster = getSharedPtr<Monster>(L, 2);
	} else {
		monster = nullptr;
	}

	if (monster) {
		pushSharedPtr(L, monster);
		setMetatable(L, -1, "Monster");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterDelete(lua_State* L)
{
	if (auto& monster = getSharedPtr<Monster>(L, 1)) {
		monster.reset();
	}
	return 0;
}

int LuaScriptInterface::luaMonsterGetId(lua_State* L)
{
	// monster:getId()
	if (auto& monster = getSharedPtr<Monster>(L, 1)) {
		// Set monster id if it's not set yet (only for onSpawn event)
		if (getScriptEnv()->getScriptId() == g_events->getScriptId(EventInfoId::MONSTER_ONSPAWN)) {
			monster->setID();
		}

		lua_pushinteger(L, monster->getID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterIsMonster(lua_State* L)
{
	// monster:isMonster()
	pushBoolean(L, getUserdata<const Monster>(L, 1) != nullptr);
	return 1;
}

int LuaScriptInterface::luaMonsterGetType(lua_State* L)
{
	// monster:getType()
	if (const auto monster = getSharedPtr<const Monster>(L, 1)) {
		pushUserdata<MonsterType>(L, monster->mType);
		setMetatable(L, -1, "MonsterType");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterRename(lua_State* L)
{
	// monster:rename(name[, nameDescription])
	const auto monster = getSharedPtr<Monster>(L, 1);
	if (!monster) {
		lua_pushnil(L);
		return 1;
	}

	monster->setName(getString(L, 2));
	if (lua_gettop(L) >= 3) {
		monster->setNameDescription(getString(L, 3));
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterGetSpawnPosition(lua_State* L)
{
	// monster:getSpawnPosition()
	if (const auto monster = getSharedPtr<const Monster>(L, 1)) {
		pushPosition(L, monster->getMasterPos());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterIsInSpawnRange(lua_State* L)
{
	// monster:isInSpawnRange([position])
	if (const auto monster = getSharedPtr<Monster>(L, 1)) {
		pushBoolean(L, monster->isInSpawnRange(lua_gettop(L) >= 2 ? getPosition(L, 2) : monster->getPosition()));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterIsTarget(lua_State* L)
{
	// todo update this too
	// monster:isTarget(creature)
	if (const auto& monster = getSharedPtr<Monster>(L, 1)) {
		const auto& creature = getCreature(L, 2);
		if (!creature) {
			reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		pushBoolean(L, monster->canTarget(creature));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterIsOpponent(lua_State* L)
{
	// monster:isOpponent(creature)
	if (const auto monster = getSharedPtr<Monster>(L, 1)) {
		const auto creature = getCreature(L, 2);
		if (!creature) {
			reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		pushBoolean(L, monster->isOpponent(creature));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterIsFriend(lua_State* L)
{
	// monster:isFriend(creature)
	if (const auto monster = getSharedPtr<Monster>(L, 1)) {
		const auto creature = getCreature(L, 2);
		if (!creature) {
			reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		pushBoolean(L, monster->isFriend(creature));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterIsIdle(lua_State* L)
{
	if (const auto monster = getSharedPtr<Monster>(L, 1))
	{
		pushBoolean(L, monster->isIdle());
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterSetIdle(lua_State* L)
{
	const auto monster = getSharedPtr<Monster>(L, 1);
	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	monster->setIdle(getBoolean(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterAddTarget(lua_State* L)
{
	const auto monster = getSharedPtr<Monster>(L, 1);
	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto creature = getCreature(L, 2);
	if (not creature)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	pushBoolean(L, monster->selectTarget(creature));
	return 1;
}

int LuaScriptInterface::luaMonsterRemoveTarget(lua_State* L)
{
	const auto monster = getSharedPtr<Monster>(L, 1);
	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto creature = getCreature(L, 2);
	if (not creature)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
		pushBoolean(L, false);
		return 1;
	}

	pushBoolean(L, monster->removeTarget(creature));
	return 1;
}

int LuaScriptInterface::luaMonsterGetTargetList(lua_State* L)
{
	const auto monster = getSharedPtr<Monster>(L, 1);
	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto targetList = monster->getTargetList();
	lua_createtable(L, static_cast<int>(targetList.size()), 0);

	int index = 0;
	for (const auto& creature : targetList)
	{
		pushSharedPtr(L, creature);
		setCreatureMetatable(L, -1, creature);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterGetTargetCount(lua_State* L)
{
	if (const auto monster = getSharedPtr<Monster>(L, 1))
	{
		lua_pushinteger(L, monster->getTargetCount());
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterSelectTarget(lua_State* L)
{
	if (const auto monster = getSharedPtr<Monster>(L, 1))
	{
		const auto creature = getCreature(L, 2);
		if (not creature)
		{
			reportErrorFunc(L, getErrorDesc(LUA_ERROR_CREATURE_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		pushBoolean(L, monster->selectTarget(creature));
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterSearchTarget(lua_State* L)
{
	if (const auto monster = getSharedPtr<Monster>(L, 1))
	{
		monster->searchTarget();
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterGetFriendList(lua_State* L)
{
	const auto monster = getSharedPtr<Monster>(L, 1);
	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto friendList = monster->getFriendList();
	lua_createtable(L, static_cast<int>(friendList.size()), 0);

	int index = 0;
	for (const auto& creature : friendList)
	{
		pushSharedPtr(L, creature);
		setCreatureMetatable(L, -1, creature);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterGetFriendCount(lua_State* L)
{
	if (const auto monster = getSharedPtr<Monster>(L, 1))
	{
		lua_pushinteger(L, monster->getFriendCount());
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterIsWalkingToSpawn(lua_State* L)
{
	// monster:isWalkingToSpawn()
	if (const auto monster = getSharedPtr<Monster>(L, 1)) {
		pushBoolean(L, monster->isWalkingToSpawn());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterWalkToSpawn(lua_State* L)
{
	// monster:walkToSpawn()
	if (const auto monster = getSharedPtr<Monster>(L, 1)) {
		pushBoolean(L, monster->walkToSpawn());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

namespace
{
	[[nodiscard]] std::optional<MonsterType::Flag> ReadLuaBehaviorFlag(lua_State* L, const int32_t index)
	{
		if (lua_type(L, index) == LUA_TSTRING)
			return BlackTek::MonsterLoad::ParseBehaviorFlag(asLowerCaseString(LuaScriptInterface::getString(L, index)));

		if (lua_isnumber(L, index))
		{
			const uint8_t raw = LuaScriptInterface::getNumber<uint8_t>(L, index);

			if (raw <= static_cast<uint8_t>(MonsterType::Flag::PlaysDeadNeverBreaks))
				return static_cast<MonsterType::Flag>(raw);
		}

		return std::nullopt;
	}
}

int LuaScriptInterface::luaMonsterGetBehaviorFlag(lua_State* L)
{
	// monster:getBehaviorFlag(flag)
	const auto monster = getSharedPtr<Monster>(L, 1);

	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto flag = ReadLuaBehaviorFlag(L, 2);

	if (not flag)
	{
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, monster->hasFlag(*flag));
	return 1;
}

int LuaScriptInterface::luaMonsterSetBehaviorFlag(lua_State* L)
{
	// monster:setBehaviorFlag(flag, enabled)
	const auto monster = getSharedPtr<Monster>(L, 1);

	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto flag = ReadLuaBehaviorFlag(L, 2);

	if (not flag)
	{
		pushBoolean(L, false);
		return 1;
	}

	const bool enabled = getBoolean(L, 3);

	if (*flag == MonsterType::Flag::IsAlpha)
		monster->setAlpha(enabled);

	else
		monster->setFlag(*flag, enabled);

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterIsAlpha(lua_State* L)
{
	// monster:isAlpha()
	const auto monster = getSharedPtr<Monster>(L, 1);

	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, monster->isAlpha());
	return 1;
}

int LuaScriptInterface::luaMonsterSetAlpha(lua_State* L)
{
	// monster:setAlpha(enabled)
	const auto monster = getSharedPtr<Monster>(L, 1);

	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	monster->setAlpha(getBoolean(L, 2, true));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterGetAlpha(lua_State* L)
{
	// monster:getAlpha()
	const auto monster = getSharedPtr<Monster>(L, 1);

	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	const uint32_t alphaId = monster->getAlphaId();

	if (alphaId == 0)
	{
		lua_pushnil(L);
		return 1;
	}

	if (const auto alpha = g_game.getMonsterByID(alphaId))
	{
		pushSharedPtr(L, alpha);
		setMetatable(L, -1, "Monster");
		return 1;
	}

	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaMonsterIsPlayingDead(lua_State* L)
{
	// monster:isPlayingDead()
	const auto monster = getSharedPtr<Monster>(L, 1);

	if (not monster)
	{
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, monster->isPlayingDead());
	return 1;
}

// Npc
int LuaScriptInterface::luaNpcCreate(lua_State* L)
{
	// Npc([id or name or userdata])
	NpcPtr npc;
	if (lua_gettop(L) >= 2) {
		if (isNumber(L, 2)) {
			npc = g_game.getNpcByID(getNumber<uint32_t>(L, 2));
		} else if (isString(L, 2)) {
			npc = g_game.getNpcByName(getString(L, 2));
		} else if (isUserdata(L, 2)) {
			if (getUserdataType(L, 2) != LuaData_Npc) {
				lua_pushnil(L);
				return 1;
			}
			npc = getSharedPtr<Npc>(L, 2);
		} else {
			npc = nullptr;
		}
	} else {
		npc = getScriptEnv()->getNpc();
	}

	if (npc) {
		pushSharedPtr(L, npc);
		setMetatable(L, -1, "Npc");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNpcDelete(lua_State* L)
{
	if (auto& npc = getSharedPtr<Npc>(L, 1)) {
		npc.reset();
	}
	return 0;
}

int LuaScriptInterface::luaNpcIsNpc(lua_State* L)
{
	// npc:isNpc()
	pushBoolean(L, getSharedPtr<const Npc>(L, 1) != nullptr);
	return 1;
}

int LuaScriptInterface::luaNpcSetMasterPos(lua_State* L)
{
	// npc:setMasterPos(pos[, radius])
	const auto npc = getSharedPtr<Npc>(L, 1);
	if (!npc) {
		lua_pushnil(L);
		return 1;
	}

	const Position& pos = getPosition(L, 2);
	const int32_t radius = getNumber<int32_t>(L, 3, 1);
	npc->setMasterPos(pos, radius);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaNpcGetSpeechBubble(lua_State* L)
{
	// npc:getSpeechBubble()
	if (const auto npc = getSharedPtr<Npc>(L, 1)) {
		lua_pushinteger(L, npc->getSpeechBubble());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaNpcSetSpeechBubble(lua_State* L)
{
	// npc:setSpeechBubble(speechBubble)
	const auto npc = getSharedPtr<Npc>(L, 1);
	if (!npc) {
		lua_pushnil(L);
		return 1;
	}

	if (!isNumber(L, 2)) {
		lua_pushnil(L);
		return 1;
	}

	if (const uint8_t speechBubble = getNumber<uint8_t>(L, 2); speechBubble > SPEECHBUBBLE_LAST) {
		lua_pushnil(L);
	} else {
		npc->setSpeechBubble(speechBubble);
		// update creature speech bubble
		g_game.notifySpectators(npc);
		pushBoolean(L, true);
	}
	return 1;
}

int LuaScriptInterface::luaNpcGetSpectators(lua_State* L)
{
	// npc:getSpectators()
	const auto npc = getSharedPtr<Npc>(L, 1);
	if (!npc) {
		lua_pushnil(L);
		return 1;
	}

	const auto& spectators = npc->getSpectators();
	lua_createtable(L, spectators.size(), 0);
	int index = 0;

	for (const auto& spectatorPlayer : npc->getSpectators()) {
		pushSharedPtr(L, spectatorPlayer);
		setMetatable(L, -1, "Player");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

// Guild
int LuaScriptInterface::luaGuildCreate(lua_State* L)
{
	// Guild(id)
	const uint32_t id = getNumber<uint32_t>(L, 2);

	if (const auto guild = g_game.getGuild(id)) {
		pushSharedPtr(L, guild);
		setMetatable(L, -1, "Guild");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGuildGetId(lua_State* L)
{
	// guild:getId()
	if (const auto guild = getUserdata<Guild>(L, 1)) {
		lua_pushinteger(L, guild->getId());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGuildGetName(lua_State* L)
{
	// guild:getName()
	if (const auto guild = getUserdata<Guild>(L, 1)) {
		pushString(L, guild->getName());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGuildGetMembersOnline(lua_State* L)
{
	// guild:getMembersOnline()
	const auto guild = getUserdata<const Guild>(L, 1);
	if (!guild) {
		lua_pushnil(L);
		return 1;
	}

	const auto& members = guild->getMembersOnline();
	lua_createtable(L, members.size(), 0);

	int index = 0;
	for (const auto& player : members) {
		pushSharedPtr(L, player);
		setMetatable(L, -1, "Player");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaGuildAddRank(lua_State* L)
{
	// guild:addRank(id, name, level)
	if (const auto guild = getSharedPtr<Guild>(L, 1)) {
		const uint32_t id = getNumber<uint32_t>(L, 2);
		const std::string& name = getString(L, 3);
		const uint8_t level = getNumber<uint8_t>(L, 4);
		guild->addRank(id, name, level);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGuildGetRankById(lua_State* L)
{
	// guild:getRankById(id)
	const auto guild = getUserdata<Guild>(L, 1);
	if (!guild) {
		lua_pushnil(L);
		return 1;
	}

	const uint32_t id = getNumber<uint32_t>(L, 2);
	if (const auto rank = guild->getRankById(id)) {
		lua_createtable(L, 0, 3);
		setField(L, "id", rank->id);
		setField(L, "name", rank->name);
		setField(L, "level", static_cast<uint16_t>(rank->level));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGuildGetRankByLevel(lua_State* L)
{
	// guild:getRankByLevel(level)
	const auto guild = getUserdata<const Guild>(L, 1);
	if (!guild) {
		lua_pushnil(L);
		return 1;
	}

	const uint8_t level = getNumber<uint8_t>(L, 2);
	if (const auto rank = guild->getRankByLevel(level)) {
		lua_createtable(L, 0, 3);
		setField(L, "id", rank->id);
		setField(L, "name", rank->name);
		setField(L, "level", static_cast<uint16_t>(rank->level));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGuildGetMotd(lua_State* L)
{
	// guild:getMotd()
	if (const auto guild = getUserdata<Guild>(L, 1)) {
		pushString(L, guild->getMotd());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGuildSetMotd(lua_State* L)
{
	// guild:setMotd(motd)
	const std::string& motd = getString(L, 2);
	if (const auto guild = getUserdata<Guild>(L, 1)) {
		guild->setMotd(motd);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Group
int LuaScriptInterface::luaGroupCreate(lua_State* L)
{
	// Group(id)
	const uint32_t id = getNumber<uint32_t>(L, 2);

	if (const auto group = g_game.groups.getGroup(id)) {
		pushUserdata<Group>(L, group);
		setMetatable(L, -1, "Group");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGroupGetId(lua_State* L)
{
	// group:getId()
	if (const auto group = getUserdata<Group>(L, 1)) {
		lua_pushinteger(L, group->id);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGroupGetName(lua_State* L)
{
	// group:getName()
	if (const auto group = getUserdata<Group>(L, 1)) {
		pushString(L, group->name);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGroupGetFlags(lua_State* L)
{
	// group:getFlags()
	if (const auto group = getUserdata<Group>(L, 1)) {
		lua_pushinteger(L, group->flags);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGroupGetAccess(lua_State* L)
{
	// group:getAccess()
	if (const auto group = getUserdata<Group>(L, 1)) {
		pushBoolean(L, group->access);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGroupGetMaxDepotItems(lua_State* L)
{
	// group:getMaxDepotItems()
	if (const auto group = getUserdata<Group>(L, 1)) {
		lua_pushinteger(L, group->maxDepotItems);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGroupGetMaxVipEntries(lua_State* L)
{
	// group:getMaxVipEntries()
	if (const auto group = getUserdata<Group>(L, 1)) {
		lua_pushinteger(L, group->maxVipEntries);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGroupHasFlag(lua_State* L)
{
	// group:hasFlag(flag)
	if (const auto group = getUserdata<Group>(L, 1)) {
		const auto flag = getNumber<PlayerFlags>(L, 2);
		pushBoolean(L, (group->flags & flag) != 0);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Vocation
int LuaScriptInterface::luaVocationCreate(lua_State* L)
{
	// Vocation(id or name)
	uint32_t id;
	if (isNumber(L, 2)) {
		id = getNumber<uint32_t>(L, 2);
	} else {
		id = g_vocations.getVocationId(getString(L, 2));
	}

	if (const auto vocation = g_vocations.getVocation(id)) {
		pushUserdata<Vocation>(L, vocation);
		setMetatable(L, -1, "Vocation");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetId(lua_State* L)
{
	// vocation:getId()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getId());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetClientId(lua_State* L)
{
	// vocation:getClientId()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getClientId());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetName(lua_State* L)
{
	// vocation:getName()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		pushString(L, vocation->getVocName());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetDescription(lua_State* L)
{
	// vocation:getDescription()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		pushString(L, vocation->getVocDescription());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetRequiredSkillTries(lua_State* L)
{
	// vocation:getRequiredSkillTries(skillType, skillLevel)
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		const auto skillType = getNumber<skills_t>(L, 2);
		const uint16_t skillLevel = getNumber<uint16_t>(L, 3);
		lua_pushinteger(L, vocation->getReqSkillTries(skillType, skillLevel));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetRequiredManaSpent(lua_State* L)
{
	// vocation:getRequiredManaSpent(magicLevel)
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		const uint32_t magicLevel = getNumber<uint32_t>(L, 2);
		lua_pushinteger(L, vocation->getReqMana(magicLevel));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetCapacityGain(lua_State* L)
{
	// vocation:getCapacityGain()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getCapGain());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetHealthGain(lua_State* L)
{
	// vocation:getHealthGain()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getHPGain());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetHealthGainTicks(lua_State* L)
{
	// vocation:getHealthGainTicks()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getHealthGainTicks());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetHealthGainAmount(lua_State* L)
{
	// vocation:getHealthGainAmount()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getHealthGainAmount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetManaGain(lua_State* L)
{
	// vocation:getManaGain()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getManaGain());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetManaGainTicks(lua_State* L)
{
	// vocation:getManaGainTicks()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getManaGainTicks());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetManaGainAmount(lua_State* L)
{
	// vocation:getManaGainAmount()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getManaGainAmount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetMaxSoul(lua_State* L)
{
	// vocation:getMaxSoul()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getSoulMax());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetSoulGainTicks(lua_State* L)
{
	// vocation:getSoulGainTicks()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getSoulGainTicks());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetAttackSpeed(lua_State* L)
{
	// vocation:getAttackSpeed()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getAttackSpeed());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetBaseSpeed(lua_State* L)
{
	// vocation:getBaseSpeed()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		lua_pushinteger(L, vocation->getBaseSpeed());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetDemotion(lua_State* L)
{
	// vocation:getDemotion()
	const auto vocation = getUserdata<Vocation>(L, 1);
	if (!vocation) {
		lua_pushnil(L);
		return 1;
	}

	const uint16_t fromId = vocation->getFromVocation();
	if (fromId == VOCATION_NONE) {
		lua_pushnil(L);
		return 1;
	}

	const auto demotedVocation = g_vocations.getVocation(fromId);
	if (demotedVocation && demotedVocation != vocation) {
		pushUserdata(L, demotedVocation);
		setMetatable(L, -1, "Vocation");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationGetPromotion(lua_State* L)
{
	// vocation:getPromotion()
	const auto vocation = getUserdata<Vocation>(L, 1);
	if (!vocation) {
		lua_pushnil(L);
		return 1;
	}

	const uint16_t promotedId = g_vocations.getPromotedVocation(vocation->getId());
	if (promotedId == VOCATION_NONE) {
		lua_pushnil(L);
		return 1;
	}

	const auto promotedVocation = g_vocations.getVocation(promotedId);
	if (promotedVocation && promotedVocation != vocation) {
		pushUserdata(L, promotedVocation);
		setMetatable(L, -1, "Vocation");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaVocationAllowsPvp(lua_State* L)
{
	// vocation:allowsPvp()
	if (const auto vocation = getUserdata<Vocation>(L, 1)) {
		pushBoolean(L, vocation->allowsPvp());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Town
int LuaScriptInterface::luaTownCreate(lua_State* L)
{
	// Town(id or name)
	Town* town;
	if (isNumber(L, 2)) {
		town = g_game.map.towns.getTown(getNumber<uint32_t>(L, 2));
	} else if (isString(L, 2)) {
		town = g_game.map.towns.getTown(getString(L, 2));
	} else {
		town = nullptr;
	}

	if (town) {
		pushUserdata<Town>(L, town);
		setMetatable(L, -1, "Town");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTownGetId(lua_State* L)
{
	// town:getId()
	if (const auto town = getUserdata<Town>(L, 1)) {
		lua_pushinteger(L, town->getID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTownGetName(lua_State* L)
{
	// town:getName()
	if (const auto town = getUserdata<Town>(L, 1)) {
		pushString(L, town->getName());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTownGetTemplePosition(lua_State* L)
{
	// town:getTemplePosition()
	if (const auto town = getUserdata<Town>(L, 1)) {
		pushPosition(L, town->getTemplePosition());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// House
int LuaScriptInterface::luaHouseCreate(lua_State* L)
{
	// House(id)
	if (const auto house = g_game.map.houses.getHouse(getNumber<uint32_t>(L, 2))) {
		pushUserdata<House>(L, house);
		setMetatable(L, -1, "House");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetId(lua_State* L)
{
	// house:getId()
	if (const auto house = getUserdata<House>(L, 1)) {
		lua_pushinteger(L, house->getId());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetName(lua_State* L)
{
	// house:getName()
	if (const auto house = getUserdata<House>(L, 1)) {
		pushString(L, house->getName());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetTown(lua_State* L)
{
	// house:getTown()
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto town = g_game.map.towns.getTown(house->getTownId())) {
		pushUserdata<Town>(L, town);
		setMetatable(L, -1, "Town");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetExitPosition(lua_State* L)
{
	// house:getExitPosition()
	if (const auto house = getUserdata<House>(L, 1)) {
		pushPosition(L, house->getEntryPosition());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetRent(lua_State* L)
{
	// house:getRent()
	if (const auto house = getUserdata<House>(L, 1)) {
		lua_pushinteger(L, house->getRent());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseSetRent(lua_State* L)
{
	// house:setRent(rent)
	const uint32_t rent = getNumber<uint32_t>(L, 2);
	if (const auto house = getUserdata<House>(L, 1)) {
		house->setRent(rent);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetPaidUntil(lua_State* L)
{
	// house:getPaidUntil()
	if (const auto house = getUserdata<House>(L, 1)) {
		lua_pushinteger(L, house->getPaidUntil());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseSetPaidUntil(lua_State* L)
{
	// house:setPaidUntil(timestamp)
	const time_t timestamp = getNumber<time_t>(L, 2);
	if (const auto house = getUserdata<House>(L, 1)) {
		house->setPaidUntil(timestamp);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetPayRentWarnings(lua_State* L)
{
	// house:getPayRentWarnings()
	if (const auto house = getUserdata<House>(L, 1)) {
		lua_pushinteger(L, house->getPayRentWarnings());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseSetPayRentWarnings(lua_State* L)
{
	// house:setPayRentWarnings(warnings)
	const uint32_t warnings = getNumber<uint32_t>(L, 2);
	if (const auto house = getUserdata<House>(L, 1)) {
		house->setPayRentWarnings(warnings);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetOwnerGuid(lua_State* L)
{
	// house:getOwnerGuid()
	if (const auto house = getUserdata<House>(L, 1)) {
		lua_pushinteger(L, house->getOwner());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseSetOwnerGuid(lua_State* L)
{
	// house:setOwnerGuid(guid[, updateDatabase = true])
	if (const auto house = getUserdata<House>(L, 1)) {
		const uint32_t guid = getNumber<uint32_t>(L, 2);
		const bool updateDatabase = getBoolean(L, 3, true);
		house->setOwner(guid, updateDatabase);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseStartTrade(lua_State* L)
{
	// house:startTrade(player, tradePartner)
	const auto house = getUserdata<House>(L, 1);
	const auto player = getSharedPtr<Player>(L, 2);
	const auto tradePartner = getSharedPtr<Player>(L, 3);

	if (!player || !tradePartner || !house) {
		lua_pushnil(L);
		return 1;
	}

	if (!Position::areInRange<2, 2, 0>(tradePartner->getPosition(), player->getPosition())) {
		lua_pushinteger(L, RETURNVALUE_TRADEPLAYERFARAWAY);
		return 1;
	}

	if (house->getOwner() != player->getGUID()) {
		lua_pushinteger(L, RETURNVALUE_YOUDONTOWNTHISHOUSE);
		return 1;
	}

	if (g_game.map.houses.getHouseByPlayerId(tradePartner->getGUID())) {
		lua_pushinteger(L, RETURNVALUE_TRADEPLAYERALREADYOWNSAHOUSE);
		return 1;
	}

	if (IOLoginData::hasBiddedOnHouse(tradePartner->getGUID())) {
		lua_pushinteger(L, RETURNVALUE_TRADEPLAYERHIGHESTBIDDER);
		return 1;
	}

	const auto transferItem = house->getTransferItem();
	if (!transferItem) {
		lua_pushinteger(L, RETURNVALUE_YOUCANNOTTRADETHISHOUSE);
		return 1;
	}
	transferItem->getContainerParent()->setInventoryOwner(player);
	if (!g_game.internalStartTrade(player, tradePartner, transferItem)) {
		house->resetTransferItem();
	}

	lua_pushinteger(L, RETURNVALUE_NOERROR);
	return 1;
}

int LuaScriptInterface::luaHouseGetBeds(lua_State* L)
{
	// house:getBeds()
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	const auto& beds = house->getBeds();
	lua_createtable(L, beds.size(), 0);

	int index = 0;
	for (const auto& bedItem : beds) {
		pushSharedPtr(L, bedItem);
		setItemMetatable(L, -1, bedItem);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetBedCount(lua_State* L)
{
	// house:getBedCount()
	if (const auto house = getUserdata<House>(L, 1)) {
		lua_pushinteger(L, house->getBedCount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetDoors(lua_State* L)
{
	// house:getDoors()
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	const auto& doors = house->getDoors();
	lua_createtable(L, doors.size(), 0);

	int index = 0;
	for (const auto& door : doors) {
		pushSharedPtr(L, door);
		setItemMetatable(L, -1, door);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetDoorCount(lua_State* L)
{
	// house:getDoorCount()
	if (const auto house = getUserdata<House>(L, 1)) {
		lua_pushinteger(L, house->getDoors().size());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetDoorIdByPosition(lua_State* L)
{
	// house:getDoorIdByPosition(position)
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto door = house->getDoorByPosition(getPosition(L, 2))) {
		lua_pushinteger(L, door->getDoorId());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetTiles(lua_State* L)
{
	// house:getTiles()
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	const auto& tiles = house->getTiles();
	lua_createtable(L, tiles.size(), 0);

	int index = 0;
	for (const auto& tile : tiles) {
		pushSharedPtr(L, tile);
		setMetatable(L, -1, "Tile");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetItems(lua_State* L)
{
	// house:getItems()
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	const auto& tiles = house->getTiles();
	lua_newtable(L);

	int index = 0;
	for (const auto& tile : tiles) {
		if(const auto itemVector = tile->getItemList()) {
			for(const auto& item : *itemVector) {
				pushSharedPtr(L, item);
				setItemMetatable(L, -1, item);
				lua_rawseti(L, -2, ++index);
			}
		}
	}
	return 1;
}

int LuaScriptInterface::luaHouseGetTileCount(lua_State* L)
{
	// house:getTileCount()
	if (const auto house = getUserdata<House>(L, 1)) {
		lua_pushinteger(L, house->getTiles().size());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaHouseCanEditAccessList(lua_State* L)
{
	// house:canEditAccessList(listId, player)
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	uint32_t listId = getNumber<uint32_t>(L, 2);
	const auto player = getPlayer(L, 3);

	pushBoolean(L, house->canEditAccessList(listId, player));
	return 1;
}

int LuaScriptInterface::luaHouseGetAccessList(lua_State* L)
{
	// house:getAccessList(listId)
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	std::string list;
	if (const uint32_t listId = getNumber<uint32_t>(L, 2); house->getAccessList(listId, list)) {
		pushString(L, list);
	} else {
		pushBoolean(L, false);
	}
	return 1;
}

int LuaScriptInterface::luaHouseSetAccessList(lua_State* L)
{
	// house:setAccessList(listId, list)
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	const uint32_t listId = getNumber<uint32_t>(L, 2);
	const std::string& list = getString(L, 3);
	house->setAccessList(listId, list);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaHouseKickPlayer(lua_State* L)
{
	// house:kickPlayer(player, targetPlayer)
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, house->kickPlayer(getPlayer(L, 2), getPlayer(L, 3)));
	return 1;
}

int LuaScriptInterface::luaHouseSave(lua_State* L)
{
	// house:save()
	const auto house = getUserdata<House>(L, 1);
	if (!house) {
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, IOMapSerialize::saveHouse(house));
	return 1;
}

namespace
{
	class LuaZoneRef
	{
	public:
		LuaZoneRef() : pending(std::make_unique<Zones::Zone>()) {}
		explicit LuaZoneRef(Zones::ZoneHandle h) noexcept : handle(h) {}

		Zones::Zone* Get() const noexcept
		{
			return pending ? pending.get() : Zones::ZoneManager::TryGetMutable(handle);
		}

		bool IsRegistered() const noexcept { return not pending; }

		void SetRange(Position start, Position end)
		{
			if (pending)
				pendingRange = { start, end };
			else if (Zones::Zone* zone = Get())
				zone->SetRange(start, end);
		}

		bool Register(bool autoActivate)
		{
			if (not pending)
				return true;

			auto result = Zones::ZoneManager::RegisterZone(std::move(*pending));

			if (not result)
				return false;

			handle = *result;
			pending.reset();

			Zones::Zone* zone = Zones::ZoneManager::TryGetMutable(handle);

			if (zone and pendingRange)
				zone->SetRange(pendingRange->first, pendingRange->second);

			if (zone and autoActivate)
				zone->Activate();

			return true;
		}

	private:
		std::unique_ptr<Zones::Zone>                  pending;
		Zones::ZoneHandle                             handle;
		std::optional<std::pair<Position, Position>>  pendingRange;
	};

	Zones::ZoneFlag LuaZoneGetFlagArg(lua_State* L, int32_t arg)
	{
		if (lua_isnumber(L, arg))
			return static_cast<Zones::ZoneFlag>(static_cast<uint32_t>(lua_tonumber(L, arg)));

		if (lua_isstring(L, arg))
			return Zones::ZoneManager::ParseZoneFlagString(lua_tostring(L, arg));

		return Zones::ZoneFlag::None;
	}

	uint32_t LuaZoneGetOptionNumber(lua_State* L, int32_t arg, const char* key, uint32_t defaultValue)
	{
		if (not lua_istable(L, arg))
			return defaultValue;

		lua_getfield(L, arg, key);
		uint32_t value = lua_isnumber(L, -1) ? static_cast<uint32_t>(lua_tonumber(L, -1)) : defaultValue;
		lua_pop(L, 1);
		return value;
	}

	std::string LuaZoneBuildCreatureList(lua_State* L, int32_t arg, uint32_t defaultChance)
	{
		std::string creatures;

		if (lua_istable(L, arg))
		{
			auto len = lua_rawlen(L, arg);

			for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
			{
				lua_rawgeti(L, arg, i);

				if (lua_istable(L, -1))
				{
					lua_getfield(L, -1, "name");
					std::string name = lua_isstring(L, -1) ? lua_tostring(L, -1) : std::string();
					lua_pop(L, 1);

					lua_getfield(L, -1, "chance");
					uint32_t chance = lua_isnumber(L, -1) ? static_cast<uint32_t>(lua_tonumber(L, -1)) : 100u;
					lua_pop(L, 1);

					if (not name.empty())
						creatures += name + ":" + std::to_string(chance) + ";";
				}

				lua_pop(L, 1);
			}
		}
		else if (lua_isstring(L, arg))
		{
			creatures += std::string(lua_tostring(L, arg)) + ":" + std::to_string(defaultChance) + ";";
		}

		return creatures;
	}

	void LuaZonePlaceMonsterEntry(Zones::Zone& zone, Zones::SpawnCreaturePtr entry, uint32_t wave)
	{
		if (zone.policy == Zones::Policy::Staged)
		{
			entry->wave = static_cast<uint8_t>(wave);
			zone.waves[entry->wave].push_back(entry);

			if (entry->wave == 1)
				zone.creature_list = zone.waves[1];
		}
		else
		{
			zone.creature_list.push_back(entry);
		}
	}

	struct LuaZoneNameResult
	{
		std::optional<std::string> name;
		std::string reason;
	};

	LuaZoneNameResult LuaZoneResolveName(lua_State* L, int32_t nameValueArg)
	{
		if (not lua_isstring(L, nameValueArg))
		{
			static uint32_t luaZoneNameCounter = 0;
			return { "LuaZone" + std::to_string(++luaZoneNameCounter), "" };
		}

		std::string name = lua_tostring(L, nameValueArg);

		if (name.empty())
		{
			BlackTek::Console::Warn("[Lua] Zone name rejected: must not be empty");
			return { std::nullopt, "name must not be empty" };
		}

		if (name.length() > 64)
		{
			BlackTek::Console::Warn("[Lua] Zone name rejected: '{}' is over the 64 character limit", name);
			return { std::nullopt, "name exceeds the 64 character limit" };
		}

		if (Zones::ZoneManager::GetZoneByName(name))
		{
			BlackTek::Console::Warn("[Lua] Zone name rejected: duplicate name '{}'", name);
			return { std::nullopt, "a zone named '" + name + "' already exists" };
		}

		return { name, "" };
	}

	Zones::SpawnCreaturePtr LuaZoneBuildEntryFromTable(lua_State* L, int32_t entryArg, uint32_t defaultInterval)
	{
		uint32_t defaultChance = LuaZoneGetOptionNumber(L, entryArg, "chance", 100u);

		auto entry = std::make_shared<Zones::SpawnCreature>();

		lua_getfield(L, entryArg, "spec");
		entry->creatures = LuaZoneBuildCreatureList(L, lua_gettop(L), defaultChance);
		lua_pop(L, 1);

		lua_getfield(L, entryArg, "position");
		entry->position = LuaScriptInterface::getPosition(L, lua_gettop(L));
		lua_pop(L, 1);

		entry->chance   = defaultChance;
		entry->interval = LuaZoneGetOptionNumber(L, entryArg, "interval", defaultInterval) * 1000u;

		return entry;
	}

	void LuaZoneApplyTable(lua_State* L, LuaZoneRef& ref, int32_t tableArg)
	{
		Zones::Zone& zone = *ref.Get();

		lua_getfield(L, tableArg, "positions");
		if (lua_istable(L, -1))
		{
			auto len = lua_rawlen(L, -1);
			int positionsIdx = lua_gettop(L);

			for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
			{
				lua_rawgeti(L, positionsIdx, i);
				zone.positions.push_back(LuaScriptInterface::getPosition(L, lua_gettop(L)));
				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "range");
		if (lua_istable(L, -1) and lua_rawlen(L, -1) >= 2)
		{
			int rangeIdx = lua_gettop(L);

			lua_rawgeti(L, rangeIdx, 1);
			Position start = LuaScriptInterface::getPosition(L, lua_gettop(L));
			lua_pop(L, 1);

			lua_rawgeti(L, rangeIdx, 2);
			Position end = LuaScriptInterface::getPosition(L, lua_gettop(L));
			lua_pop(L, 1);

			ref.SetRange(start, end);
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "startPosition");
		if (not lua_isnil(L, -1))
			zone.startpos = LuaScriptInterface::getPosition(L, lua_gettop(L));
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "flags");
		if (lua_istable(L, -1))
		{
			auto len = lua_rawlen(L, -1);
			int flagsIdx = lua_gettop(L);

			for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
			{
				lua_rawgeti(L, flagsIdx, i);
				zone.SetFlag(LuaZoneGetFlagArg(L, lua_gettop(L)));
				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "spawnType");
		if (lua_isstring(L, -1))
			zone.entity_type = Zones::ZoneManager::ParseSpawnTypeString(lua_tostring(L, -1));
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "policy");
		if (lua_isstring(L, -1))
			zone.policy = Zones::ZoneManager::ParsePolicyString(lua_tostring(L, -1));
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "monsters");
		if (lua_istable(L, -1))
		{
			auto len = lua_rawlen(L, -1);
			int monstersIdx = lua_gettop(L);

			for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
			{
				lua_rawgeti(L, monstersIdx, i);
				int entryIdx = lua_gettop(L);

				if (lua_istable(L, entryIdx))
				{
					auto wave  = LuaZoneGetOptionNumber(L, entryIdx, "wave", 1u);
					auto entry = LuaZoneBuildEntryFromTable(L, entryIdx, 60u);
					LuaZonePlaceMonsterEntry(zone, entry, wave);
				}

				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "npcs");
		if (lua_istable(L, -1))
		{
			auto len = lua_rawlen(L, -1);
			int npcsIdx = lua_gettop(L);

			for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
			{
				lua_rawgeti(L, npcsIdx, i);
				int entryIdx = lua_gettop(L);

				if (lua_istable(L, entryIdx))
				{
					auto entry = std::make_shared<Zones::SpawnCreature>();

					lua_getfield(L, entryIdx, "name");
					entry->creatures = lua_isstring(L, -1) ? lua_tostring(L, -1) : std::string();
					lua_pop(L, 1);

					lua_getfield(L, entryIdx, "position");
					entry->position = LuaScriptInterface::getPosition(L, lua_gettop(L));
					lua_pop(L, 1);

					entry->interval = LuaZoneGetOptionNumber(L, entryIdx, "interval", 0u) * 1000u;

					zone.creature_list.push_back(entry);
				}

				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "master");
		if (lua_istable(L, -1))
		{
			auto entry = LuaZoneBuildEntryFromTable(L, lua_gettop(L), 60u);
			entry->link_type = Zones::LinkType::Master;
			zone.creature_list.push_back(entry);
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "minions");
		if (lua_istable(L, -1))
		{
			auto len = lua_rawlen(L, -1);
			int minionsIdx = lua_gettop(L);

			for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
			{
				lua_rawgeti(L, minionsIdx, i);
				int entryIdx = lua_gettop(L);

				if (lua_istable(L, entryIdx))
				{
					auto entry = LuaZoneBuildEntryFromTable(L, entryIdx, 60u);
					entry->link_type = Zones::LinkType::Minion;
					entry->delay     = LuaZoneGetOptionNumber(L, entryIdx, "delay", 0u);
					zone.creature_list.push_back(entry);
				}

				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "minionBehavior");
		if (lua_isstring(L, -1))
			zone.minion_behavior = Zones::ZoneManager::ParseMinionBehavior(lua_tostring(L, -1));
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "trigger");
		if (lua_isstring(L, -1))
			zone.configured_trigger = Zones::ZoneManager::ParseTriggerString(lua_tostring(L, -1));
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "weekdays");
		if (lua_istable(L, -1))
		{
			auto len = lua_rawlen(L, -1);

			if (len > 0)
			{
				int weekdaysIdx = lua_gettop(L);
				zone.weekdays.reset();

				for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
				{
					lua_rawgeti(L, weekdaysIdx, i);

					if (lua_isstring(L, -1))
					{
						auto parsed = Zones::ZoneManager::ParseWeekDayString(lua_tostring(L, -1));

						if (parsed != Zones::WeekDay::None)
							zone.weekdays.set(static_cast<size_t>(parsed));
					}

					lua_pop(L, 1);
				}
			}
		}
		lua_pop(L, 1);

		static const std::vector<std::pair<const char*, Zones::ConfigFlag>> configFields =
		{
			{ "passive",    Zones::ConfigFlag::Passive    },
			{ "forced",     Zones::ConfigFlag::Forced     },
			{ "positional", Zones::ConfigFlag::Positional },
			{ "instant",    Zones::ConfigFlag::Instant    },
			{ "rebootable", Zones::ConfigFlag::Rebootable },
			{ "resumable",  Zones::ConfigFlag::Resumable  },
			{ "degradable", Zones::ConfigFlag::Degradable },
			{ "timed",      Zones::ConfigFlag::Timed      },
		};

		for (const auto& [key, flag] : configFields)
		{
			lua_getfield(L, tableArg, key);

			if (lua_isboolean(L, -1))
				zone.config.set(static_cast<size_t>(flag), lua_toboolean(L, -1) != 0);

			lua_pop(L, 1);
		}

		lua_getfield(L, tableArg, "cooldown");
		if (lua_isnumber(L, -1))
		{
			double ms = lua_tonumber(L, -1);

			if (ms >= 0 and ms <= std::numeric_limits<uint16_t>::max())
				zone.cooldown = static_cast<uint16_t>(ms);
			else
				BlackTek::Console::Warn("[Lua] Zone '{}': cooldown {} is out of range (0-65535ms), left at the default", zone.name, ms);
		}
		lua_pop(L, 1);

		static const std::vector<std::pair<const char*, uint8_t Zones::Zone::*>> multiplierFields =
		{
			{ "spawnMultiplier", &Zones::Zone::spawn_multiplier },
			{ "expMultiplier",   &Zones::Zone::exp_multiplier   },
			{ "lootMultiplier",  &Zones::Zone::loot_multiplier  },
			{ "skillMultiplier", &Zones::Zone::skill_multiplier },
		};

		for (const auto& [key, member] : multiplierFields)
		{
			lua_getfield(L, tableArg, key);

			if (lua_isnumber(L, -1))
			{
				double n = lua_tonumber(L, -1);

				if (n >= 1 and n <= 255)
					zone.*member = static_cast<uint8_t>(n);
				else
					BlackTek::Console::Warn("[Lua] Zone '{}': {} value {} is out of range (1-255), left at the default", zone.name, key, n);
			}

			lua_pop(L, 1);
		}
	}

	std::shared_ptr<LuaZoneRef> LuaZoneBuildFromTable(lua_State* L, int32_t tableArg)
	{
		lua_getfield(L, tableArg, "name");
		auto result = LuaZoneResolveName(L, lua_gettop(L));
		lua_pop(L, 1);

		if (not result.name)
			return nullptr;

		auto ref = std::make_shared<LuaZoneRef>();
		ref->Get()->name = *result.name;

		LuaZoneApplyTable(L, *ref, tableArg);

		return ref;
	}
}

int LuaScriptInterface::luaZoneCreate(lua_State* L)
{
	if (isTable(L, 2))
	{
		auto ref = LuaZoneBuildFromTable(L, 2);

		if (ref)
		{
			pushSharedPtr(L, ref);
			setMetatable(L, -1, "Zone");
		}
		else
		{
			lua_pushnil(L);
		}
		return 1;
	}

	const auto handle = Zones::ZoneManager::GetZoneByName(getString(L, 2));

	if (handle)
	{
		pushSharedPtr(L, std::make_shared<LuaZoneRef>(*handle));
		setMetatable(L, -1, "Zone");
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaZoneEq(lua_State* L)
{
	const auto a = getSharedPtr<LuaZoneRef>(L, 1);
	const auto b = getSharedPtr<LuaZoneRef>(L, 2);

	Zones::Zone* zoneA = a ? a->Get() : nullptr;
	Zones::Zone* zoneB = b ? b->Get() : nullptr;

	pushBoolean(L, zoneA != nullptr and zoneA == zoneB);
	return 1;
}

int LuaScriptInterface::luaZoneDelete(lua_State* L)
{
	if (auto* ref = getSharedPtrPtr<LuaZoneRef>(L, 1))
	{
		std::destroy_at(ref);
	}
	return 0;
}

int LuaScriptInterface::luaZoneGetId(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (zone)
		lua_pushinteger(L, zone->id);
	else
		lua_pushnil(L);

	return 1;
}

int LuaScriptInterface::luaZoneGetName(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (zone)
		pushString(L, zone->name);
	else
		lua_pushnil(L);

	return 1;
}

int LuaScriptInterface::luaZoneStartPosition(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		pushPosition(L, zone->startpos);
	}
	else
	{
		zone->startpos = getPosition(L, 2);
		pushBoolean(L, true);
	}
	return 1;
}

int LuaScriptInterface::luaZoneGetPositions(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	lua_newtable(L);
	int index = 0;

	for (const auto& position : zone->positions)
	{
		pushPosition(L, position);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaZoneAddPosition(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	zone->positions.push_back(getPosition(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneSetPositions(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone or not isTable(L, 2))
	{
		lua_pushnil(L);
		return 1;
	}

	std::vector<Position> positions;
	auto len = lua_rawlen(L, 2);

	for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
	{
		lua_rawgeti(L, 2, i);
		positions.push_back(getPosition(L, -1));
		lua_pop(L, 1);
	}

	zone->positions = std::move(positions);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneGetRange(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone or not zone->range_end)
	{
		lua_pushnil(L);
		return 1;
	}

	pushPosition(L, zone->startpos);
	pushPosition(L, *zone->range_end);
	return 2;
}

int LuaScriptInterface::luaZoneSetRange(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	zoneRef->SetRange(getPosition(L, 2), getPosition(L, 3));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneHasFlag(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, zone->HasFlag(LuaZoneGetFlagArg(L, 2)));
	return 1;
}

int LuaScriptInterface::luaZoneSetFlag(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	zone->SetFlag(LuaZoneGetFlagArg(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneClearFlag(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	zone->ClearFlag(LuaZoneGetFlagArg(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneGetFlags(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	static const std::vector<Zones::ZoneFlag> allFlags =
	{
		Zones::ZoneFlag::Protection, Zones::ZoneFlag::NoPvp, Zones::ZoneFlag::Pvp, Zones::ZoneFlag::NoLogout,
		Zones::ZoneFlag::NoExperience, Zones::ZoneFlag::NoTrading, Zones::ZoneFlag::NoTransaction, Zones::ZoneFlag::NoParty,
		Zones::ZoneFlag::NoDrop, Zones::ZoneFlag::NoDeath, Zones::ZoneFlag::NoDeathPenalty, Zones::ZoneFlag::NoEquipmentLoss,
		Zones::ZoneFlag::NoSummons, Zones::ZoneFlag::Ghost, Zones::ZoneFlag::NoPathfinding, Zones::ZoneFlag::NoWalk,
		Zones::ZoneFlag::NoMonsters, Zones::ZoneFlag::NoNpcs,
	};

	lua_newtable(L);
	int index = 0;

	for (auto flag : allFlags)
	{
		if (zone->HasFlag(flag))
		{
			lua_pushinteger(L, static_cast<uint32_t>(flag));
			lua_rawseti(L, -2, ++index);
		}
	}
	return 1;
}

int LuaScriptInterface::luaZoneSetFlags(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone or not isTable(L, 2))
	{
		lua_pushnil(L);
		return 1;
	}

	zone->world_flags = 0;
	auto len = lua_rawlen(L, 2);

	for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
	{
		lua_rawgeti(L, 2, i);
		zone->SetFlag(LuaZoneGetFlagArg(L, -1));
		lua_pop(L, 1);
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneSpawnType(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		switch (zone->entity_type)
		{
			case Zones::SpawnType::Monster: pushString(L, "monster"); break;
			case Zones::SpawnType::Npc:     pushString(L, "npc");     break;
			case Zones::SpawnType::Boss:    pushString(L, "boss");    break;
			case Zones::SpawnType::Item:    pushString(L, "item");    break;
			default:                        lua_pushnil(L);          break;
		}
	}
	else
	{
		zone->entity_type = Zones::ZoneManager::ParseSpawnTypeString(getString(L, 2));
		pushBoolean(L, true);
	}
	return 1;
}

int LuaScriptInterface::luaZonePolicy(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		switch (zone->policy)
		{
			case Zones::Policy::Fixed:     pushString(L, "fixed");     break;
			case Zones::Policy::Relative:  pushString(L, "relative");  break;
			case Zones::Policy::Staged:    pushString(L, "staged");    break;
			case Zones::Policy::Triggered: pushString(L, "triggered"); break;
			default:                       lua_pushnil(L);             break;
		}
	}
	else
	{
		zone->policy = Zones::ZoneManager::ParsePolicyString(getString(L, 2));
		pushBoolean(L, true);
	}
	return 1;
}

int LuaScriptInterface::luaZoneAddMonster(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	uint32_t defaultChance = LuaZoneGetOptionNumber(L, 4, "chance", 100u);

	auto entry = std::make_shared<Zones::SpawnCreature>();
	entry->creatures = LuaZoneBuildCreatureList(L, 2, defaultChance);
	entry->position  = getPosition(L, 3);
	entry->chance    = defaultChance;
	entry->interval  = LuaZoneGetOptionNumber(L, 4, "interval", 60u) * 1000u;

	LuaZonePlaceMonsterEntry(*zone, entry, LuaZoneGetOptionNumber(L, 4, "wave", 1u));

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneAddNpc(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	auto entry = std::make_shared<Zones::SpawnCreature>();
	entry->creatures = getString(L, 2);
	entry->position  = getPosition(L, 3);
	entry->interval  = LuaZoneGetOptionNumber(L, 4, "interval", 0u) * 1000u;

	zone->creature_list.push_back(entry);

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneSetBossMaster(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	uint32_t defaultChance = LuaZoneGetOptionNumber(L, 4, "chance", 100u);

	auto entry = std::make_shared<Zones::SpawnCreature>();
	entry->creatures = LuaZoneBuildCreatureList(L, 2, defaultChance);
	entry->position  = getPosition(L, 3);
	entry->chance    = defaultChance;
	entry->interval  = LuaZoneGetOptionNumber(L, 4, "interval", 60u) * 1000u;
	entry->link_type = Zones::LinkType::Master;

	zone->creature_list.push_back(entry);

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneAddMinion(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	uint32_t defaultChance = LuaZoneGetOptionNumber(L, 4, "chance", 100u);

	auto entry = std::make_shared<Zones::SpawnCreature>();
	entry->creatures = LuaZoneBuildCreatureList(L, 2, defaultChance);
	entry->position  = getPosition(L, 3);
	entry->chance    = defaultChance;
	entry->interval  = LuaZoneGetOptionNumber(L, 4, "interval", 60u) * 1000u;
	entry->link_type = Zones::LinkType::Minion;
	entry->delay     = LuaZoneGetOptionNumber(L, 4, "delay", 0u);

	zone->creature_list.push_back(entry);

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneMinionBehavior(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		switch (zone->minion_behavior)
		{
			case Zones::MinionBehavior::DespawnOnMasterDeath: pushString(L, "despawn_on_master_death"); break;
			case Zones::MinionBehavior::FinishLifeOnly:       pushString(L, "finish_life_only");        break;
			case Zones::MinionBehavior::IndependentRespawn:   pushString(L, "independent_respawn");     break;
			default:                                          lua_pushnil(L);                           break;
		}
	}
	else
	{
		zone->minion_behavior = Zones::ZoneManager::ParseMinionBehavior(getString(L, 2));
		pushBoolean(L, true);
	}
	return 1;
}

int LuaScriptInterface::luaZoneTrigger(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		static const std::unordered_map<Zones::SpawnTrigger, std::string> triggerNames =
		{
			{ Zones::SpawnTrigger::Spawn, "Spawn" },
			{ Zones::SpawnTrigger::Enter, "Enter" },
			{ Zones::SpawnTrigger::Leave, "Leave" },
			{ Zones::SpawnTrigger::Death, "Death" },
			{ Zones::SpawnTrigger::Despawn, "Despawn" },
			{ Zones::SpawnTrigger::Login, "Login" },
			{ Zones::SpawnTrigger::Logout, "Logout" },
			{ Zones::SpawnTrigger::Use, "Use" },
			{ Zones::SpawnTrigger::Remove, "Remove" },
			{ Zones::SpawnTrigger::Transform, "Transform" },
			{ Zones::SpawnTrigger::Speak, "Speak" },
			{ Zones::SpawnTrigger::Look, "Look" },
			{ Zones::SpawnTrigger::Summon, "Summon" },
			{ Zones::SpawnTrigger::Equip, "Equip" },
			{ Zones::SpawnTrigger::DeEquip, "DeEquip" },
			{ Zones::SpawnTrigger::Attack, "Attack" },
			{ Zones::SpawnTrigger::Defend, "Defend" },
			{ Zones::SpawnTrigger::Idle, "Idle" },
			{ Zones::SpawnTrigger::GainCondition, "GainCondition" },
			{ Zones::SpawnTrigger::LoseCondition, "LoseCondition" },
			{ Zones::SpawnTrigger::Kill, "Kill" },
			{ Zones::SpawnTrigger::HealthChange, "HealthChange" },
			{ Zones::SpawnTrigger::ManaChange, "ManaChange" },
			{ Zones::SpawnTrigger::SoulChange, "SoulChange" },
			{ Zones::SpawnTrigger::StaminaChange, "StaminaChange" },
			{ Zones::SpawnTrigger::GainSkull, "GainSkull" },
			{ Zones::SpawnTrigger::LoseSkull, "LoseSkull" },
			{ Zones::SpawnTrigger::EnterBattle, "EnterBattle" },
			{ Zones::SpawnTrigger::LeaveBattle, "LeaveBattle" },
			{ Zones::SpawnTrigger::GainPzLock, "GainPzLock" },
			{ Zones::SpawnTrigger::LosePzLock, "LosePzLock" },
		};

		auto it = triggerNames.find(zone->configured_trigger);

		if (it != triggerNames.end())
			pushString(L, it->second);
		else
			lua_pushnil(L);
	}
	else
	{
		zone->configured_trigger = Zones::ZoneManager::ParseTriggerString(getString(L, 2));
		pushBoolean(L, true);
	}
	return 1;
}

int LuaScriptInterface::luaZoneGetCreatureList(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	lua_newtable(L);
	int index = 0;

	for (const auto& entry : zone->creature_list)
	{
		lua_newtable(L);
		setField(L, "creatures", entry->creatures);
		setField(L, "chance", entry->chance);
		setField(L, "interval", entry->interval);
		setField(L, "delay", entry->delay);
		setField(L, "wave", static_cast<uint16_t>(entry->wave));
		pushPosition(L, entry->position);
		lua_setfield(L, -2, "position");

		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaZoneGetActiveCreatures(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	lua_newtable(L);
	int index = 0;

	for (const auto& [creatureId, entry] : zone->active_creatures)
	{
		const auto creature = g_game.getCreatureByID(creatureId);

		if (creature)
		{
			pushSharedPtr(L, creature);
			setCreatureMetatable(L, -1, creature);
			lua_rawseti(L, -2, ++index);
		}
	}
	return 1;
}

namespace
{
	int LuaZoneConfigFlag(lua_State* L, Zones::ConfigFlag flag)
	{
		const auto zoneRef = LuaScriptInterface::getSharedPtr<LuaZoneRef>(L, 1);
		Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

		if (not zone)
		{
			lua_pushnil(L);
			return 1;
		}

		auto bit = static_cast<size_t>(flag);

		if (lua_gettop(L) == 1)
		{
			LuaScriptInterface::pushBoolean(L, zone->config.test(bit));
		}
		else
		{
			zone->config.set(bit, LuaScriptInterface::getBoolean(L, 2));
			LuaScriptInterface::pushBoolean(L, true);
		}
		return 1;
	}
}

int LuaScriptInterface::luaZonePassive(lua_State* L)
{
	return LuaZoneConfigFlag(L, Zones::ConfigFlag::Passive);
}

int LuaScriptInterface::luaZoneForced(lua_State* L)
{
	return LuaZoneConfigFlag(L, Zones::ConfigFlag::Forced);
}

int LuaScriptInterface::luaZonePositional(lua_State* L)
{
	return LuaZoneConfigFlag(L, Zones::ConfigFlag::Positional);
}

int LuaScriptInterface::luaZoneInstant(lua_State* L)
{
	return LuaZoneConfigFlag(L, Zones::ConfigFlag::Instant);
}

int LuaScriptInterface::luaZoneRebootable(lua_State* L)
{
	return LuaZoneConfigFlag(L, Zones::ConfigFlag::Rebootable);
}

int LuaScriptInterface::luaZoneResumable(lua_State* L)
{
	return LuaZoneConfigFlag(L, Zones::ConfigFlag::Resumable);
}

int LuaScriptInterface::luaZoneDegradable(lua_State* L)
{
	return LuaZoneConfigFlag(L, Zones::ConfigFlag::Degradable);
}

int LuaScriptInterface::luaZoneTimed(lua_State* L)
{
	return LuaZoneConfigFlag(L, Zones::ConfigFlag::Timed);
}

int LuaScriptInterface::luaZoneCooldown(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		lua_pushinteger(L, zone->cooldown);
		return 1;
	}

	auto ms = getNumber<uint32_t>(L, 2);

	if (ms > std::numeric_limits<uint16_t>::max())
	{
		pushBoolean(L, false);
		return 1;
	}

	zone->cooldown = static_cast<uint16_t>(ms);
	pushBoolean(L, true);
	return 1;
}

namespace
{
	int LuaZoneMultiplier(lua_State* L, uint8_t Zones::Zone::* member)
	{
		const auto zoneRef = LuaScriptInterface::getSharedPtr<LuaZoneRef>(L, 1);
		Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

		if (not zone)
		{
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1)
		{
			lua_pushinteger(L, zone->*member);
			return 1;
		}

		auto n = LuaScriptInterface::getNumber<uint32_t>(L, 2);

		if (n < 1 or n > 255)
		{
			LuaScriptInterface::pushBoolean(L, false);
			return 1;
		}

		zone->*member = static_cast<uint8_t>(n);
		LuaScriptInterface::pushBoolean(L, true);
		return 1;
	}
}

int LuaScriptInterface::luaZoneSpawnMultiplier(lua_State* L)
{
	return LuaZoneMultiplier(L, &Zones::Zone::spawn_multiplier);
}

int LuaScriptInterface::luaZoneExpMultiplier(lua_State* L)
{
	return LuaZoneMultiplier(L, &Zones::Zone::exp_multiplier);
}

int LuaScriptInterface::luaZoneLootMultiplier(lua_State* L)
{
	return LuaZoneMultiplier(L, &Zones::Zone::loot_multiplier);
}

int LuaScriptInterface::luaZoneSkillMultiplier(lua_State* L)
{
	return LuaZoneMultiplier(L, &Zones::Zone::skill_multiplier);
}

int LuaScriptInterface::luaZoneWeekdays(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	static const std::vector<std::pair<Zones::WeekDay, std::string>> weekdayNames =
	{
		{ Zones::WeekDay::Monday,    "monday"    },
		{ Zones::WeekDay::Tuesday,   "tuesday"   },
		{ Zones::WeekDay::Wednesday, "wednesday" },
		{ Zones::WeekDay::Thursday,  "thursday"  },
		{ Zones::WeekDay::Friday,    "friday"    },
		{ Zones::WeekDay::Saturday,  "saturday"  },
		{ Zones::WeekDay::Sunday,    "sunday"    },
	};

	if (lua_gettop(L) == 1)
	{
		lua_newtable(L);
		int index = 0;

		for (const auto& [day, name] : weekdayNames)
		{
			if (zone->weekdays.test(static_cast<size_t>(day)))
			{
				pushString(L, name);
				lua_rawseti(L, -2, ++index);
			}
		}
		return 1;
	}

	if (not isTable(L, 2))
	{
		lua_pushnil(L);
		return 1;
	}

	auto len = lua_rawlen(L, 2);

	if (len > 0)
	{
		zone->weekdays.reset();

		for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
		{
			lua_rawgeti(L, 2, i);

			if (lua_isstring(L, -1))
			{
				auto parsed = Zones::ZoneManager::ParseWeekDayString(lua_tostring(L, -1));

				if (parsed != Zones::WeekDay::None)
					zone->weekdays.set(static_cast<size_t>(parsed));
			}

			lua_pop(L, 1);
		}
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneRegister(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);

	if (not zoneRef or not zoneRef->Get())
	{
		lua_pushnil(L);
		return 1;
	}

	bool autoActivate = lua_isnone(L, 2) ? true : getBoolean(L, 2);
	pushBoolean(L, zoneRef->Register(autoActivate));
	return 1;
}

int LuaScriptInterface::luaZoneIsActive(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, zone->Active());
	return 1;
}

int LuaScriptInterface::luaZoneIsPaused(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, zone->Paused());
	return 1;
}

int LuaScriptInterface::luaZoneActivate(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	if (zoneRef and not zoneRef->IsRegistered() and not zoneRef->Register(false))
	{
		pushBoolean(L, false);
		return 1;
	}
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	zone->Activate();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneDeactivate(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	zone->Deactivate();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZonePause(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	zone->Pause();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneUnpause(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	zone->Unpause();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaZoneRemove(lua_State* L)
{
	const auto zoneRef = getSharedPtr<LuaZoneRef>(L, 1);
	Zones::Zone* zone = zoneRef ? zoneRef->Get() : nullptr;

	if (not zone)
	{
		lua_pushnil(L);
		return 1;
	}

	pushBoolean(L, Zones::ZoneManager::RemoveZoneByName(zone->name));
	return 1;
}

int LuaScriptInterface::luaZonesCreate(lua_State* L)
{
	auto result = LuaZoneResolveName(L, 1);

	if (not result.name)
	{
		lua_pushnil(L);
		pushBoolean(L, false);
		pushString(L, result.reason);
		return 3;
	}

	auto ref = std::make_shared<LuaZoneRef>();
	ref->Get()->name = *result.name;

	pushSharedPtr(L, ref);
	setMetatable(L, -1, "Zone");
	return 1;
}

int LuaScriptInterface::luaZonesGet(lua_State* L)
{
	auto id = getNumber<int>(L, 1);
	auto& registry = Zones::ZoneManager::Get();

	if (id > 0 and id < static_cast<int>(registry.size()) and registry[id].IsValid())
	{
		pushSharedPtr(L, std::make_shared<LuaZoneRef>(registry[id]));
		setMetatable(L, -1, "Zone");
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaZonesGetByName(lua_State* L)
{
	const auto handle = Zones::ZoneManager::GetZoneByName(getString(L, 1));

	if (handle)
	{
		pushSharedPtr(L, std::make_shared<LuaZoneRef>(*handle));
		setMetatable(L, -1, "Zone");
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaZonesRemove(lua_State* L)
{
	pushBoolean(L, Zones::ZoneManager::RemoveZone(getNumber<int>(L, 1)));
	return 1;
}

int LuaScriptInterface::luaZonesRemoveByName(lua_State* L)
{
	pushBoolean(L, Zones::ZoneManager::RemoveZoneByName(getString(L, 1)));
	return 1;
}

int LuaScriptInterface::luaZonesGetAll(lua_State* L)
{
	lua_newtable(L);
	int index = 0;

	for (Zones::ZoneHandle handle : Zones::ZoneManager::Get())
	{
		if (not handle.IsValid())
			continue;

		pushSharedPtr(L, std::make_shared<LuaZoneRef>(handle));
		setMetatable(L, -1, "Zone");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaZonesGetCount(lua_State* L)
{
	lua_pushinteger(L, static_cast<lua_Integer>(Zones::ZoneManager::Count()));
	return 1;
}

int LuaScriptInterface::luaZonesGetByPosition(lua_State* L)
{
	auto ids = Zones::ZoneManager::GetZonesByPosition(getPosition(L, 1));
	auto& registry = Zones::ZoneManager::Get();

	lua_newtable(L);
	int index = 0;

	for (auto id : ids)
	{
		if (id > 0 and id < static_cast<int>(registry.size()) and registry[id].IsValid())
		{
			pushSharedPtr(L, std::make_shared<LuaZoneRef>(registry[id]));
			setMetatable(L, -1, "Zone");
			lua_rawseti(L, -2, ++index);
		}
	}
	return 1;
}

int LuaScriptInterface::luaZonesHasWorldFlag(lua_State* L)
{
	pushBoolean(L, Zones::ZoneManager::HasWorldFlag(getPosition(L, 1), LuaZoneGetFlagArg(L, 2)));
	return 1;
}

int LuaScriptInterface::luaZonesGetWorldFlags(lua_State* L)
{
	lua_pushinteger(L, Zones::ZoneManager::GetWorldFlags(getPosition(L, 1)));
	return 1;
}

int LuaScriptInterface::luaZonesGetZoneType(lua_State* L)
{
	lua_pushinteger(L, Zones::ZoneManager::GetZoneType(getPosition(L, 1)));
	return 1;
}

// ItemType
int LuaScriptInterface::luaItemTypeCreate(lua_State* L)
{
	// ItemType(id or name)
	uint32_t id;
	if (isNumber(L, 2)) {
		id = getNumber<uint32_t>(L, 2);
	} else if (isString(L, 2)) {
		id = Item::items.getItemIdByName(getString(L, 2));
	} else {
		lua_pushnil(L);
		return 1;
	}

	const ItemType& itemType = Item::items[id];
	pushUserdata<const ItemType>(L, &itemType);
	setMetatable(L, -1, "ItemType");
	return 1;
}

int LuaScriptInterface::luaItemTypeIsCorpse(lua_State* L)
{
	// itemType:isCorpse()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->corpseType != RACE_NONE);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsDoor(lua_State* L)
{
	// itemType:isDoor()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->isDoor());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsContainer(lua_State* L)
{
	// itemType:isContainer()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->isContainer());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsFluidContainer(lua_State* L)
{
	// itemType:isFluidContainer()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->isFluidContainer());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsMovable(lua_State* L)
{
	// itemType:isMovable()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->moveable);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsRune(lua_State* L)
{
	// itemType:isRune()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->isRune());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsStackable(lua_State* L)
{
	// itemType:isStackable()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->stackable);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsReadable(lua_State* L)
{
	// itemType:isReadable()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->canReadText);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsWritable(lua_State* L)
{
	// itemType:isWritable()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->canWriteText);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsBlocking(lua_State* L)
{
	// itemType:isBlocking()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->blockProjectile || itemType->blockSolid);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsGroundTile(lua_State* L)
{
	// itemType:isGroundTile()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->isGroundTile());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsMagicField(lua_State* L)
{
	// itemType:isMagicField()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->isMagicField());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsUseable(lua_State* L)
{
	// itemType:isUseable()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->isUseable());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsPickupable(lua_State* L)
{
	// itemType:isPickupable()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->isPickupable());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsRotatable(lua_State* L)
{
	// itemType:isRotatable()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->rotatable);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetType(lua_State* L)
{
	// itemType:getType()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->type);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetGroup(lua_State* L)
{
	// itemType:getGroup()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->group);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetId(lua_State* L)
{
	// itemType:getId()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->getID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetClientId(lua_State* L)
{
	// itemType:getClientId()
	std::cout << "[Warning - itemType:getClientId()] This function is deprecated. Use itemType:getId() instead." << std::endl;
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->getID());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetName(lua_State* L)
{
	// itemType:getName()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		pushString(L, itemType->name);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetPluralName(lua_State* L)
{
	// itemType:getPluralName()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushString(L, itemType->getPluralName());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetRotateTo(lua_State* L)
{
	// itemType:getRotateTo()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->rotateTo);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetArticle(lua_State* L)
{
	// itemType:getArticle()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		pushString(L, itemType->article);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetDescription(lua_State* L)
{
	// itemType:getDescription()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		pushString(L, itemType->description);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetSlotPosition(lua_State *L)
{
	// itemType:getSlotPosition()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		lua_pushinteger(L, itemType->slotPosition);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetCharges(lua_State* L)
{
	// itemType:getCharges()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		lua_pushinteger(L, itemType->charges);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetFluidSource(lua_State* L)
{
	// itemType:getFluidSource()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		lua_pushinteger(L, itemType->fluidSource);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetCapacity(lua_State* L)
{
	// itemType:getCapacity()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		lua_pushinteger(L, itemType->maxItems);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetWeight(lua_State* L)
{
	// itemType:getWeight([count = 1])
	const uint16_t count = getNumber<uint16_t>(L, 2, 1);

	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (!itemType) {
		lua_pushnil(L);
		return 1;
	}

	const uint64_t weight = static_cast<uint64_t>(itemType->weight) * std::max<int32_t>(1, count);
	lua_pushinteger(L, weight);
	return 1;
}

int LuaScriptInterface::luaItemTypeGetWorth(lua_State* L)
{
	// itemType:getWorth()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (!itemType) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, itemType->worth);
	return 1;
}

int LuaScriptInterface::luaItemTypeGetHitChance(lua_State* L)
{
	// itemType:getHitChance()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->hitChance);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetShootRange(lua_State* L)
{
	// itemType:getShootRange()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->shootRange);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetAttack(lua_State* L)
{
	// itemType:getAttack()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->attack);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetAttackSpeed(lua_State* L)
{
	// itemType:getAttackSpeed()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->attackSpeed);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetClassification(lua_State* L)
{
	// itemType:getClassification()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		pushString(L, itemType->classification);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetTier(lua_State* L)
{
	// itemType:getTier()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		pushString(L, itemType->tier);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetDefense(lua_State* L)
{
	// itemType:getDefense()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		lua_pushinteger(L, itemType->defense);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetExtraDefense(lua_State* L)
{
	// itemType:getExtraDefense()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		lua_pushinteger(L, itemType->extraDefense);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetArmor(lua_State* L)
{
	// itemType:getArmor()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		lua_pushinteger(L, itemType->armor);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetWeaponType(lua_State* L)
{
	// itemType:getWeaponType()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		lua_pushinteger(L, itemType->weaponType);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetAmmoType(lua_State* L)
{
	// itemType:getAmmoType()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->ammoType);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetShootType(lua_State* L)
{
	// itemType:getShootType()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->shootType);
	}
	else {
		lua_pushnil(L);
	}
	return 1;
}



int LuaScriptInterface::luaItemTypeGetCorpseType(lua_State* L)
{
	// itemType:getCorpseType()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->corpseType);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetAbilities(lua_State* L)
{
	// itemType:getAbilities()
	if (const auto itemType = getUserdata<ItemType>(L, 1)) {
		Abilities& abilities = itemType->getAbilities();
		lua_createtable(L, 10, 12);
		setField(L, "healthGain", abilities.healthGain);
		setField(L, "healthTicks", abilities.healthTicks);
		setField(L, "manaGain", abilities.manaGain);
		setField(L, "manaTicks", abilities.manaTicks);
		setField(L, "conditionImmunities", abilities.conditionImmunities);
		setField(L, "conditionSuppressions", abilities.conditionSuppressions);
		setField(L, "speed", abilities.speed);
		setField(L, "elementDamage", abilities.elementDamage);
		setField(L, "elementType", abilities.elementType);

		lua_pushboolean(L, abilities.manaShield);
		lua_setfield(L, -2, "manaShield");
		lua_pushboolean(L, abilities.invisible);
		lua_setfield(L, -2, "invisible");
		lua_pushboolean(L, abilities.regeneration);
		lua_setfield(L, -2, "regeneration");

		// Stats
		lua_createtable(L, 0, STAT_LAST + 1);
		for (int32_t i = STAT_FIRST; i <= STAT_LAST; i++) {
			lua_pushinteger(L, abilities.stats[i]);
			lua_rawseti(L, -2, i + 1);
		}
		lua_setfield(L, -2, "stats");

		// Stats percent
		lua_createtable(L, 0, STAT_LAST + 1);
		for (int32_t i = STAT_FIRST; i <= STAT_LAST; i++) {
			lua_pushinteger(L, abilities.statsPercent[i]);
			lua_rawseti(L, -2, i + 1);
		}
		lua_setfield(L, -2, "statsPercent");

		// Skills
		lua_createtable(L, 0, SKILL_LAST + 1);
		for (int32_t i = SKILL_FIRST; i <= SKILL_LAST; i++) {
			lua_pushinteger(L, abilities.skills[i]);
			lua_rawseti(L, -2, i + 1);
		}
		lua_setfield(L, -2, "skills");

		// Special skills
		lua_createtable(L, 0, SPECIALSKILL_LAST + 1);
		for (int32_t i = SPECIALSKILL_FIRST; i <= SPECIALSKILL_LAST; i++) {
			lua_pushinteger(L, abilities.specialSkills[i]);
			lua_rawseti(L, -2, i + 1);
		}
		lua_setfield(L, -2, "specialSkills");
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeHasShowAttributes(lua_State* L)
{
	// itemType:hasShowAttributes()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->showAttributes);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeHasShowCount(lua_State* L)
{
	// itemType:hasShowCount()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->showCount);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeHasShowCharges(lua_State* L)
{
	// itemType:hasShowCharges()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->showCharges);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeHasShowDuration(lua_State* L)
{
	// itemType:hasShowDuration()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->showDuration);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeHasAllowDistRead(lua_State* L)
{
	// itemType:hasAllowDistRead()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->allowDistRead);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetWieldInfo(lua_State* L)
{
	// itemType:getWieldInfo()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->wieldInfo);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetDuration(lua_State* L)
{
	// itemType:getDuration()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->decayTime);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetLevelDoor(lua_State* L)
{
	// itemType:getLevelDoor()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->levelDoor);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetVocationString(lua_State* L)
{
	// itemType:getVocationString()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (itemType) {
		pushString(L, itemType->vocationString);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetMinReqLevel(lua_State* L)
{
	// itemType:getMinReqLevel()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->minReqLevel);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetMinReqMagicLevel(lua_State* L)
{
	// itemType:getMinReqMagicLevel()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->minReqMagicLevel);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetElementType(lua_State* L)
{
	// itemType:getElementType()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (!itemType) {
		lua_pushnil(L);
		return 1;
	}

	if (auto& abilities = itemType->abilities) {
		lua_pushinteger(L, abilities->elementType);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetElementDamage(lua_State* L)
{
	// itemType:getElementDamage()
	const auto itemType = getUserdata<const ItemType>(L, 1);
	if (!itemType) {
		lua_pushnil(L);
		return 1;
	}

	if (auto& abilities = itemType->abilities) {
		lua_pushinteger(L, abilities->elementDamage);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetTransformEquipId(lua_State* L)
{
	// itemType:getTransformEquipId()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->transformEquipTo);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetTransformDeEquipId(lua_State* L)
{
	// itemType:getTransformDeEquipId()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->transformDeEquipTo);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetDestroyId(lua_State* L)
{
	// itemType:getDestroyId()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->destroyTo);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetDecayId(lua_State* L)
{
	// itemType:getDecayId()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->decayTo);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeGetRequiredLevel(lua_State* L)
{
	// itemType:getRequiredLevel()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		lua_pushinteger(L, itemType->minReqLevel);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeHasSubType(lua_State* L)
{
	// itemType:hasSubType()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->hasSubType());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemTypeIsStoreItem(lua_State* L)
{
	// itemType:isStoreItem()
	if (const auto itemType = getUserdata<const ItemType>(L, 1)) {
		pushBoolean(L, itemType->storeItem);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Combat
int LuaScriptInterface::luaCombatCreate(lua_State* L)
{
	// Combat() or Combat(table)
	pushCombatHandle(L, g_luaEnvironment.createCombatObject(getScriptEnv()->getScriptInterface()));
	setMetatable(L, -1, "Combat");

	if (not isTable(L, 2))
	{
		return 1;
	}

	auto& combat = getCombatHandle<BlackTek::Combat>(L, -1);
	if (not combat)
	{
		return 1;
	}

	lua_getfield(L, 2, "damageType");
	if (lua_isnumber(L, -1))
	{
		const auto type = static_cast<uint16_t>(lua_tointeger(L, -1));
		combat->SetDamageType(type);
		using DT = BlackTek::Combat::DamageType;
		const bool is_utility = (type == DT::Unknown || type == DT::Healing);
		combat->SetConfig(BlackTek::Combat::Config::Aggressive, !is_utility);
		combat->SetConfig(BlackTek::Combat::Config::IsUtility, is_utility);

		if (type == DT::Healing)
		{
			combat->SetConfig(BlackTek::Combat::Config::HealthTarget);
		}
	}
	lua_pop(L, 1);

	lua_getfield(L, 2, "impactEffect");
	if (lua_isnumber(L, -1))
	{
		combat->SetImpactEffect(static_cast<uint8_t>(lua_tointeger(L, -1)));
	}
	lua_pop(L, 1);

	lua_getfield(L, 2, "distanceEffect");
	if (lua_isnumber(L, -1))
	{
		combat->SetDistanceEffect(static_cast<uint8_t>(lua_tointeger(L, -1)));
	}
	lua_pop(L, 1);

	// createdItem and itemId are aliases; createdItem takes priority
	lua_getfield(L, 2, "createdItem");
	const bool hasCreatedItem = lua_isnumber(L, -1);
	if (hasCreatedItem)
	{
		combat->SetItemId(static_cast<uint16_t>(lua_tointeger(L, -1)));
	}
	lua_pop(L, 1);
	if (not hasCreatedItem)
	{
		lua_getfield(L, 2, "itemId");
		if (lua_isnumber(L, -1))
		{
			combat->SetItemId(static_cast<uint16_t>(lua_tointeger(L, -1)));
		}
		lua_pop(L, 1);
	}

	lua_getfield(L, 2, "origin");
	if (lua_isnumber(L, -1))
	{
		combat->setOrigin(static_cast<BlackTek::Combat::Origin>(lua_tointeger(L, -1)));
	}
	lua_pop(L, 1);

	lua_getfield(L, 2, "damage");
	if (lua_isnumber(L, -1))
	{
		combat->SetDamage(static_cast<uint32_t>(std::abs(static_cast<int32_t>(lua_tointeger(L, -1)))));
	}
	lua_pop(L, 1);

	using Config = BlackTek::Combat::Config;
	const auto applyFlag = [&](const char* key, Config flag)
	{
		lua_getfield(L, 2, key);
		if (lua_isboolean(L, -1))
		{
			combat->SetConfig(flag, lua_toboolean(L, -1) != 0);
		}
		lua_pop(L, 1);
	};
	applyFlag("trueDamage",      Config::TrueDamage);
	applyFlag("blockedByArmor",  Config::BlockedByArmor);
	applyFlag("blockedByShield", Config::BlockedByDefense);
	applyFlag("topTargetOnly",   Config::TopTargetOnly);
	applyFlag("selfOnly",        Config::SelfOnly);
	applyFlag("friendlyParty",   Config::FriendlyParty);
	applyFlag("enemyParty",      Config::EnemyParty);
	applyFlag("fraggedOnly",     Config::FraggedOnly);
	applyFlag("multiLevel",      Config::MultiLevel);
	applyFlag("ignoreGround",    Config::IgnoreGround);
	applyFlag("aggressive",      Config::Aggressive);
	applyFlag("isUtility",       Config::IsUtility);
	applyFlag("ignoreBarriers",  Config::IgnoreBarriers);
	applyFlag("useCharges",      Config::UseCharges);

	const auto applyStatTarget = [&](const char* key, Config flag)
	{
		lua_getfield(L, 2, key);
		if (lua_isboolean(L, -1) and lua_toboolean(L, -1) != 0)
		{
			combat->SetConfig(Config::HealthTarget, false);
			combat->SetConfig(flag, true);
		}
		lua_pop(L, 1);
	};
	applyStatTarget("manaTarget",    Config::ManaTarget);
	applyStatTarget("staminaTarget", Config::StaminaTarget);
	applyStatTarget("soulTarget",    Config::SoulTarget);

	lua_getfield(L, 2, "area");
	if (lua_isnumber(L, -1))
	{
		const BlackTek::AreaCombat* area = g_luaEnvironment.getAreaObject(static_cast<uint32_t>(lua_tointeger(L, -1)));
		if (area)
		{
			combat->setArea(std::make_unique<BlackTek::AreaCombat>(*area));
		}
	}
	lua_pop(L, 1);

	// formula = { mina, minb, maxa, maxb } — positional array, or named fields, or both
	// Named fields (mina/minb/maxa/maxb) override positional values when present.
	// Applies the same output factors to all four combat situations.
	lua_getfield(L, 2, "formula");
	if (lua_istable(L, -1))
	{
		float mina = 0.f, minb = 0.f, maxa = 0.f, maxb = 0.f;

		lua_rawgeti(L, -1, 1); if (lua_isnumber(L, -1)) { mina = static_cast<float>(lua_tonumber(L, -1)); } lua_pop(L, 1);
		lua_rawgeti(L, -1, 2); if (lua_isnumber(L, -1)) { minb = static_cast<float>(lua_tonumber(L, -1)); } lua_pop(L, 1);
		lua_rawgeti(L, -1, 3); if (lua_isnumber(L, -1)) { maxa = static_cast<float>(lua_tonumber(L, -1)); } lua_pop(L, 1);
		lua_rawgeti(L, -1, 4); if (lua_isnumber(L, -1)) { maxb = static_cast<float>(lua_tonumber(L, -1)); } lua_pop(L, 1);

		lua_getfield(L, -1, "mina"); if (lua_isnumber(L, -1)) { mina = static_cast<float>(lua_tonumber(L, -1)); } lua_pop(L, 1);
		lua_getfield(L, -1, "minb"); if (lua_isnumber(L, -1)) { minb = static_cast<float>(lua_tonumber(L, -1)); } lua_pop(L, 1);
		lua_getfield(L, -1, "maxa"); if (lua_isnumber(L, -1)) { maxa = static_cast<float>(lua_tonumber(L, -1)); } lua_pop(L, 1);
		lua_getfield(L, -1, "maxb"); if (lua_isnumber(L, -1)) { maxb = static_cast<float>(lua_tonumber(L, -1)); } lua_pop(L, 1);

		BlackTek::Combat::OutputFactors factors = BlackTek::Combat::ClassicOutput;
		factors.min_scale = mina;
		factors.min_base  = minb;
		factors.max_scale = maxa;
		factors.max_base  = maxb;

		for (uint8_t i = 0; i < 4; ++i)
		{
			BlackTek::SituationFormulas sf = BlackTek::g_default_situation_formulas[i];
			sf.output = factors;
			combat->SetSituationFormulas(i, std::move(sf));
		}
	}
	lua_pop(L, 1);

	// situationFormulas = { [0]={...}, [1]={...}, [2]={...}, [3]={...} }
	// Uses 0-based keys consistent with Combat.Situation.PvP/PvM/MvP/MvM constants.
	// Each sub-table accepts "output", "defense", "armor", and "resolution" preset name strings.
	// Applied after "formula", so per-situation overrides always win.
	lua_getfield(L, 2, "situationFormulas");
	if (lua_istable(L, -1))
	{
		for (uint8_t sit = 0; sit < 4; ++sit)
		{
			lua_rawgeti(L, -1, sit);
			if (lua_istable(L, -1))
			{
				BlackTek::SituationFormulas sf = BlackTek::g_default_situation_formulas[sit];

				lua_getfield(L, -1, "output");
				if (isString(L, -1)) { BlackTek::ApplyOutputPreset(sf.output, getString(L, -1)); }
				lua_pop(L, 1);

				lua_getfield(L, -1, "defense");
				if (isString(L, -1)) { BlackTek::ApplyDefensePreset(sf.defense, getString(L, -1)); }
				lua_pop(L, 1);

				lua_getfield(L, -1, "armor");
				if (isString(L, -1)) { BlackTek::ApplyArmorPreset(sf.armor, getString(L, -1)); }
				lua_pop(L, 1);

				lua_getfield(L, -1, "resolution");
				if (isString(L, -1)) { BlackTek::ApplyResolutionPreset(sf.resolution, getString(L, -1)); }
				lua_pop(L, 1);

				combat->SetSituationFormulas(sit, std::move(sf));
			}
			lua_pop(L, 1);
		}
	}
	lua_pop(L, 1);

	// conditions = { cond1, cond2, ... } — array of Condition userdata; all are cloned onto the combat
	lua_getfield(L, 2, "conditions");
	if (lua_istable(L, -1))
	{
		lua_pushnil(L);
		while (lua_next(L, -2) != 0)
		{
			Condition* cond = getUserdata<Condition>(L, -1);
			if (cond)
			{
				combat->AddCondition(cond->clone());
			}
			lua_pop(L, 1);
		}
	}
	lua_pop(L, 1);

	// condition = cond — single Condition userdata, convenience alias for a one-condition combat
	lua_getfield(L, 2, "condition");
	if (not lua_isnil(L, -1))
	{
		Condition* cond = getUserdata<Condition>(L, -1);
		if (cond)
		{
			combat->AddCondition(cond->clone());
		}
	}
	lua_pop(L, 1);

	return 1;
}

int LuaScriptInterface::luaCombatDelete(lua_State* L)
{
	if (auto* handle = getCombatHandlePtr<BlackTek::Combat>(L, 1))
	{
		std::destroy_at(handle);
	}
	return 0;
}

int LuaScriptInterface::luaCombatSetConfigFlag(lua_State* L)
{
	// combat:setXxx(value) — Config flag is upvalue 1
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	const auto flag = static_cast<BlackTek::Combat::Config>(
		static_cast<int>(lua_tointeger(L, lua_upvalueindex(1))));
	const bool value = getBoolean(L, 2, true);
	combat->SetConfig(flag, value);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatGetConfigFlag(lua_State* L)
{
	// combat:isXxx() — Config flag is upvalue 1
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	const auto flag = static_cast<BlackTek::Combat::Config>(
		static_cast<int>(lua_tointeger(L, lua_upvalueindex(1))));
	pushBoolean(L, combat->GetConfig(flag));
	return 1;
}

int LuaScriptInterface::luaCombatSetDamageType(lua_State* L)
{
	// combat:setDamageType(damageType)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	const auto type = getNumber<uint16_t>(L, 2);
	combat->SetDamageType(type);
	using DT = BlackTek::Combat::DamageType;
	const bool is_utility = (type == DT::Unknown or type == DT::Healing);
	combat->SetConfig(BlackTek::Combat::Config::Aggressive, not is_utility);
	combat->SetConfig(BlackTek::Combat::Config::IsUtility, is_utility);
	if (type == DT::Healing)
	{
		combat->SetConfig(BlackTek::Combat::Config::HealthTarget);
	}
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatGetDamageType(lua_State* L)
{
	// combat:getDamageType()
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, combat->GetDamageType());
	return 1;
}

int LuaScriptInterface::luaCombatSetImpactEffect(lua_State* L)
{
	// combat:setImpactEffect(effect)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	combat->SetImpactEffect(getNumber<uint8_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatGetImpactEffect(lua_State* L)
{
	// combat:getImpactEffect()
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, combat->GetImpactEffect());
	return 1;
}

int LuaScriptInterface::luaCombatSetDistanceEffect(lua_State* L)
{
	// combat:setDistanceEffect(effect)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	combat->SetDistanceEffect(getNumber<uint8_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatGetDistanceEffect(lua_State* L)
{
	// combat:getDistanceEffect()
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, combat->GetDistanceEffect());
	return 1;
}

int LuaScriptInterface::luaCombatSetCreatedItem(lua_State* L)
{
	// combat:setCreatedItem(itemId)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	combat->SetItemId(getNumber<uint16_t>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatGetCreatedItem(lua_State* L)
{
	// combat:getCreatedItem()
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, combat->GetItemId());
	return 1;
}

int LuaScriptInterface::luaCombatSetFormula(lua_State* L)
{
	// combat:setMinMaxFormula(mina, minb, maxa, maxb)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	float mina = static_cast<float>(getNumber<double>(L, 2));
	float minb = static_cast<float>(getNumber<double>(L, 3));
	float maxa = static_cast<float>(getNumber<double>(L, 4));
	float maxb = static_cast<float>(getNumber<double>(L, 5));

	BlackTek::Combat::OutputFactors factors = BlackTek::Combat::ClassicOutput;
	factors.min_scale = mina;
	factors.min_base  = minb;
	factors.max_scale = maxa;
	factors.max_base  = maxb;

	for (uint8_t i = 0; i < 4; ++i)
	{
		BlackTek::SituationFormulas sf = BlackTek::g_default_situation_formulas[i];
		sf.output = factors;
		combat->SetSituationFormulas(i, std::move(sf));
	}
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatSetArea(lua_State* L)
{
	// combat:setArea(area)
	if (getScriptEnv()->getScriptId() != EVENT_ID_LOADING)
	{
		reportErrorFunc(L, "This function can only be used while loading the script.");
		lua_pushnil(L);
		return 1;
	}

	const BlackTek::AreaCombat* area = g_luaEnvironment.getAreaObject(getNumber<uint32_t>(L, 2));
	if (not area)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_AREA_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	combat->setArea(std::make_unique<BlackTek::AreaCombat>(*area));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatAddCondition(lua_State* L)
{
	// combat:addCondition(condition)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	Condition* condition = getUserdata<Condition>(L, 2);
	if (condition)
	{
		combat->AddCondition(condition->clone());
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCombatClearConditions(lua_State* L)
{
	// combat:clearConditions()
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	combat->ClearConditions();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatSetOrigin(lua_State* L)
{
	// combat:setOrigin(origin)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	combat->setOrigin(getNumber<BlackTek::Combat::Origin>(L, 2));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatExecute(lua_State* L)
{
	// combat:execute(creature, variant)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	if (isUserdata(L, 2))
	{
		LuaDataType type = getUserdataType(L, 2);
		if (type != LuaData_Player and type != LuaData_Monster and type != LuaData_Npc)
		{
			pushBoolean(L, false);
			return 1;
		}
	}

	auto creature = getCreature(L, 2);
	if (isUserdata(L, 2) and not creature)
	{
		pushBoolean(L, false);
		return 1;
	}

	const LuaVariant& variant = getVariant(L, 3);

	switch (variant.type())
	{
		case VARIANT_NUMBER:
		{
			const auto target = g_game.getCreatureByID(variant.getNumber());
			if (not target)
			{
				pushBoolean(L, false);
				return 1;
			}

			if (combat->hasArea())
				combat->execute(creature, target->getPosition());
			else
				combat->strike_target(creature, target);
			break;
		}

		case VARIANT_POSITION:
		{
			if (combat->hasArea())
			{
				combat->execute(creature, variant.getPosition());
			}
			else
			{
				const TilePtr tile = g_game.map.getTile(variant.getPosition());
				const CreaturePtr target = tile ? tile->getTopVisibleCreature(creature) : nullptr;

				if (target)
					combat->strike_target(creature, target);
				else
				{
					combat->postCombatEffects(creature, variant.getPosition());
					g_game.addMagicEffect(variant.getPosition(), CONST_ME_POFF);
				}
			}
			break;
		}

		case VARIANT_TARGETPOSITION:
		{
			if (combat->hasArea())
				combat->execute(creature, variant.getTargetPosition());
			else
			{
				combat->postCombatEffects(creature, variant.getTargetPosition());
				g_game.addMagicEffect(variant.getTargetPosition(), CONST_ME_POFF);
			}
			break;
		}

		case VARIANT_STRING:
		{
			const auto target = g_game.getPlayerByName(variant.getString());
			if (not target)
			{
				pushBoolean(L, false);
				return 1;
			}
			combat->strike_target(creature, target);
			break;
		}

		case VARIANT_NONE:
		{
			reportErrorFunc(L, getErrorDesc(LUA_ERROR_VARIANT_NOT_FOUND));
			pushBoolean(L, false);
			return 1;
		}

		default:
			break;
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatSetSituationFormulas(lua_State* L)
{
	// combat:setSituationFormulas(sit_idx, { output="Preset", defense="Preset", armor="Preset", resolution="Preset" })
	// sit_idx: 0=PvP, 1=PvM, 2=MvP, 3=MvM
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	const uint8_t sit_idx = getNumber<uint8_t>(L, 2);
	if (sit_idx > 3)
	{
		reportErrorFunc(L, "Situation index out of range — use 0 (PvP), 1 (PvM), 2 (MvP) or 3 (MvM).");
		lua_pushnil(L);
		return 1;
	}

	if (not isTable(L, 3))
	{
		reportErrorFunc(L, "Table expected as third argument.");
		lua_pushnil(L);
		return 1;
	}

	BlackTek::SituationFormulas sf = BlackTek::g_default_situation_formulas[sit_idx];

	lua_getfield(L, 3, "output");
	if (isString(L, -1))
		BlackTek::ApplyOutputPreset(sf.output, getString(L, -1));
	lua_pop(L, 1);

	lua_getfield(L, 3, "defense");
	if (isString(L, -1))
		BlackTek::ApplyDefensePreset(sf.defense, getString(L, -1));
	lua_pop(L, 1);

	lua_getfield(L, 3, "armor");
	if (isString(L, -1))
		BlackTek::ApplyArmorPreset(sf.armor, getString(L, -1));
	lua_pop(L, 1);

	lua_getfield(L, 3, "resolution");
	if (isString(L, -1))
		BlackTek::ApplyResolutionPreset(sf.resolution, getString(L, -1));
	lua_pop(L, 1);

	combat->SetSituationFormulas(sit_idx, std::move(sf));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatSetDamage(lua_State* L)
{
	// combat:setDamage(amount)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	combat->SetDamage(static_cast<uint32_t>(std::abs(getNumber<int32_t>(L, 2))));
	pushBoolean(L, true);
	return 1;
}

// ── FormulaNode ──────────────────────────────────────────────────────────────
// A Lua userdata wrapping a CompiledFormula (std::function<double(FormulaContext)>).
// All arithmetic on FormulaNode values builds new C++ lambdas — no Lua VM is entered
// when the formula executes during combat.

static void pushFormulaNode(lua_State* L, BlackTek::CompiledFormula fn)
{
	void* ud = lua_newuserdatauv(L, sizeof(BlackTek::CompiledFormula), 0);
	new (ud) BlackTek::CompiledFormula(std::move(fn));
	luaL_setmetatable(L, "FormulaNode");
}

static BlackTek::CompiledFormula* getFormulaNode(lua_State* L, int32_t arg)
{
	return static_cast<BlackTek::CompiledFormula*>(luaL_checkudata(L, arg, "FormulaNode"));
}

// Helper: read one argument as either a FormulaNode or a literal number
static BlackTek::CompiledFormula nodeOrNumber(lua_State* L, int32_t arg)
{
	if (lua_isnumber(L, arg))
	{
		const double k = lua_tonumber(L, arg);
		return [k](const BlackTek::FormulaContext&) -> double { return k; };
	}
	if (lua_isuserdata(L, arg))
	{
		BlackTek::CompiledFormula fn = *getFormulaNode(L, arg);
		return fn;
	}
	return [](const BlackTek::FormulaContext&) -> double { return 0.0; };
}

int LuaScriptInterface::luaFormulaNodeBind(lua_State* L)
{
	// FormulaNode.bind(BindSource, BindKey) — creates a node that reads a creature stat
	const auto source = getNumber<BlackTek::Combat::BindSource>(L, 1);
	const auto key    = getNumber<BlackTek::Combat::BindKey>(L, 2);

	pushFormulaNode(L, [source, key](const BlackTek::FormulaContext& ctx) -> double
	{
		const CreaturePtr& creature = (source == BlackTek::Combat::BindSource::Caster) ? ctx.caster : ctx.target;
		if (!creature)
			return 0.0;
		return static_cast<double>(BlackTek::resolve_bind_key(key, creature));
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeBindSkill(lua_State* L)
{
	// FormulaNode.bindSkill(BindSource, skillId) — creates a node reading a specific skill level
	const auto source  = getNumber<BlackTek::Combat::BindSource>(L, 1);
	const auto skillId = getNumber<uint8_t>(L, 2);

	if (skillId > SKILL_LAST)
	{
		pushFormulaNode(L, [](const BlackTek::FormulaContext&) -> double { return 0.0; });
		return 1;
	}

	pushFormulaNode(L, [source, skillId](const BlackTek::FormulaContext& ctx) -> double
	{
		const CreaturePtr& creature = (source == BlackTek::Combat::BindSource::Caster) ? ctx.caster : ctx.target;
		if (not creature or not creature->is_player())
			return 0.0;
		return static_cast<double>(creature->getPlayer()->getSkillLevel(skillId));
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeOutput(lua_State* L)
{
	// FormulaNode.output() — reads pipeline_a (output damage, used in resolution formulas)
	pushFormulaNode(L, [](const BlackTek::FormulaContext& ctx) -> double
	{
		return static_cast<double>(ctx.pipeline_a);
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeResistance(lua_State* L)
{
	// FormulaNode.resistance() — reads pipeline_b (resistance value, used in resolution formulas)
	pushFormulaNode(L, [](const BlackTek::FormulaContext& ctx) -> double
	{
		return static_cast<double>(ctx.pipeline_b);
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeConst(lua_State* L)
{
	// FormulaNode.const(n) — a node that always returns the given value
	const double k = lua_tonumber(L, 1);
	pushFormulaNode(L, [k](const BlackTek::FormulaContext&) -> double { return k; });
	return 1;
}

int LuaScriptInterface::luaFormulaNodeRandom(lua_State* L)
{
	// FormulaNode.random(min_node_or_number, max_node_or_number) — integer uniform roll
	auto lo = nodeOrNumber(L, 1);
	auto hi = nodeOrNumber(L, 2);
	pushFormulaNode(L, [lo = std::move(lo), hi = std::move(hi)](const BlackTek::FormulaContext& ctx) -> double
	{
		const int32_t a = static_cast<int32_t>(lo(ctx));
		const int32_t b = static_cast<int32_t>(hi(ctx));
		return static_cast<double>(uniform_random(std::min(a, b), std::max(a, b)));
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeMin(lua_State* L)
{
	auto a = nodeOrNumber(L, 1);
	auto b = nodeOrNumber(L, 2);
	pushFormulaNode(L, [a = std::move(a), b = std::move(b)](const BlackTek::FormulaContext& ctx) -> double
	{
		return std::min(a(ctx), b(ctx));
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeMax(lua_State* L)
{
	auto a = nodeOrNumber(L, 1);
	auto b = nodeOrNumber(L, 2);
	pushFormulaNode(L, [a = std::move(a), b = std::move(b)](const BlackTek::FormulaContext& ctx) -> double
	{
		return std::max(a(ctx), b(ctx));
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeFloor(lua_State* L)
{
	auto a = nodeOrNumber(L, 1);
	pushFormulaNode(L, [a = std::move(a)](const BlackTek::FormulaContext& ctx) -> double
	{
		return std::floor(a(ctx));
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeCeil(lua_State* L)
{
	auto a = nodeOrNumber(L, 1);
	pushFormulaNode(L, [a = std::move(a)](const BlackTek::FormulaContext& ctx) -> double
	{
		return std::ceil(a(ctx));
	});
	return 1;
}

// ── Arithmetic metamethods ────────────────────────────────────────────────────

int LuaScriptInterface::luaFormulaNodeAdd(lua_State* L)
{
	auto lhs = nodeOrNumber(L, 1);
	auto rhs = nodeOrNumber(L, 2);
	pushFormulaNode(L, [lhs = std::move(lhs), rhs = std::move(rhs)](const BlackTek::FormulaContext& ctx) -> double
	{
		return lhs(ctx) + rhs(ctx);
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeSub(lua_State* L)
{
	auto lhs = nodeOrNumber(L, 1);
	auto rhs = nodeOrNumber(L, 2);
	pushFormulaNode(L, [lhs = std::move(lhs), rhs = std::move(rhs)](const BlackTek::FormulaContext& ctx) -> double
	{
		return lhs(ctx) - rhs(ctx);
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeMul(lua_State* L)
{
	auto lhs = nodeOrNumber(L, 1);
	auto rhs = nodeOrNumber(L, 2);
	pushFormulaNode(L, [lhs = std::move(lhs), rhs = std::move(rhs)](const BlackTek::FormulaContext& ctx) -> double
	{
		return lhs(ctx) * rhs(ctx);
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeDiv(lua_State* L)
{
	auto lhs = nodeOrNumber(L, 1);
	auto rhs = nodeOrNumber(L, 2);
	pushFormulaNode(L, [lhs = std::move(lhs), rhs = std::move(rhs)](const BlackTek::FormulaContext& ctx) -> double
	{
		const double d = rhs(ctx);
		return d != 0.0 ? lhs(ctx) / d : 0.0;
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeUnm(lua_State* L)
{
	auto a = nodeOrNumber(L, 1);
	pushFormulaNode(L, [a = std::move(a)](const BlackTek::FormulaContext& ctx) -> double
	{
		return -a(ctx);
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodePow(lua_State* L)
{
	auto lhs = nodeOrNumber(L, 1);
	auto rhs = nodeOrNumber(L, 2);
	pushFormulaNode(L, [lhs = std::move(lhs), rhs = std::move(rhs)](const BlackTek::FormulaContext& ctx) -> double
	{
		return std::pow(lhs(ctx), rhs(ctx));
	});
	return 1;
}

int LuaScriptInterface::luaFormulaNodeGC(lua_State* L)
{
	auto* fn = static_cast<BlackTek::CompiledFormula*>(lua_touserdata(L, 1));
	if (fn)
		std::destroy_at(fn);
	return 0;
}

namespace
{
	using namespace BlackTek::Metrics;

	std::optional<uint8_t> MetricsParseSituation(const std::string& s)
	{
		if (s == "pvp") return 1;
		if (s == "pvm") return 2;
		if (s == "mvp") return 4;
		if (s == "mvm") return 8;
		return std::nullopt;
	}

	std::optional<uint8_t> MetricsParseOrigin(const std::string& s)
	{
		static const std::unordered_map<std::string, uint8_t> table{
			{"none",0},{"condition",1},{"spell",2},{"melee",3},{"ranged",4},{"fist",5},{"sword",6},
			{"axe",7},{"club",8},{"wand",9},{"rod",10},{"bow",11},{"crossbow",12},{"throwable",13},
			{"augment",14},{"absorb",15},{"restore",16},{"replenish",17},{"revive",18},{"reflect",19},
			{"deflect",20},{"ricochet",21},{"piercing",22},{"lifesteal",23},{"manasteal",24},
			{"staminasteal",25},{"soulsteal",26}
		};
		const auto it = table.find(s);
		return it == table.end() ? std::nullopt : std::optional<uint8_t>(it->second);
	}

	std::optional<uint16_t> MetricsParseDamageType(const std::string& s)
	{
		static const std::unordered_map<std::string, uint16_t> table{
			{"physical",1u<<0},{"energy",1u<<1},{"earth",1u<<2},{"fire",1u<<3},{"undefined",1u<<4},
			{"lifedrain",1u<<5},{"manadrain",1u<<6},{"healing",1u<<7},{"water",1u<<8},{"ice",1u<<9},
			{"holy",1u<<10},{"death",1u<<11}
		};
		const auto it = table.find(s);
		return it == table.end() ? std::nullopt : std::optional<uint16_t>(it->second);
	}

	std::optional<uint32_t> MetricsParseConditionType(const std::string& s)
	{
		if (s == "fire")
			return static_cast<uint32_t>(CONDITION_FIRE);
		if (s == "energy")
			return static_cast<uint32_t>(CONDITION_ENERGY);
		if (s == "poison")
			return static_cast<uint32_t>(CONDITION_POISON);
		if (s == "drown")
			return static_cast<uint32_t>(CONDITION_DROWN);
		if (s == "freezing")
			return static_cast<uint32_t>(CONDITION_FREEZING);
		if (s == "dazzled")
			return static_cast<uint32_t>(CONDITION_DAZZLED);
		if (s == "cursed")
			return static_cast<uint32_t>(CONDITION_CURSED);
		if (s == "bleeding")
			return static_cast<uint32_t>(CONDITION_BLEEDING);
		return std::nullopt;
	}

	std::vector<std::string> MetricsGetStringArray(lua_State* L, int32_t arg, const char* key)
	{
		std::vector<std::string> fieldStrings;
		lua_getfield(L, arg, key);
		if (lua_istable(L, -1))
		{
			const auto len = lua_rawlen(L, -1);
			for (lua_Integer tableIndex = 1; tableIndex <= static_cast<lua_Integer>(len); ++tableIndex)
			{
				lua_rawgeti(L, -1, tableIndex);
				if (lua_isstring(L, -1))
					fieldStrings.emplace_back(lua_tostring(L, -1));
				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1);
		return fieldStrings;
	}
}

int LuaScriptInterface::luaCombatMetricsQuery(lua_State* L)
{
	using namespace BlackTek::Metrics;

	if (not isTable(L, 1))
	{
		lua_newtable(L);
		return 1;
	}

	StrikeQueryOptions options{};
	options.source = (getFieldString(L, 1, "source") == "window") ? QuerySource::Window : QuerySource::Session;

	options.filter.situation = MetricsParseSituation(getFieldString(L, 1, "situation"));
	options.filter.origin = MetricsParseOrigin(getFieldString(L, 1, "origin"));
	options.filter.damage_type = MetricsParseDamageType(getFieldString(L, 1, "damage_type"));

	lua_getfield(L, 1, "attacker_vocation");
	if (isNumber(L, -1)) options.filter.attacker_vocation = getNumber<uint8_t>(L, -1);
	lua_pop(L, 1);

	lua_getfield(L, 1, "defender_vocation");
	if (isNumber(L, -1)) options.filter.defender_vocation = getNumber<uint8_t>(L, -1);
	lua_pop(L, 1);

	lua_getfield(L, 1, "combat_id");
	if (isNumber(L, -1)) options.filter.combat_id = getNumber<int64_t>(L, -1);
	lua_pop(L, 1);

	for (const auto& dim : MetricsGetStringArray(L, 1, "group_by"))
	{
		if (dim == "situation") options.group_by.push_back(StrikeGroupDim::Situation);
		else if (dim == "attacker_vocation") options.group_by.push_back(StrikeGroupDim::AttackerVocation);
		else if (dim == "defender_vocation") options.group_by.push_back(StrikeGroupDim::DefenderVocation);
		else if (dim == "origin") options.group_by.push_back(StrikeGroupDim::Origin);
		else if (dim == "damage_type") options.group_by.push_back(StrikeGroupDim::DamageType);
		else if (dim == "combat_id") options.group_by.push_back(StrikeGroupDim::CombatId);
	}

	const auto requestedMetrics = MetricsGetStringArray(L, 1, "metrics");

	const auto sortBy = getFieldString(L, 1, "sort_by");
	if (not sortBy.empty()) options.sort_by = sortBy;
	options.limit = getField<uint32_t>(L, 1, "limit", 50u);

	const auto rows = Query(options);

	const auto wants = [&](const char* name)
	{
		return requestedMetrics.empty() or std::ranges::find(requestedMetrics, name) != requestedMetrics.end();
	};
	const auto groupedBy = [&](StrikeGroupDim dim)
	{
		return std::ranges::find(options.group_by, dim) != options.group_by.end();
	};

	lua_createtable(L, static_cast<int>(rows.size()), 0);
	int index = 0;
	for (const auto& row : rows)
	{
		lua_newtable(L);
		if (groupedBy(StrikeGroupDim::Situation)) setField(L, "situation", std::string(SituationName(row.situation)));
		if (groupedBy(StrikeGroupDim::AttackerVocation)) setField(L, "attacker_vocation", static_cast<uint16_t>(row.attacker_vocation));
		if (groupedBy(StrikeGroupDim::DefenderVocation)) setField(L, "defender_vocation", static_cast<uint16_t>(row.defender_vocation));
		if (groupedBy(StrikeGroupDim::Origin)) setField(L, "origin", std::string(OriginName(row.origin)));
		if (groupedBy(StrikeGroupDim::DamageType)) setField(L, "damage_type", row.damage_type);
		if (groupedBy(StrikeGroupDim::CombatId)) setField(L, "combat_id", row.combat_id);

		if (wants("total_strikes")) setField(L, "total_strikes", row.total_strikes);
		if (wants("avg_damage")) setField(L, "avg_damage", row.avg_damage);
		if (wants("avg_raw")) setField(L, "avg_raw", row.avg_raw);
		if (wants("defense_mitigation_pct")) setField(L, "defense_mitigation_pct", row.defense_mitigation_pct);
		if (wants("armor_mitigation_pct")) setField(L, "armor_mitigation_pct", row.armor_mitigation_pct);
		if (wants("modifier_mitigation_pct")) setField(L, "modifier_mitigation_pct", row.modifier_mitigation_pct);
		if (wants("overall_mitigation_pct")) setField(L, "overall_mitigation_pct", row.overall_mitigation_pct);
		if (wants("block_rate")) setField(L, "block_rate", row.block_rate);
		if (wants("crit_rate")) setField(L, "crit_rate", row.crit_rate);
		if (wants("kill_rate")) setField(L, "kill_rate", row.kill_rate);
		if (wants("leech_efficiency")) setField(L, "leech_efficiency", row.leech_efficiency);
		if (wants("min_damage")) setField(L, "min_damage", row.min_damage);
		if (wants("max_damage")) setField(L, "max_damage", row.max_damage);

		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaCombatMetricsQueryEvents(lua_State* L)
{
	using namespace BlackTek::Metrics;

	EventFilter filter{};
	uint32_t limit = 50;

	if (isTable(L, 1))
	{
		const auto casterName = getFieldString(L, 1, "caster_name");
		if (not casterName.empty())
			if (const auto& creature = g_game.getCreatureByName(casterName)) filter.caster_id = creature->getID();

		const auto targetName = getFieldString(L, 1, "target_name");
		if (not targetName.empty())
			if (const auto& creature = g_game.getCreatureByName(targetName)) filter.target_id = creature->getID();

		filter.damage_type = MetricsParseDamageType(getFieldString(L, 1, "damage_type"));

		lua_getfield(L, 1, "min_damage");
		if (isNumber(L, -1)) filter.min_damage = getNumber<uint32_t>(L, -1);
		lua_pop(L, 1);
	}

	if (isNumber(L, 2))
		limit = getNumber<uint32_t>(L, 2);

	const auto events = QueryEvents(filter, limit);

	lua_createtable(L, static_cast<int>(events.size()), 0);
	int index = 0;
	for (const auto& strikeEvent : events)
	{
		lua_newtable(L);
		setField(L, "timestamp_ms", strikeEvent.timestamp_ms);
		setField(L, "combat_id", strikeEvent.combat_id);
		setField(L, "caster_id", strikeEvent.caster_id);
		setField(L, "target_id", strikeEvent.target_id);
		if (const auto& creature = g_game.getCreatureByID(strikeEvent.caster_id)) setField(L, "caster_name", creature->getName());
		if (const auto& creature = g_game.getCreatureByID(strikeEvent.target_id)) setField(L, "target_name", creature->getName());
		setField(L, "raw_output", strikeEvent.raw_output);
		setField(L, "defense_value", strikeEvent.defense_value);
		setField(L, "armor_value", strikeEvent.armor_value);
		setField(L, "post_defense", strikeEvent.post_defense);
		setField(L, "post_armor", strikeEvent.post_armor);
		setField(L, "final_damage", strikeEvent.final_damage);
		setField(L, "was_critical", (strikeEvent.flags & static_cast<uint8_t>(StrikeFlag::WasCritical)) != 0);
		setField(L, "was_fatal", (strikeEvent.flags & static_cast<uint8_t>(StrikeFlag::WasFatal)) != 0);
		setField(L, "block_type_name", std::string(BlockTypeName(strikeEvent.block_type)));
		setField(L, "output_preset_name", std::string(PresetName(strikeEvent.formula.output_preset)));
		setField(L, "resolution_preset_name", std::string(PresetName(strikeEvent.formula.resolution_preset)));

		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaCombatMetricsQueryModifiers(lua_State* L)
{
	using namespace BlackTek::Metrics;

	std::string sortBy = "total_procs";
	uint32_t limit = 20;

	if (isTable(L, 1))
	{
		const auto sortFieldString = getFieldString(L, 1, "sort_by");
		if (not sortFieldString.empty()) sortBy = sortFieldString;
		limit = getField<uint32_t>(L, 1, "limit", 20u);
	}

	const auto rows = QueryModifiers(sortBy, limit);

	lua_createtable(L, static_cast<int>(rows.size()), 0);
	int index = 0;
	for (const auto& row : rows)
	{
		lua_newtable(L);
		setField(L, "stance", std::string(row.stance == 1 ? "Defense" : "Attack"));
		setField(L, "mod_type", std::string(ModTypeName(row.stance, row.mod_type)));
		setField(L, "total_procs", row.total_procs);
		setField(L, "avg_damage_delta_pct", row.avg_damage_delta_pct);
		setField(L, "avg_secondary_amount", row.avg_secondary_amount);
		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaCombatMetricsQueryConditions(lua_State* L)
{
	using namespace BlackTek::Metrics;

	ConditionQueryOptions options{};

	if (isTable(L, 1))
	{
		options.source = (getFieldString(L, 1, "source") == "window") ? QuerySource::Window : QuerySource::Session;
		options.filter.situation = MetricsParseSituation(getFieldString(L, 1, "situation"));
		options.filter.condition_type = MetricsParseConditionType(getFieldString(L, 1, "condition_type"));

		for (const auto& dim : MetricsGetStringArray(L, 1, "group_by"))
		{
			if (dim == "condition_type") options.group_by.push_back(ConditionGroupDim::ConditionType);
			else if (dim == "applier_vocation") options.group_by.push_back(ConditionGroupDim::ApplierVocation);
			else if (dim == "target_vocation") options.group_by.push_back(ConditionGroupDim::TargetVocation);
			else if (dim == "situation") options.group_by.push_back(ConditionGroupDim::Situation);
		}

		const auto sortBy = getFieldString(L, 1, "sort_by");
		if (not sortBy.empty()) options.sort_by = sortBy;
		options.limit = getField<uint32_t>(L, 1, "limit", 30u);
	}

	const auto rows = QueryConditions(options);

	lua_createtable(L, static_cast<int>(rows.size()), 0);
	int index = 0;
	for (const auto& row : rows)
	{
		lua_newtable(L);
		setField(L, "condition_type", std::string(ConditionTypeName(row.condition_type)));
		setField(L, "applier_vocation", static_cast<uint16_t>(row.applier_vocation));
		setField(L, "target_vocation", static_cast<uint16_t>(row.target_vocation));
		setField(L, "situation", std::string(SituationName(row.situation)));
		setField(L, "total_applications", row.total_applications);
		setField(L, "avg_damage_per_app", row.avg_damage_per_app);
		setField(L, "avg_damage_per_tick", row.avg_damage_per_tick);
		setField(L, "avg_ticks_per_app", row.avg_ticks_per_app);
		setField(L, "completion_rate", row.completion_rate);
		setField(L, "realised_pct", row.realised_pct);
		setField(L, "fatal_tick_rate", row.fatal_tick_rate);
		setField(L, "total_damage", row.total_damage);
		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaCombatMetricsQueryConditionEvents(lua_State* L)
{
	using namespace BlackTek::Metrics;

	ConditionEventFilter filter{};
	uint32_t limit = 100;

	if (isTable(L, 1))
	{
		const auto targetName = getFieldString(L, 1, "target_name");
		if (not targetName.empty())
			if (const auto& creature = g_game.getCreatureByName(targetName)) filter.target_id = creature->getID();

		filter.condition_type = MetricsParseConditionType(getFieldString(L, 1, "condition_type"));

		const auto recordTypeStr = getFieldString(L, 1, "record_type");
		if (recordTypeStr == "application") filter.record_type = 0;
		else if (recordTypeStr == "tick") filter.record_type = 1;
		else if (recordTypeStr == "expiry") filter.record_type = 2;
		else if (recordTypeStr == "cancelled") filter.record_type = 3;
	}

	if (isNumber(L, 2))
		limit = getNumber<uint32_t>(L, 2);

	const auto events = QueryConditionEvents(filter, limit);

	lua_createtable(L, static_cast<int>(events.size()), 0);
	int index = 0;
	for (const auto& conditionEvent : events)
	{
		lua_newtable(L);
		setField(L, "instance_guid", conditionEvent.instance_guid);
		setField(L, "applier_id", conditionEvent.applier_id);
		setField(L, "target_id", conditionEvent.target_id);
		setField(L, "source_combat_id", conditionEvent.source_combat_id);
		setField(L, "condition_type", std::string(ConditionTypeName(conditionEvent.condition_type)));
		setField(L, "record_type", static_cast<uint16_t>(conditionEvent.record_type));
		setField(L, "tick_number", conditionEvent.tick_number);
		setField(L, "tick_damage", conditionEvent.tick_damage);
		setField(L, "running_total", conditionEvent.running_total);
		setField(L, "was_fatal", conditionEvent.was_fatal);
		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaCombatMetricsQueryFormulaUsage(lua_State* L)
{
	using namespace BlackTek::Metrics;

	uint32_t limit = 100;
	if (isTable(L, 1))
		limit = getField<uint32_t>(L, 1, "limit", 100u);

	const auto rows = QueryFormulaUsage(limit);

	lua_createtable(L, static_cast<int>(rows.size()), 0);
	int index = 0;
	for (const auto& row : rows)
	{
		lua_newtable(L);
		setField(L, "combat_id", row.combat_id);
		setField(L, "total_strikes", row.signature.total_strikes);
		setField(L, "output_preset", std::string(PresetName(row.signature.output_preset)));
		setField(L, "defense_preset", std::string(PresetName(row.signature.defense_preset)));
		setField(L, "armor_preset", std::string(PresetName(row.signature.armor_preset)));
		setField(L, "resolution_preset", std::string(PresetName(row.signature.resolution_preset)));
		setField(L, "bind_key", std::string(BindKeyName(row.signature.bind_key)));
		setField(L, "bind_source", std::string(BindSourceName(row.signature.bind_source)));
		setField(L, "has_override", row.signature.has_per_combat_override);
		setField(L, "has_lua", row.signature.has_lua_override);
		setField(L, "inconsistency_count", row.signature.inconsistency_count);
		setField(L, "is_anomaly", row.is_anomaly);
		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaCombatMetricsReset(lua_State* L)
{
	using namespace BlackTek::Metrics;

	const std::string scope = getString(L, 1, "all");
	ResetScope s = ResetScope::All;
	if (scope == "session") s = ResetScope::Session;
	else if (scope == "window") s = ResetScope::Window;
	else if (scope == "formulas") s = ResetScope::Formulas;

	Reset(s);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatMetricsExport(lua_State* L)
{
	using namespace BlackTek::Metrics;

	const std::string path = getString(L, 1);
	const std::string format = getString(L, 2, "csv");
	bool includeRing = false;

	if (isTable(L, 3))
	{
		lua_getfield(L, 3, "include_ring");
		includeRing = getBoolean(L, -1, false);
		lua_pop(L, 1);
	}

	pushBoolean(L, Export(path, format, includeRing));
	return 1;
}

int LuaScriptInterface::luaCombatRegisterFormula(lua_State* L)
{
	// combat:registerFormula(stage, sit_idx, node)
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	if (not combat)
	{
		reportErrorFunc(L, getErrorDesc(LUA_ERROR_COMBAT_NOT_FOUND));
		lua_pushnil(L);
		return 1;
	}

	const auto stage   = getNumber<BlackTek::FormulaStage>(L, 2);
	const uint8_t sit  = getNumber<uint8_t>(L, 3);
	if (sit > 3)
	{
		reportErrorFunc(L, "Situation index out of range — use 0 (PvP), 1 (PvM), 2 (MvP) or 3 (MvM).");
		lua_pushnil(L);
		return 1;
	}

	auto* node = getFormulaNode(L, 4);
	if (not node or not *node)
	{
		reportErrorFunc(L, "FormulaNode expected as fourth argument.");
		lua_pushnil(L);
		return 1;
	}

	combat->RegisterCompiledFormula(sit, stage, *node);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaCombatGetAreaPositions(lua_State* L)
{
	// combat:getAreaPositions(creature, variant) → array of positions
	auto& combat = getCombatHandle<BlackTek::Combat>(L, 1);
	const auto creature = getCreature(L, 2);
	const LuaVariant& variant = getVariant(L, 3);

	if (not combat or not creature)
	{
		lua_newtable(L);
		return 1;
	}

	Position center;
	switch (variant.type())
	{
		case VARIANT_NUMBER:
		{
			const auto target = g_game.getCreatureByID(variant.getNumber());
			center = target ? target->getPosition() : creature->getPosition();
			break;
		}
		case VARIANT_STRING:
		{
			const auto target = g_game.getPlayerByName(variant.getString());
			center = target ? target->getPosition() : creature->getPosition();
			break;
		}
		case VARIANT_POSITION:
			center = variant.getPosition();
			break;
		case VARIANT_TARGETPOSITION:
			center = variant.getTargetPosition();
			break;
		default:
			lua_newtable(L);
			return 1;
	}

	const auto& area = combat->getAreaPositions(creature->getPosition(), center);

	lua_newtable(L);
	int32_t idx = 0;
	for (const auto& pos : area.positions)
	{
		pushPosition(L, pos);
		lua_rawseti(L, -2, ++idx);
	}
	return 1;
}

// Condition
int LuaScriptInterface::luaConditionCreate(lua_State* L)
{
	// Condition(conditionType[, conditionId = CONDITIONID_COMBAT])
	ConditionType_t conditionType = getNumber<ConditionType_t>(L, 2);
	ConditionId_t conditionId = getNumber<ConditionId_t>(L, 3, CONDITIONID_COMBAT);

	auto condition = Condition::createCondition(conditionId, conditionType, 0, 0);
	if (condition) {
		// release() transfers raw ownership to Lua; __gc calls delete which routes through Condition::operator delete
		pushUserdata<Condition>(L, condition.release());
		setMetatable(L, -1, "Condition");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionDelete(lua_State* L)
{
	// condition:delete()
	Condition** conditionPtr = getRawUserdata<Condition>(L, 1);
	if (conditionPtr && *conditionPtr) {
		delete *conditionPtr;
		*conditionPtr = nullptr;
	}
	return 0;
}

int LuaScriptInterface::luaConditionGetId(lua_State* L)
{
	// condition:getId()
	Condition* condition = getUserdata<Condition>(L, 1);
	if (condition) {
		lua_pushinteger(L, condition->getId());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionGetSubId(lua_State* L)
{
	// condition:getSubId()
	Condition* condition = getUserdata<Condition>(L, 1);
	if (condition) {
		lua_pushinteger(L, condition->getSubId());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionGetType(lua_State* L)
{
	// condition:getType()
	Condition* condition = getUserdata<Condition>(L, 1);
	if (condition) {
		lua_pushinteger(L, condition->getType());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionGetIcons(lua_State* L)
{
	// condition:getIcons()
	Condition* condition = getUserdata<Condition>(L, 1);
	if (condition) {
		lua_pushinteger(L, condition->getIcons());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionGetEndTime(lua_State* L)
{
	// condition:getEndTime()
	Condition* condition = getUserdata<Condition>(L, 1);
	if (condition) {
		lua_pushinteger(L, condition->getEndTime());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionClone(lua_State* L)
{
	// condition:clone()
	Condition* condition = getUserdata<Condition>(L, 1);
	if (condition) {
		auto cloned = condition->clone();
		pushUserdata<Condition>(L, cloned.release());
		setMetatable(L, -1, "Condition");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionGetTicks(lua_State* L)
{
	// condition:getTicks()
	Condition* condition = getUserdata<Condition>(L, 1);
	if (condition) {
		lua_pushinteger(L, condition->getTicks());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionSetTicks(lua_State* L)
{
	// condition:setTicks(ticks)
	int32_t ticks = getNumber<int32_t>(L, 2);
	Condition* condition = getUserdata<Condition>(L, 1);
	if (condition) {
		condition->setTicks(ticks);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionSetParameter(lua_State* L)
{
	// condition:setParameter(key, value)
	Condition* condition = getUserdata<Condition>(L, 1);
	if (!condition) {
		lua_pushnil(L);
		return 1;
	}

	ConditionParam_t key = getNumber<ConditionParam_t>(L, 2);
	int32_t value;
	if (isBoolean(L, 3)) {
		value = getBoolean(L, 3) ? 1 : 0;
	} else {
		value = getNumber<int32_t>(L, 3);
	}
	condition->setParam(key, value);
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaConditionGetParameter(lua_State* L)
{
	// condition:getParameter(key)
	Condition* condition = getUserdata<Condition>(L, 1);
	if (!condition) {
		lua_pushnil(L);
		return 1;
	}

	int32_t value = condition->getParam(getNumber<ConditionParam_t>(L, 2));
	if (value == std::numeric_limits<int32_t>().max()) {
		lua_pushnil(L);
		return 1;
	}

	lua_pushinteger(L, value);
	return 1;
}

int LuaScriptInterface::luaConditionSetFormula(lua_State* L)
{
	// condition:setFormula(mina, minb, maxa, maxb)
	double maxb = getNumber<double>(L, 5);
	double maxa = getNumber<double>(L, 4);
	double minb = getNumber<double>(L, 3);
	double mina = getNumber<double>(L, 2);
	ConditionSpeed* condition = dynamic_cast<ConditionSpeed*>(getUserdata<Condition>(L, 1));
	if (condition) {
		condition->setFormulaVars(mina, minb, maxa, maxb);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionSetOutfit(lua_State* L)
{
	// condition:setOutfit(outfit)
	// condition:setOutfit(lookTypeEx, lookType, lookHead, lookBody, lookLegs, lookFeet[, lookAddons[, lookMount]])
	Outfit_t outfit;
	if (isTable(L, 2)) {
		outfit = getOutfit(L, 2);
	} else {
		outfit.lookMount = getNumber<uint16_t>(L, 9, outfit.lookMount);
		outfit.lookAddons = getNumber<uint8_t>(L, 8, outfit.lookAddons);
		outfit.lookFeet = getNumber<uint8_t>(L, 7);
		outfit.lookLegs = getNumber<uint8_t>(L, 6);
		outfit.lookBody = getNumber<uint8_t>(L, 5);
		outfit.lookHead = getNumber<uint8_t>(L, 4);
		outfit.lookType = getNumber<uint16_t>(L, 3);
		outfit.lookTypeEx = getNumber<uint16_t>(L, 2);
	}

	ConditionOutfit* condition = dynamic_cast<ConditionOutfit*>(getUserdata<Condition>(L, 1));
	if (condition) {
		condition->setOutfit(outfit);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaConditionAddDamage(lua_State* L)
{
	// condition:addDamage(rounds, time, value)
	int32_t value = getNumber<int32_t>(L, 4);
	int32_t time = getNumber<int32_t>(L, 3);
	int32_t rounds = getNumber<int32_t>(L, 2);
	ConditionDamage* condition = dynamic_cast<ConditionDamage*>(getUserdata<Condition>(L, 1));
	if (condition) {
		pushBoolean(L, condition->addDamage(rounds, time, value));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Outfit
int LuaScriptInterface::luaOutfitCreate(lua_State* L)
{
	// Outfit(looktype)
	const Outfit* outfit = Outfits::getInstance().getOutfitByLookType(getNumber<uint16_t>(L, 2));
	if (outfit) {
		pushOutfit(L, outfit);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaOutfitCompare(lua_State* L)
{
	// outfit == outfitEx
	Outfit outfitEx = getOutfitClass(L, 2);
	Outfit outfit = getOutfitClass(L, 1);
	pushBoolean(L, outfit == outfitEx);
	return 1;
}

// MonsterType
int LuaScriptInterface::luaMonsterTypeCreate(lua_State* L)
{
	// MonsterType(name)
	MonsterType* monsterType = g_monsters.getMonsterType(getString(L, 2));
	if (monsterType) {
		pushUserdata<MonsterType>(L, monsterType);
		setMetatable(L, -1, "MonsterType");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsAttackable(lua_State* L)
{
	// get: monsterType:isAttackable() set: monsterType:isAttackable(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.isAttackable);
		} else {
			monsterType->info.isAttackable = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsRewardBoss(lua_State* L)
{
	// lua monsterType:isRewardBoss()
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		pushBoolean(L, monsterType->info.isRewardBoss);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsChallengeable(lua_State* L)
{
	// get: monsterType:isChallengeable() set: monsterType:isChallengeable(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.isChallengeable);
		} else {
			monsterType->info.isChallengeable = getBoolean(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsConvinceable(lua_State* L)
{
	// get: monsterType:isConvinceable() set: monsterType:isConvinceable(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.isConvinceable);
		} else {
			monsterType->info.isConvinceable = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsSummonable(lua_State* L)
{
	// get: monsterType:isSummonable() set: monsterType:isSummonable(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.isSummonable);
		} else {
			monsterType->info.isSummonable = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsIgnoringSpawnBlock(lua_State* L)
{
	// get: monsterType:isIgnoringSpawnBlock() set: monsterType:isIgnoringSpawnBlock(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.isIgnoringSpawnBlock);
		} else {
			monsterType->info.isIgnoringSpawnBlock = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsIllusionable(lua_State* L)
{
	// get: monsterType:isIllusionable() set: monsterType:isIllusionable(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.isIllusionable);
		} else {
			monsterType->info.isIllusionable = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsHostile(lua_State* L)
{
	// get: monsterType:isHostile() set: monsterType:isHostile(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.isHostile);
		} else {
			monsterType->info.isHostile = getBoolean(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsPushable(lua_State* L)
{
	// get: monsterType:isPushable() set: monsterType:isPushable(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.pushable);
		} else {
			monsterType->info.pushable = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsHealthHidden(lua_State* L)
{
	// get: monsterType:isHealthHidden() set: monsterType:isHealthHidden(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.hiddenHealth);
		} else {
			monsterType->info.hiddenHealth = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsBoss(lua_State* L)
{
	// get: monsterType:isBoss() set: monsterType:isBoss(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.isBoss);
		} else {
			monsterType->info.isBoss = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeCanPushItems(lua_State* L)
{
	// get: monsterType:canPushItems() set: monsterType:canPushItems(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.canPushItems);
		} else {
			monsterType->info.canPushItems = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeCanPushCreatures(lua_State* L)
{
	// get: monsterType:canPushCreatures() set: monsterType:canPushCreatures(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.canPushCreatures);
		} else {
			monsterType->info.canPushCreatures = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeCanWalkOnEnergy(lua_State* L)
{
	// get: monsterType:canWalkOnEnergy() set: monsterType:canWalkOnEnergy(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.canWalkOnEnergy);
		} else {
			monsterType->info.canWalkOnEnergy = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeCanWalkOnFire(lua_State* L)
{
	// get: monsterType:canWalkOnFire() set: monsterType:canWalkOnFire(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.canWalkOnFire);
		} else {
			monsterType->info.canWalkOnFire = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeCanWalkOnPoison(lua_State* L)
{
	// get: monsterType:canWalkOnPoison() set: monsterType:canWalkOnPoison(bool)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, monsterType->info.canWalkOnPoison);
		} else {
			monsterType->info.canWalkOnPoison = getBoolean(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int32_t LuaScriptInterface::luaMonsterTypeName(lua_State* L)
{
	// get: monsterType:name() set: monsterType:name(name)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushString(L, monsterType->name);
		} else {
			monsterType->name = getString(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeNameDescription(lua_State* L)
{
	// get: monsterType:nameDescription() set: monsterType:nameDescription(desc)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushString(L, monsterType->nameDescription);
		} else {
			monsterType->nameDescription = getString(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeHealth(lua_State* L)
{
	// get: monsterType:health() set: monsterType:health(health)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.health);
		} else {
			monsterType->info.health = getNumber<int32_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeMaxHealth(lua_State* L)
{
	// get: monsterType:maxHealth() set: monsterType:maxHealth(health)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.healthMax);
		} else {
			monsterType->info.healthMax = getNumber<int32_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeRunHealth(lua_State* L)
{
	// get: monsterType:runHealth() set: monsterType:runHealth(health)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.runAwayHealth);
		} else {
			monsterType->info.runAwayHealth = getNumber<int32_t>(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeExperience(lua_State* L)
{
	// get: monsterType:experience() set: monsterType:experience(exp)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.experience);
		} else {
			monsterType->info.experience = getNumber<uint64_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeSkull(lua_State* L)
{
	// get: monsterType:skull() set: monsterType:skull(str/constant)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.skull);
		} else {
			if (isNumber(L, 2)) {
				monsterType->info.skull = getNumber<Skulls_t>(L, 2);
			} else {
				monsterType->info.skull = getSkullType(getString(L, 2));
			}
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeCombatImmunities(lua_State* L)
{
	// get: monsterType:combatImmunities() set: monsterType:combatImmunities(immunity)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.damageImmunities);
		} else {
			std::string immunity = getString(L, 2);
			if (immunity == "physical") {
				monsterType->info.damageImmunities |= COMBAT_PHYSICALDAMAGE;
				pushBoolean(L, true);
			} else if (immunity == "energy") {
				monsterType->info.damageImmunities |= COMBAT_ENERGYDAMAGE;
				pushBoolean(L, true);
			} else if (immunity == "fire") {
				monsterType->info.damageImmunities |= COMBAT_FIREDAMAGE;
				pushBoolean(L, true);
			} else if (immunity == "poison" || immunity == "earth") {
				monsterType->info.damageImmunities |= COMBAT_EARTHDAMAGE;
				pushBoolean(L, true);
			} else if (immunity == "drown") {
				monsterType->info.damageImmunities |= COMBAT_DROWNDAMAGE;
				pushBoolean(L, true);
			} else if (immunity == "ice") {
				monsterType->info.damageImmunities |= COMBAT_ICEDAMAGE;
				pushBoolean(L, true);
			} else if (immunity == "holy") {
				monsterType->info.damageImmunities |= COMBAT_HOLYDAMAGE;
				pushBoolean(L, true);
			} else if (immunity == "death") {
				monsterType->info.damageImmunities |= COMBAT_DEATHDAMAGE;
				pushBoolean(L, true);
			} else if (immunity == "lifedrain") {
				monsterType->info.damageImmunities |= COMBAT_LIFEDRAIN;
				pushBoolean(L, true);
			} else if (immunity == "manadrain") {
				monsterType->info.damageImmunities |= COMBAT_MANADRAIN;
				pushBoolean(L, true);
			} else {
				std::cout << "[Warning - Monsters::loadMonster] Unknown immunity name " << immunity << " for monster: " << monsterType->name << std::endl;
				lua_pushnil(L);
			}
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeConditionImmunities(lua_State* L)
{
	// get: monsterType:conditionImmunities() set: monsterType:conditionImmunities(immunity)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.conditionImmunities);
		} else {
			std::string immunity = getString(L, 2);
			if (immunity == "physical") {
				monsterType->info.conditionImmunities |= CONDITION_BLEEDING;
				pushBoolean(L, true);
			} else if (immunity == "energy") {
				monsterType->info.conditionImmunities |= CONDITION_ENERGY;
				pushBoolean(L, true);
			} else if (immunity == "fire") {
				monsterType->info.conditionImmunities |= CONDITION_FIRE;
				pushBoolean(L, true);
			} else if (immunity == "poison" || immunity == "earth") {
				monsterType->info.conditionImmunities |= CONDITION_POISON;
				pushBoolean(L, true);
			} else if (immunity == "drown") {
				monsterType->info.conditionImmunities |= CONDITION_DROWN;
				pushBoolean(L, true);
			} else if (immunity == "ice") {
				monsterType->info.conditionImmunities |= CONDITION_FREEZING;
				pushBoolean(L, true);
			} else if (immunity == "holy") {
				monsterType->info.conditionImmunities |= CONDITION_DAZZLED;
				pushBoolean(L, true);
			} else if (immunity == "death") {
				monsterType->info.conditionImmunities |= CONDITION_CURSED;
				pushBoolean(L, true);
			} else if (immunity == "paralyze") {
				monsterType->info.conditionImmunities |= CONDITION_PARALYZE;
				pushBoolean(L, true);
			} else if (immunity == "outfit") {
				monsterType->info.conditionImmunities |= CONDITION_OUTFIT;
				pushBoolean(L, true);
			} else if (immunity == "drunk") {
				monsterType->info.conditionImmunities |= CONDITION_DRUNK;
				pushBoolean(L, true);
			} else if (immunity == "invisible" || immunity == "invisibility") {
				monsterType->info.conditionImmunities |= CONDITION_INVISIBLE;
				pushBoolean(L, true);
			} else if (immunity == "bleed") {
				monsterType->info.conditionImmunities |= CONDITION_BLEEDING;
				pushBoolean(L, true);
			} else {
				std::cout << "[Warning - Monsters::loadMonster] Unknown immunity name " << immunity << " for monster: " << monsterType->name << std::endl;
				lua_pushnil(L);
			}
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeGetAttackList(lua_State* L)
{
	// monsterType:getAttackList()
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto& arsenal = monsterType->info.arsenal;
	const std::size_t total = arsenal.melee_attacks.size() + arsenal.ranged_attacks.size() + arsenal.attack_abilities.size() + arsenal.attack_fields.size() + arsenal.attack_spells.size();
	lua_createtable(L, static_cast<int>(total), 0);

	int index = 0;

	const auto pushAutoAttack = [&](const MonsterType::Scheduled<MonsterType::AutoAttack>& entry, const std::string_view kind, const bool isMelee)
	{
		lua_createtable(L, 0, 8);
		setField(L, "kind", kind);
		setField(L, "chance", static_cast<uint32_t>(entry.data.chance));
		setField(L, "interval", entry.interval);
		setField(L, "minimum", entry.data.minimum);
		setField(L, "maximum", entry.data.maximum);
		setField(L, "range", static_cast<uint32_t>(entry.data.range));
		setField(L, "damageType", entry.data.damage_type);
		setField(L, "isMelee", isMelee ? 1 : 0);
		lua_rawseti(L, -2, ++index);
	};

	for (const auto& entry : arsenal.melee_attacks)
		pushAutoAttack(entry, "melee", true);

	for (const auto& entry : arsenal.ranged_attacks)
		pushAutoAttack(entry, "ranged", false);

	for (const auto& entry : arsenal.attack_abilities)
	{
		lua_createtable(L, 0, 12);
		setField(L, "kind", std::string_view{ "ability" });
		setField(L, "chance", static_cast<uint32_t>(entry.data.chance));
		setField(L, "interval", entry.interval);
		setField(L, "minimum", entry.data.minimum);
		setField(L, "maximum", entry.data.maximum);
		setField(L, "range", static_cast<uint32_t>(entry.data.range));
		setField(L, "radius", static_cast<uint32_t>(entry.data.radius));
		setField(L, "length", static_cast<uint32_t>(entry.data.length));
		setField(L, "spread", static_cast<uint32_t>(entry.data.spread));
		setField(L, "damageType", entry.data.damage_type);
		setField(L, "needsTarget", entry.data.needs_target ? 1 : 0);
		setField(L, "isMelee", entry.data.is_melee ? 1 : 0);
		lua_rawseti(L, -2, ++index);
	}

	for (const auto& entry : arsenal.attack_fields)
	{
		lua_createtable(L, 0, 9);
		setField(L, "kind", std::string_view{ "field" });
		setField(L, "itemId", entry.data.item_id);
		setField(L, "chance", static_cast<uint32_t>(entry.data.chance));
		setField(L, "interval", entry.interval);
		setField(L, "range", static_cast<uint32_t>(entry.data.range));
		setField(L, "radius", static_cast<uint32_t>(entry.data.radius));
		setField(L, "length", static_cast<uint32_t>(entry.data.length));
		setField(L, "spread", static_cast<uint32_t>(entry.data.spread));
		setField(L, "needsTarget", entry.data.needs_target ? 1 : 0);
		lua_rawseti(L, -2, ++index);
	}

	for (const auto& entry : arsenal.attack_spells)
	{
		lua_createtable(L, 0, 10);
		setField(L, "kind", std::string_view{ "spell" });
		setField(L, "spell", entry.data.instant_name);
		setField(L, "script", entry.data.script_name);
		setField(L, "chance", static_cast<uint32_t>(entry.data.chance));
		setField(L, "interval", entry.interval);
		setField(L, "minimum", entry.data.minimum);
		setField(L, "maximum", entry.data.maximum);
		setField(L, "range", static_cast<uint32_t>(entry.data.range));
		setField(L, "needsTarget", entry.data.needs_target ? 1 : 0);
		setField(L, "needsDirection", entry.data.needs_direction ? 1 : 0);
		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaMonsterTypeGetDefenseList(lua_State* L)
{
	// monsterType:getDefenseList()
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto& arsenal = monsterType->info.arsenal;
	const std::size_t total = arsenal.defense_abilities.size() + arsenal.defense_fields.size() + arsenal.defense_spells.size();
	lua_createtable(L, static_cast<int>(total), 0);

	int index = 0;

	for (const auto& entry : arsenal.defense_abilities)
	{
		lua_createtable(L, 0, 12);
		setField(L, "kind", std::string_view{ "ability" });
		setField(L, "chance", static_cast<uint32_t>(entry.data.chance));
		setField(L, "interval", entry.interval);
		setField(L, "minimum", entry.data.minimum);
		setField(L, "maximum", entry.data.maximum);
		setField(L, "range", static_cast<uint32_t>(entry.data.range));
		setField(L, "radius", static_cast<uint32_t>(entry.data.radius));
		setField(L, "length", static_cast<uint32_t>(entry.data.length));
		setField(L, "spread", static_cast<uint32_t>(entry.data.spread));
		setField(L, "damageType", entry.data.damage_type);
		setField(L, "needsTarget", entry.data.needs_target ? 1 : 0);
		setField(L, "isMelee", entry.data.is_melee ? 1 : 0);
		lua_rawseti(L, -2, ++index);
	}

	for (const auto& entry : arsenal.defense_fields)
	{
		lua_createtable(L, 0, 9);
		setField(L, "kind", std::string_view{ "field" });
		setField(L, "itemId", entry.data.item_id);
		setField(L, "chance", static_cast<uint32_t>(entry.data.chance));
		setField(L, "interval", entry.interval);
		setField(L, "range", static_cast<uint32_t>(entry.data.range));
		setField(L, "radius", static_cast<uint32_t>(entry.data.radius));
		setField(L, "length", static_cast<uint32_t>(entry.data.length));
		setField(L, "spread", static_cast<uint32_t>(entry.data.spread));
		setField(L, "needsTarget", entry.data.needs_target ? 1 : 0);
		lua_rawseti(L, -2, ++index);
	}

	for (const auto& entry : arsenal.defense_spells)
	{
		lua_createtable(L, 0, 10);
		setField(L, "kind", std::string_view{ "spell" });
		setField(L, "spell", entry.data.instant_name);
		setField(L, "script", entry.data.script_name);
		setField(L, "chance", static_cast<uint32_t>(entry.data.chance));
		setField(L, "interval", entry.interval);
		setField(L, "minimum", entry.data.minimum);
		setField(L, "maximum", entry.data.maximum);
		setField(L, "range", static_cast<uint32_t>(entry.data.range));
		setField(L, "needsTarget", entry.data.needs_target ? 1 : 0);
		setField(L, "needsDirection", entry.data.needs_direction ? 1 : 0);
		lua_rawseti(L, -2, ++index);
	}

	return 1;
}

int LuaScriptInterface::luaMonsterTypeGetElementList(lua_State* L)
{
	// monsterType:getElementList()
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (!monsterType) {
		lua_pushnil(L);
		return 1;
	}

	lua_createtable(L, monsterType->info.elementMap.size(), 0);
	for (const auto& elementEntry : monsterType->info.elementMap) {
		lua_pushinteger(L, elementEntry.second);
		lua_rawseti(L, -2, elementEntry.first);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeAddElement(lua_State* L)
{
	// monsterType:addElement(type, percent)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		CombatType_t element = getNumber<CombatType_t>(L, 2);
		monsterType->info.elementMap[element] = getNumber<int32_t>(L, 3);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeGetVoices(lua_State* L)
{
	// monsterType:getVoices()
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (!monsterType) {
		lua_pushnil(L);
		return 1;
	}

	int index = 0;
	lua_createtable(L, monsterType->info.voiceVector.size(), 0);
	for (const auto& voiceBlock : monsterType->info.voiceVector) {
		lua_createtable(L, 0, 2);
		setField(L, "text", voiceBlock.text);
		setField(L, "yellText", voiceBlock.yellText);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeAddVoice(lua_State* L)
{
	// monsterType:addVoice(sentence, interval, chance, yell)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		voiceBlock_t voice;
		voice.text = getString(L, 2);
		monsterType->info.yellSpeedTicks = getNumber<uint32_t>(L, 3);
		monsterType->info.yellChance = getNumber<uint32_t>(L, 4);
		voice.yellText = getBoolean(L, 5);
		monsterType->info.voiceVector.push_back(voice);
		monsterType->InvalidateBrainSnapshot();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeGetLoot(lua_State* L)
{
	// monsterType:getLoot()
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (!monsterType) {
		lua_pushnil(L);
		return 1;
	}

	pushLoot(L, monsterType->info.lootItems);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeAddLoot(lua_State* L)
{
	// monsterType:addLoot(loot)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		Loot* loot = getUserdata<Loot>(L, 2);
		if (loot) {
			monsterType->loadLoot(loot->lootBlock);
			pushBoolean(L, true);
		} else {
			lua_pushnil(L);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeGetCreatureEvents(lua_State* L)
{
	// monsterType:getCreatureEvents()
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (!monsterType) {
		lua_pushnil(L);
		return 1;
	}

	int index = 0;
	lua_createtable(L, monsterType->info.scripts.size(), 0);
	for (const std::string& creatureEvent : monsterType->info.scripts) {
		pushString(L, creatureEvent);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeRegisterEvent(lua_State* L)
{
	// monsterType:registerEvent(name)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		monsterType->info.scripts.push_back(getString(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeEventOnCallback(lua_State* L)
{
	// monsterType:onAppear(callback)
	// monsterType:onDisappear(callback)
	// monsterType:onMove(callback)
	// monsterType:onSay(callback)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (monsterType->loadCallback(&g_scripts->getScriptInterface())) {
			pushBoolean(L, true);
			return 1;
		}
		pushBoolean(L, false);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeEventType(lua_State* L)
{
	// monstertype:eventType(event)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		monsterType->info.eventType = getNumber<MonstersEvent_t>(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeGetSummonList(lua_State* L)
{
	// monsterType:getSummonList()
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (!monsterType) {
		lua_pushnil(L);
		return 1;
	}

	int index = 0;
	lua_createtable(L, monsterType->info.summons.size(), 0);
	for (const auto& summonBlock : monsterType->info.summons) {
		lua_createtable(L, 0, 7);
		setField(L, "name", summonBlock.name);
		setField(L, "speed", summonBlock.speed);
		setField(L, "chance", summonBlock.chance);
		setField(L, "max", summonBlock.max);
		setField(L, "effect", summonBlock.effect);
		setField(L, "masterEffect", summonBlock.masterEffect);
		setField(L, "summonable", summonBlock.summonable);
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeAddSummon(lua_State* L)
{
	// monsterType:addSummon(name, interval, chance[, max = -1[, effect = CONST_ME_TELEPORT[, masterEffect = CONST_ME_NONE[, summonable]]]])
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		summonBlock_t summon;
		summon.name = getString(L, 2);
		const int32_t rawSpeed = getNumber<int32_t>(L, 3);
		summon.speed = static_cast<uint32_t>(rawSpeed > 0 ? rawSpeed : 1000);
		summon.chance = getNumber<uint32_t>(L, 4);
		const int32_t rawMax = getNumber<int32_t>(L, 5, 0);
		summon.max = rawMax > 0 ? static_cast<uint32_t>(rawMax) : 0u;
		summon.effect = getNumber<MagicEffectClasses>(L, 6, CONST_ME_TELEPORT);
		summon.masterEffect = getNumber<MagicEffectClasses>(L, 7, CONST_ME_NONE);

		if (lua_gettop(L) >= 8 and not lua_isnil(L, 8))
			summon.summonable = getBoolean(L, 8);

		else
			summon.summonable = true;
		monsterType->info.summons.push_back(std::move(summon));
		monsterType->InvalidateBrainSnapshot();
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeMaxSummons(lua_State* L)
{
	// get: monsterType:maxSummons() set: monsterType:maxSummons(ammount)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.maxSummons);
		} else {
			monsterType->info.maxSummons = getNumber<uint32_t>(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeArmor(lua_State* L)
{
	// get: monsterType:armor() set: monsterType:armor(armor)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.armor);
		} else {
			monsterType->info.armor = getNumber<int32_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeDefense(lua_State* L)
{
	// get: monsterType:defense() set: monsterType:defense(defense)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.defense);
		} else {
			monsterType->info.defense = getNumber<int32_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeDefenseChargeInterval(lua_State* L)
{
	// get: monsterType:defenseChargeInterval() set: monsterType:defenseChargeInterval(ms)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.defense_charge_interval);
		} else {
			monsterType->info.defense_charge_interval = getNumber<uint32_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeDefenseChargesCap(lua_State* L)
{
	// get: monsterType:defenseChargesCap() set: monsterType:defenseChargesCap(cap)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.defense_charges_cap);
		} else {
			monsterType->info.defense_charges_cap = getNumber<uint32_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeArmorChargesCap(lua_State* L)
{
	// get: monsterType:armorChargesCap() set: monsterType:armorChargesCap(cap)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.armor_charges_cap);
		} else {
			monsterType->info.armor_charges_cap = getNumber<uint32_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeDefenseChargeCostMultiplier(lua_State* L)
{
	// get: monsterType:defenseChargeCostMultiplier() set: monsterType:defenseChargeCostMultiplier(mult)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushnumber(L, monsterType->info.defense_charge_cost_multiplier);
		} else {
			monsterType->info.defense_charge_cost_multiplier = getNumber<float>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeArmorChargeCostMultiplier(lua_State* L)
{
	// get: monsterType:armorChargeCostMultiplier() set: monsterType:armorChargeCostMultiplier(mult)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushnumber(L, monsterType->info.armor_charge_cost_multiplier);
		} else {
			monsterType->info.armor_charge_cost_multiplier = getNumber<float>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeOutfit(lua_State* L)
{
	// get: monsterType:outfit() set: monsterType:outfit(outfit)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			pushOutfit(L, monsterType->info.outfit);
		} else {
			monsterType->info.outfit = getOutfit(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeRace(lua_State* L)
{
	// get: monsterType:race() set: monsterType:race(race)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	std::string race = getString(L, 2);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.race);
		} else {
			if (race == "venom") {
				monsterType->info.race = RACE_VENOM;
			} else if (race == "blood") {
				monsterType->info.race = RACE_BLOOD;
			} else if (race == "undead") {
				monsterType->info.race = RACE_UNDEAD;
			} else if (race == "fire") {
				monsterType->info.race = RACE_FIRE;
			} else if (race == "energy") {
				monsterType->info.race = RACE_ENERGY;
			} else {
				std::cout << "[Warning - Monsters::loadMonster] Unknown race type " << race << "." << std::endl;
				lua_pushnil(L);
				return 1;
			}
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeCorpseId(lua_State* L)
{
	// get: monsterType:corpseId() set: monsterType:corpseId(id)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.lookcorpse);
		} else {
			monsterType->info.lookcorpse = getNumber<uint16_t>(L, 2);
			lua_pushboolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeManaCost(lua_State* L)
{
	// get: monsterType:manaCost() set: monsterType:manaCost(mana)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.manaCost);
		} else {
			monsterType->info.manaCost = getNumber<uint32_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeBaseSpeed(lua_State* L)
{
	// get: monsterType:baseSpeed() set: monsterType:baseSpeed(speed)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.baseSpeed);
		} else {
			monsterType->info.baseSpeed = getNumber<uint32_t>(L, 2);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeLight(lua_State* L)
{
	// get: monsterType:light() set: monsterType:light(color, level)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (!monsterType) {
		lua_pushnil(L);
		return 1;
	}
	if (lua_gettop(L) == 1) {
		lua_pushinteger(L, monsterType->info.light.level);
		lua_pushinteger(L, monsterType->info.light.color);
		return 2;
	} else {
		monsterType->info.light.color = getNumber<uint8_t>(L, 2);
		monsterType->info.light.level = getNumber<uint8_t>(L, 3);
		pushBoolean(L, true);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeStaticAttackChance(lua_State* L)
{
	// get: monsterType:staticAttackChance() set: monsterType:staticAttackChance(chance)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.staticAttackChance);
		} else {
			monsterType->info.staticAttackChance = getNumber<uint32_t>(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeTargetDistance(lua_State* L)
{
	// get: monsterType:targetDistance() set: monsterType:targetDistance(distance)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.targetDistance);
		} else {
			monsterType->info.targetDistance = getNumber<int32_t>(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeYellChance(lua_State* L)
{
	// get: monsterType:yellChance() set: monsterType:yellChance(chance)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.yellChance);
		} else {
			monsterType->info.yellChance = getNumber<uint32_t>(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeYellSpeedTicks(lua_State* L)
{
	// get: monsterType:yellSpeedTicks() set: monsterType:yellSpeedTicks(rate)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.yellSpeedTicks);
		} else {
			monsterType->info.yellSpeedTicks = getNumber<uint32_t>(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeChangeTargetChance(lua_State* L)
{
	// get: monsterType:changeTargetChance() set: monsterType:changeTargetChance(chance)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.changeTargetChance);
		} else {
			monsterType->info.changeTargetChance = getNumber<int32_t>(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeChangeTargetSpeed(lua_State* L)
{
	// get: monsterType:changeTargetSpeed() set: monsterType:changeTargetSpeed(speed)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);
	if (monsterType) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, monsterType->info.changeTargetSpeed);
		} else {
			monsterType->info.changeTargetSpeed = getNumber<uint32_t>(L, 2);
			monsterType->InvalidateBrainSnapshot();
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaMonsterTypeThinkLevel(lua_State* L)
{
	// get: monsterType:thinkLevel() set: monsterType:thinkLevel(level)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		lua_pushinteger(L, static_cast<lua_Integer>(monsterType->info.behavior.think_level));
		return 1;
	}

	if (lua_type(L, 2) == LUA_TSTRING)
	{
		const std::string level = asLowerCaseString(getString(L, 2));

		if (level == "drone")
			monsterType->info.behavior.think_level = MonsterType::ThinkLevel::Drone;

		else if (level == "normal")
			monsterType->info.behavior.think_level = MonsterType::ThinkLevel::Normal;

		else if (level == "advanced")
			monsterType->info.behavior.think_level = MonsterType::ThinkLevel::Advanced;

		else if (level == "hyper")
			monsterType->info.behavior.think_level = MonsterType::ThinkLevel::Hyper;

		else
		{
			BlackTek::Console::Warn("MonsterType:thinkLevel: unknown level '{}' for monster '{}'", level, monsterType->name);
			pushBoolean(L, false);
			return 1;
		}
	}
	else
	{
		const uint8_t raw = getNumber<uint8_t>(L, 2);
		monsterType->info.behavior.think_level = static_cast<MonsterType::ThinkLevel>(std::min<uint8_t>(raw, 3));
	}

	monsterType->InvalidateBrainSnapshot();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeTemperament(lua_State* L)
{
	// get: monsterType:temperament() set: monsterType:temperament(temperament)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		lua_pushinteger(L, static_cast<lua_Integer>(monsterType->info.behavior.temperament));
		return 1;
	}

	if (lua_type(L, 2) == LUA_TSTRING)
	{
		const std::string temp = asLowerCaseString(getString(L, 2));

		if (temp == "passive")
			monsterType->info.behavior.temperament = MonsterType::Temperament::Passive;

		else if (temp == "hostile")
			monsterType->info.behavior.temperament = MonsterType::Temperament::Hostile;

		else if (temp == "skittish")
			monsterType->info.behavior.temperament = MonsterType::Temperament::Skittish;

		else if (temp == "territorial")
			monsterType->info.behavior.temperament = MonsterType::Temperament::Territorial;

		else if (temp == "defensive")
			monsterType->info.behavior.temperament = MonsterType::Temperament::Defensive;

		else if (temp == "protective")
			monsterType->info.behavior.temperament = MonsterType::Temperament::Protective;

		else if (temp == "hive")
			monsterType->info.behavior.temperament = MonsterType::Temperament::Hive;

		else
		{
			BlackTek::Console::Warn("MonsterType:temperament: unknown temperament '{}' for monster '{}'", temp, monsterType->name);
			pushBoolean(L, false);
			return 1;
		}
	}
	else
	{
		const uint8_t raw = getNumber<uint8_t>(L, 2);
		monsterType->info.behavior.temperament = static_cast<MonsterType::Temperament>(std::min<uint8_t>(raw, 6));
	}

	monsterType->InvalidateBrainSnapshot();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeVision(lua_State* L)
{
	// get: monsterType:vision() set: monsterType:vision({ vision = ..., aggro = ..., pursuit = ..., path = ..., search = ..., territory = ... })
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	auto& vision = monsterType->info.vision;

	if (lua_gettop(L) == 1)
	{
		lua_createtable(L, 0, 7);
		setField(L, "vision", static_cast<uint32_t>(vision.vision_range));
		setField(L, "aggro", static_cast<uint32_t>(vision.aggro_range));
		setField(L, "pursuit", static_cast<uint32_t>(vision.pursuit_range));
		setField(L, "path", static_cast<uint32_t>(vision.path_range));
		setField(L, "search", static_cast<uint32_t>(vision.search_range));
		setField(L, "territory", static_cast<uint32_t>(vision.territory_range));
		setField(L, "searchType", static_cast<uint32_t>(vision.search_type));
		return 1;
	}

	if (lua_istable(L, 2))
	{
		const auto readRange = [&](const char* key, const char* altKey, uint8_t& dest)
		{
			lua_getfield(L, 2, key);
			if (lua_isnumber(L, -1))
				dest = getNumber<uint8_t>(L, -1);
			lua_pop(L, 1);

			if (altKey)
			{
				lua_getfield(L, 2, altKey);
				if (lua_isnumber(L, -1))
					dest = getNumber<uint8_t>(L, -1);
				lua_pop(L, 1);
			}
		};

		readRange("vision", "visionRange", vision.vision_range);
		readRange("aggro", "aggroRange", vision.aggro_range);
		readRange("pursuit", "pursuitRange", vision.pursuit_range);
		readRange("path", "pathRange", vision.path_range);
		readRange("search", "searchRange", vision.search_range);
		readRange("territory", "territoryRange", vision.territory_range);

		lua_getfield(L, 2, "searchType");
		if (lua_type(L, -1) == LUA_TSTRING)
		{
			const std::string st = asLowerCaseString(getString(L, -1));
			if (st == "none")
				vision.search_type = MonsterType::SearchGroup::None;

			else if (st == "target")
				vision.search_type = MonsterType::SearchGroup::Target;

			else if (st == "attacker")
				vision.search_type = MonsterType::SearchGroup::Attacker;

			else if (st == "friend")
				vision.search_type = MonsterType::SearchGroup::Friend;
		}
		else if (lua_isnumber(L, -1))
		{
			vision.search_type = static_cast<MonsterType::SearchGroup>(std::min<uint8_t>(getNumber<uint8_t>(L, -1), 3));
		}
		lua_pop(L, 1);

		monsterType->InvalidateBrainSnapshot();
		pushBoolean(L, true);
		return 1;
	}

	if (lua_isnumber(L, 2))
	{
		vision.vision_range = getNumber<uint8_t>(L, 2);
		monsterType->InvalidateBrainSnapshot();
		pushBoolean(L, true);
		return 1;
	}

	pushBoolean(L, false);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeTerritoryRange(lua_State* L)
{
	// get: monsterType:territoryRange() set: monsterType:territoryRange(range)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		lua_pushinteger(L, static_cast<lua_Integer>(monsterType->info.vision.territory_range));
		return 1;
	}

	if (not lua_isnumber(L, 2))
	{
		pushBoolean(L, false);
		return 1;
	}

	monsterType->info.vision.territory_range = getNumber<uint8_t>(L, 2);
	monsterType->InvalidateBrainSnapshot();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeSearchType(lua_State* L)
{
	// get: monsterType:searchType() set: monsterType:searchType(searchType)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1)
	{
		lua_pushinteger(L, static_cast<lua_Integer>(monsterType->info.vision.search_type));
		return 1;
	}

	if (lua_type(L, 2) == LUA_TSTRING)
	{
		const std::string st = asLowerCaseString(getString(L, 2));

		if (st == "none")
			monsterType->info.vision.search_type = MonsterType::SearchGroup::None;

		else if (st == "target")
			monsterType->info.vision.search_type = MonsterType::SearchGroup::Target;

		else if (st == "attacker")
			monsterType->info.vision.search_type = MonsterType::SearchGroup::Attacker;

		else if (st == "friend")
			monsterType->info.vision.search_type = MonsterType::SearchGroup::Friend;

		else
		{
			BlackTek::Console::Warn("MonsterType:searchType: unknown searchType '{}' for monster '{}'", st, monsterType->name);
			pushBoolean(L, false);
			return 1;
		}
	}
	else
	{
		const uint8_t raw = getNumber<uint8_t>(L, 2);
		monsterType->info.vision.search_type = static_cast<MonsterType::SearchGroup>(std::min<uint8_t>(raw, 3));
	}

	monsterType->InvalidateBrainSnapshot();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeFriends(lua_State* L)
{
	// get: monsterType:friends() set: monsterType:friends({ "dragon", "dragon hatchling" })
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	auto& friendList = monsterType->info.behavior.friends;

	if (lua_gettop(L) == 1)
	{
		lua_createtable(L, static_cast<int>(friendList.size()), 0);
		int index = 0;

		for (const auto& name : friendList)
		{
			pushString(L, name);
			lua_rawseti(L, -2, ++index);
		}

		return 1;
	}

	if (not lua_istable(L, 2))
	{
		pushBoolean(L, false);
		return 1;
	}

	friendList.clear();
	lua_pushnil(L);

	while (lua_next(L, 2) != 0)
	{
		if (lua_type(L, -1) == LUA_TSTRING)
			friendList.push_back(asLowerCaseString(getString(L, -1)));

		lua_pop(L, 1);
	}

	monsterType->InvalidateBrainSnapshot();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeAddFriend(lua_State* L)
{
	// monsterType:addFriend(name)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	const std::string lowerName = asLowerCaseString(getString(L, 2));

	if (not lowerName.empty())
	{
		auto& friendList = monsterType->info.behavior.friends;

		if (std::ranges::find(friendList, lowerName) == friendList.end())
			friendList.push_back(lowerName);

		monsterType->InvalidateBrainSnapshot();
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeTargetPriority(lua_State* L)
{
	// get: monsterType:targetPriority() set: monsterType:targetPriority({ primary = "distance", primaryOrder = "lesser", secondary = "health", secondaryOrder = "lesser" })
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	auto& profile = monsterType->info.behavior.target_priority;

	if (lua_gettop(L) == 1)
	{
		lua_createtable(L, 0, 4);
		setField(L, "primary", static_cast<uint32_t>(profile.primary));
		setField(L, "primaryOrder", static_cast<uint32_t>(profile.primary_order));
		setField(L, "secondary", static_cast<uint32_t>(profile.secondary));
		setField(L, "secondaryOrder", static_cast<uint32_t>(profile.secondary_order));
		return 1;
	}

	if (not lua_istable(L, 2))
	{
		pushBoolean(L, false);
		return 1;
	}

	const auto parseFocusType = [&](const char* key, MonsterType::Focus::Type& dest)
	{
		lua_getfield(L, 2, key);
		if (lua_type(L, -1) == LUA_TSTRING)
		{
			const std::string v = asLowerCaseString(getString(L, -1));
			if (v == "none")
				dest = MonsterType::Focus::Type::None;

			else if (v == "health")
				dest = MonsterType::Focus::Type::Health;

			else if (v == "mana")
				dest = MonsterType::Focus::Type::Mana;

			else if (v == "speed")
				dest = MonsterType::Focus::Type::Speed;

			else if (v == "damage")
				dest = MonsterType::Focus::Type::Damage;

			else if (v == "distance")
				dest = MonsterType::Focus::Type::Distance;
		}
		else if (lua_isnumber(L, -1))
		{
			dest = static_cast<MonsterType::Focus::Type>(std::min<uint8_t>(getNumber<uint8_t>(L, -1), 5));
		}
		lua_pop(L, 1);
	};

	const auto parseOrder = [&](const char* key, MonsterType::Focus::Comparison& dest)
	{
		lua_getfield(L, 2, key);
		if (lua_type(L, -1) == LUA_TSTRING)
		{
			const std::string v = asLowerCaseString(getString(L, -1));
			if (v == "greater" or v == "high" or v == "max")
				dest = MonsterType::Focus::Comparison::Greater;

			else if (v == "lesser" or v == "low" or v == "min")
				dest = MonsterType::Focus::Comparison::Lesser;
		}
		else if (lua_isnumber(L, -1))
		{
			dest = getNumber<uint8_t>(L, -1) == 0 ? MonsterType::Focus::Comparison::Greater : MonsterType::Focus::Comparison::Lesser;
		}
		lua_pop(L, 1);
	};

	parseFocusType("primary", profile.primary);
	parseOrder("primaryOrder", profile.primary_order);
	parseFocusType("secondary", profile.secondary);
	parseOrder("secondaryOrder", profile.secondary_order);

	monsterType->InvalidateBrainSnapshot();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeBehaviorFlag(lua_State* L)
{
	// get: monsterType:behaviorFlag(flag)
	// set: monsterType:behaviorFlag(flag, enabled | nil)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	const auto flag = ReadLuaBehaviorFlag(L, 2);

	if (not flag)
	{
		BlackTek::Console::Warn("MonsterType:behaviorFlag: unknown behavior flag for monster '{}'", monsterType->name);
		lua_pushnil(L);
		return 1;
	}

	auto& overrides = monsterType->info.behavior.flag_overrides;

	if (lua_gettop(L) == 2)
	{
		if (not overrides.HasOverride(*flag))
		{
			lua_pushnil(L);
			return 1;
		}

		pushBoolean(L, overrides.Value(*flag));
		return 1;
	}

	if (lua_isnil(L, 3))
		overrides.Clear(*flag);

	else
		overrides.Set(*flag, getBoolean(L, 3));

	monsterType->InvalidateBrainSnapshot();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeBehaviorFlags(lua_State* L)
{
	// monsterType:behaviorFlags({ playsDead = true, stepsDiagonally = false, ... })
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType or not lua_istable(L, 2))
	{
		pushBoolean(L, false);
		return 1;
	}

	auto& overrides = monsterType->info.behavior.flag_overrides;
	lua_pushnil(L);

	while (lua_next(L, 2) != 0)
	{
		if (lua_type(L, -2) == LUA_TSTRING)
		{
			const std::string key = asLowerCaseString(getString(L, -2));

			if (const auto flag = BlackTek::MonsterLoad::ParseBehaviorFlag(key))
				overrides.Set(*flag, getBoolean(L, -1));

			else
				BlackTek::Console::Warn("MonsterType:behaviorFlags: unknown behavior flag '{}' for monster '{}'", key, monsterType->name);
		}
		else if (lua_isnumber(L, -2))
		{
			if (const auto flag = ReadLuaBehaviorFlag(L, -2))
				overrides.Set(*flag, getBoolean(L, -1));
		}

		lua_pop(L, 1);
	}

	monsterType->InvalidateBrainSnapshot();
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaMonsterTypeIsAlpha(lua_State* L)
{
	// get: monsterType:isAlpha() set: monsterType:isAlpha(enabled)
	MonsterType* monsterType = getUserdata<MonsterType>(L, 1);

	if (not monsterType)
	{
		lua_pushnil(L);
		return 1;
	}

	auto& overrides = monsterType->info.behavior.flag_overrides;

	if (lua_gettop(L) == 1)
	{
		pushBoolean(L, overrides.HasOverride(MonsterType::Flag::IsAlpha) and overrides.Value(MonsterType::Flag::IsAlpha));
		return 1;
	}

	if (lua_isnil(L, 2))
		overrides.Clear(MonsterType::Flag::IsAlpha);

	else
		overrides.Set(MonsterType::Flag::IsAlpha, getBoolean(L, 2));

	monsterType->InvalidateBrainSnapshot();
	pushBoolean(L, true);
	return 1;
}

// Loot
int LuaScriptInterface::luaCreateLoot(lua_State* L)
{
	// Loot() will create a new loot item
	Loot* loot = new Loot();
	if (loot) {
		pushUserdata<Loot>(L, loot);
		setMetatable(L, -1, "Loot");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaDeleteLoot(lua_State* L)
{
	// loot:delete() loot:__gc()
	Loot** lootPtr = getRawUserdata<Loot>(L, 1);
	if (lootPtr && *lootPtr) {
		delete *lootPtr;
		*lootPtr = nullptr;
	}
	return 0;
}

int LuaScriptInterface::luaLootSetId(lua_State* L)
{
	// loot:setId(id or name)
	Loot* loot = getUserdata<Loot>(L, 1);
	if (loot) {
		if (isNumber(L, 2)) {
			loot->lootBlock.id = getNumber<uint16_t>(L, 2);
		} else {
			auto name = getString(L, 2);
			auto ids = Item::items.nameToItems.equal_range(asLowerCaseString(name));

			if (ids.first == Item::items.nameToItems.cend()) {
				std::cout << "[Warning - Loot:setId] Unknown loot item \"" << name << "\". " << std::endl;
				pushBoolean(L, false);
				return 1;
			}

			if (std::next(ids.first) != ids.second) {
				std::cout << "[Warning - Loot:setId] Non-unique loot item \"" << name << "\". " << std::endl;
				pushBoolean(L, false);
				return 1;
			}

			loot->lootBlock.id = ids.first->second;
		}
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaLootSetSubType(lua_State* L)
{
	// loot:setSubType(type)
	Loot* loot = getUserdata<Loot>(L, 1);
	if (loot) {
		loot->lootBlock.subType = getNumber<uint16_t>(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaLootSetChance(lua_State* L)
{
	// loot:setChance(chance)
	Loot* loot = getUserdata<Loot>(L, 1);
	if (loot) {
		loot->lootBlock.chance = getNumber<uint32_t>(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaLootSetMinCount(lua_State* L)
{
	// loot:setMinCount(min)
	Loot* loot = getUserdata<Loot>(L, 1);
	if (loot) {
		loot->lootBlock.countmin = getNumber<uint16_t>(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaLootSetMaxCount(lua_State* L)
{
	// loot:setMaxCount(max)
	Loot* loot = getUserdata<Loot>(L, 1);
	if (loot) {
		loot->lootBlock.countmax = getNumber<uint16_t>(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaLootSetActionId(lua_State* L)
{
	// loot:setActionId(actionid)
	Loot* loot = getUserdata<Loot>(L, 1);
	if (loot) {
		loot->lootBlock.actionId = getNumber<uint32_t>(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaLootSetDescription(lua_State* L)
{
	// loot:setDescription(desc)
	Loot* loot = getUserdata<Loot>(L, 1);
	if (loot) {
		loot->lootBlock.text = getString(L, 2);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaLootAddChildLoot(lua_State* L)
{
	// loot:addChildLoot(loot)
	Loot* loot = getUserdata<Loot>(L, 1);
	if (loot) {
		Loot* childLoot = getUserdata<Loot>(L, 2);
		if (childLoot) {
			loot->lootBlock.childLoot.push_back(childLoot->lootBlock);
			pushBoolean(L, true);
		} else {
			pushBoolean(L, false);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Skill (custom)

int LuaScriptInterface::luaCreateCustomSkill(lua_State* L)
{
	// Skill(level = 1, [ max = 0, [ formula = FormulaType::EXPONENTIAL, [ multiplier = 1.0, [ difficulty = 50, [ threshold = 10]]]]]])
	// return type is userdata

	auto level = (isNumber(L, 2)) ? getNumber<uint16_t>(L, 2) : 1;
	auto max = (isNumber(L, 3)) ? getNumber<uint16_t>(L, 3) : 0;
	auto formula = (isNumber(L, 4)) ? getNumber<FormulaType>(L, 4) : FormulaType::EXPONENTIAL;
	auto multiplier = (isNumber(L, 5)) ? getNumber<float>(L, 5) : 1.0;
	auto difficulty = (isNumber(L, 6)) ? getNumber<float>(L, 6) : 10;
	auto threshold = (isNumber(L, 7)) ? getNumber<float>(L, 7) : 50;

	// note: the factory method handles the params in a different order than our lua constructor
	auto skill = Components::Skills::CustomSkill::make_skill(level, formula, max, multiplier, difficulty, threshold);
	pushSharedPtr(L, skill);
	setMetatable(L, -1, "Skill");

	return 1;
}

int LuaScriptInterface::luaDeleteCustomSkill(lua_State* L)
{
	// for lua's garbage collector
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		skill.reset();
	}

	return 1;
}

int LuaScriptInterface::luaCustomSkillGetLevel(lua_State* L)
{
	// skill:level(include_bonus = true)
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		auto include_bonus = (isBoolean(L, 2)) ? getBoolean(L, 2) : true;
		lua_pushinteger(L, skill->level(include_bonus));
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillAddLevels(lua_State* L)
{
	// skill:addLevels(levels)
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		if (isNumber(L, 2))
		{
			auto levels = getNumber<uint16_t>(L, 2);
			pushBoolean(L, skill->addLevels(levels));
			return 1;
		}
		BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
		reportErrorFunc(L, "levels argument must be a number");
		pushBoolean(L, false);
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillSubtractLevels(lua_State* L)
{
	// skill:removeLevels(levels)
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		if (isNumber(L, 2))
		{
			auto levels = getNumber<uint16_t>(L, 2);
			pushBoolean(L, skill->removeLevels(levels));
			return 1;
		}
		BlackTek::Console::Script::Warn("{}: 'levels' argument must be a number", __FUNCTION__);
		reportErrorFunc(L, "levels argument must be a number");
		pushBoolean(L, false);
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillClearLevels(lua_State* L)
{
	// skill:clearLevels() -- resets to 1 not 0
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		auto include_bonus = (isBoolean(L, 2)) ? getBoolean(L, 2) : true;
		skill->clearLevels(include_bonus);
		pushBoolean(L, true);
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillGetBonusLevel(lua_State* L)
{
	// skill:getBonusLevels()
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		lua_pushinteger(L, skill->bonus());
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillAddBonusLevels(lua_State* L)
{
	// skill:addBonusLevels(levels)
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		if (isNumber(L, 2))
		{
			auto levels = getNumber<uint16_t>(L, 2);
			pushBoolean(L, skill->addBonusLevels(levels));
			return 1;
		}
		pushBoolean(L, false);
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillSubtractBonusLevels(lua_State* L)
{
	// skill:removeBonusLevels(levels)
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		if (isNumber(L, 2))
		{
			auto levels = getNumber<uint16_t>(L, 2);
			pushBoolean(L, skill->removeBonusLevels(levels));
			return 1;
		}
		pushBoolean(L, false);
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillClearBonus(lua_State* L)
{
	// skill:clearBonusLevels() -- resets to 0 not 1
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		skill->setBonus(0);
		pushBoolean(L, true);
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillGetPoints(lua_State* L)
{
	// skill:points()
	// skill:getPoints()
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		lua_pushinteger(L, skill->points());
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillAddPoints(lua_State* L)
{
	// skill:addPoints(points)
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		if (isNumber(L, 2))
		{
			auto points = getNumber<uint32_t>(L, 2);
			pushBoolean(L, skill->addPoints(points));
			return 1;
		}
		pushBoolean(L, false);
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillSubtractPoints(lua_State* L)
{
	// skill:removePoints(points)
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		if (isNumber(L, 2))
		{
			auto points = getNumber<uint32_t>(L, 2);
			pushBoolean(L, skill->removePoints(points));
			return 1;
		}
		pushBoolean(L, false);
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillClearPoints(lua_State* L)
{
	// skill:clearPoints() -- sets current points to 0 for current level
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		skill->clearPoints();
		pushBoolean(L, true);
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillGetPointsForLevel(lua_State* L)
{
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		lua_pushinteger(L, skill->needed());
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillGetMaxLevel(lua_State* L)
{
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		lua_pushinteger(L, skill->max());
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaCustomSkillGetPercentToLevel(lua_State* L)
{
	if (auto& skill = getSharedPtr<CustomSkill>(L, 1))
	{
		lua_pushnumber(L, skill->percent());
		return 1;
	}
	lua_pushnil(L);
	return 1;
}

// Party
int32_t LuaScriptInterface::luaPartyCreate(lua_State* L)
{
	// Party(userdata)
	const auto& player = getSharedPtr<Player>(L, 2);
	if (!player) {
		lua_pushnil(L);
		return 1;
	}

	auto party = player->getParty();
	if (!party) {
		party = Party::make(player);
		player->setParty(party->getId());
		g_game.updatePlayerShield(player);
		player->sendCreatureSkull(player);
		pushSharedPtr(L, party);
		setMetatable(L, -1, "Party");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyDisband(lua_State* L)
{
	// party:disband()
	const auto party = getSharedPtr<Party>(L, 1);
	if (party)
	{
		party->disband();
		pushBoolean(L, not party->getLeader());
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyGetLeader(lua_State* L)
{
	// party:getLeader()
	const auto& party = getSharedPtr<Party>(L, 1);
	if (!party) {
		lua_pushnil(L);
		return 1;
	}

	if (const auto leader = party->getLeader()) {
		pushSharedPtr(L, leader);
		setMetatable(L, -1, "Player");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartySetLeader(lua_State* L)
{
	// party:setLeader(player)
	const auto& player = getPlayer(L, 2);
	const auto& party = getSharedPtr<Party>(L, 1);
	if (party && player) {
		pushBoolean(L, party->passPartyLeadership(player, true));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyGetMembers(lua_State* L)
{
	// party:getMembers()
	const auto& party = getSharedPtr<Party>(L, 1);
	if (!party) {
		lua_pushnil(L);
		return 1;
	}

	int index = 0;
	lua_createtable(L, party->getMemberCount(), 0);
	for (const auto& player : party->getMembers()) {
		pushSharedPtr(L, player);
		setMetatable(L, -1, "Player");
		lua_rawseti(L, -2, ++index);
	}
	return 1;
}

int LuaScriptInterface::luaPartyGetMemberCount(lua_State* L)
{
	// party:getMemberCount()
	const auto& party = getSharedPtr<Party>(L, 1);
	if (party) {
		lua_pushinteger(L, party->getMemberCount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyGetInvitees(lua_State* L)
{
	// party:getInvitees()
	if (const auto& party = getSharedPtr<Party>(L, 1)) {
		lua_createtable(L, party->getInvitationCount(), 0);

		int index = 0;
		for (const auto& player : party->getInvitees()) {
			pushSharedPtr(L, player);
			setMetatable(L, -1, "Player");
			lua_rawseti(L, -2, ++index);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyGetInviteeCount(lua_State* L)
{
	// party:getInviteeCount()
	const auto& party = getSharedPtr<Party>(L, 1);
	if (party) {
		lua_pushinteger(L, party->getInvitationCount());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyAddInvite(lua_State* L)
{
	// party:addInvite(player)
	const auto& player = getPlayer(L, 2);
	const auto& party = getSharedPtr<Party>(L, 1);
	if (party && player) {
		pushBoolean(L, party->invitePlayer(player));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyRemoveInvite(lua_State* L)
{
	// party:removeInvite(player)
	const auto& player = getPlayer(L, 2);
	const auto& party = getSharedPtr<Party>(L, 1);
	if (party && player) {
		pushBoolean(L, party->removeInvite(player));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyAddMember(lua_State* L)
{
	// party:addMember(player)
	const auto& player = getPlayer(L, 2);
	const auto& party = getSharedPtr<Party>(L, 1);
	if (party && player) {
		pushBoolean(L, party->joinParty(player));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyRemoveMember(lua_State* L)
{
	// party:removeMember(player)
	const auto& player = getPlayer(L, 2);
	const auto& party = getSharedPtr<Party>(L, 1);
	if (party && player) {
		pushBoolean(L, party->leaveParty(player));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyIsSharedExperienceActive(lua_State* L)
{
	// party:isSharedExperienceActive()
	if (const auto& party = getSharedPtr<Party>(L, 1)) {
		pushBoolean(L, party->isSharedExperienceActive());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyIsSharedExperienceEnabled(lua_State* L)
{
	// party:isSharedExperienceEnabled()
	if (const auto& party = getSharedPtr<Party>(L, 1)) {
		pushBoolean(L, party->isSharedExperienceEnabled());
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartyShareExperience(lua_State* L)
{
	// party:shareExperience(experience)
	uint64_t experience = getNumber<uint64_t>(L, 2); // todo : validate experience passed
	if (const auto& party = getSharedPtr<Party>(L, 1)) {
		party->shareExperience(experience);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaPartySetSharedExperience(lua_State* L)
{
	// party:setSharedExperience(active)
	const bool active = getBoolean(L, 2, true);
	if (const auto& party = getSharedPtr<Party>(L, 1)) {
		pushBoolean(L, party->setSharedExperience(party->getLeader(), active));
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// Spells
int LuaScriptInterface::luaSpellCreate(lua_State* L)
{
	// Spell(words, name or id) to get an existing spell
	// Spell(type) ex: Spell(SPELL_INSTANT) or Spell(SPELL_RUNE) to create a new spell
	if (lua_gettop(L) == 1) {
		std::cout << "[Error - Spell::luaSpellCreate] There is no parameter set!" << std::endl;
		lua_pushnil(L);
		return 1;
	}

	SpellType_t spellType = SPELL_UNDEFINED;

	if (isNumber(L, 2)) {
		int32_t id = getNumber<int32_t>(L, 2);
		RuneSpell* rune = g_spells->getRuneSpell(id);

		if (rune) {
			pushUserdata<Spell>(L, rune);
			setWeakMetatable(L, -1, "Spell");
			return 1;
		}

		spellType = static_cast<SpellType_t>(id);
	} else if (isString(L, 2)) {
		std::string arg = getString(L, 2);
		InstantSpell* instant = g_spells->getInstantSpellByName(arg);
		if (instant) {
			pushUserdata<Spell>(L, instant);
			setWeakMetatable(L, -1, "Spell");
			return 1;
		}
		instant = g_spells->getInstantSpell(arg);
		if (instant) {
			pushUserdata<Spell>(L, instant);
			setWeakMetatable(L, -1, "Spell");
			return 1;
		}
		RuneSpell* rune = g_spells->getRuneSpellByName(arg);
		if (rune) {
			pushUserdata<Spell>(L, rune);
			setWeakMetatable(L, -1, "Spell");
			return 1;
		}

		std::string tmp = asLowerCaseString(arg);
		if (tmp == "instant") {
			spellType = SPELL_INSTANT;
		} else if (tmp == "rune") {
			spellType = SPELL_RUNE;
		}
	}

	if (spellType == SPELL_INSTANT) {
		InstantSpell* spell = new InstantSpell(getScriptEnv()->getScriptInterface());
		spell->fromLua = true;
		pushUserdata<Spell>(L, spell);
		setMetatable(L, -1, "Spell");
		spell->spellType = SPELL_INSTANT;
		return 1;
	} else if (spellType == SPELL_RUNE) {
		RuneSpell* spell = new RuneSpell(getScriptEnv()->getScriptInterface());
		spell->fromLua = true;
		pushUserdata<Spell>(L, spell);
		setMetatable(L, -1, "Spell");
		spell->spellType = SPELL_RUNE;
		return 1;
	}

	lua_pushnil(L);
	return 1;
}

int LuaScriptInterface::luaSpellOnCastSpell(lua_State* L)
{
	// spell:onCastSpell(callback)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (spell->spellType == SPELL_INSTANT) {
			InstantSpell* instant = dynamic_cast<InstantSpell*>(getUserdata<Spell>(L, 1));
			if (!instant->loadCallback()) {
				pushBoolean(L, false);
				return 1;
			}
			instant->scripted = true;
			pushBoolean(L, true);
		} else if (spell->spellType == SPELL_RUNE) {
			RuneSpell* rune = dynamic_cast<RuneSpell*>(getUserdata<Spell>(L, 1));
			if (!rune->loadCallback()) {
				pushBoolean(L, false);
				return 1;
			}
			rune->scripted = true;
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellRegister(lua_State* L)
{
	// spell:register()
	Spell** spellPtr = static_cast<Spell**>(luaL_testudata(L, 1, "Spell"));
	if (spellPtr and *spellPtr)
	{
		Spell* spell = *spellPtr;
		if (spell->spellType == SPELL_INSTANT) {
			InstantSpell* instant = dynamic_cast<InstantSpell*>(spell);
			if (not instant or not instant->isScripted())
			{
				pushBoolean(L, false);
				return 1;
			}
			*spellPtr = nullptr;
			pushBoolean(L, g_spells->registerInstantLuaEvent(instant));
		} else if (spell->spellType == SPELL_RUNE) {
			RuneSpell* rune = dynamic_cast<RuneSpell*>(spell);
			if (not rune)
			{
				pushBoolean(L, false);
				return 1;
			}
			if (rune->getMagicLevel() != 0 || rune->getLevel() != 0) {
				//Change information in the ItemType to get accurate description
				ItemType& iType = Item::items.getItemType(rune->getRuneItemId());
				iType.name = rune->getName();
				iType.runeMagLevel = rune->getMagicLevel();
				iType.runeLevel = rune->getLevel();
				iType.charges = rune->getCharges();
			}
			if (not rune->isScripted())
			{
				pushBoolean(L, false);
				return 1;
			}
			*spellPtr = nullptr;
			pushBoolean(L, g_spells->registerRuneLuaEvent(rune));
		}
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellName(lua_State* L)
{
	// spell:name(name)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushString(L, spell->getName());
		} else {
			spell->setName(getString(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellId(lua_State* L)
{
	// spell:id(id)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getId());
		} else {
			spell->setId(getNumber<uint8_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellGroup(lua_State* L)
{
	// spell:group(primaryGroup[, secondaryGroup])
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getGroup());
			lua_pushinteger(L, spell->getSecondaryGroup());
			return 2;
		} else if (lua_gettop(L) == 2) {
			SpellGroup_t group = getNumber<SpellGroup_t>(L, 2);
			if (group) {
				spell->setGroup(group);
				pushBoolean(L, true);
			} else if (isString(L, 2)) {
				group = stringToSpellGroup(getString(L, 2));
				if (group != SPELLGROUP_UNKNOWN) {
					spell->setGroup(group);
				} else {
					std::cout << "[Warning - Spell::group] Unknown group: " << getString(L, 2) << std::endl;
					pushBoolean(L, false);
					return 1;
				}
				pushBoolean(L, true);
			} else {
				std::cout << "[Warning - Spell::group] Unknown group: " << getString(L, 2) << std::endl;
				pushBoolean(L, false);
				return 1;
			}
		} else {
			SpellGroup_t primaryGroup = getNumber<SpellGroup_t>(L, 2);
			SpellGroup_t secondaryGroup = getNumber<SpellGroup_t>(L, 3);
			if (primaryGroup && secondaryGroup) {
				spell->setGroup(primaryGroup);
				spell->setSecondaryGroup(secondaryGroup);
				pushBoolean(L, true);
			} else if (isString(L, 2) && isString(L, 3)) {
				primaryGroup = stringToSpellGroup(getString(L, 2));
				if (primaryGroup != SPELLGROUP_UNKNOWN) {
					spell->setGroup(primaryGroup);
				} else {
					std::cout << "[Warning - Spell::group] Unknown primaryGroup: " << getString(L, 2) << std::endl;
					pushBoolean(L, false);
					return 1;
				}
				secondaryGroup = stringToSpellGroup(getString(L, 3));
				if (secondaryGroup != SPELLGROUP_UNKNOWN) {
					spell->setSecondaryGroup(secondaryGroup);
				} else {
					std::cout << "[Warning - Spell::group] Unknown secondaryGroup: " << getString(L, 3) << std::endl;
					pushBoolean(L, false);
					return 1;
				}
				pushBoolean(L, true);
			} else {
				std::cout << "[Warning - Spell::group] Unknown primaryGroup: " << getString(L, 2) << " or secondaryGroup: " << getString(L, 3) << std::endl;
				pushBoolean(L, false);
				return 1;
			}
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellCooldown(lua_State* L)
{
	// spell:cooldown(cooldown)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getCooldown());
		} else {
			spell->setCooldown(getNumber<uint32_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellGroupCooldown(lua_State* L)
{
	// spell:groupCooldown(primaryGroupCd[, secondaryGroupCd])
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getGroupCooldown());
			lua_pushinteger(L, spell->getSecondaryCooldown());
			return 2;
		} else if (lua_gettop(L) == 2) {
			spell->setGroupCooldown(getNumber<uint32_t>(L, 2));
			pushBoolean(L, true);
		} else {
			spell->setGroupCooldown(getNumber<uint32_t>(L, 2));
			spell->setSecondaryCooldown(getNumber<uint32_t>(L, 3));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellLevel(lua_State* L)
{
	// spell:level(lvl)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getLevel());
		} else {
			spell->setLevel(getNumber<uint32_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellMagicLevel(lua_State* L)
{
	// spell:magicLevel(lvl)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getMagicLevel());
		} else {
			spell->setMagicLevel(getNumber<uint32_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellMana(lua_State* L)
{
	// spell:mana(mana)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getMana());
		} else {
			spell->setMana(getNumber<uint32_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellManaPercent(lua_State* L)
{
	// spell:manaPercent(percent)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getManaPercent());
		} else {
			spell->setManaPercent(getNumber<uint32_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellSoul(lua_State* L)
{
	// spell:soul(soul)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getSoulCost());
		} else {
			spell->setSoulCost(getNumber<uint32_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellRange(lua_State* L)
{
	// spell:range(range)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getRange());
		} else {
			spell->setRange(getNumber<int32_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellPremium(lua_State* L)
{
	// spell:isPremium(bool)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->isPremium());
		} else {
			spell->setPremium(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellEnabled(lua_State* L)
{
	// spell:isEnabled(bool)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->isEnabled());
		} else {
			spell->setEnabled(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellNeedTarget(lua_State* L)
{
	// spell:needTarget(bool)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getNeedTarget());
		} else {
			spell->setNeedTarget(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellNeedWeapon(lua_State* L)
{
	// spell:needWeapon(bool)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getNeedWeapon());
		} else {
			spell->setNeedWeapon(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellNeedLearn(lua_State* L)
{
	// spell:needLearn(bool)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getNeedLearn());
		} else {
			spell->setNeedLearn(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellSelfTarget(lua_State* L)
{
	// spell:isSelfTarget(bool)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getSelfTarget());
		} else {
			spell->setSelfTarget(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellBlocking(lua_State* L)
{
	// spell:isBlocking(blockingSolid, blockingCreature)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getBlockingSolid());
			pushBoolean(L, spell->getBlockingCreature());
			return 2;
		} else {
			spell->setBlockingSolid(getBoolean(L, 2));
			spell->setBlockingCreature(getBoolean(L, 3));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellAggressive(lua_State* L)
{
	// spell:isAggressive(bool)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getAggressive());
		} else {
			spell->setAggressive(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellPzLock(lua_State* L)
{
	// spell:isPzLock(bool)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (spell) {
		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getPzLock());
		} else {
			spell->setPzLock(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaSpellVocation(lua_State* L)
{
	// spell:vocation(vocation)
	Spell* spell = getUserdata<Spell>(L, 1);
	if (!spell) {
		lua_pushnil(L);
		return 1;
	}

	if (lua_gettop(L) == 1) {
		lua_createtable(L, 0, 0);
		int i = 0;
		for (const auto& voc : spell->getVocMap())
		{
			if (const Vocation* vocation = g_vocations.getVocation(voc.first))
			{
				pushString(L, vocation->getVocName());
				lua_rawseti(L, -2, ++i);
			}
		}
	} else {
		int parameters = lua_gettop(L) - 1; // - 1 because self is a parameter aswell, which we want to skip ofc
		for (int i = 0; i < parameters; ++i) {
			std::string vocData = getString(L, 2 + i);
			auto vocParts = explodeString(vocData, ";");

			std::string name = std::string(vocParts[0]);
			bool description = false;

			if (vocParts.size() > 1) {
				description = booleanString(vocParts[1]);
			}

			const int32_t vocId = g_vocations.getVocationId(name);
			if (vocId != -1)
			{
				spell->addVocMap(vocId, description);
			}
			else
			{
				BlackTek::Console::Warn("[LuaScriptInterface::luaSpellVocation] Unknown vocation '{}'", name);
			}
		}
		pushBoolean(L, true);
	}
	return 1;
}

// only for InstantSpells
int LuaScriptInterface::luaSpellWords(lua_State* L)
{
	// spell:words(words[, separator = ""])
	InstantSpell* spell = dynamic_cast<InstantSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_INSTANT, it means that this actually is no InstantSpell, so we return nil
		if (spell->spellType != SPELL_INSTANT) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			pushString(L, spell->getWords());
			pushString(L, spell->getSeparator());
			return 2;
		} else {
			std::string sep = "";
			if (lua_gettop(L) == 3) {
				sep = getString(L, 3);
			}
			spell->setWords(getString(L, 2));
			spell->setSeparator(sep);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for InstantSpells
int LuaScriptInterface::luaSpellNeedDirection(lua_State* L)
{
	// spell:needDirection(bool)
	InstantSpell* spell = dynamic_cast<InstantSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_INSTANT, it means that this actually is no InstantSpell, so we return nil
		if (spell->spellType != SPELL_INSTANT) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getNeedDirection());
		} else {
			spell->setNeedDirection(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for InstantSpells
int LuaScriptInterface::luaSpellHasParams(lua_State* L)
{
	// spell:hasParams(bool)
	InstantSpell* spell = dynamic_cast<InstantSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_INSTANT, it means that this actually is no InstantSpell, so we return nil
		if (spell->spellType != SPELL_INSTANT) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getHasParam());
		} else {
			spell->setHasParam(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for InstantSpells
int LuaScriptInterface::luaSpellHasPlayerNameParam(lua_State* L)
{
	// spell:hasPlayerNameParam(bool)
	InstantSpell* spell = dynamic_cast<InstantSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_INSTANT, it means that this actually is no InstantSpell, so we return nil
		if (spell->spellType != SPELL_INSTANT) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getHasPlayerNameParam());
		} else {
			spell->setHasPlayerNameParam(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for InstantSpells
int LuaScriptInterface::luaSpellNeedCasterTargetOrDirection(lua_State* L)
{
	// spell:needCasterTargetOrDirection(bool)
	InstantSpell* spell = dynamic_cast<InstantSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_INSTANT, it means that this actually is no InstantSpell, so we return nil
		if (spell->spellType != SPELL_INSTANT) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getNeedCasterTargetOrDirection());
		} else {
			spell->setNeedCasterTargetOrDirection(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for InstantSpells
int LuaScriptInterface::luaSpellIsBlockingWalls(lua_State* L)
{
	// spell:blockWalls(bool)
	InstantSpell* spell = dynamic_cast<InstantSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_INSTANT, it means that this actually is no InstantSpell, so we return nil
		if (spell->spellType != SPELL_INSTANT) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getBlockWalls());
		} else {
			spell->setBlockWalls(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for RuneSpells
int LuaScriptInterface::luaSpellRuneLevel(lua_State* L)
{
	// spell:runeLevel(level)
	RuneSpell* spell = dynamic_cast<RuneSpell*>(getUserdata<Spell>(L, 1));
	int32_t level = getNumber<int32_t>(L, 2);
	if (spell) {
		// if spell != SPELL_RUNE, it means that this actually is no RuneSpell, so we return nil
		if (spell->spellType != SPELL_RUNE) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getLevel());
		} else {
			spell->setLevel(level);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for RuneSpells
int LuaScriptInterface::luaSpellRuneMagicLevel(lua_State* L)
{
	// spell:runeMagicLevel(magLevel)
	RuneSpell* spell = dynamic_cast<RuneSpell*>(getUserdata<Spell>(L, 1));
	int32_t magLevel = getNumber<int32_t>(L, 2);
	if (spell) {
		// if spell != SPELL_RUNE, it means that this actually is no RuneSpell, so we return nil
		if (spell->spellType != SPELL_RUNE) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getMagicLevel());
		} else {
			spell->setMagicLevel(magLevel);
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for RuneSpells
int LuaScriptInterface::luaSpellRuneId(lua_State* L)
{
	// spell:runeId(id)
	RuneSpell* rune = dynamic_cast<RuneSpell*>(getUserdata<Spell>(L, 1));
	if (rune) {
		// if spell != SPELL_RUNE, it means that this actually is no RuneSpell, so we return nil
		if (rune->spellType != SPELL_RUNE) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, rune->getRuneItemId());
		} else {
			rune->setRuneItemId(getNumber<uint16_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for RuneSpells
int LuaScriptInterface::luaSpellCharges(lua_State* L)
{
	// spell:charges(charges)
	RuneSpell* spell = dynamic_cast<RuneSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_RUNE, it means that this actually is no RuneSpell, so we return nil
		if (spell->spellType != SPELL_RUNE) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			lua_pushinteger(L, spell->getCharges());
		} else {
			spell->setCharges(getNumber<uint32_t>(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for RuneSpells
int LuaScriptInterface::luaSpellAllowFarUse(lua_State* L)
{
	// spell:allowFarUse(bool)
	RuneSpell* spell = dynamic_cast<RuneSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_RUNE, it means that this actually is no RuneSpell, so we return nil
		if (spell->spellType != SPELL_RUNE) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getAllowFarUse());
		} else {
			spell->setAllowFarUse(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for RuneSpells
int LuaScriptInterface::luaSpellBlockWalls(lua_State* L)
{
	// spell:blockWalls(bool)
	RuneSpell* spell = dynamic_cast<RuneSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_RUNE, it means that this actually is no RuneSpell, so we return nil
		if (spell->spellType != SPELL_RUNE) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getCheckLineOfSight());
		} else {
			spell->setCheckLineOfSight(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// only for RuneSpells
int LuaScriptInterface::luaSpellCheckFloor(lua_State* L)
{
	// spell:checkFloor(bool)
	RuneSpell* spell = dynamic_cast<RuneSpell*>(getUserdata<Spell>(L, 1));
	if (spell) {
		// if spell != SPELL_RUNE, it means that this actually is no RuneSpell, so we return nil
		if (spell->spellType != SPELL_RUNE) {
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1) {
			pushBoolean(L, spell->getCheckFloor());
		} else {
			spell->setCheckFloor(getBoolean(L, 2));
			pushBoolean(L, true);
		}
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreateTalkaction(lua_State* L)
{
	// TalkAction(words)
	if (getScriptEnv()->getScriptInterface() != &g_scripts->getScriptInterface()) {
		reportErrorFunc(L, "TalkActions can only be registered in the Scripts interface.");
		lua_pushnil(L);
		return 1;
	}

	TalkAction* talk = new TalkAction(getScriptEnv()->getScriptInterface());
	if (talk) {
		for (int i = 2; i <= lua_gettop(L); i++) {
			talk->setWords(getString(L, i));
		}
		talk->fromLua = true;
		pushUserdata<TalkAction>(L, talk);
		setMetatable(L, -1, "TalkAction");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTalkactionOnSay(lua_State* L)
{
	// talkAction:onSay(callback)
	TalkAction* talk = getUserdata<TalkAction>(L, 1);
	if (talk) {
		if (!talk->loadCallback()) {
			pushBoolean(L, false);
			return 1;
		}
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTalkactionRegister(lua_State* L)
{
	// talkAction:register()
	TalkAction** talkPtr = getRawUserdata<TalkAction>(L, 1);
	if (talkPtr and *talkPtr)
	{
		TalkAction* talk = *talkPtr;
		if (not talk->isScripted())
		{
			pushBoolean(L, false);
			return 1;
		}
		*talkPtr = nullptr;
		pushBoolean(L, g_talkActions->registerLuaEvent(talk));
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTalkactionSeparator(lua_State* L)
{
	// talkAction:separator(sep)
	TalkAction* talk = getUserdata<TalkAction>(L, 1);
	if (talk) {
		talk->setSeparator(getString(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTalkactionAccess(lua_State* L)
{
	// talkAction:access(needAccess = false)
	TalkAction* talk = getUserdata<TalkAction>(L, 1);
	if (talk) {
		talk->setNeedAccess(getBoolean(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaTalkactionAccountType(lua_State* L)
{
	// talkAction:accountType(AccountType_t = ACCOUNT_TYPE_NORMAL)
	TalkAction* talk = getUserdata<TalkAction>(L, 1);
	if (talk) {
		talk->setRequiredAccountType(getNumber<AccountType_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreateCreatureEvent(lua_State* L)
{
	// CreatureEvent(eventName)
	if (getScriptEnv()->getScriptInterface() != &g_scripts->getScriptInterface()) {
		reportErrorFunc(L, "CreatureEvents can only be registered in the Scripts interface.");
		lua_pushnil(L);
		return 1;
	}

	CreatureEvent* creature = new CreatureEvent(getScriptEnv()->getScriptInterface());
	if (creature) {
		creature->setName(getString(L, 2));
		creature->fromLua = true;
		pushUserdata<CreatureEvent>(L, creature);
		setMetatable(L, -1, "CreatureEvent");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureEventType(lua_State* L)
{
	// creatureevent:type(callback)
	CreatureEvent* creature = getUserdata<CreatureEvent>(L, 1);
	if (creature) {
		std::string typeName = getString(L, 2);
		std::string tmpStr = asLowerCaseString(typeName);
		if (tmpStr == "login") {
			creature->setEventType(CREATURE_EVENT_LOGIN);
		} else if (tmpStr == "logout") {
			creature->setEventType(CREATURE_EVENT_LOGOUT);
		} else if (tmpStr == "preparedeath") {
			creature->setEventType(CREATURE_EVENT_PREPAREDEATH);
		} else if (tmpStr == "death") {
			creature->setEventType(CREATURE_EVENT_DEATH);
		} else if (tmpStr == "kill") {
			creature->setEventType(CREATURE_EVENT_KILL);
		} else if (tmpStr == "advance") {
			creature->setEventType(CREATURE_EVENT_ADVANCE);
		} else if (tmpStr == "modalwindow") {
			creature->setEventType(CREATURE_EVENT_MODALWINDOW);
		} else if (tmpStr == "textedit") {
			creature->setEventType(CREATURE_EVENT_TEXTEDIT);
		} else if (tmpStr == "healthchange") {
			creature->setEventType(CREATURE_EVENT_HEALTHCHANGE);
		} else if (tmpStr == "manachange") {
			creature->setEventType(CREATURE_EVENT_MANACHANGE);
		} else if (tmpStr == "extendedopcode") {
			creature->setEventType(CREATURE_EVENT_EXTENDED_OPCODE);
		} else {
			BlackTek::Console::Script::Error("[CreatureEvent::configureLuaEvent] Invalid type for creature event: {}", typeName);
			pushBoolean(L, false);
			return 1;
		}
		creature->setLoaded(true);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureEventRegister(lua_State* L)
{
	// creatureevent:register()
	CreatureEvent** creaturePtr = getRawUserdata<CreatureEvent>(L, 1);
	if (creaturePtr and *creaturePtr)
	{
		CreatureEvent* creature = *creaturePtr;
		if (not creature->isScripted())
		{
			pushBoolean(L, false);
			return 1;
		}
		*creaturePtr = nullptr;
		pushBoolean(L, g_creatureEvents->registerLuaEvent(creature));
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreatureEventOnCallback(lua_State* L)
{
	// creatureevent:onLogin / logout / etc. (callback)
	CreatureEvent* creature = getUserdata<CreatureEvent>(L, 1);
	if (creature) {
		if (!creature->loadCallback()) {
			pushBoolean(L, false);
			return 1;
		}
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaCreateGlobalEvent(lua_State* L)
{
	// GlobalEvent(eventName)
	if (getScriptEnv()->getScriptInterface() != &g_scripts->getScriptInterface()) {
		reportErrorFunc(L, "GlobalEvents can only be registered in the Scripts interface.");
		lua_pushnil(L);
		return 1;
	}

	GlobalEvent* global = new GlobalEvent(getScriptEnv()->getScriptInterface());
	if (global) {
		global->setName(getString(L, 2));
		global->setEventType(GLOBALEVENT_NONE);
		global->fromLua = true;
		pushUserdata<GlobalEvent>(L, global);
		setMetatable(L, -1, "GlobalEvent");
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGlobalEventType(lua_State* L)
{
	// globalevent:type(callback)
	GlobalEvent* global = getUserdata<GlobalEvent>(L, 1);
	if (global) {
		std::string typeName = getString(L, 2);
		std::string tmpStr = asLowerCaseString(typeName);
		if (tmpStr == "startup") {
			global->setEventType(GLOBALEVENT_STARTUP);
		} else if (tmpStr == "shutdown") {
			global->setEventType(GLOBALEVENT_SHUTDOWN);
		} else if (tmpStr == "record") {
			global->setEventType(GLOBALEVENT_RECORD);
		} else if (tmpStr == "save") {
			global->setEventType(GLOBALEVENT_SAVE);
		} else {
			BlackTek::Console::Script::Error("[GlobalEvent::configureLuaEvent] Invalid type for global event: {}", typeName);
			pushBoolean(L, false);
			return 1;
		}
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGlobalEventRegister(lua_State* L)
{
	// globalevent:register()
	GlobalEvent** globalPtr = getRawUserdata<GlobalEvent>(L, 1);
	if (globalPtr and *globalPtr)
	{
		GlobalEvent* globalevent = *globalPtr;
		if (not globalevent->isScripted())
		{
			pushBoolean(L, false);
			return 1;
		}

		if (globalevent->getEventType() == GLOBALEVENT_NONE and globalevent->getInterval() == 0)
		{
			std::cout << "[Error - LuaScriptInterface::luaGlobalEventRegister] No interval for globalevent with name " << globalevent->getName() << std::endl;
			pushBoolean(L, false);
			return 1;
		}

		*globalPtr = nullptr;
		pushBoolean(L, g_globalEvents->registerLuaEvent(globalevent));
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGlobalEventOnCallback(lua_State* L)
{
	// globalevent:onThink / record / etc. (callback)
	GlobalEvent* globalevent = getUserdata<GlobalEvent>(L, 1);
	if (globalevent) {
		if (!globalevent->loadCallback()) {
			pushBoolean(L, false);
			return 1;
		}
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGlobalEventTime(lua_State* L)
{
	// globalevent:time(time)
	GlobalEvent* globalevent = getUserdata<GlobalEvent>(L, 1);
	if (globalevent) {
		std::string timer = getString(L, 2);
		std::vector<int32_t> params = vectorAtoi(explodeString(timer, ":"));
		if (params.empty())
		{
			BlackTek::Console::Error("[GlobalEvent::configureEvent] Invalid time \"{}\" for globalevent with name: {}", timer, globalevent->getName());
			pushBoolean(L, false);
			return 1;
		}

		int32_t hour = params.front();
		if (hour < 0 || hour > 23) {
			std::cout << "[Error - GlobalEvent::configureEvent] Invalid hour \"" << timer << "\" for globalevent with name: " << globalevent->getName() << std::endl;
			pushBoolean(L, false);
			return 1;
		}

		globalevent->setInterval(hour << 16);

		int32_t min = 0;
		int32_t sec = 0;
		if (params.size() > 1) {
			min = params[1];
			if (min < 0 || min > 59) {
				std::cout << "[Error - GlobalEvent::configureEvent] Invalid minute \"" << timer << "\" for globalevent with name: " << globalevent->getName() << std::endl;
				pushBoolean(L, false);
				return 1;
			}

			if (params.size() > 2) {
				sec = params[2];
				if (sec < 0 || sec > 59) {
					std::cout << "[Error - GlobalEvent::configureEvent] Invalid second \"" << timer << "\" for globalevent with name: " << globalevent->getName() << std::endl;
					pushBoolean(L, false);
					return 1;
				}
			}
		}

		time_t current_time = time(nullptr);
		tm* timeinfo = localtime(&current_time);
		timeinfo->tm_hour = hour;
		timeinfo->tm_min = min;
		timeinfo->tm_sec = sec;

		time_t difference = static_cast<time_t>(difftime(mktime(timeinfo), current_time));
		if (difference < 0) {
			difference += 86400;
		}

		globalevent->setNextExecution(current_time + difference);
		globalevent->setEventType(GLOBALEVENT_TIMER);
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaGlobalEventInterval(lua_State* L)
{
	// globalevent:interval(interval)
	GlobalEvent* globalevent = getUserdata<GlobalEvent>(L, 1);
	if (globalevent) {
		globalevent->setInterval(getNumber<uint32_t>(L, 2));
		globalevent->setNextExecution(OTSYS_TIME() + getNumber<uint32_t>(L, 2));
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

// ItemEvent
namespace
{
	std::optional<BlackTek::ItemEvents::HookType> LuaItemEventParseHookType(const std::string& name)
	{
		if (name == "use")
			return BlackTek::ItemEvents::HookType::OnUse;
		if (name == "useasweapon" or name == "useweapon")
			return BlackTek::ItemEvents::HookType::OnUseAsWeapon;
		if (name == "equip")
			return BlackTek::ItemEvents::HookType::OnEquip;
		if (name == "deequip")
			return BlackTek::ItemEvents::HookType::OnDeEquip;
		if (name == "stepon")
			return BlackTek::ItemEvents::HookType::OnStepOn;
		if (name == "stepoff")
			return BlackTek::ItemEvents::HookType::OnStepOff;
		if (name == "additem")
			return BlackTek::ItemEvents::HookType::OnAddItem;
		if (name == "removeitem")
			return BlackTek::ItemEvents::HookType::OnRemoveItem;

		return std::nullopt;
	}

	std::optional<uint32_t> LuaItemEventParseSlot(const std::string& name)
	{
		if (name == "head")
			return SLOTP_HEAD;
		if (name == "necklace")
			return SLOTP_NECKLACE;
		if (name == "backpack")
			return SLOTP_BACKPACK;
		if (name == "armor" or name == "body")
			return SLOTP_ARMOR;
		if (name == "right-hand")
			return SLOTP_RIGHT;
		if (name == "left-hand")
			return SLOTP_LEFT;
		if (name == "hand" or name == "shield")
			return SLOTP_RIGHT | SLOTP_LEFT;
		if (name == "legs")
			return SLOTP_LEGS;
		if (name == "feet")
			return SLOTP_FEET;
		if (name == "ring")
			return SLOTP_RING;
		if (name == "ammo")
			return SLOTP_AMMO;

		return std::nullopt;
	}

	std::optional<CombatType_t> LuaItemEventParseElement(const std::string& name)
	{
		if (name == "earth")
			return COMBAT_EARTHDAMAGE;
		if (name == "ice")
			return COMBAT_ICEDAMAGE;
		if (name == "energy")
			return COMBAT_ENERGYDAMAGE;
		if (name == "fire")
			return COMBAT_FIREDAMAGE;
		if (name == "death")
			return COMBAT_DEATHDAMAGE;
		if (name == "holy")
			return COMBAT_HOLYDAMAGE;

		return std::nullopt;
	}

	std::optional<Ammo_t> LuaItemEventParseAmmoType(const std::string& name)
	{
		if (name == "arrow")
			return AMMO_ARROW;
		if (name == "bolt")
			return AMMO_BOLT;

		return std::nullopt;
	}

	std::optional<WeaponAction_t> LuaItemEventParseAction(const std::string& name)
	{
		if (name == "removecount")
			return WEAPONACTION_REMOVECOUNT;
		if (name == "removecharge")
			return WEAPONACTION_REMOVECHARGE;
		if (name == "move")
			return WEAPONACTION_MOVE;

		return std::nullopt;
	}

	void LuaItemEventAppendNumbers(lua_State* L, int32_t fieldArg, std::vector<uint16_t>& out)
	{
		if (lua_istable(L, fieldArg))
		{
			auto len = lua_rawlen(L, fieldArg);

			for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
			{
				lua_rawgeti(L, fieldArg, i);

				if (lua_isnumber(L, -1))
					out.push_back(static_cast<uint16_t>(lua_tonumber(L, -1)));

				lua_pop(L, 1);
			}
		}
		else if (lua_isnumber(L, fieldArg))
		{
			out.push_back(static_cast<uint16_t>(lua_tonumber(L, fieldArg)));
		}
	}

	void LuaItemEventApplyTable(lua_State* L, ItemEvent& itemEvent, int32_t tableArg)
	{
		lua_getfield(L, tableArg, "type");
		if (lua_isstring(L, -1))
		{
			std::string tmpStr = asLowerCaseString(lua_tostring(L, -1));
			auto hook = LuaItemEventParseHookType(tmpStr);

			if (hook)
				itemEvent.hook = *hook;
			else
				BlackTek::Console::Script::Warn("LuaScriptInterface::luaCreateItemEvent: No valid event name {}", tmpStr);
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "weaponType");
		if (lua_isnumber(L, -1))
		{
			itemEvent.hook = BlackTek::ItemEvents::HookType::OnUseAsWeapon;

			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->weaponType = LuaScriptInterface::getNumber<WeaponType_t>(L, lua_gettop(L));
			itemEvent.weaponConfig->weaponTypeSet = true;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "id");
		LuaItemEventAppendNumbers(L, lua_gettop(L), itemEvent.itemIds);
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "aid");
		LuaItemEventAppendNumbers(L, lua_gettop(L), itemEvent.actionIds);
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "uid");
		LuaItemEventAppendNumbers(L, lua_gettop(L), itemEvent.uniqueIds);
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "position");
		if (lua_istable(L, -1) and lua_rawlen(L, -1) > 0)
		{
			auto len = lua_rawlen(L, -1);
			int positionsIdx = lua_gettop(L);

			for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
			{
				lua_rawgeti(L, positionsIdx, i);
				itemEvent.positions.push_back(LuaScriptInterface::getPosition(L, lua_gettop(L)));
				lua_pop(L, 1);
			}
		}
		else if (not lua_isnil(L, -1))
		{
			itemEvent.positions.push_back(LuaScriptInterface::getPosition(L, lua_gettop(L)));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "allowFarUse");
		if (lua_isboolean(L, -1))
			itemEvent.allowFarUse = lua_toboolean(L, -1) != 0;
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "blockWalls");
		if (lua_isboolean(L, -1))
			itemEvent.checkLineOfSight = lua_toboolean(L, -1) != 0;
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "checkFloor");
		if (lua_isboolean(L, -1))
			itemEvent.checkFloor = lua_toboolean(L, -1) != 0;
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "level");
		if (lua_isnumber(L, -1))
		{
			itemEvent.requiredLevel = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
			itemEvent.wieldInfo |= WIELDINFO_LEVEL;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "magicLevel");
		if (lua_isnumber(L, -1))
		{
			itemEvent.requiredMagicLevel = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
			itemEvent.wieldInfo |= WIELDINFO_MAGLV;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "slot");
		if (lua_isstring(L, -1))
		{
			std::string slotName = asLowerCaseString(lua_tostring(L, -1));
			auto slot = LuaItemEventParseSlot(slotName);

			if (slot)
				itemEvent.slot = *slot;
			else
				BlackTek::Console::Script::Warn("LuaScriptInterface::luaCreateItemEvent: Unknown slot type {}", slotName);
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "premium");
		if (lua_isboolean(L, -1))
		{
			itemEvent.premium = lua_toboolean(L, -1) != 0;
			itemEvent.wieldInfo |= WIELDINFO_PREMIUM;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "tileItem");
		if (lua_isboolean(L, -1))
			itemEvent.tileItem = lua_toboolean(L, -1) != 0;
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "vocation");
		if (lua_istable(L, -1))
		{
			auto len = lua_rawlen(L, -1);
			int vocationIdx = lua_gettop(L);

			for (lua_Integer i = 1; i <= static_cast<lua_Integer>(len); ++i)
			{
				lua_rawgeti(L, vocationIdx, i);

				if (lua_isstring(L, -1))
				{
					std::string vocName = lua_tostring(L, -1);
					itemEvent.addVocEquipMap(vocName);
					itemEvent.wieldInfo |= WIELDINFO_VOCREQ;

					std::string tmp = asLowerCaseString(vocName) + "s";

					if (itemEvent.vocationString.empty())
						itemEvent.vocationString = tmp;
					else
						itemEvent.vocationString += (i == static_cast<lua_Integer>(len) ? " and " : ", ") + tmp;
				}

				lua_pop(L, 1);
			}
		}
		else if (lua_isstring(L, -1))
		{
			std::string vocName = lua_tostring(L, -1);
			itemEvent.addVocEquipMap(vocName);
			itemEvent.wieldInfo |= WIELDINFO_VOCREQ;
			itemEvent.vocationString = asLowerCaseString(vocName) + "s";
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "attack");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->attack = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
			itemEvent.weaponConfig->attackSet = true;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "defense");
		if (lua_istable(L, -1) and lua_rawlen(L, -1) >= 2)
		{
			int defenseIdx = lua_gettop(L);

			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			lua_rawgeti(L, defenseIdx, 1);
			itemEvent.weaponConfig->defense = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
			lua_pop(L, 1);

			lua_rawgeti(L, defenseIdx, 2);
			itemEvent.weaponConfig->extraDefense = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
			lua_pop(L, 1);

			itemEvent.weaponConfig->defenseSet = true;
		}
		else if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->defense = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
			itemEvent.weaponConfig->defenseSet = true;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "range");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->range = LuaScriptInterface::getNumber<uint8_t>(L, lua_gettop(L));
			itemEvent.weaponConfig->rangeSet = true;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "element");
		if (lua_isnumber(L, -1) or lua_isstring(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			if (not itemEvent.weaponConfig->combat)
				itemEvent.weaponConfig->combat = BlackTek::g_combat_registry.Create();

			if (lua_isnumber(L, -1))
			{
				itemEvent.weaponConfig->combat->SetDamageType(static_cast<uint16_t>(LuaScriptInterface::getNumber<CombatType_t>(L, lua_gettop(L))));
			}
			else
			{
				std::string element = lua_tostring(L, -1);
				auto parsed = LuaItemEventParseElement(asLowerCaseString(element));

				if (parsed)
					itemEvent.weaponConfig->combat->SetDamageType(static_cast<uint16_t>(*parsed));
				else
					BlackTek::Console::Script::Warn("LuaScriptInterface::luaCreateItemEvent: Type \"{}\" does not exist.", element);
			}
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "mana");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->mana = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "manaPercent");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->manaPercent = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "health");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->health = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "healthPercent");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->healthPercent = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "soul");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->soul = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "breakChance");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->breakChance = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "hitChance");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->hitChance = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "maxHitChance");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->maxHitChance = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "wieldUnproperly");
		if (lua_isboolean(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->wieldUnproperly = lua_toboolean(L, -1) != 0;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "charges");
		if (lua_istable(L, -1) and lua_rawlen(L, -1) >= 2)
		{
			int chargesIdx = lua_gettop(L);

			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			lua_rawgeti(L, chargesIdx, 1);
			itemEvent.weaponConfig->charges = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
			lua_pop(L, 1);

			lua_rawgeti(L, chargesIdx, 2);
			itemEvent.weaponConfig->showCharges = lua_toboolean(L, lua_gettop(L)) != 0;
			lua_pop(L, 1);

			itemEvent.weaponConfig->chargesSet = true;
		}
		else if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->charges = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
			itemEvent.weaponConfig->chargesSet = true;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "duration");
		if (lua_istable(L, -1) and lua_rawlen(L, -1) >= 2)
		{
			int durationIdx = lua_gettop(L);

			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			lua_rawgeti(L, durationIdx, 1);
			itemEvent.weaponConfig->duration = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
			lua_pop(L, 1);

			lua_rawgeti(L, durationIdx, 2);
			itemEvent.weaponConfig->showDuration = lua_toboolean(L, lua_gettop(L)) != 0;
			lua_pop(L, 1);

			itemEvent.weaponConfig->durationSet = true;
		}
		else if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->duration = LuaScriptInterface::getNumber<uint32_t>(L, lua_gettop(L));
			itemEvent.weaponConfig->durationSet = true;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "decayTo");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->decayTo = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
			itemEvent.weaponConfig->decayToSet = true;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "transformEquipTo");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->transformEquipTo = LuaScriptInterface::getNumber<uint16_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "transformDeEquipTo");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->transformDeEquipTo = LuaScriptInterface::getNumber<uint16_t>(L, lua_gettop(L));
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "ammoType");
		if (lua_isstring(L, -1))
		{
			std::string type = lua_tostring(L, -1);
			auto ammoType = LuaItemEventParseAmmoType(type);

			if (ammoType)
			{
				if (not itemEvent.weaponConfig)
					itemEvent.weaponConfig.emplace();

				itemEvent.weaponConfig->ammoType = *ammoType;
				itemEvent.weaponConfig->ammoTypeSet = true;
			}
			else
			{
				BlackTek::Console::Script::Warn("LuaScriptInterface::luaCreateItemEvent: Type \"{}\" does not exist.", type);
			}
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "shootType");
		if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->shootType = LuaScriptInterface::getNumber<ShootType_t>(L, lua_gettop(L));
			itemEvent.weaponConfig->shootTypeSet = true;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "damage");
		if (lua_istable(L, -1) and lua_rawlen(L, -1) >= 2)
		{
			int damageIdx = lua_gettop(L);

			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			lua_rawgeti(L, damageIdx, 1);
			itemEvent.weaponConfig->minChange = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
			lua_pop(L, 1);

			lua_rawgeti(L, damageIdx, 2);
			itemEvent.weaponConfig->maxChange = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
			lua_pop(L, 1);
		}
		else if (lua_isnumber(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->minChange = LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L));
			itemEvent.weaponConfig->maxChange = itemEvent.weaponConfig->minChange;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "action");
		if (lua_isstring(L, -1))
		{
			std::string typeName = lua_tostring(L, -1);
			auto action = LuaItemEventParseAction(asLowerCaseString(typeName));

			if (action)
			{
				if (not itemEvent.weaponConfig)
					itemEvent.weaponConfig.emplace();

				itemEvent.weaponConfig->action = *action;
			}
			else
			{
				BlackTek::Console::Script::Warn("LuaScriptInterface::luaCreateItemEvent: No valid action \"{}\"", typeName);
			}
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "slotType");
		if (lua_isstring(L, -1))
		{
			if (not itemEvent.weaponConfig)
				itemEvent.weaponConfig.emplace();

			itemEvent.weaponConfig->twoHanded = (std::string(lua_tostring(L, -1)) == "two-handed");
			itemEvent.weaponConfig->slotTypeSet = true;
		}
		lua_pop(L, 1);

		lua_getfield(L, tableArg, "extraElement");
		if (not lua_isnil(L, -1))
		{
			bool valid = false;

			if (lua_istable(L, -1) and lua_rawlen(L, -1) >= 2)
			{
				int extraElementIdx = lua_gettop(L);

				lua_rawgeti(L, extraElementIdx, 1);
				bool atkIsNumber = lua_isnumber(L, -1);
				int32_t extraAtk = atkIsNumber ? LuaScriptInterface::getNumber<int32_t>(L, lua_gettop(L)) : 0;
				lua_pop(L, 1);

				lua_rawgeti(L, extraElementIdx, 2);
				std::optional<CombatType_t> extraType;

				if (lua_isnumber(L, -1))
					extraType = LuaScriptInterface::getNumber<CombatType_t>(L, lua_gettop(L));
				else if (lua_isstring(L, -1))
					extraType = LuaItemEventParseElement(asLowerCaseString(lua_tostring(L, -1)));

				lua_pop(L, 1);

				if (atkIsNumber and extraType)
				{
					if (not itemEvent.weaponConfig)
						itemEvent.weaponConfig.emplace();

					itemEvent.weaponConfig->extraElementDamage = extraAtk;
					itemEvent.weaponConfig->extraElementType = *extraType;
					itemEvent.weaponConfig->extraElementSet = true;
					valid = true;
				}
			}

			if (not valid)
				BlackTek::Console::Script::Warn("LuaScriptInterface::luaCreateItemEvent: extraElement requires a valid {{atk, type}} array");
		}
		lua_pop(L, 1);

		static const std::vector<std::pair<const char*, BlackTek::ItemEvents::HookType>> callbackFields =
		{
			{ "onUse",            BlackTek::ItemEvents::HookType::OnUse            },
			{ "onUseAsWeapon",    BlackTek::ItemEvents::HookType::OnUseAsWeapon    },
			{ "onEquip",          BlackTek::ItemEvents::HookType::OnEquip          },
			{ "onDeEquip",        BlackTek::ItemEvents::HookType::OnDeEquip        },
			{ "onStepOn",         BlackTek::ItemEvents::HookType::OnStepOn         },
			{ "onStepOff",        BlackTek::ItemEvents::HookType::OnStepOff        },
			{ "onAddItem",        BlackTek::ItemEvents::HookType::OnAddItem        },
			{ "onRemoveItem",     BlackTek::ItemEvents::HookType::OnRemoveItem     },
			{ "onAttack",         BlackTek::ItemEvents::HookType::OnAttack         },
			{ "onDefend",         BlackTek::ItemEvents::HookType::OnDefend         },
			{ "onAugment",        BlackTek::ItemEvents::HookType::OnAugment        },
			{ "onRemoveAugment",  BlackTek::ItemEvents::HookType::OnRemoveAugment  },
			{ "onAttackMod",      BlackTek::ItemEvents::HookType::OnAttackMod      },
			{ "onDefenseMod",     BlackTek::ItemEvents::HookType::OnDefenseMod     },
		};

		for (const auto& [key, hookType] : callbackFields)
		{
			lua_getfield(L, tableArg, key);

			if (lua_isfunction(L, -1))
			{
				if (itemEvent.loadCallback())
					itemEvent.hook = hookType;
			}
			else if (not lua_isnil(L, -1))
			{
				BlackTek::Console::Script::Warn("LuaScriptInterface::luaCreateItemEvent: {} must be a function", key);
			}

			lua_pop(L, 1);
		}

		lua_getfield(L, tableArg, "nativeFunction");
		if (lua_isstring(L, -1))
		{
			std::string functionName = lua_tostring(L, -1);
			bool matched = true;

			if (itemEvent.hook == BlackTek::ItemEvents::HookType::OnUse and caseInsensitiveEqual(functionName, "market"))
				itemEvent.actionFunction = BlackTek::ItemEvents::Defaults::EnterMarket;
			else if (itemEvent.hook == BlackTek::ItemEvents::HookType::OnStepOn and caseInsensitiveEqual(functionName, "onsteponfield"))
				itemEvent.stepFunction = BlackTek::ItemEvents::Defaults::StepOnField;
			else if (itemEvent.hook == BlackTek::ItemEvents::HookType::OnStepOff and caseInsensitiveEqual(functionName, "onstepofffield"))
				itemEvent.stepFunction = BlackTek::ItemEvents::Defaults::StepOffField;
			else if (itemEvent.hook == BlackTek::ItemEvents::HookType::OnAddItem and caseInsensitiveEqual(functionName, "onaddfield"))
				itemEvent.moveFunction = BlackTek::ItemEvents::Defaults::AddItemField;
			else if (itemEvent.hook == BlackTek::ItemEvents::HookType::OnRemoveItem and caseInsensitiveEqual(functionName, "onremovefield"))
				itemEvent.moveFunction = BlackTek::ItemEvents::Defaults::RemoveItemField;
			else if (itemEvent.hook == BlackTek::ItemEvents::HookType::OnEquip and caseInsensitiveEqual(functionName, "onequipitem"))
				itemEvent.equipFunction = BlackTek::ItemEvents::Defaults::EquipItem;
			else if (itemEvent.hook == BlackTek::ItemEvents::HookType::OnDeEquip and caseInsensitiveEqual(functionName, "ondeequipitem"))
				itemEvent.equipFunction = BlackTek::ItemEvents::Defaults::DeEquipItem;
			else
				matched = false;

			if (not matched)
				BlackTek::Console::Script::Warn("LuaScriptInterface::luaCreateItemEvent: Function \"{}\" does not exist for this hook.", functionName);
		}
		lua_pop(L, 1);
	}
}

int LuaScriptInterface::luaCreateItemEvent(lua_State* L)
{
	// ItemEvent([weaponType]) or ItemEvent(table)
	if (getScriptEnv()->getScriptInterface() != &g_scripts->getScriptInterface())
	{
		reportErrorFunc(L, "ItemEvents can only be registered in the Scripts interface.");
		lua_pushnil(L);
		return 1;
	}

	ItemEvent* itemEvent = new ItemEvent(getScriptEnv()->getScriptInterface());
	itemEvent->fromLua = true;

	if (isTable(L, 2))
	{
		LuaItemEventApplyTable(L, *itemEvent, 2);
	}
	else if (lua_gettop(L) >= 2)
	{
		itemEvent->hook = BlackTek::ItemEvents::HookType::OnUseAsWeapon;
		itemEvent->weaponConfig.emplace();
		itemEvent->weaponConfig->weaponType = getNumber<WeaponType_t>(L, 2);
		itemEvent->weaponConfig->weaponTypeSet = true;
	}

	pushUserdata<ItemEvent>(L, itemEvent);
	setMetatable(L, -1, "ItemEvent");
	return 1;
}

int LuaScriptInterface::luaItemEventType(lua_State* L)
{
	// itemEvent:type(name)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);

	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	std::string tmpStr = asLowerCaseString(getString(L, 2));
	auto hook = LuaItemEventParseHookType(tmpStr);

	if (not hook)
	{
		BlackTek::Console::Script::Warn("LuaScriptInterface::luaItemEventType: No valid event name {}", tmpStr);
		pushBoolean(L, false);
		return 1;
	}

	itemEvent->hook = *hook;

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemEventNativeFunction(lua_State* L)
{
	// itemEvent:nativeFunction(name)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);

	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	std::string functionName = getString(L, 2);

	if (itemEvent->hook == BlackTek::ItemEvents::HookType::OnUse and caseInsensitiveEqual(functionName, "market"))
	{
		itemEvent->actionFunction = BlackTek::ItemEvents::Defaults::EnterMarket;
	}
	else if (itemEvent->hook == BlackTek::ItemEvents::HookType::OnStepOn and caseInsensitiveEqual(functionName, "onsteponfield"))
	{
		itemEvent->stepFunction = BlackTek::ItemEvents::Defaults::StepOnField;
	}
	else if (itemEvent->hook == BlackTek::ItemEvents::HookType::OnStepOff and caseInsensitiveEqual(functionName, "onstepofffield"))
	{
		itemEvent->stepFunction = BlackTek::ItemEvents::Defaults::StepOffField;
	}
	else if (itemEvent->hook == BlackTek::ItemEvents::HookType::OnAddItem and caseInsensitiveEqual(functionName, "onaddfield"))
	{
		itemEvent->moveFunction = BlackTek::ItemEvents::Defaults::AddItemField;
	}
	else if (itemEvent->hook == BlackTek::ItemEvents::HookType::OnRemoveItem and caseInsensitiveEqual(functionName, "onremovefield"))
	{
		itemEvent->moveFunction = BlackTek::ItemEvents::Defaults::RemoveItemField;
	}
	else if (itemEvent->hook == BlackTek::ItemEvents::HookType::OnEquip and caseInsensitiveEqual(functionName, "onequipitem"))
	{
		itemEvent->equipFunction = BlackTek::ItemEvents::Defaults::EquipItem;
	}
	else if (itemEvent->hook == BlackTek::ItemEvents::HookType::OnDeEquip and caseInsensitiveEqual(functionName, "ondeequipitem"))
	{
		itemEvent->equipFunction = BlackTek::ItemEvents::Defaults::DeEquipItem;
	}
	else
	{
		BlackTek::Console::Script::Warn("LuaScriptInterface::luaItemEventNativeFunction: Function \"{}\" does not exist for this hook.", functionName);
		pushBoolean(L, false);
		return 1;
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemEventRegister(lua_State* L)
{
	// itemEvent:register([registerType])
	ItemEvent** itemEventPtr = getRawUserdata<ItemEvent>(L, 1);

	if (not itemEventPtr or not *itemEventPtr)
	{
		lua_pushnil(L);
		return 1;
	}

	ItemEvent* itemEvent = *itemEventPtr;

	if (lua_gettop(L) >= 2)
		itemEvent->categories.push_back(getNumber<ItemEvent::Register::Type>(L, 2));

	pushBoolean(L, g_itemEvents->registerLuaEvent(itemEvent));
	*itemEventPtr = nullptr;
	return 1;
}

int LuaScriptInterface::luaItemEventOnCallback(lua_State* L)
{
	// itemEvent.onX = function(...) / itemEvent:onX(callback) - HookType is upvalue 1
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);

	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	if (not itemEvent->loadCallback())
	{
		pushBoolean(L, false);
		return 1;
	}

	itemEvent->hook = static_cast<BlackTek::ItemEvents::HookType>(lua_tointeger(L, lua_upvalueindex(1)));
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemEventItemId(lua_State* L)
{
	// itemEvent:id(ids)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);

	if (itemEvent)
	{
		int parameters = lua_gettop(L) - 1; // - 1 because self is a parameter aswell, which we want to skip ofc

		if (parameters > 1)
		{
			for (int i = 0; i < parameters; ++i)
				itemEvent->itemIds.push_back(getNumber<uint16_t>(L, 2 + i));
		}
		else
		{
			itemEvent->itemIds.push_back(getNumber<uint16_t>(L, 2));
		}
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventActionId(lua_State* L)
{
	// itemEvent:aid(aids)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);

	if (itemEvent)
	{
		int parameters = lua_gettop(L) - 1;

		if (parameters > 1)
		{
			for (int i = 0; i < parameters; ++i)
				itemEvent->actionIds.push_back(getNumber<uint16_t>(L, 2 + i));
		}
		else
		{
			itemEvent->actionIds.push_back(getNumber<uint16_t>(L, 2));
		}
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventUniqueId(lua_State* L)
{
	// itemEvent:uid(uids)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		int parameters = lua_gettop(L) - 1;

		if (parameters > 1)
		{
			for (int i = 0; i < parameters; ++i)
				itemEvent->uniqueIds.push_back(getNumber<uint16_t>(L, 2 + i));
		}
		else
		{
			itemEvent->uniqueIds.push_back(getNumber<uint16_t>(L, 2));
		}
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventPosition(lua_State* L)
{
	// itemEvent:position(positions)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent) {
		int parameters = lua_gettop(L) - 1;
		if (parameters > 1) {
			for (int i = 0; i < parameters; ++i) {
				itemEvent->positions.push_back(getPosition(L, 2 + i));
			}
		} else {
			itemEvent->positions.push_back(getPosition(L, 2));
		}
		pushBoolean(L, true);
	} else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventAllowFarUse(lua_State* L)
{
	// itemEvent:allowFarUse(bool)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		itemEvent->allowFarUse = getBoolean(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventBlockWalls(lua_State* L)
{
	// itemEvent:blockWalls(bool)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		itemEvent->checkLineOfSight = getBoolean(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventCheckFloor(lua_State* L)
{
	// itemEvent:checkFloor(bool)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		itemEvent->checkFloor = getBoolean(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventLevel(lua_State* L)
{
	// itemEvent:level(lvl)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		itemEvent->requiredLevel = getNumber<uint32_t>(L, 2);
		itemEvent->wieldInfo |= WIELDINFO_LEVEL;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventMagLevel(lua_State* L)
{
	// itemEvent:magicLevel(lvl)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		itemEvent->requiredMagicLevel = getNumber<uint32_t>(L, 2);
		itemEvent->wieldInfo |= WIELDINFO_MAGLV;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventSlot(lua_State* L)
{
	// itemEvent:slot(slot)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	std::string slotName = asLowerCaseString(getString(L, 2));
	auto slot = LuaItemEventParseSlot(slotName);

	if (not slot)
	{
		BlackTek::Console::Script::Warn("LuaScriptInterface::luaItemEventSlot: Unknown slot type {}", slotName);
		pushBoolean(L, false);
		return 1;
	}

	itemEvent->slot = *slot;

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemEventPremium(lua_State* L)
{
	// itemEvent:premium(bool)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		itemEvent->premium = getBoolean(L, 2);
		itemEvent->wieldInfo |= WIELDINFO_PREMIUM;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventVocation(lua_State* L)
{
	// itemEvent:vocation(vocName[, showInDescription = false, lastVoc = false])
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	itemEvent->addVocEquipMap(getString(L, 2));
	itemEvent->wieldInfo |= WIELDINFO_VOCREQ;

	if (getBoolean(L, 3, false))
	{
		bool lastVoc = getBoolean(L, 4, false);
		std::string tmp;
		if (itemEvent->vocationString.empty())
		{
			tmp = asLowerCaseString(getString(L, 2));
			tmp += "s";
			itemEvent->vocationString = tmp;
		}
		else
		{
			tmp = itemEvent->vocationString;
			tmp += lastVoc ? " and " : ", ";
			tmp += asLowerCaseString(getString(L, 2));
			tmp += "s";
			itemEvent->vocationString = tmp;
		}
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemEventTileItem(lua_State* L)
{
	// itemEvent:tileItem(bool)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		itemEvent->tileItem = getBoolean(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventAttack(lua_State* L)
{
	// itemEvent:attack(atk)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->attack = getNumber<int32_t>(L, 2);
		itemEvent->weaponConfig->attackSet = true;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventDefense(lua_State* L)
{
	// itemEvent:defense(defense[, extraDefense])
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->defense = getNumber<int32_t>(L, 2);

		if (lua_gettop(L) > 2)
			itemEvent->weaponConfig->extraDefense = getNumber<int32_t>(L, 3);

		itemEvent->weaponConfig->defenseSet = true;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventRange(lua_State* L)
{
	// itemEvent:range(range)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->range = getNumber<uint8_t>(L, 2);
		itemEvent->weaponConfig->rangeSet = true;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventElement(lua_State* L)
{
	// itemEvent:element(combatType)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	if (not itemEvent->weaponConfig)
		itemEvent->weaponConfig.emplace();

	if (not itemEvent->weaponConfig->combat)
		itemEvent->weaponConfig->combat = BlackTek::g_combat_registry.Create();

	if (not getNumber<CombatType_t>(L, 2))
	{
		std::string element = getString(L, 2);
		auto parsed = LuaItemEventParseElement(asLowerCaseString(element));

		if (parsed)
			itemEvent->weaponConfig->combat->SetDamageType(static_cast<uint16_t>(*parsed));
		else
			BlackTek::Console::Script::Warn("LuaScriptInterface::luaItemEventElement: Type \"{}\" does not exist.", element);
	}
	else
	{
		itemEvent->weaponConfig->combat->SetDamageType(static_cast<uint16_t>(getNumber<CombatType_t>(L, 2)));
	}

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemEventMana(lua_State* L)
{
	// itemEvent:mana(mana)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->mana = getNumber<uint32_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventManaPercent(lua_State* L)
{
	// itemEvent:manaPercent(percent)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->manaPercent = getNumber<uint32_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventHealth(lua_State* L)
{
	// itemEvent:health(health)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->health = getNumber<uint32_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventHealthPercent(lua_State* L)
{
	// itemEvent:healthPercent(percent)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->healthPercent = getNumber<uint32_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventSoul(lua_State* L)
{
	// itemEvent:soul(soul)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->soul = getNumber<uint32_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventBreakChance(lua_State* L)
{
	// itemEvent:breakChance(percent)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->breakChance = getNumber<int32_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventHitChance(lua_State* L)
{
	// itemEvent:hitChance(chance)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->hitChance = getNumber<int32_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventMaxHitChance(lua_State* L)
{
	// itemEvent:maxHitChance(max)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->maxHitChance = getNumber<int32_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventWieldUnproperly(lua_State* L)
{
	// itemEvent:wieldUnproperly(bool)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->wieldUnproperly = getBoolean(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventCharges(lua_State* L)
{
	// itemEvent:charges(charges[, showCharges = true])
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->charges = getNumber<uint32_t>(L, 2);
		itemEvent->weaponConfig->showCharges = getBoolean(L, 3, true);
		itemEvent->weaponConfig->chargesSet = true;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventDuration(lua_State* L)
{
	// itemEvent:duration(duration[, showDuration = true])
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->duration = getNumber<uint32_t>(L, 2);
		itemEvent->weaponConfig->showDuration = getBoolean(L, 3, true);
		itemEvent->weaponConfig->durationSet = true;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventDecayTo(lua_State* L)
{
	// itemEvent:decayTo([itemid = 0])
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->decayTo = getNumber<int32_t>(L, 2, 0);
		itemEvent->weaponConfig->decayToSet = true;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventTransformEquipTo(lua_State* L)
{
	// itemEvent:transformEquipTo(itemid)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->transformEquipTo = getNumber<uint16_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventTransformDeEquipTo(lua_State* L)
{
	// itemEvent:transformDeEquipTo(itemid)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->transformDeEquipTo = getNumber<uint16_t>(L, 2);
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventAmmoType(lua_State* L)
{
	// itemEvent:ammoType(type)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	if (not itemEvent->weaponConfig)
		itemEvent->weaponConfig.emplace();

	std::string type = getString(L, 2);
	auto ammoType = LuaItemEventParseAmmoType(type);

	if (not ammoType)
	{
		BlackTek::Console::Script::Warn("LuaScriptInterface::luaItemEventAmmoType: Type \"{}\" does not exist.", type);
		lua_pushnil(L);
		return 1;
	}

	itemEvent->weaponConfig->ammoType = *ammoType;
	itemEvent->weaponConfig->ammoTypeSet = true;
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemEventShootType(lua_State* L)
{
	// itemEvent:shootType(type)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->shootType = getNumber<ShootType_t>(L, 2);
		itemEvent->weaponConfig->shootTypeSet = true;
		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventWandDamage(lua_State* L)
{
	// itemEvent:damage(damage[, max]) - wands only
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (itemEvent)
	{
		if (not itemEvent->weaponConfig)
			itemEvent->weaponConfig.emplace();

		itemEvent->weaponConfig->minChange = getNumber<int32_t>(L, 2);

		if (lua_gettop(L) > 2)
			itemEvent->weaponConfig->maxChange = getNumber<int32_t>(L, 3);
		else
			itemEvent->weaponConfig->maxChange = itemEvent->weaponConfig->minChange;

		pushBoolean(L, true);
	}
	else
	{
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaItemEventAction(lua_State* L)
{
	// itemEvent:action(name) removecount, removecharge, move
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);

	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	if (not itemEvent->weaponConfig)
		itemEvent->weaponConfig.emplace();

	std::string typeName = getString(L, 2);
	auto action = LuaItemEventParseAction(asLowerCaseString(typeName));

	if (not action)
	{
		BlackTek::Console::Script::Warn("LuaScriptInterface::luaItemEventAction: No valid action \"{}\"", typeName);
		pushBoolean(L, false);
		return 1;
	}

	itemEvent->weaponConfig->action = *action;

	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemEventSlotType(lua_State* L)
{
	// itemEvent:slotType(slot) - "two-handed" or anything else for one-handed
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	if (not itemEvent->weaponConfig)
		itemEvent->weaponConfig.emplace();

	itemEvent->weaponConfig->twoHanded = (getString(L, 2) == "two-handed");
	itemEvent->weaponConfig->slotTypeSet = true;
	pushBoolean(L, true);
	return 1;
}

int LuaScriptInterface::luaItemEventExtraElement(lua_State* L)
{
	// itemEvent:extraElement(atk, combatType)
	ItemEvent* itemEvent = getUserdata<ItemEvent>(L, 1);
	if (not itemEvent)
	{
		lua_pushnil(L);
		return 1;
	}

	if (not itemEvent->weaponConfig)
		itemEvent->weaponConfig.emplace();

	itemEvent->weaponConfig->extraElementDamage = getNumber<int32_t>(L, 2);

	if (not getNumber<CombatType_t>(L, 3))
	{
		std::string element = getString(L, 3);
		auto parsed = LuaItemEventParseElement(asLowerCaseString(element));

		if (parsed)
			itemEvent->weaponConfig->extraElementType = *parsed;
		else
			BlackTek::Console::Script::Warn("LuaScriptInterface::luaItemEventExtraElement: Type \"{}\" does not exist.", element);
	}
	else
	{
		itemEvent->weaponConfig->extraElementType = getNumber<CombatType_t>(L, 3);
	}

	itemEvent->weaponConfig->extraElementSet = true;
	pushBoolean(L, true);
	return 1;
}

// XML
namespace
{
	constexpr int XmlOwnerValue = 1;

	pugi::xml_document* LuaXmlGetDocument(lua_State* L, int32_t arg)
	{
		auto** document = static_cast<pugi::xml_document**>(luaL_testudata(L, arg, "XMLDocument"));
		if (not document)
			return nullptr;

		return *document;
	}

	pugi::xml_node* LuaXmlGetNode(lua_State* L, int32_t arg)
	{
		auto** node = static_cast<pugi::xml_node**>(luaL_testudata(L, arg, "XMLNode"));
		if (not node or not *node)
			return nullptr;

		lua_getiuservalue(L, arg, XmlOwnerValue);
		auto** owner = static_cast<pugi::xml_document**>(lua_touserdata(L, -1));
		const bool ownerAlive = owner and *owner;
		lua_pop(L, 1);

		if (not ownerAlive)
			return nullptr;

		return *node;
	}
}

int LuaScriptInterface::luaCreateXmlDocument(lua_State* L)
{
	// XMLDocument(filename)
	std::string filename = getString(L, 2);
	if (filename.empty()) {
		lua_pushnil(L);
		return 1;
	}

	auto doc = std::make_unique<pugi::xml_document>();
	if (auto result = doc->load_file(filename.c_str())) {
		pushUserdata<pugi::xml_document>(L, doc.release());
		setMetatable(L, -1, "XMLDocument");
	}
	else {
		printXMLError("Error - LuaScriptInterface::luaCreateXmlDocument", filename, result);
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaDeleteXmlDocument(lua_State* L)
{
	// doc:delete() or doc:__gc()
	pugi::xml_document** document = getRawUserdata<pugi::xml_document>(L, 1);
	if (document && *document) {
		delete* document;
		*document = nullptr;
	}
	return 1;
}

int LuaScriptInterface::luaXmlDocumentChild(lua_State* L)
{
	// doc:child(name)
	pugi::xml_document* document = LuaXmlGetDocument(L, 1);
	if (!document) {
		lua_pushnil(L);
		return 1;
	}

	std::string name = getString(L, 2);
	if (name.empty()) {
		lua_pushnil(L);
		return 1;
	}

	auto node = std::make_unique<pugi::xml_node>(document->child(name.c_str()));
	pushUserdata<pugi::xml_node>(L, node.release());
	setMetatable(L, -1, "XMLNode");
	lua_pushvalue(L, 1);
	lua_setiuservalue(L, -2, XmlOwnerValue);
	return 1;
}

int LuaScriptInterface::luaDeleteXmlNode(lua_State* L)
{
	// node:delete() or node:__gc()
	pugi::xml_node** node = getRawUserdata<pugi::xml_node>(L, 1);
	if (node && *node) {
		delete* node;
		*node = nullptr;
	}
	return 1;
}

int LuaScriptInterface::luaXmlNodeAttribute(lua_State* L)
{
	// node:attribute(name)
	pugi::xml_node* node = LuaXmlGetNode(L, 1);
	if (!node) {
		lua_pushnil(L);
		return 1;
	}

	std::string name = getString(L, 2);
	if (name.empty()) {
		lua_pushnil(L);
		return 1;
	}

	pugi::xml_attribute attribute = node->attribute(name.c_str());
	if (attribute) {
		pushString(L, attribute.value());
	}
	else {
		lua_pushnil(L);
	}
	return 1;
}

int LuaScriptInterface::luaXmlNodeName(lua_State* L)
{
	// node:name()
	pugi::xml_node* node = LuaXmlGetNode(L, 1);
	if (!node) {
		lua_pushnil(L);
		return 1;
	}

	pushString(L, node->name());
	return 1;
}

int LuaScriptInterface::luaXmlNodeFirstChild(lua_State* L)
{
	// node:firstChild()
	pugi::xml_node* node = LuaXmlGetNode(L, 1);
	if (!node) {
		lua_pushnil(L);
		return 1;
	}

	auto firstChild = node->first_child();
	if (!firstChild) {
		lua_pushnil(L);
		return 1;
	}

	auto newNode = std::make_unique<pugi::xml_node>(std::move(firstChild));
	pushUserdata<pugi::xml_node>(L, newNode.release());
	setMetatable(L, -1, "XMLNode");
	lua_getiuservalue(L, 1, XmlOwnerValue);
	lua_setiuservalue(L, -2, XmlOwnerValue);
	return 1;
}

int LuaScriptInterface::luaXmlNodeNextSibling(lua_State* L)
{
	// node:nextSibling()
	pugi::xml_node* node = LuaXmlGetNode(L, 1);
	if (!node) {
		lua_pushnil(L);
		return 1;
	}

	auto nextSibling = node->next_sibling();
	if (!nextSibling) {
		lua_pushnil(L);
		return 1;
	}

	auto newNode = std::make_unique<pugi::xml_node>(std::move(nextSibling));
	pushUserdata<pugi::xml_node>(L, newNode.release());
	setMetatable(L, -1, "XMLNode");
	lua_getiuservalue(L, 1, XmlOwnerValue);
	lua_setiuservalue(L, -2, XmlOwnerValue);
	return 1;
}


//
LuaEnvironment::LuaEnvironment() : LuaScriptInterface("Main Interface") {}

LuaEnvironment::~LuaEnvironment()
{
	delete testInterface;
	closeState();
}

bool LuaEnvironment::initState()
{
	luaState = luaL_newstate();
	if (!luaState) {
		return false;
	}

	luaL_openlibs(luaState);
	LuaScriptInterface::initSharedPtrCache(luaState);
	registerFunctions();

	runningEventId = EVENT_ID_USER;
	return true;
}

bool LuaEnvironment::reInitState()
{
	// TODO: get children, reload children
	closeState();
	return initState();
}

bool LuaEnvironment::closeState()
{
	if (!luaState) {
		return false;
	}

	for (const auto& combatEntry : combatIdMap) {
		clearCombatObjects(combatEntry.first);
	}

	for (const auto& areaEntry : areaIdMap) {
		clearAreaObjects(areaEntry.first);
	}

	for (auto& timerEntry : timerEvents) {
		LuaTimerEventDesc timerEventDesc = std::move(timerEntry.second);
		for (int32_t parameter : timerEventDesc.parameters) {
			luaL_unref(luaState, LUA_REGISTRYINDEX, parameter);
		}
		luaL_unref(luaState, LUA_REGISTRYINDEX, timerEventDesc.function);
	}

	combatIdMap.clear();
	areaIdMap.clear();
	timerEvents.clear();
	cacheFiles.clear();

	lua_close(luaState);
	luaState = nullptr;
	return true;
}

LuaScriptInterface* LuaEnvironment::getTestInterface()
{
	if (!testInterface) {
		testInterface = new LuaScriptInterface("Test Interface");
		testInterface->initState();
	}
	return testInterface;
}

Combat_ptr LuaEnvironment::getCombatObject(uint32_t id) const
{
	auto it = combatMap.find(id);
	if (it == combatMap.end())
		return {};
	return it->second;
}

Combat_ptr LuaEnvironment::createCombatObject(LuaScriptInterface* interface)
{
	auto handle = BlackTek::g_combat_registry.Create();
	combatMap[++lastCombatId] = handle;
	combatIdMap[interface].push_back(lastCombatId);
	return handle;
}

void LuaEnvironment::clearCombatObjects(LuaScriptInterface* interface)
{
	auto it = combatIdMap.find(interface);
	if (it == combatIdMap.end())
		return;

	for (uint32_t id : it->second)
	{
		auto itt = combatMap.find(id);
		if (itt != combatMap.end())
			combatMap.erase(itt);
	}
	it->second.clear();
}

BlackTek::AreaCombat* LuaEnvironment::getAreaObject(uint32_t id) const
{
	auto it = areaMap.find(id);
	if (it == areaMap.end()) {
		return nullptr;
	}
	return it->second;
}

uint32_t LuaEnvironment::createAreaObject(LuaScriptInterface* interface)
{
	areaMap[++lastAreaId] = new BlackTek::AreaCombat;
	areaIdMap[interface].push_back(lastAreaId);
	return lastAreaId;
}

void LuaEnvironment::clearAreaObjects(LuaScriptInterface* interface)
{
	auto it = areaIdMap.find(interface);
	if (it == areaIdMap.end()) {
		return;
	}

	for (uint32_t id : it->second) {
		auto itt = areaMap.find(id);
		if (itt != areaMap.end()) {
			delete itt->second;
			areaMap.erase(itt);
		}
	}
	it->second.clear();
}

void LuaEnvironment::executeTimerEvent(uint32_t eventIndex)
{
	auto it = timerEvents.find(eventIndex);
	if (it == timerEvents.end()) {
		return;
	}

	LuaTimerEventDesc timerEventDesc = std::move(it->second);
	timerEvents.erase(it);

	//call the function
	if (reserveScriptEnv()) {
		//push function
		lua_rawgeti(luaState, LUA_REGISTRYINDEX, timerEventDesc.function);

		//push parameters
		for (auto parameter : boost::adaptors::reverse(timerEventDesc.parameters))
		{
			lua_rawgeti(luaState, LUA_REGISTRYINDEX, parameter);
		}

		ScriptEnvironment* env = getScriptEnv();
		env->setTimerEvent();
		env->setScriptId(timerEventDesc.scriptId, this);
		callFunction(timerEventDesc.parameters.size());
	} else {
		BlackTek::Console::Script::Error("[LuaScriptInterface::executeTimerEvent] Call stack overflow");
	}

	//free resources
	luaL_unref(luaState, LUA_REGISTRYINDEX, timerEventDesc.function);
	for (auto parameter : timerEventDesc.parameters) {
		luaL_unref(luaState, LUA_REGISTRYINDEX, parameter);
	}
}
