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

#include "item.h"
#include "itemcontainer.h"
#include "house.h"
#include "combat.h"
#include "game.h"
#include "scheduler.h"
#include "iologindata.h"
#include "spells.h"
#include "events.h"
#include "itemevents.h"

#include <fmt/format.h>
#include <cassert>

extern Game g_game;
extern Spells* g_spells;
extern Vocations g_vocations;
extern ItemEvents* g_itemEvents;

Items Item::items;

// Description Utility Functions
void handleRuneDescription(std::ostringstream& s, const ItemType& it, const ItemConstPtr& item, int32_t& subType);
void handleWeaponDistanceDescription(std::ostringstream& s, const ItemType& it, const ItemConstPtr& item, int32_t& subType);
void handleWeaponMeleeDescription(std::ostringstream& s, const ItemType& it, const ItemConstPtr& item, int32_t& subType, bool& begin);
void handleSkillsDescription(std::ostringstream& s, const ItemType& it, bool& begin);
void handleStatsDescription(std::ostringstream& s, const ItemType& it, bool& begin);
void handleStatsPercentDescription(std::ostringstream& s, const ItemType& it, bool& begin);
void handleAbilitiesDescription(std::ostringstream& s, const ItemType& it, bool& begin);
void handleMiscDescription(std::ostringstream& s, const ItemType& it, bool& begin);

ItemPtr Item::CreateItem(const uint16_t type, uint16_t count /*= 0*/)
{
    const ItemType& it = Item::items[type];
    if (it.group == ITEM_GROUP_DEPRECATED or it.getID() == 0) {
        return nullptr;
    }

    if (it.stackable and count == 0) {
        count = 1;
    }

	ItemPtr item;

	bool allowAugments = false;
	std::pmr::polymorphic_allocator<Item> allocator(&g_game.getItemPool());

	if (it.isDepot()) {
		item = std::allocate_shared<Item>(allocator, type, count);
		item->attachContainer(it.maxItems, true, false, ContainerSubType::DepotLocker);
	} else if (it.isRewardChest()) {
		item = std::allocate_shared<Item>(allocator, type, count);
		item->attachContainer(it.maxItems, true, true, ContainerSubType::RewardChest);
	} else if (it.isContainer()) {
		item = std::allocate_shared<Item>(allocator, type, count);
		item->attachContainer(it.maxItems, true, false, ContainerSubType::None);
		if (it.slotPosition & SLOTP_BACKPACK) {
			allowAugments = true;
		}
	} else if (it.isTeleport()) {
		item = std::allocate_shared<Item>(allocator, type);
		item->item_subtype = ItemSubType::Teleport;
	} else if (it.isMagicField()) {
		item = std::allocate_shared<Item>(allocator, type);
		item->item_subtype = ItemSubType::MagicField;
		item->magicFieldCreateTime = OTSYS_TIME();
	} else if (it.isDoor()) {
		item = std::allocate_shared<Item>(allocator, type);
		item->item_subtype = ItemSubType::Door;
	} else if (it.isTrashHolder()) {
		item = std::allocate_shared<Item>(allocator, type);
		item->item_subtype = ItemSubType::TrashHolder;
	} else if (it.isMailbox()) {
		item = std::allocate_shared<Item>(allocator, type);
		item->item_subtype = ItemSubType::Mailbox;
	} else if (it.isBed()) {
		item = std::allocate_shared<Item>(allocator, type);
		item->item_subtype = ItemSubType::BedItem;
		item->internalRemoveSleeper();
	} else {
		item = std::allocate_shared<Item>(allocator, type, count);
		allowAugments = true;
	}

	if (allowAugments and item) {
		for (const auto& augName : it.augments) {
			auto augment = BlackTek::Augments::GetAugment(augName);
			if (augment) {
				item->addAugment(augment);
			}
		}
	}
	return item;
}

ItemPtr Item::CreateContainerItem(const uint16_t type, uint16_t size)
{
	const ItemType& it = Item::items[type];
	if (it.getID() == 0 || it.group == ITEM_GROUP_DEPRECATED || it.stackable || it.useable || it.moveable || it.pickupable || it.isDepot() || it.isSplash() || it.isDoor()) {
		return nullptr;
	}

	std::pmr::polymorphic_allocator<Item> allocator(&g_game.getItemPool());
	auto newItem = std::allocate_shared<Item>(allocator, type, 0);
	newItem->attachContainer(size, true, false, ContainerSubType::None);
	return newItem;
}

bool Item::giveCustomSkill(std::string_view name, uint16_t level)
{
	auto new_skill = std::make_shared<CustomSkill>(FormulaType::EXPONENTIAL);
	new_skill->addLevels(level);
	return custom_skills.try_emplace(name, new_skill).second;
}

bool Item::giveCustomSkill(std::string_view name, std::shared_ptr<CustomSkill> new_skill)
{
	return custom_skills.try_emplace(name, new_skill).second;
}

bool Item::removeCustomSkill(std::string_view name)
{
	return custom_skills.erase(name) > 0;
}

std::shared_ptr<CustomSkill> Item::getCustomSkill(std::string_view name)
{
	auto it = custom_skills.find(name);
	if (it != custom_skills.end()) {
		return it->second;
	}
	return nullptr;
}

ItemPtr Item::CreateItem(PropStream& propStream)
{
	uint16_t id;
	if (!propStream.read<uint16_t>(id)) {
		return nullptr;
	}

	switch (id) {
		case ITEM_FIREFIELD_PVP_FULL:
			id = ITEM_FIREFIELD_PERSISTENT_FULL;
			break;

		case ITEM_FIREFIELD_PVP_MEDIUM:
			id = ITEM_FIREFIELD_PERSISTENT_MEDIUM;
			break;

		case ITEM_FIREFIELD_PVP_SMALL:
			id = ITEM_FIREFIELD_PERSISTENT_SMALL;
			break;

		case ITEM_ENERGYFIELD_PVP:
			id = ITEM_ENERGYFIELD_PERSISTENT;
			break;

		case ITEM_POISONFIELD_PVP:
			id = ITEM_POISONFIELD_PERSISTENT;
			break;

		case ITEM_MAGICWALL:
			id = ITEM_MAGICWALL_PERSISTENT;
			break;

		case ITEM_WILDGROWTH:
			id = ITEM_WILDGROWTH_PERSISTENT;
			break;

		default:
			break;
	}

	auto item = Item::CreateItem(id, 0);

	if (item)
		++s_loadedItemCount;

	return item;
}

Item::Item(const uint16_t type, uint16_t count /*= 0*/) :
	id(type)
{
	const ItemType& it = items[id];

	if (it.isFluidContainer() || it.isSplash()) {
		setFluidType(count);
	} else if (it.stackable) {
		if (count != 0) {
			setItemCount(count);
		} else if (it.charges != 0) {
			setItemCount(it.charges);
		}
	} else if (it.charges != 0) {
		if (count != 0) {
			setCharges(count);
		} else {
			setCharges(it.charges);
		}
	}

	setDefaultDuration();
}

Item::Item(const Item& i) :
	id(i.id), count(i.count), loadedFromMap(i.loadedFromMap)
{
	assert(i.item_subtype == ItemSubType::None);

	if (i.attributes) {
		attributes.reset(new ItemAttributes(*i.attributes));
	}
}

Item::~Item()
{
	if (not container)
	{
		return;
	}

	if (getID() == ITEM_BROWSEFIELD)
	{
		if (auto directParent = tileParent.lock())
		{
			g_game.browseFields.erase(directParent);
		}
		for (const auto& child : container->getItemList())
		{
			child->setTileParent(tileParent);
		}
	}
	else
	{
		for (const auto& child : container->getItemList())
		{
			child->clearParent();
		}
	}
}

void Item::attachContainer(uint16_t size, bool unlocked, bool pagination, ContainerSubType subtype /*= ContainerSubType::None*/)
{
	container = std::make_unique<ItemContainer>(size, unlocked, pagination, subtype);
	container->owner = static_shared_this<Item>();
	containerAlias = ContainerPtr(static_shared_this<Item>(), container.get());
}

bool Item::canRemove() const
{
	if (item_subtype == ItemSubType::BedItem)
	{
		return canBedBeRemoved();
	}
	return not container or container->canRemove();
}

bool Item::canTransform() const
{
	if (item_subtype == ItemSubType::HouseTransferItem)
	{
		return false;
	}
	return true;
}

ContainerPtr Item::getContainer()
{
	return containerAlias.lock();
}

ContainerConstPtr Item::getContainer() const
{
	return containerAlias.lock();
}

TeleportPtr Item::getTeleport()
{
	return getAsSubType<ItemSubType::Teleport>();
}

TeleportConstPtr Item::getTeleport() const
{
	return getAsSubType<ItemSubType::Teleport>();
}

TrashHolderPtr Item::getTrashHolder()
{
	return getAsSubType<ItemSubType::TrashHolder>();
}

TrashHolderConstPtr Item::getTrashHolder() const
{
	return getAsSubType<ItemSubType::TrashHolder>();
}

MailboxPtr Item::getMailbox()
{
	return getAsSubType<ItemSubType::Mailbox>();
}

MailboxConstPtr Item::getMailbox() const
{
	return getAsSubType<ItemSubType::Mailbox>();
}

DoorPtr Item::getDoor()
{
	return getAsSubType<ItemSubType::Door>();
}

DoorConstPtr Item::getDoor() const
{
	return getAsSubType<ItemSubType::Door>();
}

MagicFieldPtr Item::getMagicField()
{
	return getAsSubType<ItemSubType::MagicField>();
}

MagicFieldConstPtr Item::getMagicField() const
{
	return getAsSubType<ItemSubType::MagicField>();
}

BedItemPtr Item::getBed()
{
	return getAsSubType<ItemSubType::BedItem>();
}

BedItemConstPtr Item::getBed() const
{
	return getAsSubType<ItemSubType::BedItem>();
}

