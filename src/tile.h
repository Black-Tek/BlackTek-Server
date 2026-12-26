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

#ifndef FS_TILE_H
#define FS_TILE_H

#include "enums.h"
#include "item.h"
#include "tools.h"
#include "spectators.h"
#include "declarations.h"
#include "gamemodel.h"
#include "itemlocation.h"
#include "chunk.h"

#include <optional>

enum tileflags_t : uint32_t {
	TILESTATE_NONE = 0,

	TILESTATE_FLOORCHANGE_DOWN = 1 << 0,
	TILESTATE_FLOORCHANGE_NORTH = 1 << 1,
	TILESTATE_FLOORCHANGE_SOUTH = 1 << 2,
	TILESTATE_FLOORCHANGE_EAST = 1 << 3,
	TILESTATE_FLOORCHANGE_WEST = 1 << 4,
	TILESTATE_FLOORCHANGE_SOUTH_ALT = 1 << 5,
	TILESTATE_FLOORCHANGE_EAST_ALT = 1 << 6,
	TILESTATE_TELEPORT = 1 << 11,
	TILESTATE_MAGICFIELD = 1 << 12,
	TILESTATE_MAILBOX = 1 << 13,
	TILESTATE_TRASHHOLDER = 1 << 14,
	TILESTATE_BED = 1 << 15,
	TILESTATE_DEPOT = 1 << 16,
	TILESTATE_BLOCKSOLID = 1 << 17,
	TILESTATE_BLOCKPATH = 1 << 18,
	TILESTATE_IMMOVABLEBLOCKSOLID = 1 << 19,
	TILESTATE_IMMOVABLEBLOCKPATH = 1 << 20,
	TILESTATE_IMMOVABLENOFIELDBLOCKPATH = 1 << 21,
	TILESTATE_NOFIELDBLOCKPATH = 1 << 22,
	TILESTATE_SUPPORTS_HANGABLE = 1 << 23,

	TILESTATE_FLOORCHANGE = TILESTATE_FLOORCHANGE_DOWN | TILESTATE_FLOORCHANGE_NORTH | TILESTATE_FLOORCHANGE_SOUTH | TILESTATE_FLOORCHANGE_EAST | TILESTATE_FLOORCHANGE_WEST | TILESTATE_FLOORCHANGE_SOUTH_ALT | TILESTATE_FLOORCHANGE_EAST_ALT,
};

enum ZoneType_t {
	ZONE_PROTECTION,
	ZONE_NOPVP,
	ZONE_PVP,
	ZONE_NOLOGOUT,
	ZONE_NORMAL,
};

class TileItemVector : public ItemVector
{
	public:
		using ItemVector::begin;
		using ItemVector::end;
		using ItemVector::rbegin;
		using ItemVector::rend;
		using ItemVector::size;
		using ItemVector::clear;
		using ItemVector::at;
		using ItemVector::insert;
		using ItemVector::erase;
		using ItemVector::push_back;
		using ItemVector::value_type;
		using ItemVector::iterator;
		using ItemVector::const_iterator;
		using ItemVector::reverse_iterator;
		using ItemVector::const_reverse_iterator;
		using ItemVector::empty;

		iterator getBeginDownItem() {
			return begin();
		}
	
		const_iterator getBeginDownItem() const {
			return begin();
		}
	
		iterator getEndDownItem() {
			return begin() + downItemCount;
		}
	
		const_iterator getEndDownItem() const {
			return begin() + downItemCount;
		}
	
		iterator getBeginTopItem() {
			return getEndDownItem();
		}
	
		const_iterator getBeginTopItem() const {
			return getEndDownItem();
		}
	
		iterator getEndTopItem() {
			return end();
		}
	
		const_iterator getEndTopItem() const {
			return end();
		}

		uint32_t getTopItemCount() const {
			return size() - downItemCount;
		}
	
		uint32_t getDownItemCount() const {
			return downItemCount;
		}
	
		ItemPtr getTopTopItem() const {
			if (getTopItemCount() == 0) {
				return nullptr;
			}
			return *(getEndTopItem() - 1);
		}
	
		ItemPtr getTopDownItem() const {
			if (downItemCount == 0) {
				return nullptr;
			}
			return *getBeginDownItem();
		}
	
		void addDownItemCount(int32_t increment) {
			downItemCount += increment;
		}

	private:
		uint16_t downItemCount = 0;
};

class House;
class CreatureContainer;

