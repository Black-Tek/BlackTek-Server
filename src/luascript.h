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

#pragma once

#if __has_include("luajit/lua.hpp")
#include <luajit/lua.hpp>
#else
#include <lua.hpp>
#endif

#if LUA_VERSION_NUM >= 502
#ifndef LUA_COMPAT_ALL
#ifndef LUA_COMPAT_MODULE
#define luaL_register(L, libname, l) (luaL_newlib(L, l), lua_pushvalue(L, -1), lua_setglobal(L, libname))
#endif
#undef lua_equal
#define lua_equal(L, i1, i2) lua_compare(L, (i1), (i2), LUA_OPEQ)
#endif
#endif

#include "console.h"
#include "database.h"
#include "enums.h"
#include "position.h"
#include "outfit.h"
#include "mounts.h"
#include "luavariant.h"
#include <fmt/format.h>
#include "declarations.h"
#include "gamemodel.h"
#include "itemlocation.h"
#include <gtl/phmap.hpp>

#include "intrusive.h"
namespace BlackTek
{
    class Combat;
    class AreaCombat;
    using CombatHandle = intrusive_ptr<Combat>;
}
using Combat_ptr = BlackTek::CombatHandle;
class Condition;
class Guild;
class InstantSpell;
class Party;
class Spell;
class LuaScriptInterface;
class Game;
struct LootBlock;
namespace BlackTek { struct DamageModifier; }

template<typename T>
concept EnumType = std::is_enum_v<T> && !std::is_same_v<T, bool>;

template<typename T>
concept IntegerType =
	std::is_integral_v<T>
	&& !std::is_same_v<T, char>
	&& !std::is_same_v<T, wchar_t>
	&& !std::is_same_v<T, unsigned char>
	&& !std::is_same_v<T, bool>
	&& (std::is_signed_v<T> || std::is_unsigned_v<T>);

template<typename T>
concept IntLuaType =  EnumType<T> || IntegerType<T>;

template<typename T>
concept Boolean = std::is_same_v<T, bool>;

template<typename T>
concept StringType = std::is_same_v<T, std::string> || std::is_same_v<T, std::string_view>;

template <typename T>
concept SharedPtr = requires(T t)
{
	typename T::element_type;
	{ t.get() } -> std::convertible_to<typename T::element_type*>;
	{ t.operator->() } -> std::convertible_to<typename T::element_type*>;
};

enum {
	EVENT_ID_LOADING = 1,
	EVENT_ID_USER = 1000,
};

enum LuaDataType {
	LuaData_Unknown,

	LuaData_Item,
	LuaData_Container,
	LuaData_Teleport,
	LuaData_Player,
	LuaData_Monster,
	LuaData_Npc,
	LuaData_Tile,
};

struct LuaTimerEventDesc {
	int32_t scriptId = -1;
	int32_t function = -1;
	std::vector<int32_t> parameters;
	uint32_t eventId = 0;

	LuaTimerEventDesc() = default;
	LuaTimerEventDesc(LuaTimerEventDesc&& other) = default;
};


class ScriptEnvironment
{
	public:
		ScriptEnvironment();
		~ScriptEnvironment();

		// non-copyable
		ScriptEnvironment(const ScriptEnvironment&) = delete;
		ScriptEnvironment& operator=(const ScriptEnvironment&) = delete;

		void resetEnv();

		void setScriptId(int32_t scriptId, LuaScriptInterface* scriptInterface) {
			this->scriptId = scriptId;
			interface = scriptInterface;
		}
	
		bool setCallbackId(int32_t callbackId, LuaScriptInterface* scriptInterface);

		int32_t getScriptId() const {
			return scriptId;
		}
	
		LuaScriptInterface* getScriptInterface() const {
			return interface;
		}

		void setTimerEvent() {
			timerEvent = true;
		}

		void getEventInfo(int32_t& scriptId, LuaScriptInterface*& scriptInterface, int32_t& callbackId, bool& timerEvent) const;

		void addTempItem(const ItemPtr& item);
		static void removeTempItem(const ItemPtr& item);
		uint32_t addItem(const ItemPtr& item);
		void insertItem(uint32_t uid, const ItemPtr& item);

		static DBResult_ptr	getResultByID(uint32_t id);
		static uint32_t		addResult(const DBResult_ptr& res, ScriptEnvironment* owner = nullptr);
		static bool			removeResult(uint32_t id);

		void setNpc(NpcPtr npc) {
			curNpc = npc;
		}
	
		NpcPtr getNpc() const {
			return curNpc;
		}

		BlackTek::GameModel getGameModelByUID(uint32_t uid);
		ItemPtr getItemByUID(uint32_t uid);
		ContainerPtr getContainerByUID(uint32_t uid);
		void removeItemByUID(uint32_t uid);

	private:
		using VariantVector = std::vector<const LuaVariant*>;
		using StorageMap = std::map<uint32_t, int32_t>;
		using DBResultMap = std::map<uint32_t, DBResult_ptr>;

		LuaScriptInterface* interface;

		//for npc scripts
		NpcPtr curNpc = nullptr;

		//temporary item list
		static std::multimap<ScriptEnvironment*, ItemPtr> tempItems;
		static gtl::flat_hash_map<const Item*, ScriptEnvironment*> tempItemOwners;

		//local item map
		gtl::flat_hash_map<uint32_t, ItemPtr>		localMap;
		gtl::flat_hash_map<const Item*, uint32_t>	reverseMap;
		std::vector<uint32_t>						ownedResults;
		uint32_t									lastUID = std::numeric_limits<uint16_t>::max();

		//script file id
		int32_t scriptId;
		int32_t callbackId;
		bool timerEvent;

		//result map
		static uint32_t lastResultId;
		static DBResultMap tempResults;
};

#define reportErrorFunc(L, a)  LuaScriptInterface::reportError(__FUNCTION__, a, L, true)

enum ErrorCode_t {
	LUA_ERROR_PLAYER_NOT_FOUND,
	LUA_ERROR_CREATURE_NOT_FOUND,
	LUA_ERROR_ITEM_NOT_FOUND,
	LUA_ERROR_GAME_MODEL_NOT_FOUND,
	LUA_ERROR_TILE_NOT_FOUND,
	LUA_ERROR_HOUSE_NOT_FOUND,
	LUA_ERROR_COMBAT_NOT_FOUND,
	LUA_ERROR_CONDITION_NOT_FOUND,
	LUA_ERROR_AREA_NOT_FOUND,
	LUA_ERROR_CONTAINER_NOT_FOUND,
	LUA_ERROR_VARIANT_NOT_FOUND,
	LUA_ERROR_VARIANT_UNKNOWN,
	LUA_ERROR_SPELL_NOT_FOUND,
};

class LuaScriptInterface
{
	public:
		explicit LuaScriptInterface(std::string interfaceName);
		virtual ~LuaScriptInterface();

		// non-copyable
		LuaScriptInterface(const LuaScriptInterface&) = delete;
		LuaScriptInterface& operator=(const LuaScriptInterface&) = delete;

		virtual bool initState();
		bool reInitState();

		int32_t loadFile(const std::string& file, NpcPtr npc = nullptr);

		const std::string& getFileById(int32_t scriptId);
		int32_t getEvent(std::string_view eventName);
		int32_t getEvent();
		int32_t getMetaEvent(const std::string& globalName, const std::string& eventName);

		static ScriptEnvironment* getScriptEnv() {
			assert(scriptEnvIndex >= 0 && scriptEnvIndex < 16);
			return scriptEnv + scriptEnvIndex;
		}

		[[nodiscard]] static ScriptEnvironment* tryGetScriptEnv() noexcept
		{
			return (scriptEnvIndex >= 0 and scriptEnvIndex < 16) ? (scriptEnv + scriptEnvIndex) : nullptr;
		}

		static bool reserveScriptEnv() {
			if (scriptEnvIndex + 1 >= 16)
			{
				return false;
			}
			++scriptEnvIndex;
			return true;
		}

		static void resetScriptEnv() {
			assert(scriptEnvIndex >= 0 and scriptEnvIndex < 16);
			if (scriptEnvIndex >= 0 and scriptEnvIndex < 16)
			{
				scriptEnv[scriptEnvIndex--].resetEnv();
			}
		}

		static void reportError(const char* function, const std::string& error_desc, lua_State* L = nullptr, bool stack_trace = false);

		const std::string& getInterfaceName() const {
			return interfaceName;
		}
	
		const std::string& getLastLuaError() const {
			return lastLuaError;
		}

		lua_State* getLuaState() const {
			return luaState;
		}

		bool pushFunction(int32_t functionId) const;

		static int luaErrorHandler(lua_State* L);
		bool callFunction(int params) const;
		void callVoidFunction(int params) const;

		//push/pop common structures
		static void pushItem(lua_State* L, const ItemPtr& item);
		static void pushGameModel(lua_State* L, const BlackTek::GameModel& thing);
		static void pushVariant(lua_State* L, const LuaVariant& var);
		static void pushString(lua_State* L, std::string_view value);
		static void pushCallback(lua_State* L, int32_t callback);
		static void pushItemLocation(lua_State* L, const BlackTek::ItemLocation& location, const ItemPtr& locationOwner);

		static std::string popString(lua_State* L);
		static int32_t popCallback(lua_State* L);

		// Userdata
		template<class T>
		static void pushUserdata(lua_State* L, T* value)
		{
			T** userdata = static_cast<T**>(lua_newuserdata(L, sizeof(T*)));
			*userdata = value;
		}

		static inline int spCacheRef = LUA_NOREF;

		static void initSharedPtrCache(lua_State* L)
		{
			lua_newtable(L);
			lua_newtable(L);
			lua_pushstring(L, "v");
			lua_setfield(L, -2, "__mode");
			lua_setmetatable(L, -2);

			lua_pushvalue(L, -1);
			lua_setfield(L, LUA_REGISTRYINDEX, "sp_cache");
			spCacheRef = luaL_ref(L, LUA_REGISTRYINDEX);
		}

		// todo: refine all the userdata in the future to just go by an embedded GUID for lookup
		// thereby reducing size of userdata, C++ maintains ownership and lifecycle responsibility of the objects
		// and with those two things comes better performance and stability
		template <SharedPtr T>
		static inline void pushSharedPtr(lua_State* L, const T& value, int nuvalue = 1)
		{
			const void* key = value.get();

			if (key)
			{
				// optional: we could create more caches, a cache for each metatable/class type, and that would boost performance on lua even further
				lua_rawgeti(L, LUA_REGISTRYINDEX, spCacheRef);

				if (lua_rawgetp(L, -1, key) == LUA_TUSERDATA)
				{
					auto* cached = static_cast<T*>(lua_touserdata(L, -1));

					if (cached and cached->get() != nullptr)
					{
						lua_remove(L, -2);
						return;
					}
				}
				lua_pop(L, 1); // Pop nil/invalid result baecause if we made it here, we have one

				void* ud = lua_newuserdatauv(L, sizeof(T), nuvalue);
				new (ud) T(value);

				lua_pushvalue(L, -1);
				lua_rawsetp(L, -3, key);

				lua_remove(L, -2);
			}
			else
			{
				// Key is null
				// Currently we push a userdata containing an empty shared_ptr
				// We might need to push nil, but it should be the same result..
				// in the future we do extensive tests on whats best for this situation.
				new (lua_newuserdatauv(L, sizeof(T), nuvalue)) T(value);
			}
		}