ItemPtr Item::clone() const
{
	auto item = Item::CreateItem(id, count);
	if (not item)
		return nullptr;

	if (container)
	{
		// Item::CreateItem only auto-attaches a container for item IDs whose static
		// type is itself a container; a custom container built via CreateContainerItem
		// on a non-container type needs its container re-attached here before cloning into it.
		if (not item->container)
			item->attachContainer(static_cast<uint16_t>(container->capacity()), container->isUnlocked(), container->hasPagination(), container->getContainerSubType());

		container->cloneInto(*item->container);
	}

	// Replace any default augments created by Item::CreateItem with deep copies
	// of this item's exact current augments (without firing onAugment events).
	item->augments.reset();
	item->attack_modifier_count = 0;
	item->defense_modifier_count = 0;
	item->conversion_modifier_count = 0;
	item->reform_modifier_count = 0;
	item->healing_modifier_count = 0;
	item->damage_modifiers_count = 0;
	item->origin_modifiers_count = 0;
	item->creature_modifiers_count = 0;
	item->race_modifiers_count = 0;
	item->named_modifiers_count = 0;

	if (augments and not augments->empty())
	{
		item->augments = std::make_unique<std::vector<std::shared_ptr<BlackTek::Augment>>>();
		item->augments->reserve(augments->size());
		for (const auto& augment : *augments)
		{
			if (not augment)
				continue;

			auto clonedAugment = std::make_shared<BlackTek::Augment>(*augment);
			item->attack_modifier_count += clonedAugment->attack_mod_count();
			item->defense_modifier_count += clonedAugment->defense_mod_count();
			item->conversion_modifier_count += clonedAugment->conversion_count();
			item->reform_modifier_count += clonedAugment->reform_count();
			item->healing_modifier_count += clonedAugment->healing_mod_count();
			item->damage_modifiers_count += clonedAugment->damage_triggers();
			item->origin_modifiers_count += clonedAugment->origin_triggers();
			item->creature_modifiers_count += clonedAugment->creature_triggers();
			item->race_modifiers_count += clonedAugment->race_triggers();
			item->named_modifiers_count += clonedAugment->name_count();
			item->augments->push_back(std::move(clonedAugment));
		}
	}

	if (not custom_skills.empty())
	{
		SkillRegistry clonedSkills;
		clonedSkills.reserve(custom_skills.size());
		for (const auto& [skillName, skillPtr] : custom_skills)
		{
			if (skillPtr)
				clonedSkills.emplace(skillName, CustomSkill::make_skill(skillPtr));
		}
		item->setCustomSkills(std::move(clonedSkills));
	}

	if (c_stats)
		item->setCustomStats(Components::Stats::StatRegistry(*c_stats));

	if (attributes)
	{
		item->attributes.reset(new ItemAttributes(*attributes));
		if (item->getDuration() > 0)
		{
			item->setDecaying(DECAYING_TRUE);
			const auto& item_type = Item::items[id];
			const int64_t duration = item->getDuration();
			const int64_t call_time = Expirable::Now();
			const int64_t expiration = duration + call_time;
			auto expirable_data = Expirable(item, expiration, call_time);

			// Equippable expirable
			if (item_type.resumable)
			{
                g_game.equipped_decay_precache.push_back(std::move(expirable_data));
				return item;
			}
			g_game.map_decay_precache.push_back(expirable_data);
			return item;
		}
	}
	return item;
}

bool Item::equals(const ItemConstPtr& otherItem) const
{
	if (!otherItem || id != otherItem->id) {
		return false;
	}
	const auto& otherAttributes = otherItem->attributes;
	if (!attributes) {
		return !otherAttributes || (otherAttributes->attributeBits == 0);
	} else if (!otherAttributes) {
		return (attributes->attributeBits == 0);
	}

	if (attributes->attributeBits != otherAttributes->attributeBits) {
		return false;
	}

	const auto& attributeList = attributes->attributes;
	const auto& otherAttributeList = otherAttributes->attributes;
	for (const auto& attribute : attributeList) {
		if (ItemAttributes::isIntAttrType(attribute.type)) {
			for (const auto& otherAttribute : otherAttributeList) {
				if (attribute.type == otherAttribute.type && attribute.value.integer != otherAttribute.value.integer) {
					return false;
				}
			}
		} else if (ItemAttributes::isStrAttrType(attribute.type)) {
			for (const auto& otherAttribute : otherAttributeList) {
				if (attribute.type == otherAttribute.type && *attribute.value.string != *otherAttribute.value.string) {
					return false;
				}
			}
		} else {
			for (const auto& otherAttribute : otherAttributeList) {
				if (attribute.type == otherAttribute.type && *attribute.value.custom != *otherAttribute.value.custom) {
					return false;
				}
			}
		}
	}
	return true;
}

void Item::setDefaultSubtype()
{
	const ItemType& it = items[id];

	setItemCount(1);

	if (it.charges != 0) {
		if (it.stackable) {
			setItemCount(it.charges);
		} else {
			setCharges(it.charges);
		}
	}
}

void Item::onRemoved()
{
	ScriptEnvironment::removeTempItem(std::static_pointer_cast<Item>(shared_from_this()));

	if (hasAttribute(ITEM_ATTRIBUTE_UNIQUEID))
		g_game.removeUniqueItem(getUniqueId());

	if (item_subtype == ItemSubType::Door)
		onDoorRemoved();
}

void Item::onTradeEvent(TradeEvents_t event, const PlayerPtr& owner)
{
	if (item_subtype != ItemSubType::HouseTransferItem)
		return;

	if (event == ON_TRADE_TRANSFER)
	{
		const auto self = static_shared_this<Item>();

		if (house)
			house->executeTransfer(self, owner);

		g_game.internalRemoveItem(self, 1);
	}
	else if (event == ON_TRADE_CANCEL)
	{
		if (house)
			house->resetTransferItem();
	}
}

Attr_ReadValue Item::readTeleportAttr(AttrTypes_t attr, PropStream& propStream)
{
	if (attr == ATTR_TELE_DEST)
	{
		if (not propStream.read<uint16_t>(teleportDestPos.x) or not propStream.read<uint16_t>(teleportDestPos.y) or not propStream.read<uint8_t>(teleportDestPos.z))
			return ATTR_READ_ERROR;

		return ATTR_READ_CONTINUE;
	}
	return readGenericAttr(attr, propStream);
}

void Item::serializeTeleportAttr(PropWriteStream& propWriteStream) const
{
	serializeGenericAttr(propWriteStream);

	propWriteStream.write<uint8_t>(ATTR_TELE_DEST);
	propWriteStream.write<uint16_t>(teleportDestPos.x);
	propWriteStream.write<uint16_t>(teleportDestPos.y);
	propWriteStream.write<uint8_t>(teleportDestPos.z);
}

TilePtr Item::resolveDestinationTile()
{
	const auto destTile = g_game.map.getTile(teleportDestPos);

	if (not destTile)
		return nullptr;

	if (auto destTeleport = destTile->getTeleportItem())
	{
		std::vector<Position> lastPositions = { getPosition() };

		while (true)
		{
			const Position& nextPos = destTeleport->getDestPos();

			if (std::ranges::find(lastPositions, nextPos) != lastPositions.end())
			{
				std::cout << "Warning: possible infinite loop teleport. " << nextPos << std::endl;
				return nullptr;
			}

			const auto& tile = g_game.map.getTile(nextPos);

			if (not tile)
				break;

			destTeleport = tile->getTeleportItem();

			if (not destTeleport)
				break;

			lastPositions.push_back(nextPos);
		}
	}

	return destTile;
}

void Item::teleportCreature(const CreaturePtr& creature)
{
	const auto destTile = resolveDestinationTile();

	if (not destTile)
		return;

	const MagicEffectClasses effect = Item::items[id].magicEffect;

	Position origPos = creature->getPosition();
	g_game.internalCreatureTurn(creature, origPos.x > teleportDestPos.x ? DIRECTION_WEST : DIRECTION_EAST);
	auto movingCreature = creature;
	g_game.map.moveCreature(movingCreature, destTile);

	if (effect != CONST_ME_NONE)
	{
		g_game.addMagicEffect(origPos, effect);
		g_game.addMagicEffect(destTile->getPosition(), effect);
	}
}

void Item::teleportItem(const ItemPtr& item)
{
	if (not item)
		return;

	const auto destTile = resolveDestinationTile();

	if (not destTile)
		return;

	const MagicEffectClasses effect = Item::items[id].magicEffect;

	if (effect != CONST_ME_NONE)
	{
		g_game.addMagicEffect(destTile->getPosition(), effect);
		g_game.addMagicEffect(item->getPosition(), effect);
	}

	g_game.internalMoveItem({ .tile = getTile() }, { .tile = destTile }, INDEX_ANYWHERE, item, item->getItemCount(), std::nullopt, FLAG_NOLIMIT);
}

void Item::consumeItem(const ItemPtr& item)
{
	if (not item)
		return;

	if (item == this->getItem() or not item->hasProperty(CONST_PROP_MOVEABLE))
		return;

	const ItemType& it = Item::items[id];

	if (item->isHangable() and it.isGroundTile())
	{
		const auto location = getLocation();
		const auto& tile = location.tile ? location.tile : (location.player ? location.player->getTile() : nullptr);

		if (tile and tile->hasFlag(TILESTATE_SUPPORTS_HANGABLE))
			return;
	}

	g_game.internalRemoveItem(item);

	if (it.magicEffect != CONST_ME_NONE)
		g_game.addMagicEffect(getPosition(), it.magicEffect);
}

void Item::deliverItem(const ItemPtr& item)
{
	if (item and Item::canSend(item))
		sendItem(item);
}

bool Item::sendItem(const ItemPtr& item) const
{
	std::string receiver;

	if (not getReceiver(item, receiver))
		return false;

	if (receiver.empty())
		return false;

	if (const auto player = g_game.getPlayerByName(receiver))
	{
		ItemPtr inbox = player->getInbox()->getOwner();

		if (g_game.internalMoveItem(item->getLocation(), { .containerItem = inbox }, INDEX_ANYWHERE, item, item->getItemCount(), std::nullopt, FLAG_NOLIMIT) == RETURNVALUE_NOERROR)
		{
			g_game.transformItem(item, item->getID() + 1);
			player->onReceiveMail();
			return true;
		}
	}
	else
	{
		PlayerPtr tmpPlayer = std::make_shared<Player>(nullptr);

		if (not IOLoginData::loadPlayerByName(tmpPlayer, receiver))
			return false;

		ItemPtr inbox = tmpPlayer->getInbox()->getOwner();

		if (g_game.internalMoveItem(item->getLocation(), { .containerItem = inbox }, INDEX_ANYWHERE, item, item->getItemCount(), std::nullopt, FLAG_NOLIMIT) == RETURNVALUE_NOERROR)
		{
			g_game.transformItem(item, item->getID() + 1);
			IOLoginData::savePlayer(tmpPlayer);
			return true;
		}
	}
	return false;
}

bool Item::getReceiver(const ItemPtr& item, std::string& name) const
{
	if (const auto& container = item->getContainer())
	{
		for (const auto& containerItem : container->getItemList())
			if (containerItem->getID() == ITEM_LABEL and getReceiver(containerItem, name))
				return true;

		return false;
	}

	const std::string& text = item->getText();

	if (text.empty())
		return false;

	name = getFirstLine(text);
	trimString(name);
	return true;
}

bool Item::canSend(const ItemConstPtr& item)
{
	return item->getID() == ITEM_PARCEL or item->getID() == ITEM_LETTER;
}

