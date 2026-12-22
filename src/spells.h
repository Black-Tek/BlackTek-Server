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

#ifndef FS_SPELLS_H
#define FS_SPELLS_H

#include "otpch.h"

#include "baseevents.h"
#include "gamemodel.h"
#include "player.h"
#include "talkaction.h"

class InstantSpell;
class RuneSpell;
class Spell;

using VocSpellMap = std::map<uint16_t, bool>;
using InstantSpell_ptr = std::unique_ptr<InstantSpell>;
using RuneSpell_ptr = std::unique_ptr<RuneSpell>;

class Spells final : public BaseEvents
{
	public:
		Spells();
		~Spells();

		// non-copyable
		Spells(const Spells&) = delete;
		Spells& operator=(const Spells&) = delete;

		Spell* getSpellByName(const std::string& name);
		RuneSpell* getRuneSpell(uint32_t id);
		RuneSpell* getRuneSpellByName(const std::string& name);

		InstantSpell* getInstantSpell(const std::string& words);
		InstantSpell* getInstantSpellByName(const std::string& name);

		TalkActionResult_t playerSaySpell(const PlayerPtr& player, std::string& words);

		static Position getCasterPosition(const CreaturePtr& creature, Direction dir);

		const std::map<std::string, InstantSpell>& getInstantSpells() const {
			return instants;
		};

		void clearMaps(bool fromLua);
		void clear(bool fromLua) override final;
		bool reload() override;
		bool registerInstantLuaEvent(InstantSpell* event);
		bool registerRuneLuaEvent(RuneSpell* event);

	private:
		LuaScriptInterface& getScriptInterface() override;

		std::map<uint16_t, RuneSpell> runes;
		std::map<std::string, InstantSpell> instants;

		friend class CombatSpell;
		LuaScriptInterface scriptInterface { "Spell Interface" };
};

class BaseSpell
{
	public:
		constexpr BaseSpell() = default;
		virtual ~BaseSpell() = default;

		virtual bool castSpell(const CreaturePtr& creature) = 0;
		virtual bool castSpell(const CreaturePtr& creature, const CreaturePtr& target) = 0;
};

class CombatSpell final : public Event, public BaseSpell
{
	public:
		CombatSpell(const BlackTek::CombatHandle& combat, bool needTarget, bool needDirection);

		// non-copyable
		CombatSpell(const CombatSpell&) = delete;
		CombatSpell& operator=(const CombatSpell&) = delete;

		bool castSpell(const CreaturePtr& creature) override;
		bool castSpell(const CreaturePtr& creature, const CreaturePtr& target) override;

		//scripting
		bool executeCastSpell(const CreaturePtr& creature, const LuaVariant& var);

		bool loadScriptCombat();
		bool loadScript(const std::string& scriptFile);
		BlackTek::CombatHandle getCombat() {
			return combat;
		}

	private:
		std::string_view getScriptEventName() const override { return "onCastSpell"; }

		BlackTek::CombatHandle combat;

		bool needDirection;
		bool needTarget;
};

class Spell : public BaseSpell
{
	public:
		Spell() = default;
		const std::string& getName() const {
			return name;
		}
	
		void setName(const std::string& n) {
			name = n;
		}
	
		uint8_t getId() const {
			return spellId;
		}
	
		void setId(uint8_t id) {
			spellId = id;
		}

		void postCastSpell(const PlayerPtr& player, bool finishedCast = true, bool payCost = true) const;
		static void postCastSpell(const PlayerPtr& player, uint32_t manaCost, uint32_t soulCost);

		uint32_t getManaCost(const PlayerConstPtr& player) const;
		uint32_t getSoulCost() const {
			return soul;
		}
	
		void setSoulCost(uint32_t s) {
			soul = s;
		}
	
		uint32_t getLevel() const {
			return level;
		}
	
		void setLevel(uint32_t lvl) {
			level = lvl;
		}
	
		uint32_t getMagicLevel() const {
			return magLevel;
		}
	
		void setMagicLevel(uint32_t lvl) {
			magLevel = lvl;
		}
	
		uint32_t getMana() const {
			return mana;
		}
	
		void setMana(uint32_t m) {
			mana = m;
		}
	
		uint32_t getManaPercent() const {
			return manaPercent;
		}
	