		template <class T>
		int sharedPointerCleanup(lua_State* L)
		{
			if (auto* obj_ptr = getSharedPtrPtr<T>(L, 1))
			{
				std::destroy_at(obj_ptr);
			}
			return 0;
		}

		static void updateSharedPtrCache(lua_State* L, int32_t udIndex, const void* oldKey, const void* newKey)
		{
			if (oldKey == newKey)
			{
				return;
			}

			const int32_t absIndex = lua_absindex(L, udIndex);
			lua_rawgeti(L, LUA_REGISTRYINDEX, spCacheRef);
			if (oldKey)
			{
				lua_rawgetp(L, -1, oldKey);
				const bool matches = lua_rawequal(L, -1, absIndex) != 0;
				lua_pop(L, 1);
				if (matches)
				{
					lua_pushnil(L);
					lua_rawsetp(L, -2, oldKey);
				}
			}
			if (newKey)
			{
				lua_pushvalue(L, absIndex);
				lua_rawsetp(L, -2, newKey);
			}
			lua_pop(L, 1);
		}

		// Metatables
		static void setMetatable(lua_State* L, int32_t index, const std::string& name);
		static void setWeakMetatable(lua_State* L, int32_t index, const std::string& name);

		static void setItemMetatable(lua_State* L, int32_t index, const ItemConstPtr& item);
		static void setCreatureMetatable(lua_State* L, int32_t index, const CreatureConstPtr& creature);

		// Get
		template<typename T>
		static typename std::enable_if<std::is_enum<T>::value, T>::type
			getNumber(lua_State* L, int32_t arg)
		{
			const double num = lua_tonumber(L, arg);
			if (not std::isfinite(num))
			{
				return static_cast<T>(0);
			}
			return static_cast<T>(static_cast<int64_t>(num));
		}

		template<typename T>
		static typename std::enable_if<std::is_integral<T>::value && std::is_unsigned<T>::value, T>::type
			getNumber(lua_State* L, int32_t arg)
		{
			const double num = lua_tonumber(L, arg);
			if (std::isnan(num) or num < static_cast<double>(std::numeric_limits<T>::lowest()))
			{
				reportErrorFunc(L, fmt::format("Argument {} has out-of-range value for {}: {}", arg, typeid(T).name(), num));
				return 0;
			}
			if (num >= static_cast<double>(std::numeric_limits<T>::max()))
			{
				if (num > static_cast<double>(std::numeric_limits<T>::max()))
				{
					reportErrorFunc(L, fmt::format("Argument {} has out-of-range value for {}: {}", arg, typeid(T).name(), num));
				}
				return std::numeric_limits<T>::max();
			}

			return static_cast<T>(num);
		}

		template <typename T>
		static typename std::enable_if<(std::is_integral<T>::value and std::is_signed<T>::value) or std::is_floating_point<T>::value, T>::type
		getNumber(lua_State* L, int32_t arg)
		{
			const double num = lua_tonumber(L, arg);
			if constexpr (std::is_integral<T>::value)
			{
				if (std::isnan(num))
				{
					reportErrorFunc(L, fmt::format("Argument {} has out-of-range value for {}: {}", arg, typeid(T).name(), num));
					return 0;
				}
				if (num < static_cast<double>(std::numeric_limits<T>::lowest()))
				{
					reportErrorFunc(L, fmt::format("Argument {} has out-of-range value for {}: {}", arg, typeid(T).name(), num));
					return std::numeric_limits<T>::lowest();
				}
				if (num >= static_cast<double>(std::numeric_limits<T>::max()))
				{
					if (num > static_cast<double>(std::numeric_limits<T>::max()))
					{
						reportErrorFunc(L, fmt::format("Argument {} has out-of-range value for {}: {}", arg, typeid(T).name(), num));
					}
					return std::numeric_limits<T>::max();
				}
			}

			return static_cast<T>(num);
		}

		template <typename T>
		static T getNumber(lua_State* L, int32_t arg, T defaultValue)
		{
			const auto parameters = lua_gettop(L);
			if (parameters == 0 or arg > parameters or lua_isnoneornil(L, arg) or not lua_isnumber(L, arg))
			{
				return defaultValue;
			}
			return getNumber<T>(L, arg);
		}
	
		template<class T>
		static T* getUserdata(lua_State* L, int32_t arg)
		{
			T** userdata = getRawUserdata<T>(L, arg);
			if (!userdata) {
				return nullptr;
			}
			return *userdata;
		}
	
		template<class T>
		static T** getRawUserdata(lua_State* L, int32_t arg)
		{
			return static_cast<T**>(lua_touserdata(L, arg));
		}

		template <class T>
		static bool matchesSharedPtrType(lua_State* L, int32_t arg)
		{
			if (lua_type(L, arg) != LUA_TUSERDATA or lua_rawlen(L, arg) != sizeof(std::shared_ptr<T>))
			{
				return false;
			}

			using BaseT = std::remove_cv_t<T>;
			if constexpr (std::is_same_v<BaseT, Item>)
			{
				const LuaDataType type = getUserdataType(L, arg);
				return type == LuaData_Item or type == LuaData_Container or type == LuaData_Teleport;
			}
			else if constexpr (std::is_same_v<BaseT, Creature>)
			{
				const LuaDataType type = getUserdataType(L, arg);
				return type == LuaData_Player or type == LuaData_Monster or type == LuaData_Npc;
			}
			else if constexpr (std::is_same_v<BaseT, Player>)
			{
				return getUserdataType(L, arg) == LuaData_Player;
			}
			else if constexpr (std::is_same_v<BaseT, Monster>)
			{
				return getUserdataType(L, arg) == LuaData_Monster;
			}
			else if constexpr (std::is_same_v<BaseT, Npc>)
			{
				return getUserdataType(L, arg) == LuaData_Npc;
			}
			else if constexpr (std::is_same_v<BaseT, Tile>)
			{
				return getUserdataType(L, arg) == LuaData_Tile;
			}
			else if constexpr (std::is_same_v<BaseT, Guild>)
			{
				return luaL_testudata(L, arg, "Guild") != nullptr;
			}
			else if constexpr (std::is_same_v<BaseT, Party>)
			{
				return luaL_testudata(L, arg, "Party") != nullptr;
			}
			else
			{
				return true;
			}
		}

		template <class T>
		static std::shared_ptr<T>* getSharedPtrPtr(lua_State* L, int32_t arg)
		{
			if (not matchesSharedPtrType<T>(L, arg))
			{
				return nullptr;
			}
			return static_cast<std::shared_ptr<T>*>(lua_touserdata(L, arg));
		}

		template<class T>
		static std::shared_ptr<T>& getSharedPtr(lua_State* L, int32_t arg)
		{
			if (auto* ptr = getSharedPtrPtr<T>(L, arg))
			{
				return *ptr;
			}
			static thread_local std::shared_ptr<T> empty;
			empty.reset();
			return empty;
		}

		template <class T>
		static intrusive_ptr<T>* getCombatHandlePtr(lua_State* L, int32_t arg)
		{
			if (lua_type(L, arg) != LUA_TUSERDATA or lua_rawlen(L, arg) != sizeof(intrusive_ptr<T>))
			{
				return nullptr;
			}
			return static_cast<intrusive_ptr<T>*>(luaL_testudata(L, arg, "Combat"));
		}

		template<class T>
		static intrusive_ptr<T>& getCombatHandle(lua_State* L, int32_t arg)
		{
			if (auto* ptr = getCombatHandlePtr<T>(L, arg))
			{
				return *ptr;
			}
			static thread_local intrusive_ptr<T> empty;
			empty.reset();
			return empty;
		}

		template<class T>
		static void pushCombatHandle(lua_State* L, intrusive_ptr<T> value)
		{
			void* ud = lua_newuserdatauv(L, sizeof(intrusive_ptr<T>), 0);
			new (ud) intrusive_ptr<T>(std::move(value));
		}

		static bool getBoolean(lua_State* L, int32_t arg)
		{
			return lua_toboolean(L, arg) != 0;
		}
	
		static bool getBoolean(lua_State* L, int32_t arg, bool defaultValue)
		{
			return lua_isnoneornil(L, arg) ? defaultValue : (lua_toboolean(L, arg) != 0);
		}

		static std::string getString(lua_State* L, int32_t arg);
		static std::string getString(lua_State* L, int32_t arg, const std::string& fallback);
		static Position getPosition(lua_State* L, int32_t arg, int32_t& stackpos);
		static Position getPosition(lua_State* L, int32_t arg);
		static Outfit_t getOutfit(lua_State* L, int32_t arg);
		static Outfit getOutfitClass(lua_State* L, int32_t arg);
	
		static InstantSpell* getInstantSpell(lua_State* L, int32_t arg);

		static BlackTek::GameModel getGameModel(lua_State* L, int32_t arg);
		static CreaturePtr getCreature(lua_State* L, int32_t arg);
		static PlayerPtr getPlayer(lua_State* L, int32_t arg);

		template<typename T>
		static T getField(lua_State* L, int32_t arg, const std::string& key)
		{
			lua_getfield(L, arg, key.c_str());
			return getNumber<T>(L, -1);
		}

		template <typename T, typename... Args>
		static T getField(lua_State* L, int32_t arg, const std::string& key, T&& defaultValue)
		{
			lua_getfield(L, arg, key.c_str());
			return getNumber<T>(L, -1, std::forward<T>(defaultValue));
		}

		static std::string getFieldString(lua_State* L, int32_t arg, const std::string& key);

		static LuaDataType getUserdataType(lua_State* L, int32_t arg);

		// Is
		static bool isNumber(lua_State* L, int32_t arg)
		{
			return lua_type(L, arg) == LUA_TNUMBER;
		}
	
		static bool isString(lua_State* L, int32_t arg)
		{
			return lua_isstring(L, arg) != 0;
		}
	
		static bool isBoolean(lua_State* L, int32_t arg)
		{
			return lua_isboolean(L, arg);
		}
	
		static bool isTable(lua_State* L, int32_t arg)
		{
			return lua_istable(L, arg);
		}
	
		static bool isFunction(lua_State* L, int32_t arg)
		{
			return lua_isfunction(L, arg);
		}
	
		static bool isUserdata(lua_State* L, int32_t arg)
		{
			return lua_isuserdata(L, arg) != 0;
		}

		// Push
		static void pushBoolean(lua_State* L, bool value);
		static void pushInstantSpell(lua_State* L, const InstantSpell& spell);
		static void pushPosition(lua_State* L, const Position& position, int32_t stackpos = 0);
		static void pushSpell(lua_State* L, const Spell& spell);
		static void pushOutfit(lua_State* L, const Outfit_t& outfit);
		static void pushOutfit(lua_State* L, const Outfit* outfit);
		static void pushMount(lua_State* L, const Mount* mount);
		static void pushLoot(lua_State* L, const std::vector<LootBlock>& lootList);

		static void pushDamageModifier(lua_State *L, const std::shared_ptr<BlackTek::DamageModifier> &modifier);

		static void setField(lua_State* L, const char* index, std::floating_point auto value)
		{
			lua_pushnumber(L, value);
			lua_setfield(L, -2, index);
		}

		static void setField(lua_State* L, const char* index, IntLuaType auto value)
		{
			lua_pushinteger(L, value);
			lua_setfield(L, -2, index);
		}