class Tile : public SharedObject
{
	public:
		Tile(uint16_t x, uint16_t y, uint8_t z);
		Tile(uint16_t x, uint16_t y, uint8_t z, House* house);

		~Tile();

		// non-copyable
		Tile(const Tile&) = delete;
		Tile& operator=(const Tile&) = delete;

		TileItemsPtr getItemList() {
			return items;
		}

		TileItemsConstPtr getItemList() const {
			return items;
		}

		CreatureContainer* getCreatures() {
			return creatures.get();
		}

		const CreatureContainer* getCreatures() const {
			return creatures.get();
		}

		CreatureContainer& ensureCreatures();

		House* getHouse() const {
			return house;
		}

		int32_t getThrowRange() const
		{
			return 0;
		}

		bool isPushable() const
		{
			return false;
		}

		MagicFieldPtr getFieldItem() const;
		TeleportPtr getTeleportItem() const;
		TrashHolderPtr getTrashHolder() const;
		MailboxPtr getMailbox() const;
		BedItemPtr getBedItem() const;

		CreaturePtr getTopCreature() const;
		CreatureConstPtr getBottomCreature() const;
		CreaturePtr getTopVisibleCreature(const CreaturePtr creature) const;
		CreatureConstPtr getBottomVisibleCreature(const CreatureConstPtr& creature) const;
		ItemPtr getTopTopItem() const;
		ItemPtr getTopDownItem() const;
		bool isMoveableBlocking() const;
		BlackTek::GameModel getTopVisibleGameModel(const CreaturePtr& creature);
		ItemPtr getItemByTopOrder(int32_t topOrder);

		size_t getStackSize() const
		{
			size_t thingCount = getCreatureCount() + getItemCount();
			if (ground) {
				thingCount++;
			}
			return thingCount;
		}
	
		// If these return != 0 the associated vectors are guaranteed to exists
		size_t getCreatureCount() const;
		size_t getItemCount() const;
		uint32_t getTopItemCount() const;
		uint32_t getDownItemCount() const;

		bool hasProperty(ITEMPROPERTY prop) const {
			return (itemProperties >> static_cast<uint32_t>(prop)) & 1u;
		}

		bool hasProperty(const ItemPtr& exclude, ITEMPROPERTY prop) const;

		bool hasFlag(uint32_t flag) const {
			return hasBitSet(flag, flags);
		}

		uint32_t getFlags() const {
			return this->flags;
		}

		void setFlag(uint32_t flag) {
			this->flags |= flag;
		}

		void resetFlag(uint32_t flag) {
			this->flags &= ~flag;
		}

		[[nodiscard]] bool		hasZoneFlags(uint32_t mask) const noexcept	{ return (zone_flags & mask) != 0u; }
		[[nodiscard]] uint32_t	getZoneFlags() const noexcept				{ return zone_flags; }
		void					setZoneFlags(uint32_t mask) noexcept		{ zone_flags = mask; }
		void					addZoneFlags(uint32_t mask) noexcept		{ zone_flags |= mask; }

		[[nodiscard]] bool	hasSpawnOverlay() const noexcept		{ return has_spawn_overlay; }
		void				setHasSpawnOverlay(bool value) noexcept	{ has_spawn_overlay = value; }

		bool hasHeight(uint32_t n) const;

		std::string getDescription(int32_t lookDistance);

		int32_t getClientIndexOfCreature(const PlayerConstPtr& player, const CreatureConstPtr& creature) const;
		int32_t getStackposOfItem(const PlayerConstPtr& player, const ItemConstPtr& item) const;

		struct UniformStackIndex
		{
			int32_t index = -1;
			bool uniform = true;
		};

		UniformStackIndex getUniformClientIndexOfCreature(const CreatureConstPtr& creature) const;

		TilePtr resolveCreatureDestination(const CreaturePtr& creature, uint32_t& flags);

		ReturnValue canAddItem(const ItemPtr& item, uint32_t flags, const CreaturePtr& mover);
		ReturnValue checkAddCapacity(int32_t index, const ItemPtr& item, uint32_t count, uint32_t& acceptedCount, uint32_t flags);
		ReturnValue canRemoveItem(const ItemPtr& item, uint32_t count, uint32_t flags, CreaturePtr actor = nullptr);
		TilePtr resolveItemDestination(ItemPtr& destItem, uint32_t& flags);
		ReturnValue canEnter(PlayerPtr player, uint32_t flags);
		ReturnValue canEnter(MonsterPtr monster, uint32_t flags);
		ReturnValue canEnter(NpcPtr npc, uint32_t flags);

