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

#ifndef FS_PLAYER_H
#define FS_PLAYER_H

#include "creature.h"
#include "itemcontainer.h"
#include "itemlocation.h"
#include "outfit.h"
#include "enums.h"
#include "vocation.h"
#include "protocolgame.h"
#include "party.h"
#include "guild.h"
#include "groups.h"
#include "town.h"
#include "mounts.h"
#include "augments.h"
#include "accountmanager.h"
#include "coroutines.h"

#include <bitset>
#include <optional>
#include <gtl/phmap.hpp>
#include <gtl/btree.hpp>

class House;
class NetworkMessage;
class ProtocolGame;
class Npc;
class SchedulerTask;
class Bed;
class Guild;

constexpr uint16_t MaximumStamina = 2520;

enum skillsid_t
{
	SKILLVALUE_LEVEL = 0,
	SKILLVALUE_TRIES = 1,
	SKILLVALUE_PERCENT = 2,
};

enum fightMode_t : uint8_t
{
	FIGHTMODE_ATTACK = 1,
	FIGHTMODE_BALANCED = 2,
	FIGHTMODE_DEFENSE = 3,
};

enum pvpMode_t : uint8_t
{
	PVP_MODE_DOVE = 0,
	PVP_MODE_WHITE_HAND = 1,
	PVP_MODE_YELLOW_HAND = 2,
	PVP_MODE_RED_FIST = 3,
};

enum tradestate_t : uint8_t
{
	TRADE_NONE,
	TRADE_INITIATED,
	TRADE_ACCEPT,
	TRADE_ACKNOWLEDGE,
	TRADE_TRANSFER,
};

static constexpr SlotPositionBits getPositionForSlot(slots_t constSlot)
{
	switch (constSlot)
	{
		case CONST_SLOT_HEAD:		return SLOTP_HEAD;
		case CONST_SLOT_NECKLACE:	return SLOTP_NECKLACE;
		case CONST_SLOT_BACKPACK:	return SLOTP_BACKPACK;
		case CONST_SLOT_ARMOR:		return SLOTP_ARMOR;
		case CONST_SLOT_RIGHT:		return SLOTP_RIGHT;
		case CONST_SLOT_LEFT:		return SLOTP_LEFT;
		case CONST_SLOT_LEGS:		return SLOTP_LEGS;
		case CONST_SLOT_FEET:		return SLOTP_FEET;
		case CONST_SLOT_AMMO:		return SLOTP_AMMO;
		case CONST_SLOT_RING:		return SLOTP_RING;
		default: throw std::invalid_argument("Invalid ConstSlot value");
	}
}

struct VIPEntry
{
	VIPEntry(uint32_t guid, std::string_view name, std::string_view description, uint32_t icon, bool notify) : guid{ guid }, name{ name }, description{ description }, icon{ icon }, notify{ notify } {}

	uint32_t guid;
	std::string name;
	std::string description;
	uint32_t icon;
	bool notify;
};

struct OpenContainer
{
	ContainerPtr container;
	uint16_t index;
};

struct OutfitEntry
{
	constexpr OutfitEntry(uint16_t lookType, uint8_t addons) : lookType(lookType), addons(addons) {}

	uint16_t lookType;
	uint8_t addons;
};

static constexpr int16_t MINIMUM_SKILL_LEVEL = 10;

struct Skill
{
	uint64_t tries = 0;
	uint16_t level = MINIMUM_SKILL_LEVEL;
	uint8_t percent = 0;
};

using MuteCountMap = gtl::btree_map<uint32_t, uint32_t>;

static constexpr int32_t NOTIFY_DEPOT_BOX_RANGE = 1;

namespace BlackTek 
{
	struct CachedModifierBucket
	{
		std::vector<DamageModifier>	mods;
		std::vector<uint64_t>		source_guids;

		void push(const DamageModifier& modifier)
		{
			mods.push_back(modifier);
			source_guids.push_back(modifier.getGUID());
		}

		void eraseBySourceGuid(uint64_t guid) noexcept
		{
			for (size_t index = mods.size(); index > 0; --index)
			{
				const size_t slot = index - 1;
				if (source_guids[slot] == guid)
				{
					mods.erase(mods.begin() + static_cast<ptrdiff_t>(slot));
					source_guids.erase(source_guids.begin() + static_cast<ptrdiff_t>(slot));
					break;
				}
			}
		}

		[[nodiscard]] std::span<const DamageModifier>	view() const noexcept	{ return mods; }
		[[nodiscard]] bool								empty() const noexcept	{ return mods.empty(); }
	};

	struct ModifierCache
	{
		constexpr static auto		AttackMods		= std::to_underlying(DamageModifier::AttackType::Last) + 1u;
		constexpr static auto		DefenseMods		= std::to_underlying(DamageModifier::DefenseType::Last) + 1u;
		constexpr static auto		HealFirst		= std::to_underlying(DamageModifier::AttackType::Regeneration);
		constexpr static auto		HealTypes		= 4u;
		std::array<ModifierSum, AttackMods>		during_main_attack{};	// todo: make the critical chance and value stored here, show in client
		std::array<ModifierSum, AttackMods>		post_main_attack{};
		std::array<ModifierSum, AttackMods>		post_main_attack_steal{};
		std::array<ModifierSum, DefenseMods>	main_defense{};
		CachedModifierBucket					during_filtered_attack;
		CachedModifierBucket					post_filtered_attack;
		CachedModifierBucket					filted_defense;
		CachedModifierBucket					during_named_attack;
		CachedModifierBucket					post_named_attack;
		CachedModifierBucket					named_defense;
		CachedModifierBucket					conversion;
		CachedModifierBucket					reform;
		std::array<ModifierSum, HealTypes>		main_healing{};
		CachedModifierBucket					filtered_healing;
		CachedModifierBucket					named_healing;
	};
}

class Player final : public Creature
{
	public:
		explicit Player(ProtocolGame_ptr protocol);
		~Player() override;

		// non-copyable
		Player(const Player&) = delete;
		Player& operator=(const Player&) = delete;

		// static
		static MuteCountMap muteCountMap;
		constexpr static auto AttackModArrayCount = std::to_underlying(BlackTek::DamageModifier::AttackType::Last) + 1u;
		constexpr static auto DefenseModArrayCount = std::to_underlying(BlackTek::DamageModifier::DefenseType::Last) + 1u;

		static bool	isInventorySlot(slots_t slot);
		static bool	lastHitIsPlayer(const CreaturePtr& lastHitCreature);

		static uint64_t getExpForLevel(const uint64_t lv) { return (((lv - 6ULL) * lv + 17ULL) * lv - 12ULL) / 6ULL * 100ULL; }

		std::string getDescription(int32_t lookDistance) override; // todo, fix overload restriction blocking this from being const

		const std::string&	getRegisteredName() const override { return getName(); }
		const std::string&	getName() const override { return name; }
		const std::string&	getNameDescription() const override { return name; }
		const std::string&	getGuildNick() const { return guildNick; }
		const std::string getTempAccountName() { return client ? client->getTempAccountName() : std::string{}; }
		const std::string getTempPassword() { return client ? client->getTempPassword() : std::string{}; }

		ContainerPtr		getContainerByID(uint8_t cid);
		ItemPtr				getInventoryItem(slots_t slot) const;
		ItemPtr				getInventoryItem(uint32_t slot) const;
		[[nodiscard]] const ItemPtr& getInventoryItemRef(slots_t slot) const noexcept;
		ContainerPtr		getDepotChest(uint32_t depotId, bool autoCreate);
		ContainerPtr&		getDepotLocker();
		ContainerPtr&		getRewardChest();
		ItemPtr				getWeapon(slots_t slot, bool ignoreAmmo) const;
		ItemPtr				getWeapon(bool ignoreAmmo = false) const;
		ItemPtr				getWriteItem(uint32_t& windowTextId, uint16_t& maxWriteLen);
		ItemPtr				getCorpse(const CreaturePtr& lastHitCreature, const CreaturePtr& mostDamageCreature);
		std::unique_ptr<BlackTek::AreaCombat> generateDeflectArea(std::optional<CreaturePtr> attacker, int32_t targetCount) const;