		void setManaPercent(uint32_t m) {
			manaPercent = m;
		}
	
		bool isPremium() const {
			return premium;
		}
	
		void setPremium(bool p) {
			premium = p;
		}
	
		bool isEnabled() const {
			return enabled;
		}
	
		void setEnabled(bool e) {
			enabled = e;
		}

		virtual bool isInstant() const = 0;
	
		bool isLearnable() const {
			return learnable;
		}
	
		void setLearnable(bool l) {
			learnable = l;
		}

		const VocSpellMap& getVocMap() const {
			return vocSpellMap;
		}
	
		void addVocMap(uint16_t n, bool b) {
			vocSpellMap[n] = b;
		}

		SpellGroup_t getGroup() const {
			return group;
		}
	
		void setGroup(SpellGroup_t g) {
			group = g;
			if(group == SPELLGROUP_NONE) {
				groupCooldown = 0;
			}
		}
	
		SpellGroup_t getSecondaryGroup() const {
			return secondaryGroup;
		}
	
		void setSecondaryGroup(SpellGroup_t g) {
			secondaryGroup = g;
		}

		uint32_t getCooldown() const {
			return cooldown;
		}
	
		void setCooldown(uint32_t cd) {
			cooldown = cd;
		}
	
		uint32_t getSecondaryCooldown() const {
			return secondaryGroupCooldown;
		}
	
		void setSecondaryCooldown(uint32_t cd) {
			secondaryGroupCooldown = cd;
		}
	
		uint32_t getGroupCooldown() const {
			return groupCooldown;
		}
	
		void setGroupCooldown(uint32_t cd) {
			groupCooldown = cd;
		}

		int32_t getRange() const {
			return range;
		}
	
		void setRange(int32_t r) {
			range = r;
		}

		bool getNeedTarget() const {
			return needTarget;
		}
	
		void setNeedTarget(bool n) {
			needTarget = n;
		}
	
		bool getNeedWeapon() const {
			return needWeapon;
		}
	
		void setNeedWeapon(bool n) {
			needWeapon = n;
		}
	
		bool getNeedLearn() const {
			return learnable;
		}
	
		void setNeedLearn(bool n) {
			learnable = n;
		}
	
		bool getSelfTarget() const {
			return selfTarget;
		}
	
		void setSelfTarget(bool s) {
			selfTarget = s;
		}
	
		bool getBlockingSolid() const {
			return blockingSolid;
		}
	
		void setBlockingSolid(bool b) {
			blockingSolid = b;
		}
	
		bool getBlockingCreature() const {
			return blockingCreature;
		}
	
		void setBlockingCreature(bool b) {
			blockingCreature = b;
		}
		bool getAggressive() const {
			return aggressive;
		}
	
		void setAggressive(bool a) {
			aggressive = a;
		}
	
		bool getPzLock() const {
			return pzLock;
		}
	
		void setPzLock(bool pzLock) {
			this->pzLock = pzLock;
		}

		SpellType_t spellType = SPELL_UNDEFINED;

	protected:
		bool playerSpellCheck(const PlayerPtr& player) const;
		bool playerInstantSpellCheck(const PlayerPtr& player, const Position& toPos);
		bool playerRuneSpellCheck(const PlayerPtr& player, const Position& toPos, CreatureConstPtr& targetCreature);
		void addCooldowns(const PlayerPtr& player) const;

		VocSpellMap vocSpellMap;

		SpellGroup_t group = SPELLGROUP_NONE;
		SpellGroup_t secondaryGroup = SPELLGROUP_NONE;

		uint32_t cooldown = 1000;
		uint32_t groupCooldown = 1000;
		uint32_t secondaryGroupCooldown = 0;
		uint32_t level = 0;
		uint32_t magLevel = 0;
		int32_t range = -1;

		uint8_t spellId = 0;

		bool selfTarget = false;
		bool needTarget = false;

	private:
		uint32_t mana = 0;
		uint32_t manaPercent = 0;
		uint32_t soul = 0;

		bool needWeapon = false;
		bool blockingSolid = false;
		bool blockingCreature = false;
		bool aggressive = true;
		bool pzLock = false;
		bool learnable = false;
		bool enabled = true;
		bool premium = false;

		std::string name;
};

