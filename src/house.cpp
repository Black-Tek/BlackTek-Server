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

#include "house.h"
#include "iologindata.h"
#include "game.h"
#include "creaturecontainer.h"
#include "configmanager.h"
#include "console.h"

#include <fmt/format.h>

extern ConfigManager g_config;
extern Game g_game;

House::House(const uint32_t houseId) : id(houseId)
{
	std::pmr::polymorphic_allocator<Item> allocator(&g_game.getItemPool());
	transferContainerItem = std::allocate_shared<Item>(allocator, ITEM_LOCKER1);
	transferContainerItem->attachContainer(Item::items[ITEM_LOCKER1].maxItems, true, false, ContainerSubType::None);
}

void House::addTile(const TilePtr& tile)
{
	Zones::ZoneManager::SetWorldFlag(tile->getPosition(), Zones::ZoneFlag::Protection);
	houseTiles.push_back(tile);
}

void House::setOwner(uint32_t guid, bool updateDatabase/* = true*/, const PlayerPtr& player)
{
	if (updateDatabase and owner != guid)
	{
		Database& db = Database::getInstance();
		if (not db.executeQuery(fmt::format("UPDATE `houses` SET `owner` = {:d}, `bid` = 0, `bid_end` = 0, `last_bid` = 0, `highest_bidder` = 0  WHERE `id` = {:d}", guid, id)))
		{
			BlackTek::Console::Database::Error("House::setOwner: failed to update owner for house {}", id);
			return;
		}
	}

	if (isLoaded && owner == guid) {
		return;
	}

	isLoaded = true;

	if (owner != 0) {
		//send items to depot
		if (player) {
			transferToDepot(player);
		} else {
			transferToDepot();
		}

		for (const auto tile : houseTiles) {
			if (const auto creatures = tile->getCreatures()) {
				for (int32_t i = creatures->size(); --i >= 0;) {
					kickPlayer(nullptr, creatures->getList()[i]->getPlayer());
				}
			}
		}

		// Remove players from beds
		for (const auto bed : bedsList) {
			if (bed->getSleeper() != 0) {
				bed->wakeUp(nullptr);
			}
		}

		//clean access lists
		owner = 0;
		ownerAccountId = 0;
		setAccessList(SUBOWNER_LIST, "");
		setAccessList(GUEST_LIST, "");

		for (const auto door : doorSet) {
			door->setAccessList("");
		}
	} else {
		std::string strRentPeriod = asLowerCaseString(g_config.GetString(ConfigManager::HOUSE_RENT_PERIOD));
		time_t currentTime = time(nullptr);
		if (strRentPeriod == "yearly") {
			currentTime += 24 * 60 * 60 * 365;
		} else if (strRentPeriod == "monthly") {
			currentTime += 24 * 60 * 60 * 30;
		} else if (strRentPeriod == "weekly") {
			currentTime += 24 * 60 * 60 * 7;
		} else if (strRentPeriod == "daily") {
			currentTime += 24 * 60 * 60;
		} else {
			currentTime = 0;
		}

		paidUntil = currentTime;
	}

	rentWarnings = 0;

	if (guid != 0) {
		if (const std::string name = IOLoginData::getNameByGuid(guid); !name.empty()) {
			owner = guid;
			ownerName = name;
			ownerAccountId = IOLoginData::getAccountIdByPlayerName(name);
		}
	}

	updateDoorDescription();
}

void House::updateDoorDescription() const
{
	const int32_t housePrice = g_config.GetNumber(ConfigManager::HOUSE_PRICE);
	for (const auto& it : doorSet) {
		it->setSpecialDescription(fmt::format("It belongs to house '{:s}'. {:s} owns this house.{:s}", houseName, (owner != 0) ? ownerName : "Nobody", g_config.GetBoolean(ConfigManager::HOUSE_DOOR_SHOW_PRICE) && (housePrice != -1) && (owner == 0) ? fmt::format(" It costs {:d} gold coins.", (houseTiles.size() * housePrice)) : ""));
	}
}

AccessHouseLevel_t House::getHouseAccessLevel(const PlayerConstPtr& player) const
{
	if (!player) {
		return HOUSE_OWNER;
	}

	if (g_config.GetBoolean(ConfigManager::HOUSE_OWNED_BY_ACCOUNT)) {
		if (ownerAccountId == player->getAccount()) {
			return HOUSE_OWNER;
		}
	}

	if (player->hasFlag(PlayerFlag_CanEditHouses)) {
		return HOUSE_OWNER;
	}

	if (player->getGUID() == owner) {
		return HOUSE_OWNER;
	}

	if (subOwnerList.isInList(player)) {
		return HOUSE_SUBOWNER;
	}

	if (guestList.isInList(player)) {
		return HOUSE_GUEST;
	}

	return HOUSE_NOT_INVITED;
}