Attr_ReadValue Item::readDoorAttr(AttrTypes_t attr, PropStream& propStream)
{
	if (attr == ATTR_HOUSEDOORID)
	{
		uint8_t doorId;

		if (not propStream.read<uint8_t>(doorId))
			return ATTR_READ_ERROR;

		setDoorId(doorId);
		return ATTR_READ_CONTINUE;
	}
	return readGenericAttr(attr, propStream);
}

bool Item::canDoorBeUsed(const PlayerConstPtr& player) const
{
	if (not house)
		return true;

	if (house->getHouseAccessLevel(player) >= HOUSE_SUBOWNER)
		return true;

	return accessList->isInList(player);
}

void Item::setAccessList(std::string_view textlist)
{
	if (not accessList)
		accessList.reset(new AccessList());

	accessList->parseList(textlist);
}

bool Item::getAccessList(std::string& list) const
{
	if (not house or not accessList)
		return false;

	accessList->getList(list);
	return true;
}

void Item::onDoorRemoved()
{
	if (house)
		house->removeDoor(static_shared_this<Item>());
}

void Item::setHouse(House* newHouse)
{
	if (item_subtype == ItemSubType::Door)
	{
		if (house != nullptr)
			return;

		house = newHouse;

		if (not accessList)
			accessList.reset(new AccessList());

		return;
	}

	house = newHouse;
}

ItemPtr Item::createHouseTransferItem(House* house)
{
	auto transferItem = std::make_shared<Item>(0);
	transferItem->item_subtype = ItemSubType::HouseTransferItem;
	transferItem->house = house;
	transferItem->setID(ITEM_DOCUMENT_RO);
	transferItem->setSubType(1);
	transferItem->setSpecialDescription(fmt::format("It is a house transfer document for '{:s}'.", house->getName()));
	return transferItem;
}

Attr_ReadValue Item::readBedAttr(AttrTypes_t attr, PropStream& propStream)
{
	switch (attr)
	{
		case ATTR_SLEEPERGUID:
		{
			uint32_t guid;

			if (not propStream.read<uint32_t>(guid))
				return ATTR_READ_ERROR;

			if (guid != 0)
			{
				std::string name = IOLoginData::getNameByGuid(guid);

				if (not name.empty())
				{
					setSpecialDescription(name + " is sleeping there.");
					g_game.setBedSleeper(getBed(), guid);
					sleeperGUID = guid;
				}
			}
			return ATTR_READ_CONTINUE;
		}

		case ATTR_SLEEPSTART:
		{
			uint32_t sleep_start;

			if (not propStream.read<uint32_t>(sleep_start))
				return ATTR_READ_ERROR;

			sleepStart = static_cast<uint64_t>(sleep_start);
			return ATTR_READ_CONTINUE;
		}

		default:
			break;
	}
	return readGenericAttr(attr, propStream);
}

void Item::serializeBedAttr(PropWriteStream& propWriteStream) const
{
	if (sleeperGUID != 0)
	{
		propWriteStream.write<uint8_t>(ATTR_SLEEPERGUID);
		propWriteStream.write<uint32_t>(sleeperGUID);
	}

	if (sleepStart != 0)
	{
		propWriteStream.write<uint8_t>(ATTR_SLEEPSTART);
		propWriteStream.write<uint32_t>(static_cast<uint32_t>(sleepStart));
	}
}

BedItemPtr Item::getNextBedItem() const
{
	Direction dir = Item::items[id].bedPartnerDir;
	Position targetPos = getNextPosition(dir, getPosition());

	auto tile = g_game.map.getTile(targetPos);

	if (not tile)
		return nullptr;

	return tile->getBedItem();
}

void Item::updateHouse()
{
	const TilePtr tile = getTile();

	if (not tile or not tile->isHouseTile())
		return;

	House* h = tile->getHouse();

	if (h)
		setHouse(h);
}

bool Item::canBedBeUsed(const PlayerConstPtr& player) const
{
	if (not house)
		const_cast<Item*>(this)->updateHouse();

	if (not player or not house or not player->isPremium() or player->getZone() != ZONE_PROTECTION)
		return false;

	if (sleeperGUID == 0)
		return true;

	if (house->getHouseAccessLevel(player) == HOUSE_OWNER)
		return true;

	const PlayerPtr sleeper = std::make_shared<Player>(nullptr);

	if (not IOLoginData::loadPlayerById(sleeper, sleeperGUID))
		return false;

	if (house->getHouseAccessLevel(sleeper) > house->getHouseAccessLevel(player))
		return false;

	return true;
}

bool Item::trySleep(const PlayerPtr& player)
{
	if (not house or player->isRemoved())
		return false;

	if (sleeperGUID != 0)
	{
		if (Item::items[id].transformToFree != 0 and house->getOwner() == player->getGUID())
			wakeUp(nullptr);

		g_game.addMagicEffect(player->getPosition(), CONST_ME_POFF);
		return false;
	}
	return true;
}

bool Item::sleep(const PlayerPtr& player)
{
	if (not house)
		return false;

	if (sleeperGUID != 0)
		return false;

	auto nextBedItem = getNextBedItem();

	internalSetSleeper(player);

	if (nextBedItem)
		nextBedItem->internalSetSleeper(player);

	g_game.setBedSleeper(getBed(), player->getGUID());

	auto creature = player->getCreature();
	auto tile = getTile();
	g_game.map.moveCreature(creature, tile);

	g_game.addMagicEffect(player->getPosition(), CONST_ME_SLEEP);

	g_scheduler.addEvent(createSchedulerTask(SCHEDULER_MINTICKS, [playerID = player->getID()]() { g_game.kickPlayer(playerID, false); }));
	updateAppearance(player);

	if (nextBedItem)
		nextBedItem->updateAppearance(player);

	return true;
}

void Item::wakeUp(const PlayerPtr& player)
{
	if (not house)
		return;

	if (sleeperGUID != 0)
	{
		if (not player)
		{
			const PlayerPtr regenPlayer = std::make_shared<Player>(nullptr);

			if (IOLoginData::loadPlayerById(regenPlayer, sleeperGUID))
			{
				regeneratePlayer(regenPlayer);
				IOLoginData::savePlayer(regenPlayer);
			}
		}
		else
		{
			regeneratePlayer(player);
			g_game.addCreatureHealth(player);
		}
	}

	g_game.removeBedSleeper(sleeperGUID);

	BedItemPtr nextBedItem = getNextBedItem();

	internalRemoveSleeper();

	if (nextBedItem)
		nextBedItem->internalRemoveSleeper();

	updateAppearance(nullptr);

	if (nextBedItem)
		nextBedItem->updateAppearance(nullptr);
}

void Item::regeneratePlayer(const PlayerPtr& player) const
{
	const int64_t elapsed = std::max<int64_t>(0, static_cast<int64_t>(time(nullptr)) - static_cast<int64_t>(sleepStart));
	const uint32_t sleptTime = static_cast<uint32_t>(std::min<int64_t>(elapsed, std::numeric_limits<uint32_t>::max()));
	auto condition = player->getCondition(CONDITION_REGENERATION, CONDITIONID_DEFAULT);

	if (condition)
	{
		uint32_t regen;

		if (condition->getTicks() != -1)
		{
			regen = std::min<int32_t>((condition->getTicks() / 1000), sleptTime) / 30;
			const int32_t newRegenTicks = condition->getTicks() - (regen * 30000);

			if (newRegenTicks <= 0)
				player->removeCondition(condition);

			else
				condition->setTicks(newRegenTicks);
		}
		else
		{
			regen = sleptTime / 30;
		}

		auto hpRegen = BlackTek::g_combat_registry.Create(static_cast<uint16_t>(BlackTek::Combat::DamageType::Healing), regen);
		hpRegen->SetConfig(BlackTek::Combat::Config::HealthTarget);
		hpRegen->SetConfig(BlackTek::Combat::Config::TrueDamage);
		hpRegen->heal_target(player, player, true);

		auto manaRegen = BlackTek::g_combat_registry.Create(static_cast<uint16_t>(BlackTek::Combat::DamageType::Healing), regen);
		manaRegen->SetConfig(BlackTek::Combat::Config::ManaTarget);
		manaRegen->SetConfig(BlackTek::Combat::Config::TrueDamage);
		manaRegen->heal_target(player, player, true);
	}

	const int32_t soulRegen = sleptTime / (60 * 15);
	player->changeSoul(soulRegen);
}

void Item::updateAppearance(const PlayerConstPtr& player)
{
	const ItemType& it = Item::items[id];

	if (it.type == ITEM_TYPE_BED)
	{
		if (player and it.transformToOnUse[player->getSex()] != 0)
		{
			const ItemType& newType = Item::items[it.transformToOnUse[player->getSex()]];

			if (newType.type == ITEM_TYPE_BED)
				g_game.transformItem(getItem(), it.transformToOnUse[player->getSex()]);
		}
		else if (it.transformToFree != 0)
		{
			const ItemType& newType = Item::items[it.transformToFree];

			if (newType.type == ITEM_TYPE_BED)
				g_game.transformItem(getItem(), it.transformToFree);
		}
	}
}

void Item::internalSetSleeper(const PlayerConstPtr& player)
{
	std::string desc_str = player->getName() + " is sleeping there.";

	sleeperGUID = player->getGUID();
	sleepStart = time(nullptr);
	setSpecialDescription(desc_str);
}

void Item::internalRemoveSleeper()
{
	sleeperGUID = 0;
	sleepStart = 0;
	setSpecialDescription("Nobody is sleeping there.");
}

bool Item::canUse(const PlayerConstPtr& player) const
{
	if (item_subtype == ItemSubType::Door)
		return canDoorBeUsed(player);

	if (item_subtype == ItemSubType::BedItem)
		return canBedBeUsed(player);
	
	return true;
}

int32_t Item::getDamage() const
{
	const ItemType& it = items[getID()];

	if (it.conditionDamage)
		return it.conditionDamage->getTotalDamage();
	
	return 0;
}

void Item::setID(uint16_t newid)
{
	// todo : this is using backwards logic to manage duration
	// we are using stopTime in a weird way, which is leading to infinite
	// decaying items when loaded in the map
	const ItemType& prevIt = Item::items[id];
	id = newid;

	const ItemType& it = Item::items[newid];
	uint32_t newDuration = it.decayTime * 1000;

	if (newDuration == 0 && !it.stopTime && it.decayTo < 0) {
		removeAttribute(ITEM_ATTRIBUTE_DECAYSTATE);
		removeAttribute(ITEM_ATTRIBUTE_DURATION);
	}

	removeAttribute(ITEM_ATTRIBUTE_CORPSEOWNER);

	auto fake_proxy = Expirable(getItem(), 0, 0);
    if (auto it = g_game.decaying_eq.find(fake_proxy); it != g_game.decaying_eq.end() and getDecaying()) {
        const int64_t now = Expirable::Now();
		const int64_t diff = std::max<int64_t>(0, it->expiration - now);
		setDecaying(DECAYING_FALSE);
		setDuration(static_cast<int32_t>(std::min<int64_t>(diff, std::numeric_limits<int32_t>::max())));
		g_game.decaying_eq.erase(it);
    }

	if (newDuration > 0 && (!prevIt.stopTime || !hasAttribute(ITEM_ATTRIBUTE_DURATION))) {
		setDecaying(DECAYING_FALSE);
		setDuration(newDuration);
	}
}