		Guild_ptr			getGuild() const					{ return guild; }
		GuildRank_ptr		getGuildRank() const				{ return guildRank; }
		ContainerPtr		getInbox() const					{ return inbox; }
		ContainerPtr		getStoreInbox() const				{ return storeInbox; }
		PartyPtr			getParty() const					{ return (party == 0) ? nullptr : Party::get(party); }
		BedItemPtr			getBedItem()						{ return bedItem; }
		ItemPtr				getTradeItem()						{ return tradeItem; }

		NpcPtr getShopOwner(int32_t& onBuy, int32_t& onSell)
		{
			onBuy = purchaseCallback;
			onSell = saleCallback;
			return shopOwner;
		}

		NpcPtr getShopOwner(int32_t& onBuy, int32_t& onSell) const
		{
			onBuy = purchaseCallback;
			onSell = saleCallback;
			return shopOwner;
		}

		House*				getEditHouse(uint32_t& windowTextId, uint32_t& listId) const;
		Vocation*			getVocation() const				{ return vocation; }
		Group*				getGroup() const				{ return group; }
		Town*				getTown() const					{ return town; }

		PartyShields_t		getPartyShield(const PlayerConstPtr& player) const;
		GuildEmblems_t		getGuildEmblem(const PlayerConstPtr& player) const;
		WeaponType_t		getWeaponType() const;
		BlockType_t			blockHit(const CreaturePtr& attacker, CombatType_t combatType, int32_t& damage, bool checkDefense = false, bool checkArmor = false, bool field = false, bool ignoreResistances = false) override;
		Skulls_t			getSkull() const override;
		Skulls_t			getSkullClient(const CreatureConstPtr& creature) const override;
		CreatureType_t		getCreatureType(const MonsterPtr& monster) const;

		CreatureType_t		getType(CreaturePtr caller = nullptr) const override { return CREATURETYPE_PLAYER; }
		OperatingSystem_t	getOperatingSystem() const		{ return operatingSystem; }
		AccountType_t		getAccountType() const			{ return accountType; }
		PlayerSex_t			getSex() const					{ return sex; }
		RaceType_t			getRace() const override		{ return RACE_BLOOD; }
		tradestate_t		getTradeState() const			{ return tradeState; }
		BlockType_t			getLastAttackBlockType() const	{ return lastAttackBlockType; }

		uint64_t getMoney() const;
		uint64_t getGainedExperience(const CreaturePtr& attacker) const override;
		uint64_t getBankBalance() const						{ return bankBalance; }
		uint64_t getSpentMana() const						{ return manaSpent; }
		uint64_t getExperience() const						{ return experience; }

		int64_t getSkullTicks() const						{ return skullTicks; }

		int32_t	getDefaultStats(stats_t stat) const;
		int32_t	getWeaponSkill(const ItemConstPtr& item) const;
		int32_t	getArmor() const override;
		int32_t	getDefense() const override;
		int32_t	getOfflineTrainingTime() const	{ return offlineTrainingTime; }
		int32_t	getOfflineTrainingSkill() const	{ return offlineTrainingSkill; }
		int32_t	getIdleTime() const				{ return idleTime; }
		int32_t	getMaxHealth() const override	{ return std::max<int32_t>(1, healthMax + varStats[STAT_MAXHITPOINTS]); }

		uint32_t getIP() const;
		uint32_t isMuted() const;
		uint32_t getDepotItemCount();
		uint32_t getNextActionTime() const;
		uint32_t get_defense_charge_interval() const noexcept override;
		uint32_t get_defense_charges_cap() const noexcept override;
		uint32_t get_armor_charges_cap() const noexcept override;
		uint32_t get_def_modifier_charges_cap() const noexcept;
		uint32_t get_atk_modifier_charges_cap() const noexcept;

		// uint32 inline
		[[nodiscard]] uint32_t	get_def_modifier_charges() const noexcept	{ return def_modifier_charges; }
		[[nodiscard]] uint32_t	get_atk_modifier_charges() const noexcept	{ return atk_modifier_charges; }
		uint32_t				getGUID() const								{ return guid; }
		uint32_t				getAccount() const							{ return accountNumber; }
		uint32_t				getLevel() const							{ return level; }
		uint32_t				getMagicLevel() const						{ return std::max<int32_t>(0, magLevel + varStats[STAT_MAGICPOINTS]); }
		uint32_t				getBaseMagicLevel() const					{ return magLevel; }
		uint32_t				getMana() const								{ return mana; }
		uint32_t				getMaxMana() const							{ return std::max<int32_t>(0, manaMax + varStats[STAT_MAXMANAPOINTS]); }
		[[nodiscard]] uint32_t	attack_mod_count() const noexcept			{ return attack_modifier_count; }
		[[nodiscard]] uint32_t	defense_mod_count() const noexcept			{ return defense_modifier_count; }
		[[nodiscard]] uint32_t	conversion_mod_count() const noexcept		{ return conversion_modifier_count; }
		[[nodiscard]] uint32_t	reform_mod_count() const noexcept			{ return reform_modifier_count; }
		[[nodiscard]] uint32_t	healing_mod_count() const noexcept			{ return healing_modifier_count; }
		[[nodiscard]] uint32_t	augment_total_count() const noexcept		{ return augment_count; }
		uint32_t				getPartyId() const							{ return party; }
		const uint32_t			getTempVocation()							{ return client ? client->getTempVocation() : 0; }
		const uint32_t			getTempCharacterChoice()					{ return client ? client->getTempCharacterChoice() : 0; }
		const uint32_t			getTempTownId()								{ return client ? client->getTempTownId() : 0; }

		// move to cpp
		uint32_t getCapacity() const
		{
			if (hasFlag(PlayerFlag_CannotPickupItem))
				return 0;

			else if (hasFlag(PlayerFlag_HasInfiniteCapacity))
				return std::numeric_limits<uint32_t>::max();

			return capacity;
		}

		// move to cpp
		uint32_t getFreeCapacity() const
		{
			if (hasFlag(PlayerFlag_CannotPickupItem))
				return 0;

			else if (hasFlag(PlayerFlag_HasInfiniteCapacity))
				return std::numeric_limits<uint32_t>::max(); // this should be max - current
			
			else
				return std::max<int32_t>(0, capacity - inventoryWeight);
		}

		uint16_t getClientIcons() const;
		uint16_t getHelpers() const;
		uint16_t getContainerIndex(uint8_t cid) const;

		uint16_t getStaminaMinutes() const				{ return staminaMinutes; }
		uint16_t getVocationId() const					{ return vocation->getId(); }
		uint16_t getSpecialSkill(uint8_t skill) const	{ return skill <= SPECIALSKILL_LAST ? std::max<int32_t>(0, varSpecialSkills[skill]) : 0; }
		uint16_t getSkillLevel(uint8_t skill) const		{ return skill <= SKILL_LAST ? std::max<int32_t>(0, skills[skill].level + varSkills[skill]) : 0; }
		uint16_t getBaseSkill(uint8_t skill) const		{ return skill <= SKILL_LAST ? skills[skill].level : 0; }

		uint16_t getProtocolVersion() const
		{
			if (not client)
				return 0;

			return client->getVersion();
		}

		uint8_t getCurrentMount() const;
		uint8_t getLevelPercent() const					{ return levelPercent; }
		uint8_t getMagicLevelPercent() const			{ return magLevelPercent; }
		uint8_t getSoul() const							{ return soul; }
		uint8_t getSkillPercent(uint8_t skill) const	{ return skill <= SKILL_LAST ? skills[skill].percent : 0; }
		uint8_t getAccountManagerLastState()			{ return accountManagerState; }

		int8_t getContainerID(const ContainerConstPtr& container) const;

		size_t	getMaxVIPEntries() const;
		size_t	getMaxDepotItems() const;