class InstantSpell final : public TalkAction, public Spell
{
	public:
		explicit InstantSpell(LuaScriptInterface* interface) : TalkAction(interface) {}

		bool playerCastInstant(const PlayerPtr& player, std::string& param);

		bool castSpell(const CreaturePtr& creature) override;
		bool castSpell(const CreaturePtr& creature, const CreaturePtr& target) override;

		//scripting
		bool executeCastSpell(const CreaturePtr& creature, const LuaVariant& var);

		bool isInstant() const override {
			return true;
		}
	
		bool getHasParam() const {
			return hasParam;
		}
	
		void setHasParam(bool p) {
			hasParam = p;
		}
	
		bool getHasPlayerNameParam() const {
			return hasPlayerNameParam;
		}
	
		void setHasPlayerNameParam(bool p) {
			hasPlayerNameParam = p;
		}
	
		bool getNeedDirection() const {
			return needDirection;
		}
	
		void setNeedDirection(bool n) {
			needDirection = n;
		}
	
		bool getNeedCasterTargetOrDirection() const {
			return casterTargetOrDirection;
		}
	
		void setNeedCasterTargetOrDirection(bool d) {
			casterTargetOrDirection = d;
		}
	
		bool getBlockWalls() const {
			return checkLineOfSight;
		}
	
		void setBlockWalls(bool w) {
			checkLineOfSight = w;
		}
	
		bool canCast(const PlayerConstPtr& player) const;
		bool canThrowSpell(const CreatureConstPtr& creature, const CreatureConstPtr& target) const;

	private:
		std::string_view getScriptEventName() const override { return "onCastSpell"; }

		bool internalCastSpell(const CreaturePtr& creature, const LuaVariant& var);

		bool needDirection = false;
		bool hasParam = false;
		bool hasPlayerNameParam = false;
		bool checkLineOfSight = true;
		bool casterTargetOrDirection = false;
};

class RuneSpell final : public Event, public Spell
{
	public:
		explicit RuneSpell(LuaScriptInterface* interface) : Event(interface) {}

		[[nodiscard]] ReturnValue canExecuteAction(const PlayerConstPtr& player, const Position& toPos);

		[[nodiscard]] bool hasOwnErrorHandler() const noexcept {
			return true;
		}

		[[nodiscard]] BlackTek::GameModel getTarget(const PlayerPtr&, const CreaturePtr& targetCreature, const Position&, uint8_t) const noexcept
		{
			return BlackTek::GameModel{targetCreature, nullptr};
		}

		bool executeUse(const PlayerPtr& player, const ItemPtr& item, const Position& fromPosition, const BlackTek::GameModel& target, const Position& toPosition, bool isHotkey);

		bool castSpell(const CreaturePtr& creature) override;
		bool castSpell(const CreaturePtr& creature, const CreaturePtr& target) override;

		//scripting
		bool executeCastSpell(const CreaturePtr& creature, const LuaVariant& var, bool isHotkey);

		bool isInstant() const override {
			return false;
		}

		uint16_t getRuneItemId() const {
			return runeId;
		}

		void setRuneItemId(uint16_t i) {
			runeId = i;
		}

		uint32_t getCharges() const {
			return charges;
		}

		void setCharges(uint32_t c) {
			if (c > 0) {
				hasCharges = true;
			}
			charges = c;
		}

		[[nodiscard]] bool getAllowFarUse() const noexcept {
			return allowFarUse;
		}

		void setAllowFarUse(bool v) noexcept {
			allowFarUse = v;
		}

		[[nodiscard]] bool getCheckLineOfSight() const noexcept {
			return checkLineOfSight;
		}

		void setCheckLineOfSight(bool v) noexcept {
			checkLineOfSight = v;
		}

		[[nodiscard]] bool getCheckFloor() const noexcept {
			return checkFloor;
		}

		void setCheckFloor(bool v) noexcept {
			checkFloor = v;
		}

	private:
		std::string_view getScriptEventName() const override { return "onCastSpell"; }

		bool internalCastSpell(const CreaturePtr& creature, const LuaVariant& var, bool isHotkey);

		uint16_t runeId = 0;
		uint32_t charges = 0;
		bool hasCharges = false;

		bool allowFarUse = false;
		bool checkFloor = true;
		bool checkLineOfSight = true;
};

#endif