const Position& Item::getPosition() const
{
	if (auto tile = getTile())
		return tile->getPosition();

	static Position null_position(0xFFFF, 0xFFFF, 0xFF);
	return null_position;
}

BlackTek::ItemLocation Item::getLocation()
{
	if (auto containerParentItem = getContainerParent())
		return { .containerItem = containerParentItem };

	if (auto tile = tileParent.lock())
		return { .tile = tile };

	if (auto player = inventoryOwner.lock())
		return { .player = player };

	return {};
}

TilePtr Item::getTile()
{
	ItemPtr current = static_shared_this<Item>();

	while (auto owner = current->getContainerParent())
		current = owner;

	if (auto tile = current->tileParent.lock())
		return tile;

	if (auto player = current->inventoryOwner.lock())
		return player->getTile();

	return nullptr;
}

TileConstPtr Item::getTile() const
{
	ItemConstPtr current = static_shared_this<const Item>();

	while (auto owner = current->getContainerParent())
		current = owner;

	if (auto tile = current->tileParent.lock())
		return tile;

	if (auto player = current->inventoryOwner.lock())
		return player->getTile();

	return nullptr;
}

bool Item::isRemoved() const
{
	if (auto containerOwner = containerParent.lock())
		return containerOwner->isRemoved();

	if (scriptDetached)
		return false;

	if (auto tile = tileParent.lock())
		return tile->isRemoved();

	if (auto player = inventoryOwner.lock())
		return player->isRemoved();

	return true;
}

uint16_t Item::getSubType() const
{
	const ItemType& it = items[id];
	if (it.isFluidContainer() || it.isSplash()) {
		return getFluidType();
	} else if (it.stackable) {
		return count;
	} else if (it.charges != 0) {
		return getCharges();
	}
	return count;
}

PlayerPtr Item::getHoldingPlayer()
{
	if (auto containerParentItem = getContainerParent())
	{
		auto holder = containerParentItem->getContainer()->getHoldingCreature();
		return holder ? holder->getPlayer() : nullptr;
	}

	return inventoryOwner.lock();
}

void Item::setSubType(uint16_t n)
{
	const ItemType& it = items[id];
	if (it.isFluidContainer() || it.isSplash()) {
		setFluidType(n);
	} else if (it.stackable) {
		setItemCount(n);
	} else if (it.charges != 0) {
		setCharges(n);
	} else {
		setItemCount(n);
	}
}

Attr_ReadValue Item::readAttr(AttrTypes_t attr, PropStream& propStream)
{
	if (item_subtype == ItemSubType::Teleport)
		return readTeleportAttr(attr, propStream);

	if (item_subtype == ItemSubType::Door)
		return readDoorAttr(attr, propStream);
	
	if (item_subtype == ItemSubType::BedItem)
		return readBedAttr(attr, propStream);
	
	return readGenericAttr(attr, propStream);
}