		float	get_defense_charge_cost_multiplier() const noexcept override;
		float	get_armor_charge_cost_multiplier() const noexcept override;
		float	get_def_modifier_charge_cost_multiplier() const noexcept;
		float	get_atk_modifier_charge_cost_multiplier() const noexcept;
		float	getAttackFactor() const override;
		float	getDefenseFactor() const override;

		[[nodiscard]] float getDualWieldMultiplier() const noexcept { return m_dual_wield_multiplier; }

		time_t	getLastLoginSaved() const	{ return lastLoginSaved; }
		time_t	getLastLogout() const		{ return lastLogout; }

		Position generateAttackPosition(std::optional<CreaturePtr> attacker, Position& defensePosition, uint8_t origin);

		const Position&	getLoginPosition() const	{ return loginPosition; }
		const Position&	getTemplePosition() const	{ return town->getTemplePosition(); }
		const Position getTempPosition() { return client ? client->getTempPosition() : Position{}; }

		LightInfo getCreatureLight() const override;

		const std::vector<std::shared_ptr<BlackTek::Augment>>& getPlayerAugments() const;

		ItemPtr (&getInventory())[CONST_SLOT_LAST + 1] { return inventory; }

		[[nodiscard]] const std::array<BlackTek::ModifierSum, AttackModArrayCount>& getMainAttackModSums() const noexcept
		{
			static constexpr std::array<BlackTek::ModifierSum, AttackModArrayCount> empty{};
			return m_modifier_cache ? m_modifier_cache->during_main_attack : empty;
		}

		[[nodiscard]] const std::array<BlackTek::ModifierSum, AttackModArrayCount>& getMainAttackModPostSums() const noexcept
		{
			static constexpr std::array<BlackTek::ModifierSum, AttackModArrayCount> empty{};
			return m_modifier_cache ? m_modifier_cache->post_main_attack : empty;
		}

		[[nodiscard]] const std::array<BlackTek::ModifierSum, AttackModArrayCount>& getMainAttackModPostStealSums() const noexcept
		{
			static constexpr std::array<BlackTek::ModifierSum, AttackModArrayCount> empty{};
			return m_modifier_cache ? m_modifier_cache->post_main_attack_steal : empty;
		}

		[[nodiscard]] const std::array<BlackTek::ModifierSum, DefenseModArrayCount>& getMainDefenseModSums() const noexcept
		{
			static constexpr std::array<BlackTek::ModifierSum, DefenseModArrayCount> empty{};
			return m_modifier_cache ? m_modifier_cache->main_defense : empty;
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getFilteredAttackMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->during_filtered_attack.view() : std::span<const BlackTek::DamageModifier>{};
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getFilteredAttackPostMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->post_filtered_attack.view() : std::span<const BlackTek::DamageModifier>{};
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getFilteredDefenseMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->filted_defense.view() : std::span<const BlackTek::DamageModifier>{};
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getNamedAttackMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->during_named_attack.view() : std::span<const BlackTek::DamageModifier>{};
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getNamedAttackPostMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->post_named_attack.view() : std::span<const BlackTek::DamageModifier>{};
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getNamedDefenseMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->named_defense.view() : std::span<const BlackTek::DamageModifier>{};
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getConversionMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->conversion.view() : std::span<const BlackTek::DamageModifier>{};
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getReformMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->reform.view() : std::span<const BlackTek::DamageModifier>{};
		}

		[[nodiscard]] const BlackTek::ModifierSum& getMainHealingModSum(BlackTek::DamageModifier::AttackType healType) const noexcept
		{
			static constexpr BlackTek::ModifierSum empty{};
			if (not m_modifier_cache)
				return empty;
			const auto idx = std::to_underlying(healType) - BlackTek::ModifierCache::HealFirst;
			if (idx >= BlackTek::ModifierCache::HealTypes)
				return empty;
			return m_modifier_cache->main_healing[idx];
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getFilteredHealingMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->filtered_healing.view() : std::span<const BlackTek::DamageModifier>{};
		}

		[[nodiscard]] std::span<const BlackTek::DamageModifier> getNamedHealingMods() const noexcept
		{
			return m_modifier_cache ? m_modifier_cache->named_healing.view() : std::span<const BlackTek::DamageModifier>{};
		}

		bool toggleMount(bool mount);
		bool tameMount(uint8_t mountId);
		bool untameMount(uint8_t mountId);
		bool hasMount(const Mount* mount) const;
		bool addOfflineTrainingTries(skills_t skill, uint64_t tries);

		// todo make all these nodiscard
		bool				isPremium() const;
		bool				hasModalWindowOpen(uint32_t modalWindowId) const;
		bool				isPushable() const;
		bool				removeItemOfType(uint16_t itemId, uint32_t amount, int32_t subType, bool ignoreEquipped = false) const;
		bool				canSee(const Position& pos) const override;
		bool				canSeeCreature(const CreatureConstPtr& creature) const override;
		bool				canWalkthrough(const CreatureConstPtr& creature) const;
		bool				canWalkthroughEx(const CreatureConstPtr& creature) const;
		bool				canOpenCorpse(uint32_t ownerId) const;
		bool				getStorageValue(const uint32_t key, int32_t& value) const;
		bool				isNearDepotBox() const;
		bool				canSeeGhostMode(const CreatureConstPtr& creature) const override;
		bool				setVocation(uint16_t vocId);
		bool				hasLearnedInstantSpell(const std::string& spellName) const;
		[[nodiscard]] bool	canDualWield() const noexcept;

		bool isInviting(const PlayerConstPtr& player) const;
		bool isPartner(const PlayerConstPtr& player) const;
		bool addPartyInvitation(PartyPtr party); // todo switch to ids
		bool isGuildMate(const PlayerConstPtr player) const;
		bool isGuildWarEnemy(const PlayerConstPtr player, bool alliesAsEnemies) const;
		bool isInWar(const PlayerConstPtr player) const;
		bool closeShopWindow(bool sendCloseShopWindow = true);
		bool updateSaleShopList(const ItemConstPtr& item);
		bool hasShopItemForSale(uint32_t itemId, uint8_t subType) const;
		bool removeVIP(uint32_t vipGuid);
		bool addVIP(uint32_t vipGuid, const std::string& vipName, VipStatus_t status);
		bool addVIPInternal(uint32_t vipGuid);
		bool editVIP(uint32_t vipGuid, const std::string& description, uint32_t icon, bool notify);
		bool setFollowCreature(const CreaturePtr& creature) override;
		bool setAttackedCreature(const CreaturePtr& creature) override;
		bool isImmune(CombatType_t type) const override;
		bool isImmune(ConditionType_t type) const override;
		bool hasShield() const;
		bool isAttackable() const override;
		bool onKilledCreature(const CreaturePtr& target, bool lastHit = true) override;
		bool hasAttacked(const PlayerConstPtr& attacked) const;
		bool canWear(uint32_t lookType, uint8_t addons) const;
		bool hasOutfit(uint32_t lookType, uint8_t addons) const;
		bool removeOutfit(uint16_t lookType);
		bool removeOutfitAddon(uint16_t lookType, uint8_t addons);
		bool getOutfitAddons(const Outfit& outfit, uint8_t& addons) const;

		const bool	addAugment(std::string_view augmentName);
		const bool	addAugment(const std::shared_ptr<BlackTek::Augment>& augment);
		const bool	removeAugment(std::string_view augmentName);
		const bool	removeAugment(const std::shared_ptr<BlackTek::Augment>& augment);
		const bool	isAugmented() const;
		const bool	hasAugment(const std::string_view augmentName, const bool checkItems);
		const bool	hasAugment(const std::shared_ptr<BlackTek::Augment>& augmentName, const bool checkItems);

		void applyEquippedAugment(const std::shared_ptr<BlackTek::Augment>& augment) noexcept;
		void withdrawEquippedAugment(const std::shared_ptr<BlackTek::Augment>& augment) noexcept;

