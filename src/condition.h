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

#ifndef FS_CONDITION_H
#define FS_CONDITION_H

#include "fileloader.h"
#include "enums.h"
#include "declarations.h"
#include "intrusive.h"

#include <memory_resource>
#include <vector>

class PropStream;

// Forward declarations for the global condition memory pool.
// Conditions are allocated from this pool via overridden operator new/delete.
namespace BlackTek
{
	extern std::pmr::unsynchronized_pool_resource g_condition_pool;
}

enum ConditionAttr_t
{
	CONDITIONATTR_TYPE = 1,
	CONDITIONATTR_ID,
	CONDITIONATTR_TICKS,
	CONDITIONATTR_HEALTHTICKS,
	CONDITIONATTR_HEALTHGAIN,
	CONDITIONATTR_MANATICKS,
	CONDITIONATTR_MANAGAIN,
	CONDITIONATTR_DELAYED,
	CONDITIONATTR_OWNER,
	CONDITIONATTR_INTERVALDATA,
	CONDITIONATTR_SPEEDDELTA,
	CONDITIONATTR_FORMULA_MINA,
	CONDITIONATTR_FORMULA_MINB,
	CONDITIONATTR_FORMULA_MAXA,
	CONDITIONATTR_FORMULA_MAXB,
	CONDITIONATTR_LIGHTCOLOR,
	CONDITIONATTR_LIGHTLEVEL,
	CONDITIONATTR_LIGHTTICKS,
	CONDITIONATTR_LIGHTINTERVAL,
	CONDITIONATTR_SOULTICKS,
	CONDITIONATTR_SOULGAIN,
	CONDITIONATTR_SKILLS,
	CONDITIONATTR_STATS,
	CONDITIONATTR_OUTFIT,
	CONDITIONATTR_PERIODDAMAGE,
	CONDITIONATTR_ISBUFF,
	CONDITIONATTR_SUBID,
	CONDITIONATTR_ISAGGRESSIVE,
	CONDITIONATTR_DISABLEDEFENSE,
	CONDITIONATTR_SPECIALSKILLS,
	CONDITIONATTR_DRUNKENNESS,

	//reserved for serialization
	CONDITIONATTR_END = 254,
};

struct IntervalInfo {
	int32_t timeLeft;
	int32_t value;
	int32_t interval;
};

class Condition;
using ConditionHandle = intrusive_ptr<Condition>;

void intrusive_ptr_add_ref(const Condition* p) noexcept;
void intrusive_ptr_release(const Condition* p) noexcept;

class Condition
{
	public:
		Condition() = default;
		Condition(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff = false, uint32_t subId = 0, bool aggressive = false) :
			endTime(ticks == -1 ? std::numeric_limits<int64_t>::max() : 0),
			subId(subId), ticks(ticks), conditionType(type), isBuff(buff), aggressive(aggressive), id(id) {}
		virtual ~Condition() = default;

		// Define explicitly: copy all data, but start the clone with zero references.
		Condition(const Condition& o) :
			endTime(o.endTime),
			subId(o.subId),
			ticks(o.ticks),
			conditionType(o.conditionType),
			isBuff(o.isBuff),
			aggressive(o.aggressive),
			id(o.id),
			source(o.source),
			m_ref_count(0)
		{}
		Condition& operator=(const Condition&) = delete;

		// Pool allocation — all concrete Condition subclasses share g_condition_pool.
		// In C++20, operator delete(void*, size_t) receives the dynamic (most-derived) size
		// even when called through a base-class pointer, so polymorphic deletion is safe.
		static void* operator new(std::size_t size);
		static void  operator delete(void* ptr, std::size_t size) noexcept;

		virtual bool startCondition(CreaturePtr creature);
		virtual bool executeCondition(CreaturePtr creature, int32_t interval);
		virtual void endCondition(CreaturePtr creature) = 0;
		virtual void addCondition(CreaturePtr creature, const Condition* condition) = 0;
		virtual uint32_t getIcons() const;

		ConditionId_t getId() const {
			return id;
		}

		uint32_t getSubId() const {
			return subId;
		}

		bool isRemoved() const noexcept
		{
			return removed_;
		}

		void markRemoved() noexcept
		{
			removed_ = true;
		}

		[[nodiscard]] virtual ConditionHandle clone() const = 0;

		ConditionType_t getType() const {
			return conditionType;
		}