		static void setField(lua_State* L, const char* index, Boolean auto value)
		{
			lua_pushboolean(L, value);
			lua_setfield(L, -2, index);
		}
	        
		static void setField(lua_State* L, const char* index, StringType auto value)
		{
			pushString(L, value);
			lua_setfield(L, -2, index);
		}

		static std::string escapeString(const std::string& string);

#ifndef LUAJIT_VERSION
		static const luaL_Reg luaBitReg[7];
#endif
		static const luaL_Reg luaConfigManagerTable[4];
		static const luaL_Reg luaDatabaseTable[9];
		static const luaL_Reg luaResultTable[6];

		static int protectedCall(lua_State* L, int nargs, int nresults);

	protected:
		virtual bool closeState();

		void registerFunctions();

		void registerMethod(const std::string& globalName, const std::string& methodName, lua_CFunction func) const;
		// Registers a method as a closure with a single integer upvalue (accessible via lua_upvalueindex(1)).
		void registerMethodClosure(const std::string& globalName, const std::string& methodName, lua_CFunction func, int upvalue) const;

		static std::string getErrorDesc(ErrorCode_t code);

		lua_State* luaState = nullptr;

		int32_t eventTableRef = -1;
		int32_t runningEventId = EVENT_ID_USER;

		//script file cache
		std::map<int32_t, std::string> cacheFiles;

	private:
		void registerClass(const std::string& className, const std::string& baseClass, lua_CFunction newFunction = nullptr) const;
		void registerTable(const std::string& tableName) const;
		void registerMetaMethod(const std::string& className, const std::string& methodName, lua_CFunction func) const;
		void registerLogChannel(const std::string& luaKey, BlackTek::Console::ChannelType channel) const;
		void registerGlobalMethod(const std::string& functionName, lua_CFunction func) const;
		void registerVariable(const std::string& tableName, const std::string& name, lua_Number value) const;
		void registerGlobalVariable(const std::string& name, lua_Number value) const;
		void registerGlobalBoolean(const std::string& name, bool value) const;

		static std::string getStackTrace(lua_State* L, const std::string& error_desc);

		static bool getArea(lua_State* L, std::vector<uint32_t>& vec, uint32_t& rows);

		//lua functions
		static int luaDoPlayerAddItem(lua_State* L);

		//get item info
		static int luaGetDepotId(lua_State* L);

		//get world info
		static int luaGetWorldTime(lua_State* L);
		static int luaGetWorldUpTime(lua_State* L);
		static int luaGetWorldLight(lua_State* L);
		static int luaSetWorldLight(lua_State* L);

		//get subtype name
		static int luaGetSubTypeName(lua_State* L);

		//type validation
		static int luaIsDepot(lua_State* L);
		static int luaIsMoveable(lua_State* L);
		static int luaIsValidUID(lua_State* L);

		//combat stuff
		static int luaCreateCombatArea(lua_State* L);
		static int luaDoAreaCombat(lua_State* L);
		static int luaDoTargetCombat(lua_State* L);
		static int luaDoChallengeCreature(lua_State* L);

		static int luaDebugPrint(lua_State* L);

		//log table — callable channel tables (log.system(...)) and tier methods (log.system.warn(...))
		static int luaLogChannelCall(lua_State* L);
		static int luaLogChannelWarn(lua_State* L);
		static int luaLogChannelError(lua_State* L);
		static int luaLogChannelDebug(lua_State* L);
		static int luaLogStats(lua_State* L);
		static int luaLogTail(lua_State* L);

		static int luaAddEvent(lua_State* L);
		static int luaStopEvent(lua_State* L);

		static int luaSaveServer(lua_State* L);
		static int luaCleanMap(lua_State* L);

		static int luaIsInWar(lua_State* L);

		static int luaGetWaypointPositionByName(lua_State* L);

		static int luaSendChannelMessage(lua_State* L);
		static int luaSendGuildChannelMessage(lua_State* L);

		static int luaIsScriptsInterface(lua_State* L);

#ifndef LUAJIT_VERSION
		static int luaBitNot(lua_State* L);
		static int luaBitAnd(lua_State* L);
		static int luaBitOr(lua_State* L);
		static int luaBitXor(lua_State* L);
		static int luaBitLeftShift(lua_State* L);
		static int luaBitRightShift(lua_State* L);
#endif

		static int luaConfigManagerGetString(lua_State* L);
		static int luaConfigManagerGetNumber(lua_State* L);
		static int luaConfigManagerGetBoolean(lua_State* L);

		static int luaDatabaseExecute(lua_State* L);
		static int luaDatabaseAsyncExecute(lua_State* L);
		static int luaDatabaseStoreQuery(lua_State* L);
		static int luaDatabaseAsyncStoreQuery(lua_State* L);
		static int luaDatabaseEscapeString(lua_State* L);
		static int luaDatabaseEscapeBlob(lua_State* L);
		static int luaDatabaseLastInsertId(lua_State* L);
		static int luaDatabaseTableExists(lua_State* L);

		static int luaResultGetNumber(lua_State* L);
		static int luaResultGetString(lua_State* L);
		static int luaResultGetStream(lua_State* L);
		static int luaResultNext(lua_State* L);
		static int luaResultFree(lua_State* L);

		// Userdata
		static int luaUserdataCompare(lua_State* L);

		// _G
		static int luaIsType(lua_State* L);
		static int luaRawGetMetatable(lua_State* L);

		// os
		static int luaSystemTime(lua_State* L);

		// table
		static int luaTableCreate(lua_State* L);
		static int luaTablePack(lua_State* L);

		// DB Insert
		static int luaDBInsertCreate(lua_State* L);
		static int luaDBInsertDelete(lua_State* L);
		static int luaDBInsertAddRow(lua_State* L);
		static int luaDBInsertExecute(lua_State* L);

		// DB Transaction
		static int luaDBTransactionCreate(lua_State* L);
		static int luaDBTransactionDelete(lua_State* L);
		static int luaDBTransactionBegin(lua_State* L);
		static int luaDBTransactionCommit(lua_State* L);

		// Game
		static int luaGameGetSpectators(lua_State* L);
		static int luaGameGetPlayers(lua_State* L);
		static int luaGameGetNpcs(lua_State* L);
		static int luaGameGetMonsters(lua_State* L);
		static int luaGameLoadMap(lua_State* L);

		static int luaGameGetExperienceStage(lua_State* L);
		static int luaGameGetExperienceForLevel(lua_State* L);
		static int luaGameGetMonsterCount(lua_State* L);
		static int luaGameGetPlayerCount(lua_State* L);
		static int luaGameGetNpcCount(lua_State* L);
		static int luaGameGetMonsterTypes(lua_State* L);
		static int luaGameGetCurrencyItems(lua_State* L);

		static int luaGameGetTowns(lua_State* L);
		static int luaGameGetHouses(lua_State* L);
		static int luaGameGetOutfits(lua_State* L);
		static int luaGameGetMounts(lua_State* L);
		static int luaGameGetVocations(lua_State* L);

		static int luaGameGetGameState(lua_State* L);
		static int luaGameSetGameState(lua_State* L);

		static int luaGameGetWorldType(lua_State* L);
		static int luaGameSetWorldType(lua_State* L);

		static int luaGameGetItemAttributeByName(lua_State* L);
		static int luaGameGetReturnMessage(lua_State* L);

		static int luaGameCreateItem(lua_State* L);
		static int luaGameCreateContainer(lua_State* L);
		static int luaGameCreateMonster(lua_State* L);
		static int luaGameCreateNpc(lua_State* L);
		static int luaGameCreateTile(lua_State* L);
		static int luaGameCreateMonsterType(lua_State* L);

		static int luaGameStartRaid(lua_State* L);

		static int luaGameGetClientVersion(lua_State* L);

		static int luaGameReload(lua_State* L);

		static int luaGameGetAccountStorageValue(lua_State* L);
		static int luaGameSetAccountStorageValue(lua_State* L);
		static int luaGameSaveAccountStorageValues(lua_State* L);

		static int luaGameSendDiscordWebhook(lua_State* L);

		// Variant
		static int luaVariantCreate(lua_State* L);

		static int luaVariantGetNumber(lua_State* L);
		static int luaVariantGetString(lua_State* L);
		static int luaVariantGetPosition(lua_State* L);
		static int luaVariantGetType(lua_State* L);

		// Position
		static int luaPositionCreate(lua_State* L);
		static int luaPositionAdd(lua_State* L);
		static int luaPositionSub(lua_State* L);
		static int luaPositionCompare(lua_State* L);

		static int luaPositionGetDistance(lua_State* L);
		static int luaPositionIsSightClear(lua_State* L);

		static int luaPositionSendMagicEffect(lua_State* L);
		static int luaPositionSendDistanceEffect(lua_State* L);

		// Tile
		static int luaTileCreate(lua_State* L);
		static int luaTileDelete(lua_State* L);
		static int luaTileRemove(lua_State* L);

		static int luaTileGetPosition(lua_State* L);
		static int luaTileGetGround(lua_State* L);
		static int luaTileGetThing(lua_State* L);
		static int luaTileGetThingCount(lua_State* L);
		static int luaTileGetTopVisibleThing(lua_State* L);

		static int luaTileGetTopTopItem(lua_State* L);
		static int luaTileGetTopDownItem(lua_State* L);
		static int luaTileGetFieldItem(lua_State* L);

		static int luaTileGetItemById(lua_State* L);
		static int luaTileGetItemByType(lua_State* L);
		static int luaTileGetItemByTopOrder(lua_State* L);
		static int luaTileGetItemCountById(lua_State* L);

		static int luaTileGetBottomCreature(lua_State* L);
		static int luaTileGetTopCreature(lua_State* L);
		static int luaTileGetBottomVisibleCreature(lua_State* L);
		static int luaTileGetTopVisibleCreature(lua_State* L);

		static int luaTileGetItems(lua_State* L);
		static int luaTileGetItemCount(lua_State* L);
		static int luaTileGetDownItemCount(lua_State* L);
		static int luaTileGetTopItemCount(lua_State* L);

		static int luaTileGetCreatures(lua_State* L);
		static int luaTileGetCreatureCount(lua_State* L);

		static int luaTileHasProperty(lua_State* L);
		static int luaTileHasFlag(lua_State* L);
		static int luaTileQueryAdd(lua_State* L);

		static int luaTileGetThingIndex(lua_State* L);

		static int luaTileAddItem(lua_State* L);
		static int luaTileAddItemEx(lua_State* L);

		static int luaTileGetHouse(lua_State* L);

		// NetworkMessage
		static int luaNetworkMessageCreate(lua_State* L);
		static int luaNetworkMessageDelete(lua_State* L);

		static int luaNetworkMessageGetByte(lua_State* L);
		static int luaNetworkMessageGetU16(lua_State* L);
		static int luaNetworkMessageGetU32(lua_State* L);
		static int luaNetworkMessageGetU64(lua_State* L);
		static int luaNetworkMessageGetString(lua_State* L);
		static int luaNetworkMessageGetPosition(lua_State* L);

		static int luaNetworkMessageAddByte(lua_State* L);
		static int luaNetworkMessageAddU16(lua_State* L);
		static int luaNetworkMessageAddU32(lua_State* L);
		static int luaNetworkMessageAddU64(lua_State* L);
		static int luaNetworkMessageAddString(lua_State* L);
		static int luaNetworkMessageAddPosition(lua_State* L);
		static int luaNetworkMessageAddDouble(lua_State* L);
		static int luaNetworkMessageAddItem(lua_State* L);
		static int luaNetworkMessageAddItemId(lua_State* L);