		// more nodiscard
		bool				isMounted() const							{ return defaultOutfit.lookMount != 0; }
		bool				isAccountManager() const					{ return guid == 1 or name == "Account Manager"; }
		bool				canSeeInvisibility() const override			{ return hasFlag(PlayerFlag_CanSenseInvisibility) or group->access; }
		bool				hasSecureMode() const						{ return secureMode; }
		bool				hasFlag(PlayerFlags value) const			{ return (group->flags & value) != 0; }
		bool				hasBlessing(uint8_t blessing) const			{ return blessing < blessings.size() and blessings.test(blessing); }
		bool				isOffline() const							{ return (getID() == 0); }
		bool				isInMarket() const							{ return inMarket; }
		bool				isInGhostMode() const override				{ return ghostMode; }
		bool				isAccessPlayer() const						{ return group->access; }
		bool				isItemAbilityEnabled(slots_t slot) const	{ return inventoryAbilities[slot]; }
		bool				isPzLocked() const							{ return pzLocked; }
		[[nodiscard]] bool	isSecondaryAttack() const noexcept			{ return m_is_secondary_attack; }
		bool				hasExtraSwing() override					{ return lastAttack > 0 and ((OTSYS_TIME() - lastAttack) >= getAttackSpeed()); }
		bool				getAddAttackSkill() const					{ return addAttackSkillPoint; }
		bool				canDoAction() const							{ return nextAction <= OTSYS_TIME(); }

		[[nodiscard]] bool	hasAugments() const noexcept				{ return augment_count > 0;				}
		[[nodiscard]] bool	hasAttackModifiers() const noexcept			{ return attack_modifier_count > 0;		}
		[[nodiscard]] bool	hasDefenseModifiers() const noexcept		{ return defense_modifier_count > 0;	}
		[[nodiscard]] bool	hasConversionModifiers() const noexcept		{ return conversion_modifier_count > 0; }
		[[nodiscard]] bool	hasReformModifiers() const noexcept			{ return reform_modifier_count > 0;		}
		[[nodiscard]] bool	hasHealingModifiers() const noexcept		{ return healing_modifier_count > 0;	}
		[[nodiscard]] uint16_t	getCombatHookMask() const noexcept			{ return combatHookMask; }
		[[nodiscard]] uint16_t	getSlotCombatHookMask(slots_t slot) const noexcept	{ return combatHookMasks[slot]; }
		[[nodiscard]] bool	hasFilteredAttackMods()	const noexcept		{ return m_modifier_cache and not m_modifier_cache->during_filtered_attack.empty();	}
		[[nodiscard]] bool	hasFilteredAttackPostMods()	const noexcept	{ return m_modifier_cache and not m_modifier_cache->post_filtered_attack.empty();	}
		[[nodiscard]] bool	hasFilteredDefenseMods() const noexcept		{ return m_modifier_cache and not m_modifier_cache->filted_defense.empty();			}
		[[nodiscard]] bool	hasNamedAttackMods() const noexcept			{ return m_modifier_cache and not m_modifier_cache->during_named_attack.empty();	}
		[[nodiscard]] bool	hasNamedAttackPostMods() const noexcept		{ return m_modifier_cache and not m_modifier_cache->post_named_attack.empty();		}
		[[nodiscard]] bool	hasNamedDefenseMods() const noexcept		{ return m_modifier_cache and not m_modifier_cache->named_defense.empty();			}
		[[nodiscard]] bool	hasFilteredHealingMods() const noexcept		{ return m_modifier_cache and not m_modifier_cache->filtered_healing.empty();		}
		[[nodiscard]] bool	hasNamedHealingMods() const noexcept		{ return m_modifier_cache and not m_modifier_cache->named_healing.empty();			}

		void dismount();
		void removeList() override;
		void addList() override;
		void kickPlayer(bool displayEffect);
		void setCurrentMount(uint8_t mountId);
		void setGuild(Guild_ptr guild);
		void addContainer(uint8_t cid, const ContainerPtr& container);
		void closeContainer(uint8_t cid);
		void setContainerIndex(uint8_t cid, uint16_t index);
		void autoOpenContainers();
		void addStorageValue(const uint32_t key, const int32_t value, const bool isLogin = false);
		void genReservedStorageRange();
		void setPremiumTime(time_t premiumEndsAt);
		void setSex(PlayerSex_t);
		void clearModalWindows();
		void onModalWindowHandled(uint32_t modalWindowId);
		void addMessageBuffer();
		void removeMessageBuffer();
		void setVarStats(stats_t stat, int32_t modifier);
		void addConditionSuppressions(uint32_t conditions);
		void removeConditionSuppressions(uint32_t conditions);
		void onReceiveMail() const;
		void setWriteItem(const ItemPtr& item, uint16_t maxWriteLen = 0);
		void setEditHouse(House* house, uint32_t listId = 0);
		void learnInstantSpell(const std::string& spellName);
		void forgetInstantSpell(const std::string& spellName);
		void updateRegeneration() const;
		void getOpenPositionsInRadius(int radius, std::vector<Position>& out) const;
		void getEquipment(std::vector<ItemPtr>& out, bool validateSlot = true) const;
		void sendPlayerPartyIcons(const PlayerPtr& player) const;
		void removePartyInvitation(PartyPtr party);
		void clearPartyInvitations();
		void openShopWindow(const NpcPtr& npc, const std::list<ShopInfo>& shop);
		void setChaseMode(bool mode);
		void notifyStatusChange(const PlayerPtr& loginPlayer, VipStatus_t status);
		void goToFollowCreature() override;
		void onFollowCreature(const CreatureConstPtr& creature) override;
		void onWalk(Direction& dir) override;
		void onWalkAborted() override;
		void onWalkComplete() override;
		void stopWalk();
		void changeHealth(int32_t healthChange, bool sendHealthChange = true, std::optional<std::span<const CreaturePtr>> spectators = std::nullopt) override;
		void changeMana(int32_t manaChange);
		void changeSoul(int32_t soulChange);
		void addSoul(uint8_t soulChange);
		void addStamina(uint16_t gain);
		void changeStamina(int32_t amount);
		void doAttacking(uint32_t interval) override;
		void doSecondaryAttack(const CreaturePtr& target);
		void drainHealth(const CreaturePtr& attacker, int32_t damage) override;
		void drainMana(const CreaturePtr& attacker, int32_t manaLoss);
		void addManaSpent(uint64_t amount);
		void removeManaSpent(uint64_t amount, bool notify = false);
		void addSkillAdvance(skills_t skill, uint64_t count);
		void removeSkillTries(skills_t skill, uint64_t count, bool notify = false);
		void addInFightTicks(bool pzlock = false);
		void onAddCondition(ConditionType_t type) override;
		void onAddCombatCondition(ConditionType_t type) override;
		void onEndCondition(ConditionType_t type) override;
		void onCombatRemoveCondition(Condition* condition) override;
		void onAttackedCreature(const CreaturePtr& target, bool addFightTicks = true) override;
		void onAttacked() override;
		void onAttackedCreatureDrainHealth(const CreaturePtr& target, int32_t points) override;
		void onTargetCreatureGainHealth(const CreaturePtr& target, int32_t points) override;
		void onGainExperience(uint64_t gainExp, const CreaturePtr& target) override;
		void onGainSharedExperience(uint64_t gainExp, const CreaturePtr& source);
		void onAttackedCreatureBlockHit(BlockType_t blockType) override;
		void onBlockHit();
		void onChangeZone(ZoneType_t zone) override;
		void onAttackedCreatureChangeZone(ZoneType_t zone) override;
		void onIdleStatus() override;
		void onPlacedCreature() override;
		void addAttacked(const PlayerConstPtr& attacked);
		void removeAttacked(const PlayerConstPtr& attacked);
		void clearAttacked();
		void addUnjustifiedDead(const PlayerConstPtr& attacked);
		void checkSkullTicks(int64_t ticks);
		void addOutfit(uint16_t lookType, uint8_t addons);
		void sendModalWindow(const ModalWindow& modalWindow);
		void sendOpenStore(const PlayerPtr& self) const { if (client) client->sendOpenStore(self); }
		void sendStoreOffers(const BlackTek::StoreCategory& category) const
		{
			if (client)
				client->sendStoreOffers(category);
		}
		void sendStoreHistory(uint32_t page, bool hasNextPage) const { if (client) client->sendStoreHistory(page, hasNextPage); }
		void sendStorePurchaseResult(bool success, const std::string& message, uint32_t newCoins, uint32_t newTransferableCoins) const
		{
			if (client) client->sendStorePurchaseResult(success, message, newCoins, newTransferableCoins);
		}
		void setStoreCoins(uint32_t coins, uint32_t transferableCoins) noexcept
		{
			store_coins = coins;
			store_transferable_coins = transferableCoins;
		}
		[[nodiscard]] uint32_t getStoreCoins() const noexcept				{ return store_coins; }
		[[nodiscard]] uint32_t getStoreTransferableCoins() const noexcept	{ return store_transferable_coins; }
		void sendAddContainerItem(const ContainerConstPtr& container, const ItemPtr& item) const;
		void sendUpdateContainerItem(const ContainerConstPtr& container, uint16_t slot, const ItemConstPtr& newItem) const;
		void sendRemoveContainerItem(const ContainerConstPtr& container, uint16_t slot);
		void onAddContainerItem(ItemPtr item);
		void onUpdateContainerItem(ContainerPtr container, ItemPtr oldItem, ItemPtr newItem);
		void onRemoveContainerItem(ContainerPtr container, ItemPtr item);
		void onCloseContainer(ContainerPtr container);
		void onSendContainer(ContainerPtr container);
		void autoCloseContainers(ContainerPtr container);
		void onUpdateTileItem(const TilePtr& tile, const Position& pos, const ItemPtr& oldItem, const ItemType& oldType, const ItemPtr& newItem, const ItemType& newType);
		void onRemoveTileItem(const TilePtr& tile, const Position& pos, const ItemType& iType, const ItemPtr& item);
		void onCreatureAppear(const CreaturePtr& creature, bool isLogin);
		void onRemoveCreature(const CreaturePtr& creature, bool isLogout);
		void onCreatureMove(const CreaturePtr& creature, const TilePtr& newTile, const Position& newPos, const TilePtr& oldTile, const Position& oldPos, bool teleport);
		void onAttackedCreatureDisappear(bool isLogout) override;
		void onFollowCreatureDisappear(bool isLogout) override;
		void onUpdateInventoryItem(ItemPtr oldItem, ItemPtr newItem);
		void onRemoveInventoryItem(ItemPtr item);
		void sendCancelMessage(ReturnValue message) const;
		void sendHouseWindow(House* house, uint32_t listId) const;
		void sendClosePrivate(uint16_t channelId);
		void sendPing();
		void sendStats();
		void onThink(uint32_t interval) override;
		void notifyItemAdded(const ItemPtr& item, const BlackTek::ItemLocation& oldLocation, int32_t index, NotifyLink link = LINK_OWNER);
		void notifyItemRemoved(const ItemPtr& item, const BlackTek::ItemLocation& newLocation, int32_t index, NotifyLink link = LINK_OWNER);
		void onNearbyCreatureMoved(const CreaturePtr& creature);