bool House::kickPlayer(const PlayerPtr& player, const PlayerPtr& target)
{
	if (!target) {
		return false;
	}

	if (!target->getTile()->isHouseTile() || target->getTile()->getHouse() != this) {
		return false;
	}

	if (getHouseAccessLevel(player) < getHouseAccessLevel(target) || target->hasFlag(PlayerFlag_CanEditHouses)) {
		return false;
	}

	Position oldPosition = target->getPosition();
	if (g_game.internalTeleport(target, getEntryPosition()) == RETURNVALUE_NOERROR) {
		g_game.addMagicEffect(oldPosition, CONST_ME_POFF);
		g_game.addMagicEffect(getEntryPosition(), CONST_ME_TELEPORT);
	}
	return true;
}

void House::setAccessList(const uint32_t listId, const std::string_view textlist)
{
	if (listId == GUEST_LIST) {
		guestList.parseList(textlist);
	} else if (listId == SUBOWNER_LIST) {
		subOwnerList.parseList(textlist);
	} else {
		if (const auto door = getDoorByNumber(listId)) {
			door->setAccessList(textlist);
		}

		// We do not have to kick anyone
		return;
	}

	//kick uninvited players
	for (const auto tile : houseTiles) {
		if (const auto creatures = tile->getCreatures()) {
			for (int32_t i = creatures->size(); --i >= 0;) {
				const auto player = creatures->getList()[i]->getPlayer();
				if (player && !isInvited(player)) {
					kickPlayer(nullptr, player);
				}
			}
		}
	}
}

bool House::transferToDepot() const
{
	if (townId == 0 || owner == 0) {
		return false;
	}

	bool transferred = false;
	if (const auto player = g_game.getPlayerByGUID(owner)) {
		transferred = transferToDepot(player);
	} else {
		const PlayerPtr tmpPlayer = std::make_shared<Player>(nullptr);
		if (!IOLoginData::loadPlayerById(tmpPlayer, owner)) {
			return false;
		}

		transferred = transferToDepot(tmpPlayer);
		IOLoginData::savePlayer(tmpPlayer);
	}
	return transferred;
}

bool House::transferToDepot(const PlayerPtr& player) const
{
	if (townId == 0 || owner == 0) {
		return false;
	}

	ItemList moveItemList;
	for (const auto tile : houseTiles) {
		if (const auto items = tile->getItemList()) {
			for (const auto item : *items) {
				if (item->isPickupable()) {
					moveItemList.push_back(item);
				} else {
					if (const auto container = item->getContainer()) {
						for (const auto containerItem : container->getItemList()) {
							moveItemList.push_back(containerItem);
						}
					}
				}
			}
		}
	}
	
	ItemPtr inbox = player->getInbox()->getOwner();
	bool transferredAll = true;
	for (const auto item : moveItemList)
	{
		const ReturnValue ret = g_game.internalMoveItem(item->getLocation(), { .containerItem = inbox }, INDEX_ANYWHERE, item, item->getItemCount(), std::nullopt, FLAG_NOLIMIT);

		if (ret != RETURNVALUE_NOERROR)
		{
			BlackTek::Console::Warn("House::transferToDepot: failed to move item {} out of house {} for owner {}: {}", item->getID(), id, owner, getReturnMessage(ret));
			transferredAll = false;
		}
	}
	return transferredAll;
}

bool House::getAccessList(const uint32_t listId, std::string& list) const
{
	if (listId == GUEST_LIST) {
		guestList.getList(list);
		return true;
	} else if (listId == SUBOWNER_LIST) {
		subOwnerList.getList(list);
		return true;
	}

	const auto door = getDoorByNumber(listId);
	if (!door) {
		return false;
	}

	return door->getAccessList(list);
}

bool House::isInvited(const PlayerConstPtr& player) const
{
	return getHouseAccessLevel(player) != HOUSE_NOT_INVITED;
}

void House::addDoor(const DoorPtr& door)
{
	doorSet.insert(door);
	door->setHouse(this);
	updateDoorDescription();
}

void House::removeDoor(const DoorPtr& door)
{
	if (const auto it = doorSet.find(door); it != doorSet.end()) {
		doorSet.erase(it);
	}
}

void House::addBed(const BedItemPtr& bed)
{
	bedsList.push_back(bed);
	bed->setHouse(this);
}

DoorPtr House::getDoorByNumber(const uint32_t doorId) const
{
	for (const auto door : doorSet) {
		if (door->getDoorId() == doorId) {
			return door;
		}
	}
	return nullptr;
}