Attr_ReadValue Item::readGenericAttr(AttrTypes_t attr, PropStream& propStream)
{
	if ((attr == ATTR_CONTAINER_ITEMS or attr == ATTR_DEPOT_ID) and container)
	{
		return container->readAttr(attr, propStream);
	}

	switch (attr) {
		case ATTR_COUNT:
		case ATTR_RUNE_CHARGES: {
			uint8_t count;
			if (!propStream.read<uint8_t>(count)) {
				std::cout << "Failed to read : Rune Charges \n";
				return ATTR_READ_ERROR;
			}

			setSubType(count);
			break;
		}

		case ATTR_ACTION_ID: {
			uint16_t actionId;
			if (!propStream.read<uint16_t>(actionId)) {
				std::cout << "Failed to read : Action ID \n";
				return ATTR_READ_ERROR;
			}

			setActionId(actionId);
			break;
		}

		case ATTR_UNIQUE_ID: {
			uint16_t uniqueId;
			if (!propStream.read<uint16_t>(uniqueId)) {
				std::cout << "Failed to read : Unique ID \n";
				return ATTR_READ_ERROR;
			}

			setUniqueId(uniqueId);
			break;
		}

		case ATTR_TEXT: {
			auto [text, ok] = propStream.readString();
			if (!ok) {
				std::cout << "Failed to read : Text Attribute String \n";
				return ATTR_READ_ERROR;
			}

			setText(text);
			break;
		}

		case ATTR_WRITTENDATE: {
			uint32_t writtenDate;
			if (!propStream.read<uint32_t>(writtenDate)) {
				std::cout << "Failed to read : Written Date \n";
				return ATTR_READ_ERROR;
			}

			setDate(writtenDate);
			break;
		}

		case ATTR_WRITTENBY: {
			auto [writer, ok] = propStream.readString();
			if (!ok) {
				std::cout << "Failed to read : Written By \n";
				return ATTR_READ_ERROR;
			}

			setWriter(writer);
			break;
		}

		case ATTR_DESC: {
			auto [text, ok] = propStream.readString();
			if (!ok) {
				std::cout << "Failed to read : Description Attribute \n";
				return ATTR_READ_ERROR;
			}

			setSpecialDescription(text);
			break;
		}

		case ATTR_CHARGES: {
			uint16_t charges;
			if (!propStream.read<uint16_t>(charges)) {
				std::cout << "Failed to read : Charges Attribute \n";
				return ATTR_READ_ERROR;
			}

			setSubType(charges);
			break;
		}

		case ATTR_DURATION: {
			int32_t duration;
			if (!propStream.read<int32_t>(duration)) {
				std::cout << "Failed to read : Duration \n";
				return ATTR_READ_ERROR;
			}

			setDuration(std::max<int32_t>(0, duration));
			break;
		}

		case ATTR_DECAYING_STATE: {
			uint8_t state;
			if (!propStream.read<uint8_t>(state)) {
				std::cout << "Failed to read : Decay State \n";
				return ATTR_READ_ERROR;
			}

			if (state != DECAYING_FALSE) {
				setDecaying(DECAYING_PENDING);
			}
			break;
		}

		case ATTR_NAME: {
			auto [name, ok] = propStream.readString();
			if (!ok) {
				std::cout << "Failed to read : Name Attribute \n";
				return ATTR_READ_ERROR;
			}

			setStrAttr(ITEM_ATTRIBUTE_NAME, name);
			break;
		}

		case ATTR_ARTICLE: {
			auto [article, ok] = propStream.readString();
			std::cout << "Failed to read : Article Attribute \n";
			if (!ok) {
				return ATTR_READ_ERROR;
			}

			setStrAttr(ITEM_ATTRIBUTE_ARTICLE, article);
			break;
		}

		case ATTR_PLURALNAME: {
			auto [pluralName, ok] = propStream.readString();
			if (!ok) {
				std::cout << "Failed to read : PluralName \n";
				return ATTR_READ_ERROR;
			}

			setStrAttr(ITEM_ATTRIBUTE_PLURALNAME, pluralName);
			break;
		}

		case ATTR_WEIGHT: {
			uint32_t weight;
			if (!propStream.read<uint32_t>(weight)) {
				std::cout << "Failed to read : Weight \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_WEIGHT, weight);
			break;
		}

		case ATTR_ATTACK: {
			int32_t attack;
			if (!propStream.read<int32_t>(attack)) {
				std::cout << "Failed to read : Attack \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_ATTACK, attack);
			break;
		}

		case ATTR_ATTACK_SPEED: {
			uint32_t attackSpeed;
			if (!propStream.read<uint32_t>(attackSpeed)) {
				std::cout << "Failed to read : Attack Speed \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_ATTACK_SPEED, attackSpeed);
			break;
		}

		case ATTR_DEFENSE: {
			int32_t defense;
			if (!propStream.read<int32_t>(defense)) {
				std::cout << "Failed to read : Defense \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_DEFENSE, defense);
			break;
		}

		case ATTR_EXTRADEFENSE: {
			int32_t extraDefense;
			if (!propStream.read<int32_t>(extraDefense)) {
				std::cout << "Failed to read : Extra Defense \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_EXTRADEFENSE, extraDefense);
			break;
		}

		case ATTR_ARMOR: {
			int32_t armor;
			if (!propStream.read<int32_t>(armor)) {
				std::cout << "Failed to read : Armor \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_ARMOR, armor);
			break;
		}

		case ATTR_HITCHANCE: {
			int8_t hitChance;
			if (!propStream.read<int8_t>(hitChance)) {
				std::cout << "Failed to read : HitChance \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_HITCHANCE, hitChance);
			break;
		}

		case ATTR_SHOOTRANGE: {
			uint8_t shootRange;
			if (!propStream.read<uint8_t>(shootRange)) {
				std::cout << "Failed to read : ShootRange \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_SHOOTRANGE, shootRange);
			break;
		}

		case ATTR_DECAYTO: {
			int32_t decayTo;
			if (!propStream.read<int32_t>(decayTo)) {
				std::cout << "Failed to read : Decay To \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_DECAYTO, decayTo);
			break;
		}

		case ATTR_WRAPID: {
			uint16_t wrapId;
			if (!propStream.read<uint16_t>(wrapId)) {
				std::cout << "Failed to read : Wrap ID \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_WRAPID, wrapId);
			break;
		}

		case ATTR_STOREITEM: {
			uint8_t storeItem;
			if (!propStream.read<uint8_t>(storeItem)) {
				std::cout << "Failed to read : Store Item \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_STOREITEM, storeItem);
			break;
		}

		//these should be handled through derived classes
		//If these are called then something has changed in the items.toml since the map was saved
		//just read the values

		//Depot class
		case ATTR_DEPOT_ID: {
			if (!propStream.skip(2)) {
				std::cout << "Failed to read : Depot ID \n";
				return ATTR_READ_ERROR;
			}
			break;
		}

		//Door class
		case ATTR_HOUSEDOORID: {
			if (!propStream.skip(1)) {
				std::cout << "Failed to read : HouseDoor ID \n";
				return ATTR_READ_ERROR;
			}
			break;
		}

		//Bed class
		case ATTR_SLEEPERGUID: {
			if (!propStream.skip(4)) {
				std::cout << "Failed to read : Sleeper GUID \n";
				return ATTR_READ_ERROR;
			}
			break;
		}

		case ATTR_SLEEPSTART: {
			if (!propStream.skip(4)) {
				std::cout << "Failed to read : Sleep Start \n";
				return ATTR_READ_ERROR;
			}
			break;
		}

		//Teleport class
		case ATTR_TELE_DEST: {
			if (!propStream.skip(5)) {
				std::cout << "Failed to read : Teleport Destination \n";
				return ATTR_READ_ERROR;
			}
			break;
		}

		//Container class
		case ATTR_CONTAINER_ITEMS: {
			std::cout << "Failed to read : Container Items \n";
			return ATTR_READ_ERROR;
		}

		case ATTR_CUSTOM_ATTRIBUTES: {
			uint64_t size;
			if (!propStream.read<uint64_t>(size)) {
				std::cout << "Failed to read : Custom Attribute Size \n";
				return ATTR_READ_ERROR;
			}

			for (uint64_t i = 0; i < size; i++) {
				// Unserialize key type and value
				auto [key, ok] = propStream.readString();
				if (!ok) {
					std::cout << "Failed to read : Custom Attribute Key \n";
					return ATTR_READ_ERROR;
				};

				// Unserialize value type and value
				ItemAttributes::CustomAttribute val;
				if (!val.unserialize(propStream)) {
					std::cout << "Failed to read : Custom Attribute Value \n";
					return ATTR_READ_ERROR;
				}

				setCustomAttribute(key, val);
			}
			break;
		}

		case ATTR_CLASSIFICATION: {
			auto [classification, ok] = propStream.readString();
			if (!ok) {
				std::cout << "Failed to read : Classification \n";
				return ATTR_READ_ERROR;
			}

			setStrAttr(ITEM_ATTRIBUTE_CLASSIFICATION, classification);
			break;
		}

		case ATTR_TIER: {
			auto [tier, ok] = propStream.readString();
			if (!ok) {
				std::cout << "Failed to read : Tier \n";
				return ATTR_READ_ERROR;
			}

			setStrAttr(ITEM_ATTRIBUTE_TIER, tier);
			break;
		}

		case ATTR_IMBUESLOTS: {
			// Legacy imbuement slot count — discard for backward compat.
			uint16_t slots;
			if (!propStream.read<uint16_t>(slots)) {
				return ATTR_READ_ERROR;
			}
			break;
		}

		case ATTR_IMBUEMENTS: {
			// Legacy imbuement data — skip all bytes for backward compat.
			// Each serialized imbuement is: type(u8) + value(u32) + duration(u32) + decaytype(u8) = 10 bytes.
			uint32_t size;
			if (!propStream.read<uint32_t>(size)) {
				return ATTR_READ_ERROR;
			}
			for (uint32_t i = 0; i < size; ++i) {
				uint8_t dummy8;
				uint32_t dummy32;
				if (!propStream.read<uint8_t>(dummy8)  ||
				    !propStream.read<uint32_t>(dummy32) ||
				    !propStream.read<uint32_t>(dummy32) ||
				    !propStream.read<uint8_t>(dummy8)) {
					return ATTR_READ_ERROR;
				}
			}
			break;
		}

		case ATTR_REWARDID: {
			uint32_t rewardid;
			if (!propStream.read<uint32_t>(rewardid)) {
				std::cout << "Failed to read : Reward ID \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_REWARDID, rewardid);
			break;
		}

		case ATTR_OPENCONTAINER: {
			uint32_t container_id;
			if (!propStream.read<uint32_t>(container_id)) {
				std::cout << "Failed to read : open container id \n";
				return ATTR_READ_ERROR;
			}

			setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, container_id);
			break;
		}

		default:
			return ATTR_READ_CONTINUE;
	}

	return ATTR_READ_CONTINUE;
}

bool Item::unserializeAttr(PropStream& propStream)
{
	uint8_t attr_type;
	while (propStream.read<uint8_t>(attr_type) && attr_type != 0) {
		Attr_ReadValue ret = readAttr(static_cast<AttrTypes_t>(attr_type), propStream);
		if (ret == ATTR_READ_ERROR) {
			return false;
		} else if (ret == ATTR_READ_END) {
			return true;
		}
	}
	return true;
}

bool Item::unserializeAugments(PropStream& propStream)
{
    uint32_t augmentCount = 0;
    if (not propStream.read<uint32_t>(augmentCount)) 
	{
        return false;
    }

	if (augmentCount > propStream.size())
	{
		return false;
	}

	if (not isAugmented() and augmentCount > 0)
    {
        augments = std::make_unique<std::vector<std::shared_ptr<BlackTek::Augment>>>();
		augments->reserve(std::min<size_t>(augmentCount, 64));
	}
    
    for (uint32_t i = 0; i < augmentCount; ++i) 
    {
        auto augment_optional = BlackTek::Augment::deserialize(propStream);
		if (not augment_optional or not (*augment_optional))
        {
            return false;
        }

        if (not hasAugment(*augment_optional))
        {
            addAugment(*augment_optional);
        }
    }

    return true;
}

bool Item::unserializeItemNode(OTB::Loader& loader, const OTB::Node& node, PropStream& propStream)
{
	if (not unserializeAttr(propStream))
	{
		return false;
	}
	if (container)
	{
		return container->unserializeItemNode(loader, node, propStream);
	}
	return true;
}

void Item::serializeAttr(PropWriteStream& propWriteStream) const
{
	if (item_subtype == ItemSubType::Teleport)
	{
		serializeTeleportAttr(propWriteStream);
		return;
	}
	if (item_subtype == ItemSubType::Door)
	{
		return;
	}
	if (item_subtype == ItemSubType::BedItem)
	{
		serializeBedAttr(propWriteStream);
		return;
	}
	serializeGenericAttr(propWriteStream);
}

void Item::serializeGenericAttr(PropWriteStream& propWriteStream) const
{
	const ItemType& it = items[id];
	if (it.stackable || it.isFluidContainer() || it.isSplash()) {
		propWriteStream.write<uint8_t>(ATTR_COUNT);
		propWriteStream.write<uint8_t>(getSubType());
	}

	uint16_t charges = getCharges();
	if (charges != 0) {
		propWriteStream.write<uint8_t>(ATTR_CHARGES);
		propWriteStream.write<uint16_t>(charges);
	}

	if (it.moveable) {
		uint16_t actionId = getActionId();
		if (actionId != 0) {
			propWriteStream.write<uint8_t>(ATTR_ACTION_ID);
			propWriteStream.write<uint16_t>(actionId);
		}
	}

	const std::string& text = getText();
	if (!text.empty()) {
		propWriteStream.write<uint8_t>(ATTR_TEXT);
		propWriteStream.writeString(text);
	}

	const time_t writtenDate = getDate();
	if (writtenDate != 0) {
		propWriteStream.write<uint8_t>(ATTR_WRITTENDATE);
		propWriteStream.write<uint32_t>(writtenDate);
	}

	const std::string& writer = getWriter();
	if (!writer.empty()) {
		propWriteStream.write<uint8_t>(ATTR_WRITTENBY);
		propWriteStream.writeString(writer);
	}

	const std::string& specialDesc = getSpecialDescription();
	if (!specialDesc.empty()) {
		propWriteStream.write<uint8_t>(ATTR_DESC);
		propWriteStream.writeString(specialDesc);
	}

	if (hasAttribute(ITEM_ATTRIBUTE_DURATION)) {
		propWriteStream.write<uint8_t>(ATTR_DURATION);
		propWriteStream.write<uint32_t>(getIntAttr(ITEM_ATTRIBUTE_DURATION));
	}

	ItemDecayState_t decayState = getDecaying();
	if (decayState == DECAYING_TRUE || decayState == DECAYING_PENDING) {
		propWriteStream.write<uint8_t>(ATTR_DECAYING_STATE);
		propWriteStream.write<uint8_t>(decayState);
	}

	if (hasAttribute(ITEM_ATTRIBUTE_NAME)) {
		propWriteStream.write<uint8_t>(ATTR_NAME);
		propWriteStream.writeString(getStrAttr(ITEM_ATTRIBUTE_NAME));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_ARTICLE)) {
		propWriteStream.write<uint8_t>(ATTR_ARTICLE);
		propWriteStream.writeString(getStrAttr(ITEM_ATTRIBUTE_ARTICLE));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_PLURALNAME)) {
		propWriteStream.write<uint8_t>(ATTR_PLURALNAME);
		propWriteStream.writeString(getStrAttr(ITEM_ATTRIBUTE_PLURALNAME));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_WEIGHT)) {
		propWriteStream.write<uint8_t>(ATTR_WEIGHT);
		propWriteStream.write<uint32_t>(getIntAttr(ITEM_ATTRIBUTE_WEIGHT));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_ATTACK)) {
		propWriteStream.write<uint8_t>(ATTR_ATTACK);
		propWriteStream.write<int32_t>(getIntAttr(ITEM_ATTRIBUTE_ATTACK));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_ATTACK_SPEED)) {
		propWriteStream.write<uint8_t>(ATTR_ATTACK_SPEED);
		propWriteStream.write<uint32_t>(getIntAttr(ITEM_ATTRIBUTE_ATTACK_SPEED));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_DEFENSE)) {
		propWriteStream.write<uint8_t>(ATTR_DEFENSE);
		propWriteStream.write<int32_t>(getIntAttr(ITEM_ATTRIBUTE_DEFENSE));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_EXTRADEFENSE)) {
		propWriteStream.write<uint8_t>(ATTR_EXTRADEFENSE);
		propWriteStream.write<int32_t>(getIntAttr(ITEM_ATTRIBUTE_EXTRADEFENSE));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_ARMOR)) {
		propWriteStream.write<uint8_t>(ATTR_ARMOR);
		propWriteStream.write<int32_t>(getIntAttr(ITEM_ATTRIBUTE_ARMOR));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_HITCHANCE)) {
		propWriteStream.write<uint8_t>(ATTR_HITCHANCE);
		propWriteStream.write<int8_t>(getIntAttr(ITEM_ATTRIBUTE_HITCHANCE));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_SHOOTRANGE)) {
		propWriteStream.write<uint8_t>(ATTR_SHOOTRANGE);
		propWriteStream.write<uint8_t>(getIntAttr(ITEM_ATTRIBUTE_SHOOTRANGE));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_DECAYTO)) {
		propWriteStream.write<uint8_t>(ATTR_DECAYTO);
		propWriteStream.write<int32_t>(getIntAttr(ITEM_ATTRIBUTE_DECAYTO));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_WRAPID)) {
		propWriteStream.write<uint8_t>(ATTR_WRAPID);
		propWriteStream.write<uint16_t>(getIntAttr(ITEM_ATTRIBUTE_WRAPID));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_STOREITEM)) {
		propWriteStream.write<uint8_t>(ATTR_STOREITEM);
		propWriteStream.write<uint8_t>(getIntAttr(ITEM_ATTRIBUTE_STOREITEM));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_CUSTOM)) {
		const ItemAttributes::CustomAttributeMap* customAttrMap = attributes->getCustomAttributeMap();
		propWriteStream.write<uint8_t>(ATTR_CUSTOM_ATTRIBUTES);
		propWriteStream.write<uint64_t>(static_cast<uint64_t>(customAttrMap->size()));
		for (const auto& entry : *customAttrMap) {
			propWriteStream.writeString(entry.first);
			entry.second.serialize(propWriteStream);
		}
	}

	if (hasAttribute(ITEM_ATTRIBUTE_CLASSIFICATION)) {
		propWriteStream.write<uint8_t>(ATTR_CLASSIFICATION);
		propWriteStream.writeString(getStrAttr(ITEM_ATTRIBUTE_CLASSIFICATION));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_TIER)) {
		propWriteStream.write<uint8_t>(ATTR_TIER);
		propWriteStream.writeString(getStrAttr(ITEM_ATTRIBUTE_TIER));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_REWARDID)) {
		propWriteStream.write<uint8_t>(ATTR_REWARDID);
		propWriteStream.write<uint32_t>(getIntAttr(ITEM_ATTRIBUTE_REWARDID));
	}

	if (hasAttribute(ITEM_ATTRIBUTE_OPENCONTAINER))
    {
        propWriteStream.write<uint8_t>(ATTR_OPENCONTAINER);
        propWriteStream.write<uint32_t>(getIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER));
    }

}