		int64_t getEndTime() const {
			return endTime;
		}

		int32_t getTicks() const {
			return ticks;
		}

		void setTicks(int32_t newTicks);

		bool isAggressive() const {
			return aggressive;
		}

		[[nodiscard]] static ConditionHandle createCondition(ConditionId_t id, ConditionType_t type, int32_t ticks, int32_t param = 0, bool buff = false, uint32_t subId = 0, bool aggressive = false);
		[[nodiscard]] static ConditionHandle createCondition(PropStream& propStream);

		virtual bool setParam(ConditionParam_t param, int32_t value);
		virtual int32_t getParam(ConditionParam_t param);

		//serialization
		bool unserialize(PropStream& propStream);
		virtual void serialize(PropWriteStream& propWriteStream);
		virtual bool unserializeProp(ConditionAttr_t attr, PropStream& propStream);

		bool isPersistent() const;

	protected:
		virtual bool updateCondition(const Condition* addCondition);

		int64_t endTime;
		uint32_t subId;
		int32_t ticks;
		ConditionType_t conditionType;
		bool isBuff;
		bool aggressive;

	private:
		ConditionId_t id;
		CreaturePtr source = nullptr;
		bool removed_ = false;

		mutable int32_t m_ref_count{ 0 };

		friend void intrusive_ptr_add_ref(const Condition* p) noexcept;
		friend void intrusive_ptr_release(const Condition* p) noexcept;
};

class ConditionGeneric : public Condition
{
	public:
		ConditionGeneric(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff = false, uint32_t subId = 0, bool aggressive = false):
			Condition(id, type, ticks, buff, subId, aggressive) {}

		bool startCondition(CreaturePtr creature) override;
		bool executeCondition(CreaturePtr creature, int32_t interval) override;
		void endCondition(CreaturePtr creature) override;
		void addCondition(CreaturePtr creature, const Condition* condition) override;
		uint32_t getIcons() const override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionGeneric(*this));
		}
};

class ConditionAttributes final : public ConditionGeneric
{
	public:
		ConditionAttributes(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff = false, uint32_t subId = 0, bool aggressive = false) :
			ConditionGeneric(id, type, ticks, buff, subId, aggressive) {}

		bool startCondition(CreaturePtr creature) override;
		bool executeCondition(CreaturePtr creature, int32_t interval) override;
		void endCondition(CreaturePtr creature) override;
		void addCondition(CreaturePtr creature, const Condition* condition) override;

		bool setParam(ConditionParam_t param, int32_t value) override;
		int32_t getParam(ConditionParam_t param) override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionAttributes(*this));
		}

		//serialization
		void serialize(PropWriteStream& propWriteStream) override;
		bool unserializeProp(ConditionAttr_t attr, PropStream& propStream) override;

	private:
		int32_t skills[SKILL_LAST + 1] = {};
		int32_t skillsPercent[SKILL_LAST + 1] = {};
		int32_t specialSkills[SPECIALSKILL_LAST + 1] = {};
		int32_t stats[STAT_LAST + 1] = {};
		int32_t statsPercent[STAT_LAST + 1] = {};
		int32_t currentSkill = 0;
		int32_t currentSpecialSkill = 0;
		int32_t currentStat = 0;

		bool disableDefense = false;

		void updatePercentStats(const PlayerPtr& player);
		void updateStats(const PlayerPtr& player) const;
		void updatePercentSkills(const PlayerPtr& player);
		void updateSkills(const PlayerPtr& player) const;
};

class ConditionRegeneration final : public ConditionGeneric
{
	public:
		ConditionRegeneration(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff = false, uint32_t subId = 0, bool aggressive = false):
			ConditionGeneric(id, type, ticks, buff, subId, aggressive) {}

		void addCondition(CreaturePtr creature, const Condition* condition) override;
		bool executeCondition(CreaturePtr creature, int32_t interval) override;

		bool setParam(ConditionParam_t param, int32_t value) override;
		int32_t getParam(ConditionParam_t param) override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionRegeneration(*this));
		}

		//serialization
		void serialize(PropWriteStream& propWriteStream) override;
 		bool unserializeProp(ConditionAttr_t attr, PropStream& propStream) override;

	private:
		uint32_t internalHealthTicks = 0;
		uint32_t internalManaTicks = 0;

		uint32_t healthTicks = 1000;
		uint32_t manaTicks = 1000;
		uint32_t healthGain = 0;
		uint32_t manaGain = 0;
};