		void sendFYIBox(const std::string& message) const					{ if (client) client->sendFYIBox(message); }
		void setGUID(const uint32_t guid)									{ this->guid = guid; }
		void addOfflineTrainingTime(int32_t addTime)						{ offlineTrainingTime = std::min<int32_t>(12 * 3600 * 1000, offlineTrainingTime + addTime); }
		void removeOfflineTrainingTime(int32_t removeTime)					{ offlineTrainingTime = std::max<int32_t>(0, offlineTrainingTime - removeTime); }
		void setOfflineTrainingSkill(int32_t skill)							{ offlineTrainingSkill = skill; }
		void setBankBalance(uint64_t balance)								{ bankBalance = balance; }
		void setGuildRank(const GuildRank_ptr& newGuildRank)				{ guildRank = newGuildRank; }
		void setID() override												{ if (id == 0) id = playerAutoID++; }
		void setName(const std::string_view name)							{ this->name = name; }
		void set_def_modifier_charges(uint32_t count) noexcept				{ def_modifier_charges = count; }
		void set_atk_modifier_charges(uint32_t count) noexcept				{ atk_modifier_charges = count; }
		void setOperatingSystem(OperatingSystem_t clientos)					{ operatingSystem = clientos; }
		void setGuildNick(const std::string& nick)							{ guildNick = nick; }
		void setLastWalkthroughAttempt(int64_t walkthroughAttempt)			{ lastWalkthroughAttempt = walkthroughAttempt; }
		void setLastWalkthroughPosition(Position walkthroughPosition)		{ lastWalkthroughPosition = walkthroughPosition; }
		void disconnect() const												{ if (client) client->disconnect(); }
		void setGroup(Group* newGroup)										{ group = newGroup; }
		void setInMarket(bool value)										{ inMarket = value; }
		void resetIdleTime()												{ idleTime = 0; }
		void switchGhostMode()												{ ghostMode = not ghostMode; }
		void setTown(Town* town)											{ this->town = town; }
		void setItemAbility(slots_t slot, bool enabled)						{ inventoryAbilities[slot] = enabled; }
		void setVarSkill(skills_t skill, int32_t modifier)
		{
			if (static_cast<size_t>(skill) <= SKILL_LAST)
				varSkills[skill] += modifier;
		}
		void setVarSpecialSkill(SpecialSkills_t skill, int32_t modifier)
		{
			if (static_cast<size_t>(skill) <= SPECIALSKILL_LAST)
				varSpecialSkills[skill] += modifier;
		}
		void setNextAction(int64_t time)									{ if (time > nextAction) nextAction = time; }
		void setAccountManagerLastState(uint8_t state)						{ accountManagerState = state; }
		void setTempAccountName(std::string name)
		{
			if (client)
				client->setTempAccountName(name);
		}
		void setTempPassword(std::string password)
		{
			if (client)
				client->setTempPassword(password);
		}
		void setTempPosition(Position spawn_pos)
		{
			if (client)
				client->setTempPosition(spawn_pos);
		}
		void setTempTownId(uint32_t id)
		{
			if (client)
				client->setTempTownId(id);
		}
		void setTempCharacterChoice(uint32_t choice)
		{
			if (client)
				client->setTempCharacterChoice(choice);
		}
		void setTempVocation(uint32_t vocation)
		{
			if (client)
				client->setTempVocation(vocation);
		}
		[[nodiscard]] uint32_t	getExpectedAccountManagerTextBox() const noexcept	{ return account_manager_text_box; }
		void					clearExpectedAccountManagerTextBox() noexcept		{ account_manager_text_box = 0; }

		void setParty(uint32_t party_id)									{ party = party_id; }
		void setParty(Party& pt)											{ party = pt.getId(); }
		void setBedItem(const BedItemPtr& b)								{ bedItem = b; }
		void addBlessing(uint8_t blessing)
		{
			if (blessing < blessings.size())
				blessings.set(blessing);
		}
		void removeBlessing(uint8_t blessing)
		{
			if (blessing < blessings.size())
				blessings.reset(blessing);
		}
		void setTradeState(tradestate_t state)								{ tradeState = state; }

		void setShopOwner(const NpcPtr& owner, int32_t onBuy, int32_t onSell)
		{
			shopOwner = owner;
			purchaseCallback = onBuy;
			saleCallback = onSell;
		}

		void setFightMode(fightMode_t mode)								{ fightMode = mode; }
		void setSecureMode(bool mode)									{ secureMode = mode; }
		void setDualWieldMultiplier(float v) noexcept					{ m_dual_wield_multiplier = v; }
		void setSkullTicks(int64_t ticks)								{ skullTicks = ticks; }
		void sendCreatureSkull(const CreatureConstPtr& creature) const	{ if (client) client->sendCreatureSkull(creature); }

		void sendAddTileItem(const TileConstPtr& tile, const Position& pos, const ItemConstPtr& item) const
		{
			if (client)
			{
				int32_t stackpos = tile->getStackposOfItem(this->getPlayer(), item);
				if (stackpos != -1)
					client->sendAddTileItem(pos, stackpos, item);
			}
		}

