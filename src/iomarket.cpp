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

#include "iomarket.h"

#include "configmanager.h"
#include "databasetasks.h"
#include "iologindata.h"
#include "game.h"
#include "scheduler.h"

#include <fmt/format.h>
#include <limits>

extern ConfigManager g_config;
extern Game g_game;

MarketOfferList IOMarket::getActiveOffers(MarketAction_t action, uint16_t itemId)
{
	MarketOfferList offerList;

	DBResult_ptr result = Database::getInstance().storeQuery(fmt::format("SELECT `id`, `amount`, `price`, `created`, `anonymous`, (SELECT `name` FROM `players` WHERE `id` = `player_id`) AS `player_name` FROM `market_offers` WHERE `sale` = {:d} AND `itemtype` = {:d}", Titan::to_underlying(action), itemId));
	if (!result) {
		return offerList;
	}

	const int32_t marketOfferDuration = g_config.GetNumber(ConfigManager::MARKET_OFFER_DURATION);

	do {
		MarketOffer offer;
		offer.amount = result->getNumber<uint16_t>("amount");
		offer.price = result->getNumber<uint32_t>("price");
		offer.timestamp = result->getNumber<uint32_t>("created") + marketOfferDuration;
		offer.counter = result->getNumber<uint32_t>("id") & 0xFFFF;
		offer.itemId = itemId;
		if (result->getNumber<uint16_t>("anonymous") == 0) {
			offer.playerName = result->getString("player_name");
		} else {
			offer.playerName = "Anonymous";
		}
		offerList.push_back(offer);
	} while (result->next());
	return offerList;
}

MarketOfferList IOMarket::getOwnOffers(MarketAction_t action, uint32_t playerId)
{
	MarketOfferList offerList;

	const int32_t marketOfferDuration = g_config.GetNumber(ConfigManager::MARKET_OFFER_DURATION);

	DBResult_ptr result = Database::getInstance().storeQuery(fmt::format("SELECT `id`, `amount`, `price`, `created`, `itemtype` FROM `market_offers` WHERE `player_id` = {:d} AND `sale` = {:d}", playerId, Titan::to_underlying(action)));
	if (!result) {
		return offerList;
	}

	do {
		MarketOffer offer;
		offer.amount = result->getNumber<uint16_t>("amount");
		offer.price = result->getNumber<uint32_t>("price");
		offer.timestamp = result->getNumber<uint32_t>("created") + marketOfferDuration;
		offer.counter = result->getNumber<uint32_t>("id") & 0xFFFF;
		offer.itemId = result->getNumber<uint16_t>("itemtype");
		offerList.push_back(offer);
	} while (result->next());
	return offerList;
}

HistoryMarketOfferList IOMarket::getOwnHistory(MarketAction_t action, uint32_t playerId)
{
	HistoryMarketOfferList offerList;

	DBResult_ptr result = Database::getInstance().storeQuery(fmt::format("SELECT `itemtype`, `amount`, `price`, `expires_at`, `state` FROM `market_history` WHERE `player_id` = {:d} AND `sale` = {:d}", playerId, Titan::to_underlying(action)));
	if (!result) {
		return offerList;
	}

	do {
		HistoryMarketOffer offer;
		offer.itemId = result->getNumber<uint16_t>("itemtype");
		offer.amount = result->getNumber<uint16_t>("amount");
		offer.price = result->getNumber<uint32_t>("price");
		offer.timestamp = result->getNumber<uint32_t>("expires_at");

		MarketOfferState_t offerState = static_cast<MarketOfferState_t>(result->getNumber<uint16_t>("state"));
		if (offerState == OFFERSTATE_ACCEPTEDEX) {
			offerState = OFFERSTATE_ACCEPTED;
		}

		offer.state = offerState;

		offerList.push_back(offer);
	} while (result->next());
	return offerList;
}