		static int luaNetworkMessageReset(lua_State* L);
		static int luaNetworkMessageSeek(lua_State* L);
		static int luaNetworkMessageTell(lua_State* L);
		static int luaNetworkMessageLength(lua_State* L);
		static int luaNetworkMessageSkipBytes(lua_State* L);
		static int luaNetworkMessageSendToPlayer(lua_State* L);

		// ModalWindow
		static int luaModalWindowCreate(lua_State* L);
		static int luaModalWindowDelete(lua_State* L);

		static int luaModalWindowGetId(lua_State* L);
		static int luaModalWindowGetTitle(lua_State* L);
		static int luaModalWindowGetMessage(lua_State* L);

		static int luaModalWindowSetTitle(lua_State* L);
		static int luaModalWindowSetMessage(lua_State* L);

		static int luaModalWindowGetButtonCount(lua_State* L);
		static int luaModalWindowGetChoiceCount(lua_State* L);

		static int luaModalWindowAddButton(lua_State* L);
		static int luaModalWindowAddChoice(lua_State* L);

		static int luaModalWindowGetDefaultEnterButton(lua_State* L);
		static int luaModalWindowSetDefaultEnterButton(lua_State* L);

		static int luaModalWindowGetDefaultEscapeButton(lua_State* L);
		static int luaModalWindowSetDefaultEscapeButton(lua_State* L);

		static int luaModalWindowHasPriority(lua_State* L);
		static int luaModalWindowSetPriority(lua_State* L);

		static int luaModalWindowSendToPlayer(lua_State* L);

		// Item
		static int luaItemCreate(lua_State* L);
		static int luaItemDelete(lua_State* L);

		static int luaItemIsItem(lua_State* L);

		static int luaItemGetParent(lua_State* L);
		static int luaItemGetTopParent(lua_State* L);

		static int luaItemGetId(lua_State* L);

		static int luaItemClone(lua_State* L);
		static int luaItemSplit(lua_State* L);
		static int luaItemRemove(lua_State* L);

		static int luaItemGetUniqueId(lua_State* L);
		static int luaItemGetActionId(lua_State* L);
		static int luaItemSetActionId(lua_State* L);

		static int luaItemGetCount(lua_State* L);
		static int luaItemGetCharges(lua_State* L);
		static int luaItemGetFluidType(lua_State* L);
		static int luaItemGetWeight(lua_State* L);
		static int luaItemGetWorth(lua_State* L);

		static int luaItemGetSubType(lua_State* L);

		static int luaItemGetName(lua_State* L);
		static int luaItemGetPluralName(lua_State* L);
		static int luaItemGetArticle(lua_State* L);

		static int luaItemGetPosition(lua_State* L);
		static int luaItemGetTile(lua_State* L);

		static int luaItemHasAttribute(lua_State* L);
		static int luaItemGetAttribute(lua_State* L);
		static int luaItemSetAttribute(lua_State* L);
		static int luaItemRemoveAttribute(lua_State* L);
		static int luaItemGetCustomAttribute(lua_State* L);
		static int luaItemSetCustomAttribute(lua_State* L);
		static int luaItemRemoveCustomAttribute(lua_State* L);

		static int luaItemMoveTo(lua_State* L);
		static int luaItemTransform(lua_State* L);
		static int luaItemDecay(lua_State* L);

		static int luaItemGetDescription(lua_State* L);
		static int luaItemGetSpecialDescription(lua_State* L);

		static int luaItemHasProperty(lua_State* L);
		static int luaItemIsLoadedFromMap(lua_State* L);

		static int luaItemSetStoreItem(lua_State* L);
		static int luaItemIsStoreItem(lua_State* L);

		static int luaItemAddAugment(lua_State* L);
		static int luaItemRemoveAugment(lua_State* L);
		static int luaItemIsAugmented(lua_State* L);
		static int luaItemHasAugment(lua_State* L);
		static int luaItemGetAugments(lua_State* L);

		static int luaItemGiveCustomSkill(lua_State* L);
		static int luaItemAddCustomSkill(lua_State* L);
		static int luaItemSubtractCustomSkill(lua_State* L);
		static int luaItemAddBonusCustomSkill(lua_State* L);
		static int luaItemSubtractBonusSkill(lua_State* L);
		static int luaItemClearBonusSkill(lua_State* L);
		static int luaItemRemoveCustomSkill(lua_State* L);
		static int luaItemHasCustomSkill(lua_State* L);
		static int luaItemCanGainSkillLevels(lua_State* L);
		static int luaItemGetCustomSkillLevel(lua_State* L);
		static int luaItemGetCustomSkillUserData(lua_State* L);
		static int luaItemGiveStat(lua_State* L);
		static int luaItemRemoveStat(lua_State* L);
		static int luaItemIncreaseStat(lua_State* L);
		static int luaItemDecreaseStat(lua_State* L);
		static int luaItemHasStat(lua_State* L);
		static int luaItemGetStat(lua_State* L);
		static int luaItemGetStats(lua_State* L);


		// DamageModifier
		static int luaDamageModifierCreate(lua_State* L);
		static int luaAugmentRegister(lua_State* L);
		static int luaDamageModifierSetType(lua_State* L);
		static int luaDamageModifierSetStance(lua_State* L);
		static int luaDamageModifierSetChance(lua_State* L);
		static int luaDamageModifierSetValue(lua_State* L);
		static int luaDamageModifierSetRateFactor(lua_State* L);
		static int luaDamageModifierSetCombatFilter(lua_State* L);
		static int luaDamageModifierSetOriginFilter(lua_State* L);
		static int luaDamageModifierSetRaceFilter(lua_State* L);
		static int luaDamageModifierSetCreatureTypeFilter(lua_State* L);
		static int luaDamageModifierSetCreatureName(lua_State* L);
		static int luaDamageModifierGetType(lua_State* L);
		static int luaDamageModifierGetStance(lua_State* L);
		static int luaDamageModifierGetChance(lua_State* L);
		static int luaDamageModifierGetValue(lua_State* L);
		static int luaDamageModifierGetFactor(lua_State* L);
		static int luaDamageModifierGetCombatType(lua_State* L);
		static int luaDamageModifierGetOriginType(lua_State* L);
		static int luaDamageModifierGetRaceType(lua_State* L);
		static int luaDamageModifierGetCreatureType(lua_State* L);
		static int luaDamageModifierGetCreatureName(lua_State* L);
		static int luaDamageModifierGetConversionType(lua_State* L);
		static int luaDamageModifierIsPercent(lua_State* L);


		// Augment
		static int luaAugmentCreate(lua_State* L);
		static int luaAugmentSetName(lua_State* L);
		static int luaAugmentSetDescription(lua_State* L);
		static int luaAugmentGetName(lua_State* L);
		static int luaAugmentGetDescription(lua_State* L);
		static int luaAugmentAddDamageModifier(lua_State* L);
		static int luaAugmentRemoveDamageModifier(lua_State* L);
		static int luaAugmentGetAttackModifiers(lua_State* L);
		static int luaAugmentGetDefenseModifiers(lua_State* L);

		// Container
		static int luaContainerCreate(lua_State* L);
		static int luaContainerDelete(lua_State* L);

		static int luaContainerGetSize(lua_State* L);
		static int luaContainerGetCapacity(lua_State* L);
		static int luaContainerGetEmptySlots(lua_State* L);
		static int luaContainerGetContentDescription(lua_State* L);
		static int luaContainerGetItems(lua_State* L);
		static int luaContainerGetItemHoldingCount(lua_State* L);
		static int luaContainerGetItemCountById(lua_State* L);

		static int luaContainerGetItem(lua_State* L);
		static int luaContainerHasItem(lua_State* L);
		static int luaContainerAddItem(lua_State* L);
		static int luaContainerAddItemEx(lua_State* L);
		static int luaContainerGetCorpseOwner(lua_State* L);

		// Teleport
		static int luaTeleportCreate(lua_State* L);
		static int luaTeleportDelete(lua_State* L);

		static int luaTeleportGetDestination(lua_State* L);
		static int luaTeleportSetDestination(lua_State* L);

		// Creature
		static int luaCreatureCreate(lua_State* L);
		static int luaCreatureDelete(lua_State* L);

		static int luaCreatureGetEvents(lua_State* L);
		static int luaCreatureRegisterEvent(lua_State* L);
		static int luaCreatureUnregisterEvent(lua_State* L);

		static int luaCreatureIsRemoved(lua_State* L);
		static int luaCreatureIsCreature(lua_State* L);
		static int luaCreatureIsInGhostMode(lua_State* L);
		static int luaCreatureIsHealthHidden(lua_State* L);
		static int luaCreatureIsMovementBlocked(lua_State* L);
		static int luaCreatureIsImmune(lua_State* L);

		static int luaCreatureCanSee(lua_State* L);
		static int luaCreatureCanSeeCreature(lua_State* L);
		static int luaCreatureCanSeeGhostMode(lua_State* L);
		static int luaCreatureCanSeeInvisibility(lua_State* L);

		static int luaCreatureGetParent(lua_State* L);

		static int luaCreatureGetId(lua_State* L);
		static int luaCreatureGetName(lua_State* L);

		static int luaCreatureGetTarget(lua_State* L);
		static int luaCreatureSetTarget(lua_State* L);

		static int luaCreatureGetFollowCreature(lua_State* L);
		static int luaCreatureSetFollowCreature(lua_State* L);

		static int luaCreatureGetMaster(lua_State* L);
		static int luaCreatureSetMaster(lua_State* L);

		static int luaCreatureGetLight(lua_State* L);
		static int luaCreatureSetLight(lua_State* L);

		static int luaCreatureGetSpeed(lua_State* L);
		static int luaCreatureGetBaseSpeed(lua_State* L);
		static int luaCreatureChangeSpeed(lua_State* L);

		static int luaCreatureSetDropLoot(lua_State* L);
		static int luaCreatureSetSkillLoss(lua_State* L);

		static int luaCreatureGetPosition(lua_State* L);
		static int luaCreatureGetTile(lua_State* L);
		static int luaCreatureGetDirection(lua_State* L);
		static int luaCreatureSetDirection(lua_State* L);

		static int luaCreatureGetHealth(lua_State* L);
		static int luaCreatureSetHealth(lua_State* L);
		static int luaCreatureAddHealth(lua_State* L);
		static int luaCreatureGetMaxHealth(lua_State* L);
		static int luaCreatureSetMaxHealth(lua_State* L);
		static int luaCreatureSetHiddenHealth(lua_State* L);
		static int luaCreatureSetMovementBlocked(lua_State* L);

		static int luaCreatureGetSkull(lua_State* L);
		static int luaCreatureSetSkull(lua_State* L);

		static int luaCreatureGetOutfit(lua_State* L);
		static int luaCreatureSetOutfit(lua_State* L);

		static int luaCreatureGetCondition(lua_State* L);
		static int luaCreatureAddCondition(lua_State* L);
		static int luaCreatureRemoveCondition(lua_State* L);
		static int luaCreatureHasCondition(lua_State* L);

		static int luaCreatureRemove(lua_State* L);
		static int luaCreatureTeleportTo(lua_State* L);
		static int luaCreatureSay(lua_State* L);

