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

#ifndef FS_NPC_H
#define FS_NPC_H

#include "creature.h"
#include "luascript.h"

#include <set>

class Npc;
class Player;

extern 	gtl::flat_hash_map<std::string, SkillRegistry> npc_skills;

class Npcs
{
	public:
		static bool addNpcSkill(std::string npc_name, std::string_view skill_name, const std::shared_ptr<CustomSkill>& skill);
		static std::optional<std::shared_ptr<CustomSkill>> getNpcSkill(std::string_view skill_name, std::string npc_name);
		static SkillRegistry getRegisteredSkills(std::string npc_name);
		static void reload();
};

class NpcScriptInterface final : public LuaScriptInterface
{
	public:
		NpcScriptInterface();

		bool loadNpcLib(const std::string& file);

	private:
		void registerFunctions() const;

		static int luaActionSay(lua_State* L);
		static int luaActionMove(lua_State* L);
		static int luaActionMoveTo(lua_State* L);
		static int luaActionTurn(lua_State* L);
		static int luaActionFollow(lua_State* L);
		static int luagetDistanceTo(lua_State* L);
		static int luaSetNpcFocus(lua_State* L);
		static int luaGetNpcCid(lua_State* L);
		static int luaGetNpcParameter(lua_State* L);
		static int luaOpenShopWindow(lua_State* L);
		static int luaCloseShopWindow(lua_State* L);
		static int luaDoSellItem(lua_State* L);

		// metatable
		static int luaNpcGetParameter(lua_State* L);
		static int luaNpcSetFocus(lua_State* L);

		static int luaNpcOpenShopWindow(lua_State* L);
		static int luaNpcCloseShopWindow(lua_State* L);

	private:
		bool initState() override;
		bool closeState() override;

		bool libLoaded;
};

class NpcEventsHandler
{
	public:
		NpcEventsHandler(const std::string& file, NpcPtr npc);

		std::unique_ptr<NpcScriptInterface> scriptInterface;

		void onCreatureAppear(const CreaturePtr& creature);
		void onCreatureDisappear(const CreaturePtr& creature);
		void onCreatureMove(const CreaturePtr& creature, const Position& oldPos, const Position& newPos);
		void onCreatureSay(const CreaturePtr& creature, SpeakClasses, const std::string& text);
		void onPlayerTrade(const PlayerPtr& player, int32_t callback, uint16_t itemId, uint8_t count, uint8_t amount, bool ignore = false, bool inBackpacks = false);
		void onPlayerCloseChannel(const PlayerPtr& player);
		void onPlayerEndTrade(const PlayerPtr& player);
		void onThink();

		bool isLoaded() const;

	private:

		std::weak_ptr<Npc> npc;
		int32_t creatureAppearEvent = -1;
		int32_t creatureDisappearEvent = -1;
		int32_t creatureMoveEvent = -1;
		int32_t creatureSayEvent = -1;
		int32_t playerCloseChannelEvent = -1;
		int32_t playerEndTradeEvent = -1;
		int32_t thinkEvent = -1;
		bool loaded = false;
};

class Npc final : public Creature
{
	public:
		explicit Npc(const std::string& name);
		~Npc() override;

		// non-copyable
		Npc(const Npc&) = delete;
		Npc& operator=(const Npc&) = delete;

		bool isPushable() const
		{
			return pushable and walkTicks != 0;
		}

		bool isPhaseable() const
		{
			return phaseable;
		}

		void setID() override
		{
			if (id == 0)
			{
				id = ++npcAutoID;
			}
		}

		void removeList() override;
		void addList() override;
		void makePhaseable()
		{
			phaseable = true;
		}

		static NpcPtr createNpc(const std::string& name);

		bool canSee(const Position& pos) const override;

		bool load();
		void reload();

		const std::string& getRegisteredName() const override
		{
			return getName();
		}

		const std::string& getName() const override
		{
			return name;
		}
	