void IOMarket::processExpiredOffers(const DBResult_ptr& result, bool)
{
	if (!result) {
		return;
	}

	do {
		const auto archived = IOMarket::archiveOfferToHistory(result->getNumber<uint32_t>("id"), OFFERSTATE_EXPIRED);
		if (not archived)
		{
			continue;
		}

		const uint32_t playerId = archived->playerId;
		const uint16_t amount = archived->amount;
		if (archived->action == MARKETACTION_SELL)
		{
			const ItemType& itemType = Item::items[archived->itemId];
			if (itemType.getID() == 0) {
				continue;
			}

			auto player = g_game.getPlayerByGUID(playerId);
			if (!player) {
				player = std::make_shared<Player>(nullptr);
				if (!IOLoginData::loadPlayerById(player, playerId)) {
					continue;
				}
			}

			if (itemType.stackable) {
				uint16_t tmpAmount = amount;
				while (tmpAmount > 0) {
					uint16_t stackCount = std::min<uint16_t>(100, tmpAmount);
					auto item = Item::CreateItem(itemType.getID(), stackCount);
					if (ItemPtr inbox = player->getInbox()->getOwner(); g_game.internalAddItem({ .containerItem = inbox }, item, INDEX_ANYWHERE, FLAG_NOLIMIT) != RETURNVALUE_NOERROR)
					{
						break;
					}

					tmpAmount -= stackCount;
				}
			} else {
				int32_t subType;
				if (itemType.charges != 0) {
					subType = itemType.charges;
				} else {
					subType = -1;
				}

				for (uint16_t i = 0; i < amount; ++i) {
					auto item = Item::CreateItem(itemType.getID(), subType);
					if (ItemPtr inbox = player->getInbox()->getOwner(); g_game.internalAddItem({ .containerItem = inbox }, item, INDEX_ANYWHERE, FLAG_NOLIMIT) != RETURNVALUE_NOERROR)
					{
						break;
					}
				}
			}

			if (player->isOffline()) {
				IOLoginData::savePlayer(player);
			}
		}
		else
		{
			const uint64_t totalPrice = static_cast<uint64_t>(archived->price) * amount;

			if (const auto player = g_game.getPlayerByGUID(playerId)) {
				const uint64_t currentBalance = player->getBankBalance();
				const uint64_t newBalance = (totalPrice > std::numeric_limits<uint64_t>::max() - currentBalance)
					? std::numeric_limits<uint64_t>::max()
					: (currentBalance + totalPrice);
				player->setBankBalance(newBalance);
			} else {
				Database& db = Database::getInstance();
				DBTransaction transaction;
				if (transaction.begin())
				{
					if (const auto balanceResult = db.storeQuery(fmt::format("SELECT `balance` FROM `players` WHERE `id` = {:d} FOR UPDATE", playerId)))
					{
						const uint64_t currentBalance = balanceResult->getNumber<uint64_t>("balance");
						const uint64_t newBalance = (totalPrice > std::numeric_limits<uint64_t>::max() - currentBalance)
							? std::numeric_limits<uint64_t>::max()
							: (currentBalance + totalPrice);
						if (db.executeQuery(fmt::format("UPDATE `players` SET `balance` = {:d} WHERE `id` = {:d}", newBalance, playerId)))
						{
							transaction.commit();
						}
					}
				}
			}
		}
	} while (result->next());
}

void IOMarket::checkExpiredOffers()
{
	const time_t lastExpireDate = time(nullptr) - g_config.GetNumber(ConfigManager::MARKET_OFFER_DURATION);

	g_databaseTasks.addTask(fmt::format("SELECT `id`, `amount`, `price`, `itemtype`, `player_id`, `sale` FROM `market_offers` WHERE `created` <= {:d}", lastExpireDate), IOMarket::processExpiredOffers, true);

	int32_t checkExpiredMarketOffersEachMinutes = g_config.GetNumber(ConfigManager::CHECK_EXPIRED_MARKET_OFFERS_EACH_MINUTES);
	if (checkExpiredMarketOffersEachMinutes <= 0) {
		return;
	}

	static auto nextTick = std::chrono::steady_clock::now();
	g_scheduler.addEvent(createSchedulerTask(BlackTek::NextResyncDelay(nextTick, checkExpiredMarketOffersEachMinutes * 60 * 1000), &IOMarket::checkExpiredOffers));
}

uint32_t IOMarket::getPlayerOfferCount(uint32_t playerId)
{
	DBResult_ptr result = Database::getInstance().storeQuery(fmt::format("SELECT COUNT(*) AS `count` FROM `market_offers` WHERE `player_id` = {:d}", playerId));
	if (!result) {
		return 0;
	}
	return result->getNumber<int32_t>("count");
}