		static int luaCreatureGetDamageMap(lua_State* L);

		static int luaCreatureGetSummons(lua_State* L);

		static int luaCreatureGetDescription(lua_State* L);

		static int luaCreatureGetPathTo(lua_State* L);
		static int luaCreatureMove(lua_State* L);

		static int luaCreatureGetZone(lua_State* L);

		static int luaCreatureGiveCustomSkill(lua_State* L);
		static int luaCreatureAddCustomSkill(lua_State* L);
		static int luaCreatureSubtractCustomSkill(lua_State* L);
		static int luaCreatureAddBonusCustomSkill(lua_State* L);
		static int luaCreatureSubtractBonusSkill(lua_State* L);
		static int luaCreatureClearBonusSkill(lua_State* L);
		static int luaCreatureRemoveCustomSkill(lua_State* L);
		static int luaCreatureHasCustomSkill(lua_State* L);
		static int luaCreatureCanGainSkillLevels(lua_State* L);
		static int luaCreatureGetCustomSkillLevel(lua_State* L);
		static int luaCreatureGetCustomSkillUserData(lua_State* L);
		static int luaCreatureGiveStat(lua_State* L);
		static int luaCreatureRemoveStat(lua_State* L);
		static int luaCreatureIncreaseStat(lua_State* L);
		static int luaCreatureDecreaseStat(lua_State* L);
		static int luaCreatureHasStat(lua_State* L);
		static int luaCreatureGetStat(lua_State* L);
		static int luaCreatureGetStats(lua_State* L);

		// Stat
		static int luaStatCreate(lua_State* L);
		static int luaStatDestroy(lua_State* L);
		static int luaStatIncrease(lua_State* L);
		static int luaStatDecrease(lua_State* L);
		static int luaStatMaxIncrease(lua_State* L);
		static int luaStatMaxDecrease(lua_State* L);
		static int luaStatId(lua_State* L);
		static int luaStatBaseMax(lua_State* L);
		static int luaStatMax(lua_State* L);
		static int luaStatValue(lua_State* L);
		static int luaStatAddModifier(lua_State* L);
		static int luaStatRemoveModifier(lua_State* L);
		

		// StatModifier
		static int luaStatModifierCreate(lua_State* L);
		static int luaStatModifierDestroy(lua_State* L);
		static int luaStatModifierType(lua_State* L);
		static int luaStatModifierValue(lua_State* L);

		// Player
		static int luaPlayerCreate(lua_State* L);
		static int luaPlayerDelete(lua_State* L);

		static int luaPlayerIsPlayer(lua_State* L);

		static int luaPlayerGetGuid(lua_State* L);
		static int luaPlayerGetIp(lua_State* L);
		static int luaPlayerGetAccountId(lua_State* L);
		static int luaPlayerGetLastLoginSaved(lua_State* L);
		static int luaPlayerGetLastLogout(lua_State* L);

		static int luaPlayerGetAccountType(lua_State* L);
		static int luaPlayerSetAccountType(lua_State* L);

		static int luaPlayerGetCapacity(lua_State* L);
		static int luaPlayerSetCapacity(lua_State* L);

		static int luaPlayerGetFreeCapacity(lua_State* L);
		static int luaPlayerGetDepotItemCount(lua_State* L);

		static int luaPlayerGetDepotChest(lua_State* L);
		static int luaPlayerGetInbox(lua_State* L);
		static int luaPlayerGetRewardChest(lua_State* L);

		static int luaPlayerGetSkullTime(lua_State* L);
		static int luaPlayerSetSkullTime(lua_State* L);
		static int luaPlayerGetDeathPenalty(lua_State* L);

		static int luaPlayerGetExperience(lua_State* L);
		static int luaPlayerAddExperience(lua_State* L);
		static int luaPlayerRemoveExperience(lua_State* L);
		static int luaPlayerGetLevel(lua_State* L);

		static int luaPlayerGetMagicLevel(lua_State* L);
		static int luaPlayerGetBaseMagicLevel(lua_State* L);
		static int luaPlayerGetMana(lua_State* L);
		static int luaPlayerAddMana(lua_State* L);
		static int luaPlayerGetMaxMana(lua_State* L);
		static int luaPlayerSetMaxMana(lua_State* L);
		static int luaPlayerGetManaSpent(lua_State* L);
		static int luaPlayerAddManaSpent(lua_State* L);
		static int luaPlayerRemoveManaSpent(lua_State* L);

		static int luaPlayerGetBaseMaxHealth(lua_State* L);
		static int luaPlayerGetBaseMaxMana(lua_State* L);

		static int luaPlayerGetSkillLevel(lua_State* L);
		static int luaPlayerGetEffectiveSkillLevel(lua_State* L);
		static int luaPlayerGetSkillPercent(lua_State* L);
		static int luaPlayerGetSkillTries(lua_State* L);
		static int luaPlayerAddSkillTries(lua_State* L);
		static int luaPlayerRemoveSkillTries(lua_State* L);
		static int luaPlayerGetSpecialSkill(lua_State* L);
		static int luaPlayerAddSpecialSkill(lua_State* L);

		static int luaPlayerAddOfflineTrainingTime(lua_State* L);
		static int luaPlayerGetOfflineTrainingTime(lua_State* L);
		static int luaPlayerRemoveOfflineTrainingTime(lua_State* L);

		static int luaPlayerAddOfflineTrainingTries(lua_State* L);

		static int luaPlayerGetOfflineTrainingSkill(lua_State* L);
		static int luaPlayerSetOfflineTrainingSkill(lua_State* L);

		static int luaPlayerGetItemCount(lua_State* L);
		static int luaPlayerGetItemById(lua_State* L);

		static int luaPlayerGetVocation(lua_State* L);
		static int luaPlayerSetVocation(lua_State* L);

		static int luaPlayerGetSex(lua_State* L);
		static int luaPlayerSetSex(lua_State* L);

		static int luaPlayerGetTown(lua_State* L);
		static int luaPlayerSetTown(lua_State* L);

		static int luaPlayerGetGuild(lua_State* L);
		static int luaPlayerSetGuild(lua_State* L);

		static int luaPlayerGetGuildLevel(lua_State* L);
		static int luaPlayerSetGuildLevel(lua_State* L);

		static int luaPlayerGetGuildNick(lua_State* L);
		static int luaPlayerSetGuildNick(lua_State* L);

		static int luaPlayerGetGroup(lua_State* L);
		static int luaPlayerSetGroup(lua_State* L);

		static int luaPlayerGetStamina(lua_State* L);
		static int luaPlayerSetStamina(lua_State* L);

		static int luaPlayerGetSoul(lua_State* L);
		static int luaPlayerAddSoul(lua_State* L);
		static int luaPlayerGetMaxSoul(lua_State* L);

		static int luaPlayerGetBankBalance(lua_State* L);
		static int luaPlayerSetBankBalance(lua_State* L);

		static int luaPlayerGetStorageValue(lua_State* L);
		static int luaPlayerSetStorageValue(lua_State* L);

		static int luaPlayerAddItem(lua_State* L);
		static int luaPlayerAddItemEx(lua_State* L);
		static int luaPlayerRemoveItem(lua_State* L);

		static int luaPlayerGetMoney(lua_State* L);
		static int luaPlayerAddMoney(lua_State* L);
		static int luaPlayerRemoveMoney(lua_State* L);

		static int luaPlayerShowTextDialog(lua_State* L);

		static int luaPlayerSendTextMessage(lua_State* L);
		static int luaPlayerSendChannelMessage(lua_State* L);
		static int luaPlayerSendPrivateMessage(lua_State* L);
		static int luaPlayerRefreshWorldView(lua_State* L);

		static int luaPlayerChannelSay(lua_State* L);
		static int luaPlayerOpenChannel(lua_State* L);

		static int luaPlayerGetSlotItem(lua_State* L);

		static int luaPlayerGetParty(lua_State* L);

		static int luaPlayerAddOutfit(lua_State* L);
		static int luaPlayerAddOutfitAddon(lua_State* L);
		static int luaPlayerRemoveOutfit(lua_State* L);
		static int luaPlayerRemoveOutfitAddon(lua_State* L);
		static int luaPlayerHasOutfit(lua_State* L);
		static int luaPlayerCanWearOutfit(lua_State* L);
		static int luaPlayerSendOutfitWindow(lua_State* L);
		static int luaPlayerForgetModalWindow(lua_State* L);

		static int luaPlayerAddMount(lua_State* L);
		static int luaPlayerRemoveMount(lua_State* L);
		static int luaPlayerHasMount(lua_State* L);

		static int luaPlayerGetPremiumEndsAt(lua_State* L);
		static int luaPlayerSetPremiumEndsAt(lua_State* L);

		static int luaPlayerHasBlessing(lua_State* L);
		static int luaPlayerAddBlessing(lua_State* L);
		static int luaPlayerRemoveBlessing(lua_State* L);

		static int luaPlayerCanLearnSpell(lua_State* L);
		static int luaPlayerLearnSpell(lua_State* L);
		static int luaPlayerForgetSpell(lua_State* L);
		static int luaPlayerHasLearnedSpell(lua_State* L);

		static int luaPlayerSendTutorial(lua_State* L);
		static int luaPlayerAddMapMark(lua_State* L);

		static int luaPlayerSave(lua_State* L);
		static int luaPlayerPopupFYI(lua_State* L);

		static int luaPlayerIsPzLocked(lua_State* L);

		static int luaPlayerGetClient(lua_State* L);

		static int luaPlayerGetHouse(lua_State* L);
		static int luaPlayerSendHouseWindow(lua_State* L);
		static int luaPlayerSetEditHouse(lua_State* L);

		static int luaPlayerSetGhostMode(lua_State* L);

		static int luaPlayerGetContainerId(lua_State* L);
		static int luaPlayerGetContainerById(lua_State* L);
		static int luaPlayerGetContainerIndex(lua_State* L);

		static int luaPlayerGetInstantSpells(lua_State* L);
		static int luaPlayerCanCast(lua_State* L);

		static int luaPlayerHasChaseMode(lua_State* L);
		static int luaPlayerHasSecureMode(lua_State* L);
		static int luaPlayerGetFightMode(lua_State* L);

		static int luaPlayerGetStoreInbox(lua_State* L);
		static int luaPlayerIsNearDepotBox(lua_State* L);

		static int luaPlayerGetIdleTime(lua_State* L);
		static int luaPlayerResetIdleTime(lua_State* L);

		static int luaPlayerSendCreatureSquare(lua_State* L);
		static int luaPlayerGetEquipment(lua_State* L);

		static int luaPlayerAddAugment(lua_State* L);
		static int luaPlayerRemoveAugment(lua_State* L);
		static int luaPlayerIsAugmented(lua_State* L);
		static int luaPlayerHasAugment(lua_State* L);
		static int luaPlayerGetAugments(lua_State* L);

		// Monster
		static int luaMonsterCreate(lua_State* L);
		static int luaMonsterDelete(lua_State* L);

		static int luaMonsterIsMonster(lua_State* L);
		static int luaMonsterGetId(lua_State* L);

		static int luaMonsterGetType(lua_State* L);

		static int luaMonsterRename(lua_State* L);

		static int luaMonsterGetSpawnPosition(lua_State* L);
		static int luaMonsterIsInSpawnRange(lua_State* L);