		void sendUpdateTileItem(const TileConstPtr& tile, const Position& pos, const ItemConstPtr& item) const
		{
			if (client)
			{
				int32_t stackpos = tile->getStackposOfItem(this->getPlayer(), item);
				if (stackpos != -1)
					client->sendUpdateTileItem(pos, stackpos, item);
			}
		}

		void sendRemoveTileThing(const Position& pos, int32_t stackpos) const { if (stackpos != -1 and client) client->sendRemoveTileThing(pos, stackpos); }
		void sendUpdateTileCreature(const CreatureConstPtr& creature) const { if (client) client->sendUpdateTileCreature(creature->getPosition(), creature->getTile()->getClientIndexOfCreature(this->getPlayer(), creature), creature); }
		void sendRemoveTileCreature(const CreatureConstPtr& creature, const Position& pos, int32_t stackpos) const { if (client) client->sendRemoveTileCreature(creature, pos, stackpos); }
		void sendUpdateTile(const TileConstPtr& tile, const Position& pos) const { if (client) client->sendUpdateTile(tile, pos); }
		void sendChannelMessage(const std::string& author, const std::string& text, SpeakClasses type, uint16_t channel) const { if (client) client->sendChannelMessage(author, text, type, channel); }
		void sendChannelEvent(uint16_t channelId, const std::string& playerName, ChannelEvent_t channelEvent) const { if (client) client->sendChannelEvent(channelId, playerName, channelEvent); }
		void sendCreatureAppear(const CreatureConstPtr& creature, const Position& pos, MagicEffectClasses magicEffect = CONST_ME_NONE) { if (client) client->sendAddCreature(creature, pos, creature->getTile()->getClientIndexOfCreature(this->getPlayer(), creature), magicEffect); }
		void sendCreatureMove(const CreatureConstPtr& creature, const Position& newPos, int32_t newStackPos, const Position& oldPos, int32_t oldStackPos, bool teleport) const { if (client) client->sendMoveCreature(creature, newPos, newStackPos, oldPos, oldStackPos, teleport); }

		void sendCreatureTurn(const CreatureConstPtr& creature)
		{
			if (client and canSeeCreature(creature))
			{
				int32_t stackpos = creature->getTile()->getClientIndexOfCreature(this->getPlayer(), creature);
				if (stackpos != -1)
					client->sendCreatureTurn(creature, stackpos);
			}
		}

		void sendCreatureSay(const CreatureConstPtr& creature, SpeakClasses type, const std::string& text, const Position* pos = nullptr) const { if (client) client->sendCreatureSay(creature, type, text, pos); }
		void sendPrivateMessage(const PlayerConstPtr& speaker, SpeakClasses type, const std::string& text) const { if (client) client->sendPrivateMessage(speaker, type, text); }
		void sendCreatureSquare(const CreatureConstPtr& creature, SquareColor_t color) const { if (client) client->sendCreatureSquare(creature, color); }
		void sendCreatureChangeOutfit(const CreatureConstPtr& creature, const Outfit_t& outfit) const { if (client) client->sendCreatureOutfit(creature, outfit); }

		// move to cpp
		void sendCreatureChangeVisible(const CreatureConstPtr& creature, bool visible) const
		{
			if (not client)
				return;

			if (creature->getPlayer())
			{
				if (visible)
					client->sendCreatureOutfit(creature, creature->getCurrentOutfit());
				else
				{
					static Outfit_t outfit;
					client->sendCreatureOutfit(creature, outfit);
				}
			}
			else if (canSeeInvisibility())
				client->sendCreatureOutfit(creature, creature->getCurrentOutfit());
			else
			{
				int32_t stackpos = creature->getTile()->getClientIndexOfCreature(this->getPlayer(), creature);
				if (stackpos == -1)
					return;

				if (visible)
					client->sendAddCreature(creature, creature->getPosition(), stackpos);
				else
					client->sendRemoveTileCreature(creature, creature->getPosition(), stackpos);
			}
		}

		void sendCreatureLight(const CreatureConstPtr& creature) const							{ if (client) client->sendCreatureLight(creature); }
		void sendCreatureWalkthrough(const CreatureConstPtr& creature, bool walkthrough) const	{ if (client) client->sendCreatureWalkthrough(creature, walkthrough); }
		void sendCreatureShield(const CreatureConstPtr& creature) const							{ if (client) client->sendCreatureShield(creature); }
		void sendCreatureType(uint32_t creatureId, uint8_t creatureType) const					{ if (client) client->sendCreatureType(creatureId, creatureType); }
		void sendCreatureHelpers(uint32_t creatureId, uint16_t helpers) const					{ if (client) client->sendCreatureHelpers(creatureId, helpers); }
		void sendSpellCooldown(uint8_t spellId, uint32_t time) const							{ if (client) client->sendSpellCooldown(spellId, time); }
		void sendSpellGroupCooldown(SpellGroup_t groupId, uint32_t time) const					{ if (client) client->sendSpellGroupCooldown(groupId, time); }
		void sendInventoryItem(slots_t slot, const ItemConstPtr& item) const					{ if (client) client->sendInventoryItem(slot, item); }
		void sendItems() const																	{ if (client) client->sendItems(); }
		void refreshWorldView() const															{ if (client) client->refreshWorldView(); }
		void sendContainer(uint8_t cid, const ContainerConstPtr& container, bool hasParent, uint16_t firstIndex) const { if (client) client->sendContainer(cid, container, hasParent, firstIndex); }

		// move to cpp
		void sendQuiverUpdate(bool sendAll = false)
		{
			if (not sendAll)
			{
				// update one slot
				auto slotItem = getInventoryItem(CONST_SLOT_RIGHT);
				if (slotItem and slotItem->getWeaponType() == WEAPON_QUIVER)
					sendInventoryItem(CONST_SLOT_RIGHT, slotItem);
			}
			else
			{
				// update all slots
				std::vector<slots_t> slots = {CONST_SLOT_RIGHT, CONST_SLOT_LEFT, CONST_SLOT_AMMO};
				for (auto const& slot : slots)
				{
					auto slotItem = getInventoryItem(slot);
					if (slotItem and slotItem->getWeaponType() == WEAPON_QUIVER)
						sendInventoryItem(slot, slotItem);
				}
			}
		}


		void sendCancelMessage(const std::string& msg) const										{ if (client) client->sendTextMessage(TextMessage(MESSAGE_STATUS_SMALL, msg)); }
		void sendCancelTarget() const																{ if (client) client->sendCancelTarget(); }
		void sendCancelWalk() const																	{ if (client) client->sendCancelWalk(); }
		void sendChangeSpeed(const CreatureConstPtr& creature, uint32_t newSpeed) const				{ if (client) client->sendChangeSpeed(creature, newSpeed); }
		void sendCreatureHealth(const CreatureConstPtr& creature) const								{ if (client) client->sendCreatureHealth(creature); }
		void sendDistanceShoot(const Position& from, const Position& to, unsigned char type) const	{ if (client) client->sendDistanceShoot(from, to, type); }
		void writeToOutputBuffer(const NetworkMessage& msg) const										{ if (client) client->writeToOutputBuffer(msg); }
		void sendAccountManagerTextWindow(uint32_t id, const std::string& text)
		{
			account_manager_text_box = id;
			if (client)
				client->sendAccountManagerTextBox(id, text);
		}
		void sendCreatePrivateChannel(uint16_t channelId, const std::string& channelName) const		{ if (client) client->sendCreatePrivateChannel(channelId, channelName); }
		void sendIcons() const																		{ if (client) client->sendIcons(getClientIcons()); }
		void sendMagicEffect(const Position& pos, uint8_t type) const								{ if (client) client->sendMagicEffect(pos, type); }
		void sendPingBack() const																	{ if (client) client->sendPingBack(); }
		void sendBasicData() const																	{ if (client) client->sendBasicData(); }
		void sendUnjustifiedStats() const															{ if (client) client->sendUnjustifiedStats(); }
		void sendPvpSituations() const																{ if (client) client->sendPvpSituations(); }
		void sendSkills() const																		{ if (client) client->sendSkills(); }
		void sendTextMessage(MessageClasses mclass, const std::string& message) const				{ if (client) client->sendTextMessage(TextMessage(mclass, message)); }
		void sendTextMessage(const TextMessage& message) const										{ if (client) client->sendTextMessage(message); }
		void sendReLoginWindow(uint8_t unfairFightReduction) const									{ if (client) client->sendReLoginWindow(unfairFightReduction); }
		void sendTextWindow(const ItemPtr& item, uint16_t maxlen, bool canWrite) const				{ if (client) client->sendTextWindow(windowTextId, item, maxlen, canWrite); }
		void sendTextWindow(uint32_t itemId, const std::string& text) const							{ if (client) client->sendTextWindow(windowTextId, itemId, text); }
		void sendShop(const NpcPtr& npc) const														{ if (client) client->sendShop(npc, client->shopItemList); }
		void sendSaleItemList() const																{ if (client) client->sendSaleItemList(client->shopItemList); }
		void sendCloseShop() const																	{ if (client) client->sendCloseShop(); }
		void sendMarketEnter() const																{ if (client) client->sendMarketEnter(); }
		void sendToChannel(const CreatureConstPtr& creature, SpeakClasses type, const std::string& text, uint16_t channelId) const { if (client) client->sendToChannel(creature, type, text, channelId); }