MarketOfferEx IOMarket::getOfferByCounter(uint32_t timestamp, uint16_t counter)
{
	MarketOfferEx offer;

	const int32_t created = timestamp - g_config.GetNumber(ConfigManager::MARKET_OFFER_DURATION);

	DBResult_ptr result = Database::getInstance().storeQuery(fmt::format("SELECT `id`, `sale`, `itemtype`, `amount`, `created`, `price`, `player_id`, `anonymous`, (SELECT `name` FROM `players` WHERE `id` = `player_id`) AS `player_name` FROM `market_offers` WHERE `created` = {:d} AND (`id` & 65535) = {:d} LIMIT 1", created, counter));
	if (!result) {
		offer.id = 0;
		offer.playerId = 0;
		return offer;
	}

	offer.id = result->getNumber<uint32_t>("id");
	offer.type = static_cast<MarketAction_t>(result->getNumber<uint16_t>("sale"));
	offer.amount = result->getNumber<uint16_t>("amount");
	offer.counter = result->getNumber<uint32_t>("id") & 0xFFFF;
	offer.timestamp = result->getNumber<uint32_t>("created");
	offer.price = result->getNumber<uint32_t>("price");
	offer.itemId = result->getNumber<uint16_t>("itemtype");
	offer.playerId = result->getNumber<uint32_t>("player_id");
	if (result->getNumber<uint16_t>("anonymous") == 0) {
		offer.playerName = result->getString("player_name");
	} else {
		offer.playerName = "Anonymous";
	}
	return offer;
}

bool IOMarket::createOffer(uint32_t playerId, MarketAction_t action, uint32_t itemId, uint16_t amount, uint32_t price, bool anonymous)
{
	return Database::getInstance().executeQuery(fmt::format("INSERT INTO `market_offers` (`player_id`, `sale`, `itemtype`, `amount`, `price`, `created`, `anonymous`) VALUES ({:d}, {:d}, {:d}, {:d}, {:d}, {:d}, {:d})", playerId, Titan::to_underlying(action), itemId, amount, price, time(nullptr), anonymous));
}

bool IOMarket::acceptOffer(uint32_t offerId, uint16_t amount)
{
	return Database::getInstance().executeQuery(fmt::format("UPDATE `market_offers` SET `amount` = `amount` - {:d} WHERE `id` = {:d}", amount, offerId));
}

bool IOMarket::deleteOffer(uint32_t offerId)
{
	return Database::getInstance().executeQuery(fmt::format("DELETE FROM `market_offers` WHERE `id` = {:d}", offerId));
}

bool IOMarket::appendHistory(uint32_t playerId, MarketAction_t action, uint16_t itemId, uint16_t amount, uint32_t price, time_t timestamp, MarketOfferState_t state)
{
	return Database::getInstance().executeQuery(fmt::format("INSERT INTO `market_history` (`player_id`, `sale`, `itemtype`, `amount`, `price`, `expires_at`, `inserted`, `state`) VALUES ({:d}, {:d}, {:d}, {:d}, {:d}, {:d}, {:d}, {:d})", playerId, Titan::to_underlying(action), itemId, amount, price, timestamp, time(nullptr), Titan::to_underlying(state)));
}

bool IOMarket::SettleAcceptedOffer(const MarketOfferEx& offer, uint32_t acceptingPlayerId, uint16_t amount, std::optional<uint64_t> sellerBalance)
{
	if (amount == 0 or amount > offer.amount)
		return false;

	DBTransaction transaction;
	if (not transaction.begin())
		return false;
	auto& db = Database::getInstance();
	const auto lockedOffer = db.storeQuery(fmt::format("SELECT `player_id`, `sale`, `itemtype`, `amount`, `price`, `created` FROM `market_offers` WHERE `id` = {:d} FOR UPDATE", offer.id));
	if (not lockedOffer
		or lockedOffer->getNumber<uint32_t>("player_id") != offer.playerId
		or lockedOffer->getNumber<uint16_t>("sale") != offer.type
		or lockedOffer->getNumber<uint16_t>("itemtype") != offer.itemId
		or lockedOffer->getNumber<uint16_t>("amount") != offer.amount
		or lockedOffer->getNumber<uint32_t>("price") != offer.price
		or lockedOffer->getNumber<uint32_t>("created") != offer.timestamp)
		return false;

	const uint32_t sellerId = offer.type == MARKETACTION_BUY ? acceptingPlayerId : offer.playerId;
	const auto seller = db.storeQuery(fmt::format("SELECT `balance` FROM `players` WHERE `id` = {:d} FOR UPDATE", sellerId));
	if (not seller)
		return false;
	const uint64_t balance = sellerBalance.value_or(seller->getNumber<uint64_t>("balance"));
	const uint64_t totalPrice = static_cast<uint64_t>(offer.price) * amount;
	if (totalPrice > std::numeric_limits<uint64_t>::max() - balance)
		return false;

	const time_t expiresAt = static_cast<time_t>(offer.timestamp) + g_config.GetNumber(ConfigManager::MARKET_OFFER_DURATION);
	const auto acceptingAction = offer.type == MARKETACTION_BUY ? MARKETACTION_SELL : MARKETACTION_BUY;
	if (not appendHistory(acceptingPlayerId, acceptingAction, offer.itemId, amount, offer.price, expiresAt, OFFERSTATE_ACCEPTEDEX)
		or not appendHistory(offer.playerId, offer.type, offer.itemId, amount, offer.price, expiresAt, OFFERSTATE_ACCEPTED)
		or not (amount == offer.amount ? deleteOffer(offer.id) : acceptOffer(offer.id, amount))
		or not db.executeQuery(fmt::format("UPDATE `players` SET `balance` = {:d} WHERE `id` = {:d}", balance + totalPrice, sellerId)))
		return false;

	return transaction.commit();
}