bool Item::hasProperty(ITEMPROPERTY prop) const
{
	const ItemType& it = items[id];
	switch (prop) {
		case CONST_PROP_BLOCKSOLID: return it.blockSolid;
		case CONST_PROP_MOVEABLE: return it.moveable && !hasAttribute(ITEM_ATTRIBUTE_UNIQUEID);
		case CONST_PROP_HASHEIGHT: return it.hasHeight;
		case CONST_PROP_BLOCKPROJECTILE: return it.blockProjectile;
		case CONST_PROP_BLOCKPATH: return it.blockPathFind;
		case CONST_PROP_ISVERTICAL: return it.isVertical;
		case CONST_PROP_ISHORIZONTAL: return it.isHorizontal;
		case CONST_PROP_IMMOVABLEBLOCKSOLID: return it.blockSolid && (!it.moveable || hasAttribute(ITEM_ATTRIBUTE_UNIQUEID));
		case CONST_PROP_IMMOVABLEBLOCKPATH: return it.blockPathFind && (!it.moveable || hasAttribute(ITEM_ATTRIBUTE_UNIQUEID));
		case CONST_PROP_IMMOVABLENOFIELDBLOCKPATH: return !it.isMagicField() && it.blockPathFind && (!it.moveable || hasAttribute(ITEM_ATTRIBUTE_UNIQUEID));
		case CONST_PROP_NOFIELDBLOCKPATH: return !it.isMagicField() && it.blockPathFind;
		case CONST_PROP_SUPPORTHANGABLE: return it.isHorizontal || it.isVertical;
		default: return false;
	}
}

uint32_t Item::getWeight() const
{
	uint32_t weight = getBaseWeight();
	if (isStackable()) {
		weight *= std::max<uint32_t>(1, getItemCount());
	}
	if (container)
	{
		weight += container->getChildWeight();
	}
	return weight;
}

std::string Item::getDescription(const ItemType& it, int32_t lookDistance,
                                 const ItemPtr& item /*= nullptr*/, int32_t subType /*= -1*/, bool addArticle /*= true*/)
{
	const std::string* text = nullptr;

	std::ostringstream s;
	s << getNameDescription(it, item, subType, addArticle);

	if (item) {
		subType = item->getSubType();
	}

	const std::string classification = item ? item->getClassification() : it.classification;
	const std::string tier = item ? item->getTier() : it.tier;

	if (it.isRune()) {
		handleRuneDescription(s, it, item, subType);
	} else if (it.weaponType != WEAPON_NONE) {
		bool begin = true;

		if (it.weaponType == WEAPON_DISTANCE && it.ammoType != AMMO_NONE) {
			handleWeaponDistanceDescription(s, it, item, subType);
			begin = false;
		} else if (it.weaponType != WEAPON_AMMO) {
			handleWeaponMeleeDescription(s, it, item, subType, begin);
		}

		if (!classification.empty()) {
			s << "\nClassification: " << classification;
		}

		if (!tier.empty()) {
			s << "\nTier: " << tier;
		}

		if (it.abilities) {
			handleAbilitiesDescription(s, it, begin);
		}

		if (!begin) {
			s << ')';
		}
	} else if (it.armor != 0 || (item && item->getArmor() != 0) || (it.showAttributes and not it.canReadText and not it.canWriteText and not it.allowDistRead)) {
		bool begin = true;

		int32_t armor = (item ? item->getArmor() : it.armor);
		if (armor != 0) {
			s << " (Arm:" << armor;
			begin = false;
		}

		if (!classification.empty()) {
			s << "\nClassification: " << classification;
		}

		if (!tier.empty()) {
			s << "\nTier: " << tier;
		}

		if (it.abilities) {
			handleAbilitiesDescription(s, it, begin);
		}

		if (!begin) {
			s << ')';
		}
	} else if (it.isContainer() || (item && item->getContainer())) {
		bool begin = true;
		uint32_t volume = 0;
		if (!item || !item->hasAttribute(ITEM_ATTRIBUTE_UNIQUEID)) {
			if (it.isContainer()) {
				volume = it.maxItems;
			} else {
				volume = item->getContainer()->capacity();
			}
		}

		if (volume != 0) {
			s << " (Vol:" << volume;
			begin = false;
		}

		if (!classification.empty()) {
			s << "\nClassification: " << classification;
		}

		if (!tier.empty()) {
			s << "\nTier: " << tier;
		}

		if (it.abilities) {
			handleAbilitiesDescription(s, it, begin);
		}

		if (!begin) {
			s << ')';
		}
	} else {
		bool found = true;

		if (it.abilities) {
			if (it.abilities->speed > 0) {
				s << " (speed " << std::showpos << (it.abilities->speed / 2) << std::noshowpos << ')';
			} else if (hasBitSet(CONDITION_DRUNK, it.abilities->conditionSuppressions)) {
				s << " (hard drinking)";
			} else if (it.abilities->invisible) {
				s << " (invisibility)";
			} else if (it.abilities->regeneration) {
				s << " (faster regeneration)";
			} else if (it.abilities->manaShield) {
				s << " (mana shield)";
			} else {
				found = false;
			}
		} else {
			found = false;
		}

		if (!found) {
			if (it.isKey()) {
				int32_t keyNumber = (item ? item->getActionId() : 0);
				if (keyNumber != 0) {
					s << " (Key:" << std::setfill('0') << std::setw(4) << keyNumber << ')';
				}
			} else if (it.isFluidContainer()) {
				if (subType > 0) {
					const std::string& itemName = items[subType].name;
					s << " of " << (!itemName.empty() ? itemName : "unknown");
				} else {
					s << ". It is empty";
				}
			} else if (it.isSplash()) {
				s << " of ";

				if (subType > 0 && !items[subType].name.empty()) {
					s << items[subType].name;
				} else {
					s << "unknown";
				}
			} else if (it.allowDistRead && (it.getID() < 7369 || it.getID() > 7371)) {
				s << ".\n";

				if (lookDistance <= 4) {
					if (item) {
						text = &item->getText();
						if (!text->empty()) {
							const std::string& writer = item->getWriter();
							if (!writer.empty()) {
								s << writer << " wrote";
								time_t date = item->getDate();
								if (date != 0) {
									s << " on " << formatDateShort(date);
								}
								s << ": ";
							} else {
								s << "You read: ";
							}
							s << *text;
						} else {
							s << "Nothing is written on it";
						}
					} else {
						s << "Nothing is written on it";
					}
				} else {
					s << "You are too far away to read it";
				}
			} else if (it.levelDoor != 0 && item) {
				uint16_t actionId = item->getActionId();
				if (actionId >= it.levelDoor) {
					s << " for level " << (actionId - it.levelDoor);
				}
			}
		}
	}

	if (it.showCharges) {
		s << " that has " << subType << " charge" << (subType != 1 ? "s" : "") << " left";
	}

	if (it.showDuration) {
		if (item && item->hasAttribute(ITEM_ATTRIBUTE_DURATION)) {

			// Todo : this is an extremely hackish way to force the description of equipped decayables
			// to actively reflect the current duration when looking at the item.
			// We eliminated the const ness of this call stack, which was a domino effect for other "thing"
			// classes using the same method... this was extremely lazy.. the better alternative is to write all the
			// methods I used here, with const versions for those missing it, so that I can reimplement the const
			// but we also need to handle checking if this item is actually equipped, a better way than this loop.
			uint32_t duration = static_cast<uint32_t>(std::max<int32_t>(0, item->getDuration()) / 1000);
			if (const auto& player = item->getLocation().player)
			{
				const auto slot = item->getEquipSlot();

				for (const auto& equipment : player->getInventory())
				{
					if (equipment == item) 
					{
						auto fake_proxy = Expirable(item->getItem(), 0, 0);
						if (auto it = g_game.decaying_eq.find(fake_proxy); it != g_game.decaying_eq.end() and item->getDecaying()) {
							const int64_t now = Expirable::Now();
							const int64_t diff = std::max<int64_t>(0, it->expiration - now);
							duration = static_cast<uint32_t>(std::min<int64_t>(diff / 1000, std::numeric_limits<uint32_t>::max()));
							break;
						}
					}
				}
			}

			s << " that will expire in ";

			if (duration >= 86400) {
				uint16_t days = duration / 86400;
				uint16_t hours = (duration % 86400) / 3600;
				s << days << " day" << (days != 1 ? "s" : "");

				if (hours > 0) {
					s << " and " << hours << " hour" << (hours != 1 ? "s" : "");
				}
			} else if (duration >= 3600) {
				uint16_t hours = duration / 3600;
				uint16_t minutes = (duration % 3600) / 60;
				s << hours << " hour" << (hours != 1 ? "s" : "");

				if (minutes > 0) {
					s << " and " << minutes << " minute" << (minutes != 1 ? "s" : "");
				}
			} else if (duration >= 60) {
				uint16_t minutes = duration / 60;
				s << minutes << " minute" << (minutes != 1 ? "s" : "");
				uint16_t seconds = duration % 60;

				if (seconds > 0) {
					s << " and " << seconds << " second" << (seconds != 1 ? "s" : "");
				}
			} else {
				s << duration << " second" << (duration != 1 ? "s" : "");
			}
		} else {
			s << " that is brand-new";
		}
	}

	if (!it.allowDistRead || (it.getID() >= 7369 && it.getID() <= 7371)) {
		s << '.';
	} else {
		if (!text && item) {
			text = &item->getText();
		}

		if (!text || text->empty()) {
			s << '.';
		}
	}

	if (it.wieldInfo != 0) {
		s << "\nIt can only be wielded properly by ";

		if (it.wieldInfo & WIELDINFO_PREMIUM) {
			s << "premium ";
		}

		if (!it.vocationString.empty()) {
			s << it.vocationString;
		} else {
			s << "players";
		}

		if (it.wieldInfo & WIELDINFO_LEVEL) {
			s << " of level " << it.minReqLevel << " or higher";
		}

		if (it.wieldInfo & WIELDINFO_MAGLV) {
			if (it.wieldInfo & WIELDINFO_LEVEL) {
				s << " and";
			} else {
				s << " of";
			}

			s << " magic level " << it.minReqMagicLevel << " or higher";
		}

		s << '.';
	}

	if (lookDistance <= 1) {
		if (item) {
			const uint32_t weight = item->getWeight();
			if (weight != 0 && it.pickupable && item->getID() != ITEM_REWARD_CONTAINER) {
				s << '\n' << getWeightDescription(it, weight, item->getItemCount());
			}
		} else if (it.weight != 0 && it.pickupable) {
			s << '\n' << getWeightDescription(it, it.weight);
		}
	}

	if (item) {
		const std::string& specialDescription = item->getSpecialDescription();
		if (!specialDescription.empty()) {
			s << '\n' << specialDescription;
		} else if (lookDistance <= 1 && !it.description.empty()) {
			s << '\n' << it.description;
		}
	} else if (lookDistance <= 1 && !it.description.empty()) {
		s << '\n' << it.description;
	}

	if (it.allowDistRead && it.getID() >= 7369 && it.getID() <= 7371) {
		if (!text && item) {
			text = &item->getText();
		}

		if (text && !text->empty()) {
			s << '\n' << *text;
		}
	}
	return s.str();
}