		static int luaMonsterIsIdle(lua_State* L);
		static int luaMonsterSetIdle(lua_State* L);

		static int luaMonsterIsTarget(lua_State* L);
		static int luaMonsterIsOpponent(lua_State* L);
		static int luaMonsterIsFriend(lua_State* L);

		static int luaMonsterAddFriend(lua_State* L);
		static int luaMonsterRemoveFriend(lua_State* L);
		static int luaMonsterGetFriendList(lua_State* L);
		static int luaMonsterGetFriendCount(lua_State* L);

		static int luaMonsterAddTarget(lua_State* L);
		static int luaMonsterRemoveTarget(lua_State* L);
		static int luaMonsterGetTargetList(lua_State* L);
		static int luaMonsterGetTargetCount(lua_State* L);

		static int luaMonsterSelectTarget(lua_State* L);
		static int luaMonsterSearchTarget(lua_State* L);

		static int luaMonsterIsWalkingToSpawn(lua_State* L);
		static int luaMonsterWalkToSpawn(lua_State* L);

		// Npc
		static int luaNpcCreate(lua_State* L);
		static int luaNpcDelete(lua_State* L);

		static int luaNpcIsNpc(lua_State* L);

		static int luaNpcSetMasterPos(lua_State* L);

		static int luaNpcGetSpeechBubble(lua_State* L);
		static int luaNpcSetSpeechBubble(lua_State* L);

		static int luaNpcGetSpectators(lua_State* L);

		// Guild
		static int luaGuildCreate(lua_State* L);

		static int luaGuildGetId(lua_State* L);
		static int luaGuildGetName(lua_State* L);
		static int luaGuildGetMembersOnline(lua_State* L);

		static int luaGuildAddRank(lua_State* L);
		static int luaGuildGetRankById(lua_State* L);
		static int luaGuildGetRankByLevel(lua_State* L);

		static int luaGuildGetMotd(lua_State* L);
		static int luaGuildSetMotd(lua_State* L);

		// Group
		static int luaGroupCreate(lua_State* L);

		static int luaGroupGetId(lua_State* L);
		static int luaGroupGetName(lua_State* L);
		static int luaGroupGetFlags(lua_State* L);
		static int luaGroupGetAccess(lua_State* L);
		static int luaGroupGetMaxDepotItems(lua_State* L);
		static int luaGroupGetMaxVipEntries(lua_State* L);
		static int luaGroupHasFlag(lua_State* L);

		// Vocation
		static int luaVocationCreate(lua_State* L);

		static int luaVocationGetId(lua_State* L);
		static int luaVocationGetClientId(lua_State* L);
		static int luaVocationGetName(lua_State* L);
		static int luaVocationGetDescription(lua_State* L);

		static int luaVocationGetRequiredSkillTries(lua_State* L);
		static int luaVocationGetRequiredManaSpent(lua_State* L);

		static int luaVocationGetCapacityGain(lua_State* L);

		static int luaVocationGetHealthGain(lua_State* L);
		static int luaVocationGetHealthGainTicks(lua_State* L);
		static int luaVocationGetHealthGainAmount(lua_State* L);

		static int luaVocationGetManaGain(lua_State* L);
		static int luaVocationGetManaGainTicks(lua_State* L);
		static int luaVocationGetManaGainAmount(lua_State* L);

		static int luaVocationGetMaxSoul(lua_State* L);
		static int luaVocationGetSoulGainTicks(lua_State* L);

		static int luaVocationGetAttackSpeed(lua_State* L);
		static int luaVocationGetBaseSpeed(lua_State* L);

		static int luaVocationGetDemotion(lua_State* L);
		static int luaVocationGetPromotion(lua_State* L);

		static int luaVocationAllowsPvp(lua_State* L);

		// Town
		static int luaTownCreate(lua_State* L);

		static int luaTownGetId(lua_State* L);
		static int luaTownGetName(lua_State* L);
		static int luaTownGetTemplePosition(lua_State* L);

		// House
		static int luaHouseCreate(lua_State* L);

		static int luaHouseGetId(lua_State* L);
		static int luaHouseGetName(lua_State* L);
		static int luaHouseGetTown(lua_State* L);
		static int luaHouseGetExitPosition(lua_State* L);
		static int luaHouseGetRent(lua_State* L);
		static int luaHouseSetRent(lua_State* L);

		static int luaHouseGetPaidUntil(lua_State* L);
		static int luaHouseSetPaidUntil(lua_State* L);

		static int luaHouseGetPayRentWarnings(lua_State* L);
		static int luaHouseSetPayRentWarnings(lua_State* L);

		static int luaHouseGetOwnerGuid(lua_State* L);
		static int luaHouseSetOwnerGuid(lua_State* L);
		static int luaHouseStartTrade(lua_State* L);

		static int luaHouseGetBeds(lua_State* L);
		static int luaHouseGetBedCount(lua_State* L);

		static int luaHouseGetDoors(lua_State* L);
		static int luaHouseGetDoorCount(lua_State* L);
		static int luaHouseGetDoorIdByPosition(lua_State* L);

		static int luaHouseGetTiles(lua_State* L);
		static int luaHouseGetItems(lua_State* L);
		static int luaHouseGetTileCount(lua_State* L);

		static int luaHouseCanEditAccessList(lua_State* L);
		static int luaHouseGetAccessList(lua_State* L);
		static int luaHouseSetAccessList(lua_State* L);

		static int luaHouseKickPlayer(lua_State* L);

		static int luaHouseSave(lua_State* L);

		static int luaZoneCreate(lua_State* L);

		static int luaZoneEq(lua_State* L);
		static int luaZoneDelete(lua_State* L);

		static int luaZoneGetId(lua_State* L);
		static int luaZoneGetName(lua_State* L);
		static int luaZoneStartPosition(lua_State* L);
		static int luaZoneGetPositions(lua_State* L);
		static int luaZoneAddPosition(lua_State* L);
		static int luaZoneSetPositions(lua_State* L);
		static int luaZoneGetRange(lua_State* L);
		static int luaZoneSetRange(lua_State* L);

		static int luaZoneHasFlag(lua_State* L);
		static int luaZoneSetFlag(lua_State* L);
		static int luaZoneClearFlag(lua_State* L);
		static int luaZoneGetFlags(lua_State* L);
		static int luaZoneSetFlags(lua_State* L);

		static int luaZoneSpawnType(lua_State* L);
		static int luaZonePolicy(lua_State* L);
		static int luaZoneAddMonster(lua_State* L);
		static int luaZoneAddNpc(lua_State* L);
		static int luaZoneSetBossMaster(lua_State* L);
		static int luaZoneAddMinion(lua_State* L);
		static int luaZoneMinionBehavior(lua_State* L);
		static int luaZoneTrigger(lua_State* L);
		static int luaZoneGetCreatureList(lua_State* L);
		static int luaZoneGetActiveCreatures(lua_State* L);

		static int luaZonePassive(lua_State* L);
		static int luaZoneForced(lua_State* L);
		static int luaZonePositional(lua_State* L);
		static int luaZoneInstant(lua_State* L);
		static int luaZoneRebootable(lua_State* L);
		static int luaZoneResumable(lua_State* L);
		static int luaZoneDegradable(lua_State* L);
		static int luaZoneTimed(lua_State* L);

		static int luaZoneCooldown(lua_State* L);
		static int luaZoneSpawnMultiplier(lua_State* L);
		static int luaZoneExpMultiplier(lua_State* L);
		static int luaZoneLootMultiplier(lua_State* L);
		static int luaZoneSkillMultiplier(lua_State* L);
		static int luaZoneWeekdays(lua_State* L);

		static int luaZoneRegister(lua_State* L);
		static int luaZoneIsActive(lua_State* L);
		static int luaZoneIsPaused(lua_State* L);
		static int luaZoneActivate(lua_State* L);
		static int luaZoneDeactivate(lua_State* L);
		static int luaZonePause(lua_State* L);
		static int luaZoneUnpause(lua_State* L);
		static int luaZoneRemove(lua_State* L);

		static int luaZonesCreate(lua_State* L);
		static int luaZonesGet(lua_State* L);
		static int luaZonesGetByName(lua_State* L);
		static int luaZonesRemove(lua_State* L);
		static int luaZonesRemoveByName(lua_State* L);
		static int luaZonesGetAll(lua_State* L);
		static int luaZonesGetCount(lua_State* L);
		static int luaZonesGetByPosition(lua_State* L);
		static int luaZonesHasWorldFlag(lua_State* L);
		static int luaZonesGetWorldFlags(lua_State* L);
		static int luaZonesGetZoneType(lua_State* L);

		// ItemType
		static int luaItemTypeCreate(lua_State* L);

		static int luaItemTypeIsCorpse(lua_State* L);
		static int luaItemTypeIsDoor(lua_State* L);
		static int luaItemTypeIsContainer(lua_State* L);
		static int luaItemTypeIsFluidContainer(lua_State* L);
		static int luaItemTypeIsMovable(lua_State* L);
		static int luaItemTypeIsRune(lua_State* L);
		static int luaItemTypeIsStackable(lua_State* L);
		static int luaItemTypeIsReadable(lua_State* L);
		static int luaItemTypeIsWritable(lua_State* L);
		static int luaItemTypeIsBlocking(lua_State* L);
		static int luaItemTypeIsGroundTile(lua_State* L);
		static int luaItemTypeIsMagicField(lua_State* L);
		static int luaItemTypeIsUseable(lua_State* L);
		static int luaItemTypeIsPickupable(lua_State* L);
		static int luaItemTypeIsRotatable(lua_State* L);

		static int luaItemTypeGetType(lua_State* L);
		static int luaItemTypeGetGroup(lua_State* L);
		static int luaItemTypeGetId(lua_State* L);
		static int luaItemTypeGetClientId(lua_State* L);
		static int luaItemTypeGetName(lua_State* L);
		static int luaItemTypeGetPluralName(lua_State* L);
		static int luaItemTypeGetRotateTo(lua_State* L);
		static int luaItemTypeGetArticle(lua_State* L);
		static int luaItemTypeGetDescription(lua_State* L);
		static int luaItemTypeGetSlotPosition(lua_State *L);

		static int luaItemTypeGetCharges(lua_State* L);
		static int luaItemTypeGetFluidSource(lua_State* L);
		static int luaItemTypeGetCapacity(lua_State* L);
		static int luaItemTypeGetWeight(lua_State* L);
		static int luaItemTypeGetWorth(lua_State* L);

		static int luaItemTypeGetHitChance(lua_State* L);
		static int luaItemTypeGetShootRange(lua_State* L);
		static int luaItemTypeGetAttack(lua_State* L);
		static int luaItemTypeGetAttackSpeed(lua_State* L);
		static int luaItemTypeGetClassification(lua_State* L);
		static int luaItemTypeGetTier(lua_State* L);
		static int luaItemTypeGetDefense(lua_State* L);
		static int luaItemTypeGetExtraDefense(lua_State* L);
		static int luaItemTypeGetArmor(lua_State* L);
		static int luaItemTypeGetWeaponType(lua_State* L);

		static int luaItemTypeGetElementType(lua_State* L);
		static int luaItemTypeGetElementDamage(lua_State* L);