class ConditionSoul final : public ConditionGeneric
{
	public:
		ConditionSoul(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff = false, uint32_t subId = 0, bool aggressive = false) :
			ConditionGeneric(id, type, ticks, buff, subId, aggressive) {}

		void addCondition(CreaturePtr creature, const Condition* condition) override;
		bool executeCondition(CreaturePtr creature, int32_t interval) override;

		bool setParam(ConditionParam_t param, int32_t value) override;
		int32_t getParam(ConditionParam_t param) override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionSoul(*this));
		}

		//serialization
		void serialize(PropWriteStream& propWriteStream) override;
		bool unserializeProp(ConditionAttr_t attr, PropStream& propStream) override;

	private:
		uint32_t internalSoulTicks = 0;
		uint32_t soulTicks = 0;
		uint32_t soulGain = 0;
};

class ConditionInvisible final : public ConditionGeneric
{
	public:
		ConditionInvisible(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff = false, uint32_t subId = 0, bool aggressive = false) :
			ConditionGeneric(id, type, ticks, buff, subId, aggressive) {}

		bool startCondition(CreaturePtr creature) override;
		void endCondition(CreaturePtr creature) override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionInvisible(*this));
		}
};

class ConditionDamage final : public Condition
{
	public:
		ConditionDamage() = default;
		ConditionDamage(ConditionId_t id, ConditionType_t type, bool buff = false, uint32_t subId = 0, bool aggressive = true) :
			Condition(id, type, 0, buff, subId, aggressive) {}

		static void generateDamageList(int32_t amount, int32_t start, std::vector<int32_t>& list);

		bool startCondition(CreaturePtr creature) override;
		bool executeCondition(CreaturePtr creature, int32_t interval) override;
		void endCondition(CreaturePtr creature) override;
		void addCondition(CreaturePtr creature, const Condition* condition) override;
		uint32_t getIcons() const override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionDamage(*this));
		}

		bool setParam(ConditionParam_t param, int32_t value) override;
		int32_t getParam(ConditionParam_t param) override;

		bool addDamage(int32_t rounds, int32_t time, int32_t value);
	
		bool doForceUpdate() const {
			return forceUpdate;
		}
	
		int32_t getTotalDamage() const;

		// Metrics-only accessors (see metrics.cpp's condition-application capture):
		// remaining ticks/per-tick amount from the current damage_front position.
		// 0 expected ticks means "unbounded" (the periodDamage continuous-tick mode).
		[[nodiscard]] uint16_t getExpectedTicks() const noexcept
		{
			return (periodDamage != 0) ? 0 : static_cast<uint16_t>(damageList.size() - damage_front);
		}

		[[nodiscard]] uint32_t getPeriodDamage() const noexcept
		{
			return static_cast<uint32_t>(std::abs(periodDamage));
		}

		void setInitDamage(int32_t initDamage) {
			this->initDamage = initDamage;
		}

		//serialization
		void serialize(PropWriteStream& propWriteStream) override;
		bool unserializeProp(ConditionAttr_t attr, PropStream& propStream) override;

	private:
		int32_t maxDamage = 0;
		int32_t minDamage = 0;
		int32_t startDamage = 0;
		int32_t periodDamage = 0;
		int32_t periodDamageTick = 0;
		int32_t tickInterval = 2000;
		int32_t initDamage = 0;

		bool forceUpdate = false;
		bool delayed = false;
		bool field = false;
		uint32_t owner = 0;

		bool init();

		std::vector<IntervalInfo> damageList;
		uint32_t damage_front = 0;

		bool getNextDamage(int32_t& damage);
		bool doDamage(CreaturePtr creature, int32_t healthChange) const;

		bool updateCondition(const Condition* addCondition) override;
};

class ConditionSpeed final : public Condition
{
	public:
		ConditionSpeed(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff, uint32_t subId, int32_t changeSpeed, bool aggressive = false) :
			Condition(id, type, ticks, buff, subId, aggressive), speedDelta(changeSpeed) {}