std::string Item::getDescription(int32_t lookDistance)
{
	const ItemType& it = items[id];
	return getDescription(it, lookDistance, getItem());
}

std::string Item::getNameDescription(const ItemType& it, const ItemConstPtr& item /*= nullptr*/, int32_t subType /*= -1*/, bool addArticle /*= true*/)
{
	if (item) {
		subType = item->getSubType();
	}

	std::ostringstream s;

	const std::string& name = (item ? item->getName() : it.name);
	if (!name.empty()) {
		if (it.stackable && subType > 1) {
			if (it.showCount) {
				s << subType << ' ';
			}

			s << (item ? item->getPluralName() : it.getPluralName());
		} else {
			if (addArticle) {
				const std::string& article = (item ? item->getArticle() : it.article);
				if (!article.empty()) {
					s << article << ' ';
				}
			}

			s << name;
		}
	} else {
		if (addArticle) {
			s << "an ";
		}
		s << "item of type " << it.getID();
	}
	return s.str();
}

std::string Item::getNameDescription() const
{
	const ItemType& it = items[id];
	return getNameDescription(it, getItem());
}

std::string Item::getWeightDescription(const ItemType& it, uint32_t weight, uint32_t count /*= 1*/)
{
	std::ostringstream ss;
	if (it.stackable && count > 1 && it.showCount != 0) {
		ss << "They weigh ";
	} else {
		ss << "It weighs ";
	}

	if (weight < 10) {
		ss << "0.0" << weight;
	} else if (weight < 100) {
		ss << "0." << weight;
	} else {
		std::string weightString = std::to_string(weight);
		weightString.insert(weightString.end() - 2, '.');
		ss << weightString;
	}

	ss << " oz.";
	return ss.str();
}

std::string Item::getWeightDescription(uint32_t weight) const
{
	const ItemType& it = Item::items[id];
	return getWeightDescription(it, weight, getItemCount());
}

std::string Item::getWeightDescription() const
{
	uint32_t weight = getWeight();
	if (weight == 0) {
		return std::string();
	}
	return getWeightDescription(weight);
}

void Item::setUniqueId(uint16_t n)
{
	if (hasAttribute(ITEM_ATTRIBUTE_UNIQUEID)) {
		return;
	}

	if (g_game.addUniqueItem(n, getItem())) {
		getAttributes()->setUniqueId(n);
	}
}

bool Item::canDecay()
{
	if (isRemoved()) {
		return false;
	}

	const ItemType& it = Item::items[id];
	if (getDecayTo() < 0 || getDecayTime() == 0) {
		return false;
	}

	if (hasAttribute(ITEM_ATTRIBUTE_UNIQUEID)) {
		return false;
	}
	// to-do: Should probably block imbued and augmented items here.
	return true;
}

uint32_t Item::getWorth() const
{
	return items[id].worth * count;
}

LightInfo Item::getLightInfo() const
{
	const ItemType& it = items[id];
	return {it.lightLevel, it.lightColor};
}

std::string ItemAttributes::emptyString;
int64_t ItemAttributes::emptyInt;
double ItemAttributes::emptyDouble;
bool ItemAttributes::emptyBool;

const std::string& ItemAttributes::getStrAttr(itemAttrTypes type) const
{
	if (!isStrAttrType(type)) {
		return emptyString;
	}

	const Attribute* attr = getExistingAttr(type);
	if (!attr) {
		return emptyString;
	}
	return *attr->value.string;
}

void ItemAttributes::setStrAttr(itemAttrTypes type, std::string_view value)
{
	if (!isStrAttrType(type)) {
		return;
	}

	if (value.empty()) {
		removeAttribute(type);
		return;
	}

	Attribute& attr = getAttr(type);
	delete attr.value.string;
	attr.value.string = new std::string(value);
}

void ItemAttributes::removeAttribute(itemAttrTypes type)
{
	if (!hasAttribute(type)) {
		return;
	}

	auto prev_it = attributes.rbegin();
	if ((*prev_it).type == type) {
		attributes.pop_back();
	} else {
		auto it = prev_it, end = attributes.rend();
		while (++it != end) {
			if ((*it).type == type) {
				(*it) = attributes.back();
				attributes.pop_back();
				break;
			}
		}
	}
	attributeBits &= ~type;
}

int64_t ItemAttributes::getIntAttr(itemAttrTypes type) const
{
	if (!isIntAttrType(type)) {
		return 0;
	}

	const Attribute* attr = getExistingAttr(type);
	if (!attr) {
		return 0;
	}
	return attr->value.integer;
}

void ItemAttributes::setIntAttr(itemAttrTypes type, int64_t value)
{
	if (!isIntAttrType(type)) {
		return;
	}

	if (type == ITEM_ATTRIBUTE_ATTACK_SPEED && value < 100) {
		value = 100;
	}

	getAttr(type).value.integer = value;
}

void ItemAttributes::increaseIntAttr(itemAttrTypes type, int64_t value)
{
	setIntAttr(type, getIntAttr(type) + value);
}

const ItemAttributes::Attribute* ItemAttributes::getExistingAttr(itemAttrTypes type) const
{
	if (hasAttribute(type)) {
		for (const Attribute& attribute : attributes) {
			if (attribute.type == type) {
				return &attribute;
			}
		}
	}
	return nullptr;
}

ItemAttributes::Attribute& ItemAttributes::getAttr(itemAttrTypes type)
{
	if (hasAttribute(type)) {
		for (Attribute& attribute : attributes) {
			if (attribute.type == type) {
				return attribute;
			}
		}
	}

	attributeBits |= type;
	attributes.emplace_back(type);
	return attributes.back();
}

void Item::startDecaying()
{
	g_game.startDecay(getItem());
	if (container)
	{
		for (const auto& child : container->getItemList())
		{
			child->startDecaying();
		}
	}
}

bool Item::hasMarketAttributes() const
{
	if (!attributes) {
		return true;
	}

	// discard items with other modified attributes
	for (const auto& attr : attributes->getList()) {
		if (attr.type == ITEM_ATTRIBUTE_CHARGES) {
			uint16_t charges = static_cast<uint16_t>(attr.value.integer);
			if (charges != items[id].charges) {
				return false;
			}
		} else if (attr.type == ITEM_ATTRIBUTE_DURATION) {
			uint32_t duration = static_cast<uint32_t>(attr.value.integer);
			if (duration != getDefaultDuration()) {
				return false;
			}
		} else {
			return false;
		}
	}
	return true;
}

template<>
const std::string& ItemAttributes::CustomAttribute::get<std::string>() {
	if (value.type() == typeid(std::string)) {
		return boost::get<std::string>(value);
	}

	return emptyString;
}

template<>
const int64_t& ItemAttributes::CustomAttribute::get<int64_t>() {
	if (value.type() == typeid(int64_t)) {
		return boost::get<int64_t>(value);
	}

	return emptyInt;
}

template<>
const double& ItemAttributes::CustomAttribute::get<double>() {
	if (value.type() == typeid(double)) {
		return boost::get<double>(value);
	}

	return emptyDouble;
}

template<>
const bool& ItemAttributes::CustomAttribute::get<bool>() {
	if (value.type() == typeid(bool)) {
		return boost::get<bool>(value);
	}

	return emptyBool;
}

const bool Item::isEquipped() {
	if (auto player = getHoldingPlayer()) {
		for (uint32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; slot++) {
			if(player->getInventoryItem(slot).get() == this) {
				return true;
			}
		}
	}
	return false;
}

const bool Item::addAugment(const std::shared_ptr<BlackTek::Augment>& augment)
{
	if (not isAugmented())
	{
        augments = std::make_unique<std::vector<std::shared_ptr<BlackTek::Augment>>>();
		attack_modifier_count += augment->attack_mod_count();
		defense_modifier_count += augment->defense_mod_count();
		conversion_modifier_count += augment->conversion_count();
		reform_modifier_count += augment->reform_count();
		healing_modifier_count += augment->healing_mod_count();
		damage_modifiers_count += augment->damage_triggers();
		origin_modifiers_count += augment->origin_triggers();
		creature_modifiers_count += augment->creature_triggers();
		race_modifiers_count += augment->race_triggers();
		named_modifiers_count += augment->name_count();
		augments->push_back(augment);
		if (isEquipped())
		{
			if (const auto holder = getHoldingPlayer())
				holder->applyEquippedAugment(augment);
		}
		g_itemEvents->fireAugment(std::static_pointer_cast<Item>(shared_from_this()), augment);
		return true;
	}

	for (const auto& aug : *augments)
    {
        bool same_pointer = (aug.get() == augment.get());
        bool same_name = (*aug == *augment);
        if (same_pointer or same_name)
			return false;
    }

	attack_modifier_count += augment->attack_mod_count();
	defense_modifier_count += augment->defense_mod_count();
	conversion_modifier_count += augment->conversion_count();
	reform_modifier_count += augment->reform_count();
	healing_modifier_count += augment->healing_mod_count();
	damage_modifiers_count += augment->damage_triggers();
	origin_modifiers_count += augment->origin_triggers();
	creature_modifiers_count += augment->creature_triggers();
	race_modifiers_count += augment->race_triggers();
	named_modifiers_count += augment->name_count();
	augments->push_back(augment);
	if (isEquipped())
	{
		if (const auto holder = getHoldingPlayer())
			holder->applyEquippedAugment(augment);
	}
	g_itemEvents->fireAugment(std::static_pointer_cast<Item>(shared_from_this()), augment);
	return true;
}