		static int luaItemTypeGetTransformEquipId(lua_State* L);
		static int luaItemTypeGetTransformDeEquipId(lua_State* L);
		static int luaItemTypeGetDestroyId(lua_State* L);
		static int luaItemTypeGetDecayId(lua_State* L);
		static int luaItemTypeGetRequiredLevel(lua_State* L);
		static int luaItemTypeGetAmmoType(lua_State* L);
		static int luaItemTypeGetShootType(lua_State* L);
		static int luaItemTypeGetCorpseType(lua_State* L);
		static int luaItemTypeHasShowCount(lua_State* L);
		static int luaItemTypeGetAbilities(lua_State* L);
		static int luaItemTypeHasShowAttributes(lua_State* L);
		static int luaItemTypeHasShowCharges(lua_State* L);
		static int luaItemTypeHasShowDuration(lua_State* L);
		static int luaItemTypeHasAllowDistRead(lua_State* L);
		static int luaItemTypeGetWieldInfo(lua_State* L);
		static int luaItemTypeGetDuration(lua_State* L);
		static int luaItemTypeGetLevelDoor(lua_State* L);
		static int luaItemTypeGetVocationString(lua_State* L);
		static int luaItemTypeGetMinReqLevel(lua_State* L);
		static int luaItemTypeGetMinReqMagicLevel(lua_State* L);

		static int luaItemTypeHasSubType(lua_State* L);

		static int luaItemTypeIsStoreItem(lua_State* L);

		// Combat
		static int luaCombatCreate(lua_State* L);
		static int luaCombatDelete(lua_State* L);

		static int luaCombatSetConfigFlag(lua_State* L);
		static int luaCombatGetConfigFlag(lua_State* L);
		static int luaCombatSetDamageType(lua_State* L);
		static int luaCombatGetDamageType(lua_State* L);
		static int luaCombatSetImpactEffect(lua_State* L);
		static int luaCombatGetImpactEffect(lua_State* L);
		static int luaCombatSetDistanceEffect(lua_State* L);
		static int luaCombatGetDistanceEffect(lua_State* L);
		static int luaCombatSetCreatedItem(lua_State* L);
		static int luaCombatGetCreatedItem(lua_State* L);

		static int luaCombatSetFormula(lua_State* L);

		static int luaCombatSetArea(lua_State* L);
		static int luaCombatAddCondition(lua_State* L);
		static int luaCombatClearConditions(lua_State* L);
		static int luaCombatSetOrigin(lua_State* L);

		static int luaCombatExecute(lua_State* L);

		// Formula override API
		static int luaCombatSetSituationFormulas(lua_State* L);
		static int luaCombatSetDamage(lua_State* L);
		static int luaCombatRegisterFormula(lua_State* L);
		static int luaCombatGetAreaPositions(lua_State* L);

		static int luaFormulaNodeBind(lua_State* L);
		static int luaFormulaNodeBindSkill(lua_State* L);
		static int luaFormulaNodeOutput(lua_State* L);
		static int luaFormulaNodeResistance(lua_State* L);
		static int luaFormulaNodeConst(lua_State* L);
		static int luaFormulaNodeRandom(lua_State* L);
		static int luaFormulaNodeMin(lua_State* L);
		static int luaFormulaNodeMax(lua_State* L);
		static int luaFormulaNodeFloor(lua_State* L);
		static int luaFormulaNodeCeil(lua_State* L);
		static int luaFormulaNodeAdd(lua_State* L);
		static int luaFormulaNodeSub(lua_State* L);
		static int luaFormulaNodeMul(lua_State* L);
		static int luaFormulaNodeDiv(lua_State* L);
		static int luaFormulaNodeUnm(lua_State* L);
		static int luaFormulaNodePow(lua_State* L);
		static int luaFormulaNodeGC(lua_State* L);

		// CombatMetrics
		static int luaCombatMetricsQuery(lua_State* L);
		static int luaCombatMetricsQueryEvents(lua_State* L);
		static int luaCombatMetricsQueryModifiers(lua_State* L);
		static int luaCombatMetricsQueryConditions(lua_State* L);
		static int luaCombatMetricsQueryConditionEvents(lua_State* L);
		static int luaCombatMetricsQueryFormulaUsage(lua_State* L);
		static int luaCombatMetricsReset(lua_State* L);
		static int luaCombatMetricsExport(lua_State* L);

		// Condition
		static int luaConditionCreate(lua_State* L);
		static int luaConditionDelete(lua_State* L);

		static int luaConditionGetId(lua_State* L);
		static int luaConditionGetSubId(lua_State* L);
		static int luaConditionGetType(lua_State* L);
		static int luaConditionGetIcons(lua_State* L);
		static int luaConditionGetEndTime(lua_State* L);

		static int luaConditionClone(lua_State* L);

		static int luaConditionGetTicks(lua_State* L);
		static int luaConditionSetTicks(lua_State* L);

		static int luaConditionSetParameter(lua_State* L);
		static int luaConditionGetParameter(lua_State* L);

		static int luaConditionSetFormula(lua_State* L);
		static int luaConditionSetOutfit(lua_State* L);

		static int luaConditionAddDamage(lua_State* L);

		// Outfit
		static int luaOutfitCreate(lua_State* L);
		static int luaOutfitCompare(lua_State* L);

		// MonsterType
		static int luaMonsterTypeCreate(lua_State* L);

		static int luaMonsterTypeIsAttackable(lua_State* L);
		static int luaMonsterTypeIsRewardBoss(lua_State* L);
		static int luaMonsterTypeIsChallengeable(lua_State* L);
		static int luaMonsterTypeIsConvinceable(lua_State* L);
		static int luaMonsterTypeIsSummonable(lua_State* L);
		static int luaMonsterTypeIsIgnoringSpawnBlock(lua_State* L);
		static int luaMonsterTypeIsIllusionable(lua_State* L);
		static int luaMonsterTypeIsHostile(lua_State* L);
		static int luaMonsterTypeIsPushable(lua_State* L);
		static int luaMonsterTypeIsHealthHidden(lua_State* L);
		static int luaMonsterTypeIsBoss(lua_State* L);

		static int luaMonsterTypeCanPushItems(lua_State* L);
		static int luaMonsterTypeCanPushCreatures(lua_State* L);

		static int luaMonsterTypeCanWalkOnEnergy(lua_State* L);
		static int luaMonsterTypeCanWalkOnFire(lua_State* L);
		static int luaMonsterTypeCanWalkOnPoison(lua_State* L);

		static int luaMonsterTypeName(lua_State* L);
		static int luaMonsterTypeNameDescription(lua_State* L);

		static int luaMonsterTypeHealth(lua_State* L);
		static int luaMonsterTypeMaxHealth(lua_State* L);
		static int luaMonsterTypeRunHealth(lua_State* L);
		static int luaMonsterTypeExperience(lua_State* L);
		static int luaMonsterTypeSkull(lua_State* L);

		static int luaMonsterTypeCombatImmunities(lua_State* L);
		static int luaMonsterTypeConditionImmunities(lua_State* L);

		static int luaMonsterTypeGetAttackList(lua_State* L);
		static int luaMonsterTypeAddAttack(lua_State* L);

		static int luaMonsterTypeGetDefenseList(lua_State* L);
		static int luaMonsterTypeAddDefense(lua_State* L);

		static int luaMonsterTypeGetElementList(lua_State* L);
		static int luaMonsterTypeAddElement(lua_State* L);

		static int luaMonsterTypeGetVoices(lua_State* L);
		static int luaMonsterTypeAddVoice(lua_State* L);

		static int luaMonsterTypeGetLoot(lua_State* L);
		static int luaMonsterTypeAddLoot(lua_State* L);

		static int luaMonsterTypeGetCreatureEvents(lua_State* L);
		static int luaMonsterTypeRegisterEvent(lua_State* L);

		static int luaMonsterTypeEventOnCallback(lua_State* L);
		static int luaMonsterTypeEventType(lua_State* L);

		static int luaMonsterTypeGetSummonList(lua_State* L);
		static int luaMonsterTypeAddSummon(lua_State* L);

		static int luaMonsterTypeMaxSummons(lua_State* L);

		static int luaMonsterTypeArmor(lua_State* L);
		static int luaMonsterTypeDefense(lua_State* L);
		static int luaMonsterTypeDefenseChargeInterval(lua_State* L);
		static int luaMonsterTypeDefenseChargesCap(lua_State* L);
		static int luaMonsterTypeArmorChargesCap(lua_State* L);
		static int luaMonsterTypeDefenseChargeCostMultiplier(lua_State* L);
		static int luaMonsterTypeArmorChargeCostMultiplier(lua_State* L);
		static int luaMonsterTypeOutfit(lua_State* L);
		static int luaMonsterTypeRace(lua_State* L);
		static int luaMonsterTypeCorpseId(lua_State* L);
		static int luaMonsterTypeManaCost(lua_State* L);
		static int luaMonsterTypeBaseSpeed(lua_State* L);
		static int luaMonsterTypeLight(lua_State* L);

		static int luaMonsterTypeStaticAttackChance(lua_State* L);
		static int luaMonsterTypeTargetDistance(lua_State* L);
		static int luaMonsterTypeYellChance(lua_State* L);
		static int luaMonsterTypeYellSpeedTicks(lua_State* L);
		static int luaMonsterTypeChangeTargetChance(lua_State* L);
		static int luaMonsterTypeChangeTargetSpeed(lua_State* L);

		// Loot
		static int luaCreateLoot(lua_State* L);
		static int luaDeleteLoot(lua_State* L);
		static int luaLootSetId(lua_State* L);
		static int luaLootSetMinCount(lua_State* L);
		static int luaLootSetMaxCount(lua_State* L);
		static int luaLootSetSubType(lua_State* L);
		static int luaLootSetChance(lua_State* L);
		static int luaLootSetActionId(lua_State* L);
		static int luaLootSetDescription(lua_State* L);
		static int luaLootAddChildLoot(lua_State* L);

		// CustomSkill

		static int luaCreateCustomSkill(lua_State* L);
		static int luaDeleteCustomSkill(lua_State* L);
		static int luaCustomSkillGetLevel(lua_State* L);
		static int luaCustomSkillAddLevels(lua_State* L);
		static int luaCustomSkillSubtractLevels(lua_State* L);
		static int luaCustomSkillClearLevels(lua_State* L);
		static int luaCustomSkillGetBonusLevel(lua_State* L);
		static int luaCustomSkillAddBonusLevels(lua_State* L);
		static int luaCustomSkillSubtractBonusLevels(lua_State* L);
		static int luaCustomSkillClearBonus(lua_State* L);
		static int luaCustomSkillGetPoints(lua_State* L);
		static int luaCustomSkillAddPoints(lua_State* L);
		static int luaCustomSkillSubtractPoints(lua_State* L);
		static int luaCustomSkillClearPoints(lua_State* L);
		static int luaCustomSkillGetPointsForLevel(lua_State* L);
		static int luaCustomSkillGetMaxLevel(lua_State* L);
		static int luaCustomSkillGetPercentToLevel(lua_State* L);