DoorPtr House::getDoorByPosition(const Position& pos)
{
	for (const auto door : doorSet) {
		if (door->getPosition() == pos) {
			return door;
		}
	}
	return nullptr;
}

bool House::canEditAccessList(const uint32_t listId, const PlayerConstPtr& player) const
{
	switch (getHouseAccessLevel(player)) {
		case HOUSE_OWNER:
			return true;

		case HOUSE_SUBOWNER:
			return listId == GUEST_LIST;

		default:
			return false;
	}
}

HouseTransferItemPtr House::getTransferItem()
{
	if (transferItem != nullptr) {
		return nullptr;
	}

	transferItem = Item::createHouseTransferItem(this);
	transferContainerItem->getContainer()->addItemAt(0, transferItem);
	return transferItem;
}

void House::resetTransferItem()
{
	if (transferItem) {
		ItemPtr tmpItem = transferItem;
		transferItem = nullptr;
		transferContainerItem->getContainer()->removeItem(tmpItem, tmpItem->getItemCount());
		// g_game.ReleaseItem(tmpItem);
	}
}

bool House::executeTransfer(const HouseTransferItemPtr& item, const PlayerPtr& newOwner)
{
	if (transferItem != item) {
		return false;
	}

	setOwner(newOwner->getGUID());
	transferItem = nullptr;
	return true;
}

void AccessList::parseList(const std::string_view list)
{
	playerList.clear();
	guildRankList.clear();
	allowEveryone = false;
	this->list = list;
	if (list.empty()) {
		return;
	}

	std::istringstream listStream{ this->list };
	std::string line;

	uint16_t lineNo = 1;
	while (getline(listStream, line)) {
		if (++lineNo > 100) {
			break;
		}

		trimString(line);
		trim_left(line, '\t');
		trim_right(line, '\t');
		trimString(line);

		if (line.empty() || line.front() == '#' || line.length() > 100) {
			continue;
		}

		toLowerCaseString(line);

		if (const std::string::size_type at_pos = line.find("@"); at_pos != std::string::npos) {
			if (at_pos == 0) {
				std::string guildName = line.substr(1);
				trimString(guildName);
				trim_left(guildName, '\t');
				trim_right(guildName, '\t');
				trimString(guildName);
				if (not guildName.empty())
				{
					addGuild(guildName);
				}
			} else {
				std::string guildName = line.substr(0, at_pos);
				std::string rankName = line.substr(at_pos + 1);
				trimString(guildName);
				trim_left(guildName, '\t');
				trim_right(guildName, '\t');
				trimString(guildName);
				trimString(rankName);
				trim_left(rankName, '\t');
				trim_right(rankName, '\t');
				trimString(rankName);
				if (not guildName.empty() and not rankName.empty())
				{
					addGuildRank(guildName, rankName);
				}
			}
		} else if (line == "*") {
			allowEveryone = true;
		} else if (line.find("!") != std::string::npos || line.find("*") != std::string::npos || line.find("?") != std::string::npos) {
			continue; // regexp no longer supported
		} else {
			addPlayer(line);
		}
	}
}

void AccessList::addPlayer(const std::string& name)
{
	if (const auto player = g_game.getPlayerByName(name)) {
		playerList.insert(player->getGUID());
	} else {
		if (const uint32_t guid = IOLoginData::getGuidByName(name); guid != 0) {
			playerList.insert(guid);
		}
	}
}

namespace {

const Guild_ptr getGuildByName(const std::string& name)
{
	uint32_t guildId = IOGuild::getGuildIdByName(name);
	if (guildId == 0) {
		return nullptr;
	}

	if (const auto guild = g_game.getGuild(guildId)) {
		return guild;
	}

	return IOGuild::loadGuild(guildId);
}

}

void AccessList::addGuild(const std::string& name)
{
	if (const auto guild = getGuildByName(name)) {
		for (const auto rank : guild->getRanks()) {
			guildRankList.insert(rank->id);
		}
	}
}

void AccessList::addGuildRank(const std::string& name, const std::string& rankName)
{
	if (const auto guild = getGuildByName(name)) {
		if (const GuildRank_ptr rank = guild->getRankByName(rankName)) {
			guildRankList.insert(rank->id);
		}
	}
}

bool AccessList::isInList(const PlayerConstPtr& player) const
{
	if (allowEveryone) {
		return true;
	}

	auto playerIt = playerList.find(player->getGUID());
	if (playerIt != playerList.end()) {
		return true;
	}

	const GuildRank_ptr rank = player->getGuildRank();
	return rank && guildRankList.contains(rank->id);
}

void AccessList::getList(std::string& list) const
{
	list = this->list;
}