		void sendMarketLeave()
		{
			inMarket = false;
			if (client)
				client->sendMarketLeave();
		}

		void sendMarketBrowseItem(uint16_t itemId, const MarketOfferList& buyOffers, const MarketOfferList& sellOffers) const		{ if (client) client->sendMarketBrowseItem(itemId, buyOffers, sellOffers); }
		void sendMarketBrowseOwnOffers(const MarketOfferList& buyOffers, const MarketOfferList& sellOffers) const					{ if (client) client->sendMarketBrowseOwnOffers(buyOffers, sellOffers); }
		void sendMarketBrowseOwnHistory(const HistoryMarketOfferList& buyOffers, const HistoryMarketOfferList& sellOffers) const	{ if (client) client->sendMarketBrowseOwnHistory(buyOffers, sellOffers); }
		void sendMarketDetail(uint16_t itemId) const																				{ if (client) client->sendMarketDetail(itemId); }
		void sendMarketAcceptOffer(const MarketOfferEx& offer) const																{ if (client) client->sendMarketAcceptOffer(offer); }
		void sendMarketCancelOffer(const MarketOfferEx& offer) const																{ if (client) client->sendMarketCancelOffer(offer); }
		void sendTradeItemRequest(const std::string& traderName, const ItemPtr& item, bool ack) const								{ if (client) client->sendTradeItemRequest(traderName, item, ack); }
		void sendTradeClose() const																									{ if (client) client->sendCloseTrade(); }
		void sendWorldLight(LightInfo lightInfo) const																				{ if (client) client->sendWorldLight(lightInfo); }
		void sendChannelsDialog() const																								{ if (client) client->sendChannelsDialog(); }
		void sendOpenPrivateChannel(const std::string& receiver) const																{ if (client) client->sendOpenPrivateChannel(receiver); }
		void sendOutfitWindow() const																								{ if (client) client->sendOutfitWindow(); }
		void sendCloseContainer(uint8_t cid) const																					{ if (client) client->sendCloseContainer(cid); }
		void sendTutorial(uint8_t tutorialId) const																					{ if (client) client->sendTutorial(tutorialId); }
		void sendAddMarker(const Position& pos, uint8_t markType, const std::string& desc) const									{ if (client) client->sendAddMarker(pos, markType, desc); }
		void sendQuestLog() const																									{ if (client) client->sendQuestLog(); }
		void sendQuestLine(const Quest* quest) const																				{ if (client) client->sendQuestLine(quest); }
		void sendEnterWorld() const																									{ if (client) client->sendEnterWorld(); }
		void sendFightModes() const																									{ if (client) client->sendFightModes(); }
		void sendNetworkMessage(const NetworkMessage& message) const																{ if (client) client->writeToOutputBuffer(message); }
		void receivePing()																											{ lastPong = OTSYS_TIME(); }
		void sendChannel(uint16_t channelId, const std::string& channelName, const UsersMap* channelUsers, const InvitedMap* invitedUsers) const { if (client) client->sendChannel(channelId, channelName, channelUsers, invitedUsers); }
	private:
		// static
		static constexpr uint16_t MODIFIER_CONDITIONAL_MASK =
			BlackTek::DamageModifier::Flag::Damage   |
			BlackTek::DamageModifier::Flag::Origin   |
			BlackTek::DamageModifier::Flag::Creature |
			BlackTek::DamageModifier::Flag::Race;

		static uint32_t playerAutoID;
		static uint8_t getPercentLevel(uint64_t count, uint64_t nextLevelCount);

		[[nodiscard]] static constexpr bool isPostDamageAttack(uint8_t modType) noexcept
		{
			using AT = BlackTek::DamageModifier::AttackType;
			switch (static_cast<AT>(modType))
			{
				case AT::Lifesteal:
				case AT::Manasteal:
				case AT::Staminasteal:
				case AT::Soulsteal:
					return true;
				default:
					return false;
			}
		}

		std::string name;
		std::string guildNick;
		std::string tempAccountName;
		std::string tempPassword;

		ContainerPtr storeInbox = nullptr;
		ContainerPtr rewardChest = nullptr;
		ContainerPtr depotLocker = nullptr;
		NpcPtr shopOwner = nullptr;
		PlayerPtr tradePartner = nullptr;
		ContainerPtr inbox;
		ItemPtr tradeItem = nullptr;
		ItemPtr writeItem = nullptr;
		BedItemPtr bedItem = nullptr;
		Guild_ptr guild = nullptr;
		GuildRank_ptr guildRank = nullptr;
		ProtocolGame_ptr client;
		std::unique_ptr<BlackTek::ModifierCache> m_modifier_cache;

		[[nodiscard]] BlackTek::ItemLocation resolveItemDestination(int32_t& index, const ItemPtr& item, ItemPtr& destItem, uint32_t& flags);

		Group* group = nullptr;
		House* editHouse = nullptr;
		SchedulerTask* walkTask = nullptr;
		Town* town = nullptr;
		Vocation* vocation = nullptr;

		PlayerSex_t sex = PLAYERSEX_FEMALE;
		OperatingSystem_t operatingSystem = CLIENTOS_NONE;
		BlockType_t lastAttackBlockType = BLOCK_NONE;
		tradestate_t tradeState = TRADE_NONE;
		fightMode_t fightMode = FIGHTMODE_ATTACK;
		AccountType_t accountType = ACCOUNT_TYPE_NORMAL;
		slots_t m_secondary_attack_slot = CONST_SLOT_LEFT;

		[[nodiscard]] ReturnValue canAddItem(const int32_t index, const ItemPtr& item, const uint32_t count, const uint32_t flags, CreaturePtr actor = nullptr) const noexcept;
		ReturnValue checkAddCapacity(int32_t index, const ItemPtr& item, uint32_t count, uint32_t& acceptedCount, uint32_t flags);
		ReturnValue canRemoveItem(const ItemPtr& item, uint32_t count, uint32_t flags, CreaturePtr actor = nullptr);

		uint64_t experience = 0;
		uint64_t manaSpent = 0;
		uint64_t lastAttack = 0;
		uint64_t bankBalance = 0;
		uint64_t lastQuestlogUpdate = 0;

		uint64_t getLostExperience() const override { return skillLoss ? static_cast<uint64_t>(experience * getLostPercent()) : 0; }

		int64_t lastFailedFollow = 0;
		int64_t skullTicks = 0;
		int64_t lastWalkthroughAttempt = 0;
		int64_t lastToggleMount = 0;
		int64_t lastPing;
		int64_t lastPong;
		int64_t nextAction = 0;

		int32_t purchaseCallback = -1;
		int32_t saleCallback = -1;
		int32_t MessageBufferCount = 0;
		int32_t bloodHitCount = 0;
		int32_t shieldBlockCount = 0;
		int32_t offlineTrainingSkill = -1;
		int32_t offlineTrainingTime = 0;
		int32_t idleTime = 0;