		// MonsterSpell
		static int luaCreateMonsterSpell(lua_State* L);
		static int luaDeleteMonsterSpell(lua_State* L);
		static int luaMonsterSpellSetType(lua_State* L);
		static int luaMonsterSpellSetScriptName(lua_State* L);
		static int luaMonsterSpellSetChance(lua_State* L);
		static int luaMonsterSpellSetInterval(lua_State* L);
		static int luaMonsterSpellSetRange(lua_State* L);
		static int luaMonsterSpellSetCombatValue(lua_State* L);
		static int luaMonsterSpellSetCombatType(lua_State* L);
		static int luaMonsterSpellSetAttackValue(lua_State* L);
		static int luaMonsterSpellSetNeedTarget(lua_State* L);
		static int luaMonsterSpellSetNeedDirection(lua_State* L);
		static int luaMonsterSpellSetCombatLength(lua_State* L);
		static int luaMonsterSpellSetCombatSpread(lua_State* L);
		static int luaMonsterSpellSetCombatRadius(lua_State* L);
		static int luaMonsterSpellSetConditionType(lua_State* L);
		static int luaMonsterSpellSetConditionDamage(lua_State* L);
		static int luaMonsterSpellSetConditionSpeedChange(lua_State* L);
		static int luaMonsterSpellSetConditionDuration(lua_State* L);
		static int luaMonsterSpellSetConditionDrunkenness(lua_State* L);
		static int luaMonsterSpellSetConditionTickInterval(lua_State* L);
		static int luaMonsterSpellSetCombatShootEffect(lua_State* L);
		static int luaMonsterSpellSetCombatEffect(lua_State* L);
		static int luaMonsterSpellSetOutfit(lua_State* L);

		// Party
		static int luaPartyCreate(lua_State* L);
		static int luaPartyDisband(lua_State* L);

		static int luaPartyGetLeader(lua_State* L);
		static int luaPartySetLeader(lua_State* L);

		static int luaPartyGetMembers(lua_State* L);
		static int luaPartyGetMemberCount(lua_State* L);

		static int luaPartyGetInvitees(lua_State* L);
		static int luaPartyGetInviteeCount(lua_State* L);

		static int luaPartyAddInvite(lua_State* L);
		static int luaPartyRemoveInvite(lua_State* L);

		static int luaPartyAddMember(lua_State* L);
		static int luaPartyRemoveMember(lua_State* L);

		static int luaPartyIsSharedExperienceActive(lua_State* L);
		static int luaPartyIsSharedExperienceEnabled(lua_State* L);
		static int luaPartyShareExperience(lua_State* L);
		static int luaPartySetSharedExperience(lua_State* L);

		// Spells
		static int luaSpellCreate(lua_State* L);

		static int luaSpellOnCastSpell(lua_State* L);
		static int luaSpellRegister(lua_State* L);
		static int luaSpellName(lua_State* L);
		static int luaSpellId(lua_State* L);
		static int luaSpellGroup(lua_State* L);
		static int luaSpellCooldown(lua_State* L);
		static int luaSpellGroupCooldown(lua_State* L);
		static int luaSpellLevel(lua_State* L);
		static int luaSpellMagicLevel(lua_State* L);
		static int luaSpellMana(lua_State* L);
		static int luaSpellManaPercent(lua_State* L);
		static int luaSpellSoul(lua_State* L);
		static int luaSpellRange(lua_State* L);
		static int luaSpellPremium(lua_State* L);
		static int luaSpellEnabled(lua_State* L);
		static int luaSpellNeedTarget(lua_State* L);
		static int luaSpellNeedWeapon(lua_State* L);
		static int luaSpellNeedLearn(lua_State* L);
		static int luaSpellSelfTarget(lua_State* L);
		static int luaSpellBlocking(lua_State* L);
		static int luaSpellAggressive(lua_State* L);
		static int luaSpellPzLock(lua_State* L);
		static int luaSpellVocation(lua_State* L);

		// only for InstantSpells
		static int luaSpellWords(lua_State* L);
		static int luaSpellNeedDirection(lua_State* L);
		static int luaSpellHasParams(lua_State* L);
		static int luaSpellHasPlayerNameParam(lua_State* L);
		static int luaSpellNeedCasterTargetOrDirection(lua_State* L);
		static int luaSpellIsBlockingWalls(lua_State* L);

		// only for RuneSpells
		static int luaSpellRuneLevel(lua_State* L);
		static int luaSpellRuneMagicLevel(lua_State* L);
		static int luaSpellRuneId(lua_State* L);
		static int luaSpellCharges(lua_State* L);
		static int luaSpellAllowFarUse(lua_State* L);
		static int luaSpellBlockWalls(lua_State* L);
		static int luaSpellCheckFloor(lua_State* L);

		// Talkactions
		static int luaCreateTalkaction(lua_State* L);
		static int luaTalkactionOnSay(lua_State* L);
		static int luaTalkactionRegister(lua_State* L);
		static int luaTalkactionSeparator(lua_State* L);
		static int luaTalkactionAccess(lua_State* L);
		static int luaTalkactionAccountType(lua_State* L);

		// StoreWindow
		static int luaStoreWindowCreate(lua_State* L);
		static int luaStoreWindowDelete(lua_State* L);
		static int luaStoreWindowAccountType(lua_State* L);
		static int luaStoreWindowCoins(lua_State* L);
		static int luaStoreWindowSetCoins(lua_State* L);
		static int luaStoreWindowOnOpen(lua_State* L);
		static int luaStoreWindowCategory(lua_State* L);
		static int luaStoreWindowRegister(lua_State* L);

		// StoreCategory
		static int luaStoreCategoryProduct(lua_State* L);
		static int luaStoreCategoryOnPurchase(lua_State* L);
		static int luaStoreCategoryCanPurchase(lua_State* L);

		// CreatureEvents
		static int luaCreateCreatureEvent(lua_State* L);
		static int luaCreatureEventType(lua_State* L);
		static int luaCreatureEventRegister(lua_State* L);
		static int luaCreatureEventOnCallback(lua_State* L);

		// GlobalEvents
		static int luaCreateGlobalEvent(lua_State* L);
		static int luaGlobalEventType(lua_State* L);
		static int luaGlobalEventRegister(lua_State* L);
		static int luaGlobalEventOnCallback(lua_State* L);
		static int luaGlobalEventTime(lua_State* L);
		static int luaGlobalEventInterval(lua_State* L);

		// ItemEvent
		static int luaCreateItemEvent(lua_State* L);
		static int luaItemEventType(lua_State* L);
		static int luaItemEventRegister(lua_State* L);
		static int luaItemEventOnCallback(lua_State* L);
		static int luaItemEventNativeFunction(lua_State* L);

		// keying
		static int luaItemEventItemId(lua_State* L);
		static int luaItemEventActionId(lua_State* L);
		static int luaItemEventUniqueId(lua_State* L);
		static int luaItemEventPosition(lua_State* L);

		// OnUse
		static int luaItemEventAllowFarUse(lua_State* L);
		static int luaItemEventBlockWalls(lua_State* L);
		static int luaItemEventCheckFloor(lua_State* L);

		// OnEquip/OnDeEquip
		static int luaItemEventLevel(lua_State* L);
		static int luaItemEventMagLevel(lua_State* L);
		static int luaItemEventSlot(lua_State* L);
		static int luaItemEventPremium(lua_State* L);
		static int luaItemEventVocation(lua_State* L);
		static int luaItemEventTileItem(lua_State* L);

		// OnUseAsWeapon
		static int luaItemEventAttack(lua_State* L);
		static int luaItemEventDefense(lua_State* L);
		static int luaItemEventRange(lua_State* L);
		static int luaItemEventElement(lua_State* L);
		static int luaItemEventMana(lua_State* L);
		static int luaItemEventManaPercent(lua_State* L);
		static int luaItemEventHealth(lua_State* L);
		static int luaItemEventHealthPercent(lua_State* L);
		static int luaItemEventSoul(lua_State* L);
		static int luaItemEventBreakChance(lua_State* L);
		static int luaItemEventHitChance(lua_State* L);
		static int luaItemEventMaxHitChance(lua_State* L);
		static int luaItemEventWieldUnproperly(lua_State* L);
		static int luaItemEventCharges(lua_State* L);
		static int luaItemEventDuration(lua_State* L);
		static int luaItemEventDecayTo(lua_State* L);
		static int luaItemEventTransformEquipTo(lua_State* L);
		static int luaItemEventTransformDeEquipTo(lua_State* L);
		static int luaItemEventAmmoType(lua_State* L);
		static int luaItemEventShootType(lua_State* L);
		static int luaItemEventWandDamage(lua_State* L);
		static int luaItemEventAction(lua_State* L);
		static int luaItemEventSlotType(lua_State* L);
		static int luaItemEventExtraElement(lua_State* L);

		// XML
		static int luaCreateXmlDocument(lua_State* L);
		static int luaDeleteXmlDocument(lua_State* L);
		static int luaXmlDocumentChild(lua_State* L);

		static int luaDeleteXmlNode(lua_State* L);
		static int luaXmlNodeAttribute(lua_State* L);
		static int luaXmlNodeName(lua_State* L);
		static int luaXmlNodeFirstChild(lua_State* L);
		static int luaXmlNodeNextSibling(lua_State* L);

		//
		std::string lastLuaError;

		std::string interfaceName;

		static ScriptEnvironment scriptEnv[16];
		static int32_t scriptEnvIndex;

		std::string loadingFile;
		template<class UserDataType>
		int luaDestroySharedUserData(lua_State* L);
};

class LuaEnvironment : public LuaScriptInterface
{
	public:
		LuaEnvironment();
		~LuaEnvironment() override;

		// non-copyable
		LuaEnvironment(const LuaEnvironment&) = delete;
		LuaEnvironment& operator=(const LuaEnvironment&) = delete;

		bool initState() override;
		bool reInitState();
		bool closeState() override;

		LuaScriptInterface* getTestInterface();

		Combat_ptr getCombatObject(uint32_t id) const;
		Combat_ptr createCombatObject(LuaScriptInterface* interface);
		void clearCombatObjects(LuaScriptInterface* interface);

		BlackTek::AreaCombat* getAreaObject(uint32_t id) const;
		uint32_t createAreaObject(LuaScriptInterface* interface);
		void clearAreaObjects(LuaScriptInterface* interface);

	private:
		void executeTimerEvent(uint32_t eventIndex);

		gtl::node_hash_map<uint32_t, LuaTimerEventDesc> timerEvents;
		LuaScriptInterface* testInterface = nullptr;
		gtl::flat_hash_map<uint32_t, BlackTek::CombatHandle> combatMap;
		gtl::flat_hash_map<LuaScriptInterface*, std::vector<uint32_t>> combatIdMap;
		gtl::flat_hash_map<uint32_t, BlackTek::AreaCombat*> areaMap;
		gtl::flat_hash_map<LuaScriptInterface*, std::vector<uint32_t>> areaIdMap;

		uint32_t lastEventTimerId = 1;
		uint32_t lastCombatId = 0;
		uint32_t lastAreaId = 0;

		friend class LuaScriptInterface;
		friend class CombatSpell;
};

template <class UserDataType>
static int destroySharedUserData(lua_State* L)
{
	if (auto* obj_ptr = LuaScriptInterface::getSharedPtrPtr<UserDataType>(L, 1))
	{
		std::destroy_at(obj_ptr);
	}
	return 0;
}

template <class UserDataType>
static int destroyOwnedUserData(lua_State* L)
{
	if (lua_type(L, 1) != LUA_TUSERDATA)
	{
		return 0;
	}
	if (auto** raw = LuaScriptInterface::getRawUserdata<UserDataType>(L, 1); raw and *raw)
	{
		std::unique_ptr<UserDataType> owned(*raw);
		*raw = nullptr;
	}
	return 0;
}