		SpectatorVec addItem(const ItemPtr& item);
		void addItemSilently(const ItemPtr& item);

		void updateItem(const ItemPtr& item, uint16_t itemId, uint32_t count);
		void replaceItem(uint32_t index, const ItemPtr& item);

		void removeItem(const ItemPtr& item, uint32_t count);
		bool hasCreature(CreaturePtr& creature);
		void removeCreature(CreaturePtr& creature);

		int32_t getItemStackIndex(const ItemConstPtr& item);
		int32_t getCreatureStackIndex(const CreatureConstPtr& creature) const;
		uint32_t getItemTypeCount(uint16_t itemId, int32_t subType = -1) const;
		BlackTek::GameModel getGameModelAt(size_t index);
		[[nodiscard]] std::optional<uint16_t> getItemIdAt(size_t index) const noexcept;

		void notifyItemAdded(const ItemPtr& item, const BlackTek::ItemLocation& oldLocation, int32_t index, NotifyLink link = LINK_OWNER);
		void notifyItemAdded(const ItemPtr& item, const BlackTek::ItemLocation& oldLocation, int32_t index, std::span<const CreaturePtr> spectators, NotifyLink link = LINK_OWNER);
		void notifyItemRemoved(const ItemPtr& item, const BlackTek::ItemLocation& newLocation, int32_t index, NotifyLink link = LINK_OWNER);
		void notifyItemRemoved(const ItemPtr& item, const BlackTek::ItemLocation& newLocation, int32_t index, std::span<const CreaturePtr> spectators, NotifyLink link = LINK_OWNER);

		void notifyCreatureAdded(const CreaturePtr& creature, const TilePtr& oldTile);
		void notifyCreatureAdded(const CreaturePtr& creature, const TilePtr& oldTile, std::span<const CreaturePtr> spectators);
		void notifyCreatureRemoved(const CreaturePtr& creature, const TilePtr& newTile);
		void notifyCreatureRemoved(const CreaturePtr& creature, const TilePtr& newTile, std::span<const CreaturePtr> spectators);

		const Position& getPosition() const
		{
			return tilePos;
		}

		BlackTek::World::ChunkHandle getOwningChunk() const
		{
			return owning_chunk;
		}

		void setOwningChunk(BlackTek::World::ChunkHandle chunk)
		{
			owning_chunk = chunk;
		}

		bool isRemoved() const
		{
			return false;
		}

		bool isHouseTile() {
			return house != nullptr;
		}

		ItemPtr getUseItem(int32_t index);

		ItemPtr getGround() const {
			return ground;
		}

		TilePtr getTile()
		{
			return static_shared_this<Tile>();
		}

		TileConstPtr getTile() const
		{
			return static_shared_this<Tile>();
		}
	
		void setGround(const ItemPtr& item) {
			ground = item;
		}

		void updateHouse(const ItemPtr& item);

	private:
        TilePtr resolveFloorChangeDestination(uint32_t& flags);

		void onAddTileItem(const ItemPtr& item, std::span<const CreaturePtr> spectators);
		void onUpdateTileItem(const ItemPtr& oldItem, const ItemType& oldType, const ItemPtr& newItem, const ItemType& newType, std::span<const CreaturePtr> spectators);
		void onRemoveTileItem(std::span<const CreaturePtr> spectators, const std::vector<int32_t>& oldStackPosVector, const ItemPtr& item);
		void onUpdateTile(std::span<const CreaturePtr> spectators);
		void removeItem(const ItemPtr& item, uint32_t count, std::span<const CreaturePtr> spectators);
		void applyItemProperties(const ItemConstPtr& item);
		void recalculateItemProperties(const ItemPtr& exclude) noexcept;
		void setTileFlags(const ItemConstPtr& item);
		void resetTileFlags(const ItemPtr& item);
		void syncChunkFlags();

		House*								house = nullptr;
		ItemPtr								ground = nullptr;
		Position							tilePos;
		bool								has_spawn_overlay = false;
		BlackTek::World::ChunkHandle		owning_chunk;
		uint32_t							flags = 0;
		uint32_t							itemProperties = 0;
		uint32_t							zone_flags = 0;
		TileItemsPtr						items;
		std::unique_ptr<CreatureContainer>	creatures;
};
#endif