		bool startCondition(CreaturePtr creature) override;
		bool executeCondition(CreaturePtr creature, int32_t interval) override;
		void endCondition(CreaturePtr creature) override;
		void addCondition(CreaturePtr creature, const Condition* condition) override;
		uint32_t getIcons() const override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionSpeed(*this));
		}

		bool setParam(ConditionParam_t param, int32_t value) override;
		int32_t getParam(ConditionParam_t param) override;

		void setFormulaVars(float mina, float minb, float maxa, float maxb);

		//serialization
		void serialize(PropWriteStream& propWriteStream) override;
		bool unserializeProp(ConditionAttr_t attr, PropStream& propStream) override;

	private:
		int32_t speedDelta;

		//formula variables
		float mina = 0.0f;
		float minb = 0.0f;
		float maxa = 0.0f;
		float maxb = 0.0f;
};

class ConditionOutfit final : public Condition
{
	public:
		ConditionOutfit(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff = false, uint32_t subId = 0, bool aggressive = false) :
			Condition(id, type, ticks, buff, subId, aggressive) {}

		bool startCondition(CreaturePtr creature) override;
		bool executeCondition(CreaturePtr creature, int32_t interval) override;
		void endCondition(CreaturePtr creature) override;
		void addCondition(CreaturePtr creature, const Condition* condition) override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionOutfit(*this));
		}

		void setOutfit(const Outfit_t& outfit);
		[[nodiscard]] const Outfit_t& getOutfit() const noexcept { return outfit; }

		//serialization
		void serialize(PropWriteStream& propWriteStream) override;
		bool unserializeProp(ConditionAttr_t attr, PropStream& propStream) override;

	private:
		Outfit_t outfit;
};

class ConditionLight final : public Condition
{
	public:
		ConditionLight(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff, uint32_t subId, uint8_t lightlevel, uint8_t lightcolor, bool aggressive = false) :
			Condition(id, type, ticks, buff, subId, aggressive), lightInfo(lightlevel, lightcolor) {}

		bool startCondition(CreaturePtr creature) override;
		bool executeCondition(CreaturePtr creature, int32_t interval) override;
		void endCondition(CreaturePtr creature) override;
		void addCondition(CreaturePtr creature, const Condition* condition) override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionLight(*this));
		}

		bool setParam(ConditionParam_t param, int32_t value) override;
		int32_t getParam(ConditionParam_t param) override;

		//serialization
		void serialize(PropWriteStream& propWriteStream) override;
		bool unserializeProp(ConditionAttr_t attr, PropStream& propStream) override;

	private:
		LightInfo lightInfo;
		uint32_t internalLightTicks = 0;
		uint32_t lightChangeInterval = 0;
};

class ConditionSpellCooldown final : public ConditionGeneric
{
	public:
		ConditionSpellCooldown(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff = false, uint32_t subId = 0, bool aggressive = false) :
			ConditionGeneric(id, type, ticks, buff, subId, aggressive) {}

		bool startCondition(CreaturePtr creature) override;
		void addCondition(CreaturePtr creature, const Condition* condition) override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionSpellCooldown(*this));
		}
};

class ConditionSpellGroupCooldown final : public ConditionGeneric
{
	public:
		ConditionSpellGroupCooldown(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff = false, uint32_t subId = 0, bool aggressive = false) :
			ConditionGeneric(id, type, ticks, buff, subId, aggressive) {}

		bool startCondition(CreaturePtr creature) override;
		void addCondition(CreaturePtr creature, const Condition* condition) override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionSpellGroupCooldown(*this));
		}
};

class ConditionDrunk final : public Condition
{
	public:
		ConditionDrunk(ConditionId_t id, ConditionType_t type, int32_t ticks, bool buff, uint32_t subId, uint8_t drunkenness, bool aggressive = false)
		    	: Condition(id, type, ticks, buff, subId, aggressive) {
			if (drunkenness != 0) {
				this->drunkenness = drunkenness;
			}
		}

		uint32_t getIcons() const override;
		void endCondition(CreaturePtr creature) override;
		bool startCondition(CreaturePtr creature) override;
		bool setParam(ConditionParam_t param, int32_t value) override;
		void addCondition(CreaturePtr creature, const Condition* condition) override;

		[[nodiscard]] ConditionHandle clone() const override {
			return ConditionHandle(new ConditionDrunk(*this));
		}

		//serialization
		void	serialize(PropWriteStream& propWriteStream) override;
		bool	unserializeProp(ConditionAttr_t attr, PropStream& propStream) override;

	private:
		uint8_t drunkenness = 25;

		bool updateCondition(const Condition* addCondition) override;
};

#endif