		const std::string& getNameDescription() const override
		{
			return name;
		}

		CreatureType_t getType(CreaturePtr caller = nullptr) const override
		{
			// Todo : create more enums for creature types being relative to caller
			// even for players and npc's, this basic expansion of possibilities
			// applied on this core function would allow vast customization opportunities down the road
			return CREATURETYPE_NPC;
		}

		uint8_t getSpeechBubble() const override
		{
			return speechBubble;
		}
	
		void setSpeechBubble(const uint8_t bubble)
		{
			speechBubble = bubble;
		}

		const auto& getSpectators()
		{ 
			return spectators; 
		}

		void doSay(const std::string& text);
		void doSayToPlayer(const PlayerPtr& player, const std::string& text);

		bool doMoveTo(const Position& pos, int32_t minTargetDist = 1, int32_t maxTargetDist = 1,
		              bool fullPathSearch = true, bool clearSight = true, int32_t maxSearchDist = 0);

		int32_t getMasterRadius() const
		{
			return masterRadius;
		}
	
		const Position& getMasterPos() const
		{
			return masterPos;
		}
	
		void setMasterPos(Position pos, int32_t radius = 1)
		{
			masterPos = pos;
			if (masterRadius == -1)
			{
				masterRadius = radius;
			}
		}

		void onPlayerCloseChannel(const PlayerPtr& player) const;
		void onPlayerTrade(const PlayerPtr& player, int32_t callback, uint16_t itemId, uint8_t count,
		                   uint8_t amount, bool ignore = false, bool inBackpacks = false) const;
		void onPlayerEndTrade(const PlayerPtr& player, int32_t buyCallback, int32_t sellCallback);

		void turnToCreature(const CreaturePtr& creature);
		void setCreatureFocus(const CreaturePtr& creature);
		void onCreatureAppear(const CreaturePtr& creature, bool isLogin, const std::optional<std::span<const CreaturePtr>> precomputed_spectators = std::nullopt);
		void onRemoveCreature(const CreaturePtr& creature, bool isLogout);
		void onCreatureMove(const CreaturePtr& creature, const TilePtr& newTile, const Position& newPos, const TilePtr& oldTile, const Position& oldPos, bool teleport);
		NpcScriptInterface* getScriptInterface() const
		{
			return npcEventHandler ? npcEventHandler->scriptInterface.get() : nullptr;
		}

		static uint32_t npcAutoID;

	private:

		void onCreatureSay(const CreaturePtr& creature, SpeakClasses type, const std::string& text) override;
		void onThink(uint32_t interval) override;
		std::string getDescription(int32_t lookDistance) override;

		bool isImmune(CombatType_t) const override
		{
			return not attackable;
		}
	
		bool isImmune(ConditionType_t) const override
		{
			return not attackable;
		}
	
		bool isAttackable() const override
		{
			return attackable;
		}
	
		bool getNextStep(Direction& dir, uint32_t& flags) override;

		void setIdle(const bool idle);

		bool canWalkTo(const Position& fromPos, Direction dir);
		bool getRandomStep(Direction& direction);

		void reset();
		bool loadFromXml();

		void addShopPlayer(const PlayerPtr& player);
		void removeShopPlayer(const PlayerPtr& player);
		void closeAllShopWindows();

		std::map<std::string, std::string> parameters;

		std::set<PlayerPtr> shopPlayerSet;
		std::set<PlayerPtr> spectators;

		std::string name;
		std::string filename;

		std::unique_ptr<NpcEventsHandler> npcEventHandler;

		Position masterPos;

		uint32_t walkTicks;
		int32_t focusCreature;
		int32_t masterRadius;

		uint8_t speechBubble;

		bool floorChange;
		bool attackable;
		bool ignoreHeight;
		bool loaded;
		bool isIdle;
		bool pushable;
		bool phaseable = false;

		friend class Npcs;
		friend class NpcScriptInterface;
};

#endif