const bool Item::addAugment(std::string_view augmentName)
{
	if (not isAugmented())
	{
        augments = std::make_unique<std::vector<std::shared_ptr<BlackTek::Augment>>>();
	}
	if (auto augment = BlackTek::Augments::GetAugment(augmentName); augment)
	{
		if (std::ranges::any_of(*augments, [&augment](const auto& aug) { return *aug == *augment; }))
		{
            return false;
        }
		augments->emplace_back(augment);
		attack_modifier_count += augment->attack_mod_count();
		defense_modifier_count += augment->defense_mod_count();
		conversion_modifier_count += augment->conversion_count();
		reform_modifier_count += augment->reform_count();
		healing_modifier_count += augment->healing_mod_count();
		damage_modifiers_count += augment->damage_triggers();
		origin_modifiers_count += augment->origin_triggers();
		creature_modifiers_count += augment->creature_triggers();
		race_modifiers_count += augment->race_triggers();
		named_modifiers_count += augment->name_count();
		if (isEquipped())
		{
			if (const auto holder = getHoldingPlayer())
				holder->applyEquippedAugment(augment);
		}
		g_itemEvents->fireAugment(std::static_pointer_cast<Item>(shared_from_this()), augment);
		return true;
	}
	return false;
}

const bool Item::removeAugment(std::shared_ptr<BlackTek::Augment>& augment)
{
    if (not isAugmented())
        return false;

	const auto removedCount = std::erase(*augments, augment);
    const bool removed = removedCount > 0;

	if (removed)
	{
		attack_modifier_count -= augment->attack_mod_count();
		defense_modifier_count -= augment->defense_mod_count();
		conversion_modifier_count -= augment->conversion_count();
		reform_modifier_count -= augment->reform_count();
		healing_modifier_count -= augment->healing_mod_count();
		damage_modifiers_count -= augment->damage_triggers();
		origin_modifiers_count -= augment->origin_triggers();
		creature_modifiers_count -= augment->creature_triggers();
		race_modifiers_count -= augment->race_triggers();
		named_modifiers_count -= augment->name_count();
		if (isEquipped())
		{
			if (const auto holder = getHoldingPlayer())
				holder->withdrawEquippedAugment(augment);
		}
		g_itemEvents->fireRemoveAugment(std::static_pointer_cast<Item>(shared_from_this()), augment);
	}
	return removed;
}

const bool Item::removeAugment(std::string_view name)
{
	if (not isAugmented())
	{
        return false;
    }

	std::vector<std::shared_ptr<BlackTek::Augment>> removed;

	std::erase_if(*augments,
		[this, &name, &removed](const std::shared_ptr<BlackTek::Augment>& augment)
	{
        const auto match = augment->getName() == name;
        if (match)
		{
			attack_modifier_count -= augment->attack_mod_count();
			defense_modifier_count -= augment->defense_mod_count();
			conversion_modifier_count -= augment->conversion_count();
			reform_modifier_count -= augment->reform_count();
			healing_modifier_count -= augment->healing_mod_count();
			damage_modifiers_count -= augment->damage_triggers();
			origin_modifiers_count -= augment->origin_triggers();
			creature_modifiers_count -= augment->creature_triggers();
			race_modifiers_count -= augment->race_triggers();
			named_modifiers_count -= augment->name_count();
			removed.push_back(augment);
		}
        return match;
	});

	const auto holder = isEquipped() ? getHoldingPlayer() : nullptr;
	const auto self = std::static_pointer_cast<Item>(shared_from_this());
	for (const auto& augment : removed)
	{
		if (holder)
			holder->withdrawEquippedAugment(augment);
		g_itemEvents->fireRemoveAugment(self, augment);
	}

	return not removed.empty();
}

// To-do: Move to const inline next three methods at least.
bool Item::isAugmented() const
{
    if (const auto& augs = augments.get(); augs and augs->size() > 0) 
	{
        return true;
	}
    return false;
}

bool Item::hasAugment(std::string_view name) const
{
    if (not isAugmented()) 
	{
        return false;
    }

	for (const auto& aug : *augments) 
	{
		if (aug->getName() == name) 
		{
			return true;
		}
	}
	return false;
}

bool Item::hasAugment(const std::shared_ptr<BlackTek::Augment>& augment) const
{
    if (not isAugmented()) 
    {
        return false;
    }
    
    for (const auto& aug : *augments) 
    {
        bool same_pointer = (aug.get() == augment.get());
        bool same_name = (*aug == *augment);
        if (same_pointer or same_name)
			return true;
    }
    
    return false;
}

void handleRuneDescription(std::ostringstream& s, const ItemType& it, const ItemConstPtr& item, int32_t& subType) {
	if (RuneSpell* rune = g_spells->getRuneSpell(it.getID())) {
		int32_t tmpSubType = subType;
		if (item) {
			tmpSubType = item->getSubType();
		}
		s << " (\"" << it.runeSpellName << "\"). " << (it.stackable && tmpSubType > 1 ? "They" : "It") << " can only be used by ";

		const VocSpellMap& vocMap = rune->getVocMap();
		std::vector<Vocation*> showVocMap;

		// vocations are usually listed with the unpromoted and promoted version, the latter being
		// hidden from description, so `total / 2` is most likely the amount of vocations to be shown.
		showVocMap.reserve(vocMap.size() / 2);
		for (const auto& voc : vocMap) {
			if (voc.second) {
				showVocMap.push_back(g_vocations.getVocation(voc.first));
			}
		}

		if (!showVocMap.empty()) {
			auto vocIt = showVocMap.begin(), vocLast = (showVocMap.end() - 1);
			while (vocIt != vocLast) {
				s << asLowerCaseString((*vocIt)->getVocName()) << "s";
				if (++vocIt == vocLast) {
					s << " and ";
				}
				else {
					s << ", ";
				}
			}
			s << asLowerCaseString((*vocLast)->getVocName()) << "s";
		} else {
			s << "players";
		}

		s << " with";

		if (it.runeLevel > 0) {
			s << " level " << it.runeLevel;
		}

		if (it.runeMagLevel > 0) {
			if (it.runeLevel > 0) {
				s << " and";
			}

			s << " magic level " << it.runeMagLevel;
		}

		s << " or higher";
	}
}

void handleWeaponDistanceDescription(std::ostringstream& s, const ItemType& it, const ItemConstPtr& item, int32_t& subType) {
	s << " (Range:" << static_cast<uint16_t>(item ? item->getShootRange() : it.shootRange);

	int32_t attack;
	int8_t hitChance;
	if (item) {
		attack = item->getAttack();
		hitChance = item->getHitChance();
	} else {
		attack = it.attack;
		hitChance = it.hitChance;
	}

	if (attack != 0) {
		s << ", Atk" << std::showpos << attack << std::noshowpos;
	}

	if (hitChance != 0) {
		s << ", Hit%" << std::showpos << static_cast<int16_t>(hitChance) << std::noshowpos;
	}
}

void handleWeaponMeleeDescription(std::ostringstream& s, const ItemType& it, const ItemConstPtr& item, int32_t& subType, bool& begin) {
	int32_t attack, defense, extraDefense;
	if (item) {
		attack = item->getAttack();
		defense = item->getDefense();
		extraDefense = item->getExtraDefense();
	} else {
		attack = it.attack;
		defense = it.defense;
		extraDefense = it.extraDefense;
	}

	if (attack != 0) {
		begin = false;
		s << " (Atk:" << attack;

		if (it.abilities && it.abilities->elementType != COMBAT_NONE && it.abilities->elementDamage != 0) {
			s << " physical + " << it.abilities->elementDamage << ' ' << getCombatName(it.abilities->elementType);
		}
	}

	uint32_t attackSpeed = item ? item->getAttackSpeed() : it.attackSpeed;
	if (attackSpeed) {
		if (begin) {
			begin = false;
			s << " (";
		} else {
			s << ", ";
		}

		s << "Atk Spd:" << (attackSpeed / 1000.) << "s";
	}

	if (defense != 0 || extraDefense != 0) {
		if (begin) {
			begin = false;
			s << " (";
		} else {
			s << ", ";
		}

		s << "Def:" << defense;
		if (extraDefense != 0) {
			s << ' ' << std::showpos << extraDefense << std::noshowpos;
		}
	}
}

void handleSkillsDescription(std::ostringstream& s, const ItemType& it, bool& begin) {
	for (uint8_t i = SKILL_FIRST; i <= SKILL_LAST; i++) {
		if (!it.abilities->skills[i]) {
			continue;
		}

		if (begin) {
			begin = false;
			s << " (";
		} else {
			s << ", ";
		}

		s << getSkillName(i) << ' ' << std::showpos << it.abilities->skills[i] << std::noshowpos;
	}

	for (uint8_t i = SPECIALSKILL_FIRST; i <= SPECIALSKILL_LAST; i++) {
		if (!it.abilities->specialSkills[i]) {
			continue;
		}

		if (begin) {
			begin = false;
			s << " (";
		} else {
			s << ", ";
		}

		s << getSpecialSkillName(i) << ' ' << std::showpos << it.abilities->specialSkills[i] << '%' << std::noshowpos;
	}
}

void handleStatsDescription(std::ostringstream& s, const ItemType& it, bool& begin) {
	for (uint8_t i = STAT_FIRST; i <= STAT_LAST; i++) {
		if (!it.abilities->stats[i]) {
			continue;
		}

		if (begin) {
			begin = false;
			s << " (";
		} else {
			s << ", ";
		}

		s << getStatName(i) << ' ' << std::showpos << it.abilities->stats[i] << std::noshowpos;
	}
}

void handleStatsPercentDescription(std::ostringstream& s, const ItemType& it, bool& begin) {
	for (uint8_t i = STAT_FIRST; i <= STAT_LAST; i++) {
		if (!it.abilities->statsPercent[i]) {
			continue;
		}

		if (begin) {
			begin = false;
			s << " (";
		} else {
			s << ", ";
		}

		s << getStatName(i) << ' ' << std::showpos << (it.abilities->statsPercent[i] - 100) << "%" << std::noshowpos;
	}
}

void handleMiscDescription(std::ostringstream& s, const ItemType& it, bool& begin) {
	if (it.abilities->speed) {
		if (begin) {
			begin = false;
			s << " (";
		} else {
			s << ", ";
		}

		s << "speed " << std::showpos << (it.abilities->speed >> 1) << std::noshowpos;
	}
}

void handleAbilitiesDescription(std::ostringstream& s, const ItemType& it, bool& begin) {
	handleSkillsDescription(s, it, begin);
	handleStatsDescription(s, it, begin);
	handleStatsPercentDescription(s, it, begin);
	handleMiscDescription(s, it, begin);
}