std::optional<IOMarket::ArchivedOffer> IOMarket::archiveOfferToHistory(uint32_t offerId, MarketOfferState_t state)
{
	const int32_t marketOfferDuration = g_config.GetNumber(ConfigManager::MARKET_OFFER_DURATION);

	Database& db = Database::getInstance();

	DBTransaction transaction;
	if (not transaction.begin())
		return std::nullopt;
	DBResult_ptr result = db.storeQuery(fmt::format("SELECT `player_id`, `sale`, `itemtype`, `amount`, `price`, `created` FROM `market_offers` WHERE `id` = {:d} FOR UPDATE", offerId));
	if (not result)
	{
		return std::nullopt;
	}

	const ArchivedOffer archived
	{
		.playerId	= result->getNumber<uint32_t>("player_id"),
		.action		= static_cast<MarketAction_t>(result->getNumber<uint16_t>("sale")),
		.itemId		= result->getNumber<uint16_t>("itemtype"),
		.amount		= result->getNumber<uint16_t>("amount"),
		.price		= result->getNumber<uint32_t>("price"),
	};
	const uint32_t created = result->getNumber<uint32_t>("created");

	if (not db.executeQuery(fmt::format("DELETE FROM `market_offers` WHERE `id` = {:d}", offerId)))
	{
		return std::nullopt;
	}

	if (not appendHistory(archived.playerId, archived.action, archived.itemId, archived.amount, archived.price, created + marketOfferDuration, state))
		return std::nullopt;

	if (not transaction.commit())
		return std::nullopt;

	return archived;
}

bool IOMarket::moveOfferToHistory(uint32_t offerId, MarketOfferState_t state)
{
	return archiveOfferToHistory(offerId, state).has_value();
}

void IOMarket::updateStatistics()
{
	DBResult_ptr result = Database::getInstance().storeQuery(fmt::format("SELECT `sale` AS `sale`, `itemtype` AS `itemtype`, COUNT(`price`) AS `num`, MIN(`price`) AS `min`, MAX(`price`) AS `max`, SUM(`price`) AS `sum` FROM `market_history` WHERE `state` = {:d} GROUP BY `itemtype`, `sale`", Titan::to_underlying(OFFERSTATE_ACCEPTED)));
	if (!result) {
		return;
	}

	do {
		MarketStatistics* statistics;
		if (result->getNumber<uint16_t>("sale") == MARKETACTION_BUY) {
			statistics = &purchaseStatistics[result->getNumber<uint16_t>("itemtype")];
		} else {
			statistics = &saleStatistics[result->getNumber<uint16_t>("itemtype")];
		}

		statistics->numTransactions = result->getNumber<uint32_t>("num");
		statistics->lowestPrice = result->getNumber<uint32_t>("min");
		statistics->totalPrice = result->getNumber<uint64_t>("sum");
		statistics->highestPrice = result->getNumber<uint32_t>("max");
	} while (result->next());
}

MarketStatistics* IOMarket::getPurchaseStatistics(uint16_t itemId)
{
	auto it = purchaseStatistics.find(itemId);
	if (it == purchaseStatistics.end()) {
		return nullptr;
	}
	return &it->second;
}

MarketStatistics* IOMarket::getSaleStatistics(uint16_t itemId)
{
	auto it = saleStatistics.find(itemId);
	if (it == saleStatistics.end()) {
		return nullptr;
	}
	return &it->second;
}