House* Houses::getHouseByPlayerId(const uint32_t playerId) const
{
	for (const auto& val : houseMap | std::views::values) {
		if (val->getOwner() == playerId) {
			return val;
		}
	}
	return nullptr;
}

bool Houses::loadHousesXML(const std::string& filename)
{
	pugi::xml_document doc;
	if (const pugi::xml_parse_result result = doc.load_file(filename.c_str()); !result) {
		printXMLError("Error - Houses::loadHousesXML", filename, result);
		return false;
	}

	for (auto houseNode : doc.child("houses").children()) {
		pugi::xml_attribute houseIdAttribute = houseNode.attribute("houseid");
		if (!houseIdAttribute) {
			return false;
		}

		const int32_t houseId = pugi::cast<int32_t>(houseIdAttribute.value());

		House* house = getHouse(houseId);
		if (!house) {
			std::cout << "Error: [Houses::loadHousesXML] Unknown house, id = " << houseId << std::endl;
			return false;
		}

		house->setName(houseNode.attribute("name").as_string());

		Position entryPos(
			pugi::cast<uint16_t>(houseNode.attribute("entryx").value()),
			pugi::cast<uint16_t>(houseNode.attribute("entryy").value()),
			pugi::cast<uint16_t>(houseNode.attribute("entryz").value())
		);
		if (entryPos.x == 0 && entryPos.y == 0 && entryPos.z == 0) {
			std::cout << "[Warning - Houses::loadHousesXML] House entry not set"
					    << " - Name: " << house->getName()
					    << " - House id: " << houseId << std::endl;
		}
		house->setEntryPos(entryPos);

		house->setRent(pugi::cast<uint32_t>(houseNode.attribute("rent").value()));
		house->setTownId(pugi::cast<uint32_t>(houseNode.attribute("townid").value()));

		house->setOwner(0, false);
	}
	return true;
}

void Houses::payHouses(const RentPeriod_t rentPeriod) const
{
	if (rentPeriod == RENTPERIOD_NEVER) {
		return;
	}

	time_t currentTime = time(nullptr);
	for (const auto& val : houseMap | std::views::values) {
		House* house = val;
		if (house->getOwner() == 0) {
			continue;
		}

		const uint32_t rent = house->getRent();
		if (rent == 0 || house->getPaidUntil() > currentTime) {
			continue;
		}

		const uint32_t ownerId = house->getOwner();
		const auto town = g_game.map.towns.getTown(house->getTownId());
		if (!town) {
			continue;
		}

		PlayerPtr player = std::make_shared<Player>(nullptr);
		if (not IOLoginData::loadPlayerById(player, ownerId))
		{
			BlackTek::Console::Error("Houses::payHouses: failed to load owner {} of house {} ({}), rent not collected and ownership left unchanged", ownerId, house->getId(), house->getName());
			continue;
		}

		if (player->getBankBalance() >= rent) {
			player->setBankBalance(player->getBankBalance() - rent);

			time_t paidUntil = currentTime;
			switch (rentPeriod) {
				case RENTPERIOD_DAILY:
					paidUntil += 24 * 60 * 60;
					break;
				case RENTPERIOD_WEEKLY:
					paidUntil += 24 * 60 * 60 * 7;
					break;
				case RENTPERIOD_MONTHLY:
					paidUntil += 24 * 60 * 60 * 30;
					break;
				case RENTPERIOD_YEARLY:
					paidUntil += 24 * 60 * 60 * 365;
					break;
				default:
					break;
			}

			house->setPaidUntil(paidUntil);
			house->setPayRentWarnings(0);
		} else {
			if (house->getPayRentWarnings() < 7) {
				int32_t daysLeft = 7 - house->getPayRentWarnings();

				auto letter = Item::CreateItem(ITEM_LETTER_STAMPED);
				std::string period;

				switch (rentPeriod) {
					case RENTPERIOD_DAILY:
						period = "daily";
						break;

					case RENTPERIOD_WEEKLY:
						period = "weekly";
						break;

					case RENTPERIOD_MONTHLY:
						period = "monthly";
						break;

					case RENTPERIOD_YEARLY:
						period = "annual";
						break;

					default:
						break;
				}

				letter->setText(fmt::format("Warning! \nThe {:s} rent of {:d} gold for your house \"{:s}\" is payable. Have it within {:d} days or you will lose this house.", period, house->getRent(), house->getName(), daysLeft));
				ItemPtr inbox = player->getInbox()->getOwner();
				g_game.internalAddItem({ .containerItem = inbox }, letter, INDEX_ANYWHERE, FLAG_NOLIMIT);
				house->setPayRentWarnings(house->getPayRentWarnings() + 1);
			} else {
				house->setOwner(0, true, player);
			}
		}

		IOLoginData::savePlayer(player);
	}
}