		int32_t getStepSpeed() const override;
		int32_t getItemSlotIndex(const ItemConstPtr& item) const;

		uint32_t party = 0;
		uint32_t inventoryWeight = 0;
		uint32_t capacity = 40000;
		uint32_t damageImmunities = 0;
		uint32_t conditionImmunities = 0;
		uint32_t conditionSuppressions = 0;
		uint32_t level = 1;
		uint32_t magLevel = 0;
		uint32_t actionTaskEvent = 0;
		uint32_t walkTaskEvent = 0;
		uint32_t attack_schedule_generation = 0;
		uint32_t classic_attack_schedule_generation = 0;
		uint32_t MessageBufferTicks = 0;
		uint32_t lastIP = 0;
		uint32_t accountNumber = 0;
		uint32_t guid = 0;
		uint32_t windowTextId = 0;
		uint32_t editListId = 0;
		uint32_t mana = 0;
		uint32_t manaMax = 0;
		uint32_t augment_count = 0;
		uint32_t conversion_modifier_count = 0;
		uint32_t def_modifier_charges = 0;
		uint32_t atk_modifier_charges = 0;
		uint32_t modifier_charge_ticks = 0;
		uint32_t reform_modifier_count = 0;
		uint32_t attack_modifier_count = 0;
		uint32_t defense_modifier_count = 0;
		uint32_t named_modifiers_count = 0;
		uint32_t damage_modifiers_count = 0;
		uint32_t origin_modifiers_count = 0;
		uint32_t creature_modifiers_count = 0;
		uint32_t race_modifiers_count = 0;
		uint32_t healing_modifier_count = 0;

		uint32_t getAttackSpeed() const;
		uint32_t getItemTypeCount(uint16_t itemId, int32_t subType = -1) const;
		uint32_t getDamageImmunities() const override			{ return damageImmunities; }
		uint32_t getConditionImmunities() const override		{ return conditionImmunities; }
		uint32_t getConditionSuppressions() const override		{ return conditionSuppressions; }

		uint16_t lastStatsTrainingTime = 0;
		uint16_t staminaMinutes = 2520;
		uint16_t maxWriteLen = 0;

		uint16_t getLookCorpse() const override;

		uint8_t		soul = 0;
		uint8_t		levelPercent = 0;
		uint8_t		magLevelPercent = 0;
		uint8_t		accountManagerState = 0;
		uint32_t	account_manager_text_box = 0;
		uint32_t	store_coins = 0;
		uint32_t	store_transferable_coins = 0;

		float m_dual_wield_multiplier = 1.0f;

		double getLostPercent() const;

		time_t lastLoginSaved = 0;
		time_t lastLogout = 0;
		time_t premiumEndsAt = 0;

		Position loginPosition;
		Position lastWalkthroughPosition;

		LightInfo itemsLight;

		gtl::btree_map<uint32_t, int32_t> storageMap;
		Skill skills[SKILL_LAST + 1];
		std::forward_list<PartyPtr> invitePartyList;
		std::forward_list<uint32_t> modalWindows;
		std::forward_list<std::string> learnedInstantSpellList;
		std::unique_ptr<std::unordered_set<uint32_t>> attackedSet;
		std::unique_ptr<std::unordered_set<uint32_t>> VIPList;
		std::unique_ptr<std::map<uint8_t, OpenContainer>> openContainers;
		std::unique_ptr<std::map<uint32_t, ContainerPtr>> depotChests;
		std::unique_ptr<std::vector<std::shared_ptr<BlackTek::Augment>>> augments;
		std::unique_ptr<std::vector<OutfitEntry>> outfits;
		ItemPtr inventory[CONST_SLOT_LAST + 1] = {};
		int32_t varSkills[SKILL_LAST + 1] = {};
		int32_t varSpecialSkills[SPECIALSKILL_LAST + 1] = {};
		int32_t varStats[STAT_LAST + 1] = {};
		std::bitset<6> blessings;
		bool inventoryAbilities[CONST_SLOT_LAST + 1] = {};
		uint16_t combatHookMasks[CONST_SLOT_LAST + 1] = {};
		uint16_t combatHookMask = 0;

		std::forward_list<Condition*>		getMuteConditions() const;
		gtl::btree_map<uint32_t, uint32_t>&	getAllItemTypeCount(gtl::btree_map<uint32_t, uint32_t>& countMap) const;

		std::unordered_set<uint32_t>& getAttackedSet()
		{
			if (not attackedSet)
				attackedSet = std::make_unique<std::unordered_set<uint32_t>>();
			return *attackedSet;
		}

		std::unordered_set<uint32_t>& getVIPList()
		{
			if (not VIPList)
				VIPList = std::make_unique<std::unordered_set<uint32_t>>();
			return *VIPList;
		}

		std::map<uint8_t, OpenContainer>& getOpenContainers()
		{
			if (not openContainers)
				openContainers = std::make_unique<std::map<uint8_t, OpenContainer>>();
			return *openContainers;
		}

		std::map<uint32_t, ContainerPtr>& getDepotChests()
		{
			if (not depotChests)
				depotChests = std::make_unique<std::map<uint32_t, ContainerPtr>>();
			return *depotChests;
		}

		std::vector<std::shared_ptr<BlackTek::Augment>>& getAugments()
		{
			if (not augments)
				augments = std::make_unique<std::vector<std::shared_ptr<BlackTek::Augment>>>();
			return *augments;
		}

		std::vector<OutfitEntry>& getOutfits()
		{
			if (not outfits)
				outfits = std::make_unique<std::vector<OutfitEntry>>();
			return *outfits;
		}


		bool chaseMode = false;
		bool secureMode = false;
		bool inMarket = false;
		bool wasMounted = false;
		bool ghostMode = false;
		bool pzLocked = false;
		bool isConnecting = false;
		bool addAttackSkillPoint = false;
		bool m_is_secondary_attack = false;

		bool hasCapacity(const ItemPtr& item, uint32_t count) const;
		bool isPromoted() const;
		bool dropCorpse(const CreaturePtr& lastHitCreature, const CreaturePtr& mostDamageCreature, bool lastHitUnjustified, bool mostDamageUnjustified) override;

		void checkTradeState(const ItemPtr& item);
		void gainExperience(uint64_t gainExp, const CreaturePtr& source);
		void addExperience(const CreaturePtr& source, uint64_t exp, bool sendText = false);
		void removeExperience(uint64_t exp, bool sendText = false);
		void updateInventoryWeight();
		void setNextWalkActionTask(SchedulerTask* task);
		void setNextActionTask(SchedulerTask* task, bool resetIdleTime = true);
		BlackTek::Common::CoroTask armNextAttackCheck(uint32_t delay, uint32_t generation, bool useClassicSchedule) noexcept;
		void death(const CreaturePtr& lastHitCreature) override;
		void cacheModifier(const BlackTek::DamageModifier& mod) noexcept;
		void uncacheModifier(const BlackTek::DamageModifier& mod) noexcept;
		void setSlotCombatHookMask(slots_t slot, uint16_t mask) noexcept;
		void clearSlotCombatHookMask(slots_t slot) noexcept;
		void updateItemsLight(bool internal = false);
		void updateBaseSpeed();
		void getPathSearchParams(const CreatureConstPtr& creature, FindPathParams& fpp) const override;

		void addInventoryItem(int32_t slot, const ItemPtr& item);
		void addInventoryItemSilently(uint32_t slot, const ItemPtr& item);
		void updateInventoryItem(const ItemPtr& item, uint16_t itemId, uint32_t count);
		void replaceInventoryItem(uint32_t slot, const ItemPtr& item);
		void removeInventoryItem(const ItemPtr& item, uint32_t count);

		friend class Game;
		friend class Npc;
		friend class LuaScriptInterface;
		friend class Map;
		friend class ItemEvents;
		friend class IOLoginData;
		friend class ProtocolGame;
		friend class ItemContainer;
};

#endif
