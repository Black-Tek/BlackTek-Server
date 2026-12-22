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
#include "tools.h"
#include "chat.h"
#include "combat.h"
#include "configmanager.h"
#include "creatureevent.h"
#include "events.h"
#include "game.h"
#include "iologindata.h"
#include "monster.h"
#include "itemevents.h"
#include "scheduler.h"
#include "player.h"
#include "spells.h"
#include "accountmanager.h"
#include "party.h"

extern ConfigManager g_config;
extern Game g_game;
extern Chat* g_chat;
extern Vocations g_vocations;
extern ItemEvents* g_itemEvents;
extern CreatureEvents* g_creatureEvents;
extern Events* g_events;

MuteCountMap Player::muteCountMap;

uint32_t Player::playerAutoID = 0x10000000;

int32_t Player::getStepSpeed() const
{
	const int32_t minSpeed = g_config.GetNumber(ConfigManager::PLAYER_MIN_SPEED);
	const int32_t maxSpeed = g_config.GetNumber(ConfigManager::PLAYER_MAX_SPEED);
	return std::max<int32_t>(minSpeed, std::min<int32_t>(maxSpeed, getSpeed()));
}

void Player::updateBaseSpeed()
{
	if (not hasFlag(PlayerFlag_SetMaxSpeed)) {
		const int32_t speedPerLevel = g_config.GetNumber(ConfigManager::PLAYER_SPEED_PER_LEVEL);
		baseSpeed = vocation->getBaseSpeed() + (speedPerLevel * (level - 1));
	} else {
		baseSpeed = g_config.GetNumber(ConfigManager::PLAYER_MAX_SPEED);
	}
}

// Stuff needed for combat situations

using RawArea = std::vector<uint32_t>;
using RawAreaVec = std::vector<RawArea>;
using DeflectionEffectMap = gtl::flat_hash_map<int, RawAreaVec>;
using DeflectAreaMap = gtl::flat_hash_map<Direction, const DeflectionEffectMap>;

static const DeflectionEffectMap _StandardDeflectionMap = DeflectionEffectMap{
		{1, {{0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 3, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0}}},

		{2, {{0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 1, 3, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0},
			 {0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 3, 1, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0},
			 {0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 1, 2, 1, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0}}},

		{3, {{0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 1, 3, 1, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0}}},

		{4, {{0, 0, 0, 0, 0,
			  0, 0, 1, 0, 0,
			  0, 1, 3, 1, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0},
			 {0, 0, 0, 0, 0,
			  0, 1, 1, 1, 0,
			  0, 0, 3, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0}}},

		{5, {{0, 0, 0, 0, 0,
			  1, 0, 0, 0, 1,
			  0, 1, 3, 1, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0},
			 {0, 0, 1, 0, 0,
			  0, 0, 1, 0, 0,
			  0, 1, 3, 1, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0},
			 {0, 0, 1, 0, 0,
			  0, 1, 1, 1, 0,
			  0, 0, 3, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0}}},

		{6, {{0, 0, 0, 0, 0,
			  1, 0, 1, 0, 1,
			  0, 1, 3, 1, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0},
			 {0, 1, 0, 1, 0,
			  0, 0, 1, 0, 0,
			  0, 1, 3, 1, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0},
			 {0, 0, 0, 0, 0,
			  0, 0, 1, 0, 0,
			  0, 1, 3, 1, 0,
			  1, 0, 0, 0, 1,
			  0, 0, 0, 0, 0},
			 {0, 0, 0, 0, 0,
			  0, 1, 1, 1, 0,
			  0, 1, 3, 1, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0}}}
};


static const DeflectionEffectMap _DiagonalDeflectionMap = DeflectionEffectMap{
	{1,  {{0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 3, 0, 0,
			  0, 0, 0, 0, 0,
			  0, 0, 0, 0, 0}}},
		{2, { // Double Diagonal
			{0, 0, 0, 0, 0,
			 0, 0, 1, 0, 0,
			 0, 0, 3, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 3, 0, 0,
			 0, 0, 1, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 1, 0, 0, 0,
			 0, 0, 3, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 2, 1, 0,
			 0, 0, 1, 0, 0,
			 0, 0, 0, 0, 0}
		}},
		{3, { // Triple Diagonal
			{0, 0, 0, 0, 0,
			 0, 0, 1, 0, 0,
			 0, 1, 3, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 0, 0, 1, 0,
			 0, 0, 3, 0, 0,
			 0, 1, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 3, 1, 0,
			 0, 0, 1, 0, 0,
			 0, 0, 0, 0, 0}
		}},
		{4, { // Quad Diagonal
			{0, 0, 0, 0, 0,
			 0, 1, 1, 0, 0,
			 0, 1, 3, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 1, 0, 1, 0,
			 0, 0, 3, 0, 0,
			 0, 1, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{1, 0, 0, 0, 0,
			 0, 1, 1, 0, 0,
			 0, 1, 2, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0}
		}},
		{5, { // Quint Diagonal
			{0, 0, 1, 0, 0,
			 0, 0, 1, 0, 0,
			 1, 1, 3, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 0, 1, 1, 0,
			 0, 1, 3, 0, 0,
			 0, 1, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 1, 0, 0,
			 0, 1, 1, 0, 0,
			 1, 1, 2, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0}
		}},
		{6, { // Sext Diagonal
			{0, 0, 1, 0, 0,
			 0, 1, 1, 0, 0,
			 1, 1, 3, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 1, 1, 1, 0,
			 0, 1, 3, 0, 0,
			 0, 1, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{1, 0, 0, 0, 0,
			 0, 1, 1, 1, 0,
			 0, 1, 2, 0, 0,
			 0, 1, 0, 0, 0,
			 0, 0, 0, 0, 0}
		}}
};

static const DeflectAreaMap DeflectAreas = DeflectAreaMap{
	{DIRECTION_NORTH, _StandardDeflectionMap},
	{DIRECTION_SOUTH, _StandardDeflectionMap},
	{DIRECTION_WEST, _StandardDeflectionMap},
	{DIRECTION_EAST, _StandardDeflectionMap},
	{DIRECTION_NORTHWEST, _DiagonalDeflectionMap},
	{DIRECTION_NORTHEAST, _DiagonalDeflectionMap},
	{DIRECTION_SOUTHWEST, _DiagonalDeflectionMap},
	{DIRECTION_SOUTHEAST, _DiagonalDeflectionMap},
};

gtl::flat_hash_map<int, RawAreaVec> deflectionAreas = {
	{1, {{0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 3, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0}}},

	{2, {{0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 1, 3, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0},
		 {0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 3, 1, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0},
		 {0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 1, 2, 1, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0}}},

	{3, {{0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 1, 3, 1, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0}}},

	{4, {{0, 0, 0, 0, 0,
		  0, 0, 1, 0, 0,
		  0, 1, 3, 1, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0},
		 {0, 0, 0, 0, 0,
		  0, 1, 1, 1, 0,
		  0, 0, 3, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0}}},

	{5, {{0, 0, 0, 0, 0,
		  1, 0, 0, 0, 1,
		  0, 1, 3, 1, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0},
		 {0, 0, 1, 0, 0,
		  0, 0, 1, 0, 0,
		  0, 1, 3, 1, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0},
		 {0, 0, 1, 0, 0,
		  0, 1, 1, 1, 0,
		  0, 0, 3, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0}}},

	{6, {{0, 0, 0, 0, 0,
		  1, 0, 1, 0, 1,
		  0, 1, 3, 1, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0},
		 {0, 1, 0, 1, 0,
		  0, 0, 1, 0, 0,
		  0, 1, 3, 1, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0},
		 {0, 0, 0, 0, 0,
		  0, 0, 1, 0, 0,
		  0, 1, 3, 1, 0,
		  0, 1, 0, 1, 0,
		  0, 0, 0, 0, 0},
		 {0, 0, 0, 0, 0,
		  0, 1, 1, 1, 0,
		  0, 1, 3, 1, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0}}}
};

gtl::flat_hash_map<int, RawAreaVec> deflectionDiagonalAreas = {
	{1,  {{0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 3, 0, 0,
		  0, 0, 0, 0, 0,
		  0, 0, 0, 0, 0}}},
	{2, { // Double Diagonal
		{0, 0, 0, 0, 0,
		 0, 0, 0, 0, 0,
		 0, 0, 3, 0, 0,
		 0, 0, 1, 0, 0,
		 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0,
		 0, 0, 1, 0, 0,
		 0, 0, 3, 0, 0,
		 0, 0, 0, 0, 0,
		 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0,
		 0, 0, 0, 0, 0,
		 0, 0, 2, 1, 0,
		 0, 0, 1, 0, 0,
		 0, 0, 0, 0, 0}
	}},
	{3, { // Triple Diagonal
		{0, 0, 0, 0, 0,
		 0, 0, 0, 0, 0,
		 0, 0, 3, 0, 0,
		 0, 0, 0, 0, 0,
		 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0,
		 0, 0, 0, 0, 0,
		 0, 0, 3, 1, 0,
		 0, 0, 1, 1, 0,
		 0, 0, 0, 0, 0}
	}},
	{4, { // Quad Diagonal
		{0, 0, 0, 0, 0,
		 0, 1, 1, 0, 0,
		 0, 1, 3, 0, 0,
		 0, 0, 0, 0, 0,
		 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0,
		 0, 1, 0, 0, 0,
		 0, 0, 3, 1, 0,
		 0, 0, 1, 0, 0,
		 0, 0, 0, 0, 0}
	}},
	{5, { // Quint Diagonal
		{0, 0, 1, 0, 0,
		 0, 0, 1, 0, 0,
		 1, 1, 3, 0, 0,
		 0, 0, 0, 0, 0,
		 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0,
		 0, 0, 1, 1, 0,
		 0, 1, 3, 0, 0,
		 0, 1, 0, 0, 0,
		 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0,
		 0, 0, 0, 1, 0,
		 0, 0, 3, 1, 0,
		 0, 1, 1, 0, 0,
		 0, 0, 0, 0, 0}
	}},
	{6, { // Sext Diagonal
		{0, 0, 1, 0, 0,
		 0, 1, 1, 0, 0,
		 1, 1, 3, 0, 0,
		 0, 0, 0, 0, 0,
		 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0,
		 0, 0, 1, 1, 0,
		 0, 1, 3, 0, 0,
		 0, 1, 0, 0, 0,
		 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0,
		 0, 0, 0, 1, 0,
		 0, 0, 3, 1, 0,
		 0, 1, 1, 0, 0,
		 0, 0, 0, 0, 0}
	}}
};



// double Diagonal
RawAreaVec DeflectDiagonal2xAreas = {
	{
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 3, 0, 0,
		0, 0, 1, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 1, 0, 0,
		0, 0, 3, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 2, 1, 0,
		0, 0, 1, 0, 0,
		0, 0, 0, 0, 0
	},
};

// triple Diagonal
RawAreaVec DeflectDiagonal3xAreas = {
	{
		0, 0, 0, 0, 0,
		0, 0, 1, 0, 0,
		0, 1, 3, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 3, 1, 0,
		0, 0, 1, 0, 0,
		0, 0, 0, 0, 0
	}
};

// quad Diagonal
RawAreaVec DeflectDiagonal4xAreas = {
	{
		0, 0, 0, 0, 0,
		0, 1, 1, 0, 0,
		0, 1, 3, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 1, 0, 0, 0,
		0, 0, 3, 1, 0,
		0, 0, 1, 0, 0,
		0, 0, 0, 0, 0
	}
};

// quint Diagonal
RawAreaVec DeflectDiagonal5xAreas = {
	{
		0, 0, 1, 0, 0,
		0, 0, 1, 0, 0,
		1, 1, 3, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 1, 1, 0,
		0, 1, 3, 0, 0,
		0, 1, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 0, 1, 0,
		0, 0, 3, 1, 0,
		0, 1, 1, 0, 0,
		0, 0, 0, 0, 0
	}
};

// sext Diagonal
RawAreaVec DeflectDiagonal6xAreas = {
	{
		0, 0, 1, 0, 0,
		0, 1, 1, 0, 0,
		1, 1, 3, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 1, 1, 0,
		0, 1, 3, 0, 0,
		0, 1, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 0, 1, 0,
		0, 0, 3, 1, 0,
		0, 1, 1, 0, 0,
		0, 0, 0, 0, 0
	}
};


// single
RawArea Deflect1xArea = {
	0, 0, 0, 0, 0,
	0, 0, 0, 0, 0,
	0, 0, 3, 0, 0,
	0, 0, 0, 0, 0,
	0, 0, 0, 0, 0
};

// doubles
RawAreaVec Deflect2xAreas = {
	{
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0,
		0, 1, 3, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 3, 1, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0,
		0, 1, 2, 1, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},
};


// triple
RawArea Deflect3xArea = {
	0, 0, 0, 0, 0,
	0, 0, 0, 0, 0,
	0, 1, 3, 1, 0,
	0, 0, 0, 0, 0,
	0, 0, 0, 0, 0
};



// quad
RawAreaVec Deflect4xAreas = {
	{
		0, 0, 0, 0, 0,
		0, 0, 1, 0, 0,
		0, 1, 3, 1, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 1, 1, 1, 0,
		0, 0, 3, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	}
};



// quint (5's)
RawAreaVec Deflect5xAreas = {
	{
		0, 0, 0, 0, 0,
		1, 0, 0, 0, 1,
		0, 1, 3, 1, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 1, 0, 0,
		0, 0, 1, 0, 0,
		0, 1, 3, 1, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 1, 0, 0,
		0, 1, 1, 1, 0,
		0, 0, 3, 0, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	}
};


// sext (6's)
RawAreaVec Deflect6xAreas = {
	{
		0, 0, 0, 0, 0,
		1, 0, 1, 0, 1,
		0, 1, 3, 1, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 1, 0, 1, 0,
		0, 0, 1, 0, 0,
		0, 1, 3, 1, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 0, 1, 0, 0,
		0, 1, 3, 1, 0,
		0, 1, 0, 1, 0,
		0, 0, 0, 0, 0
	},

	{
		0, 0, 0, 0, 0,
		0, 1, 1, 1, 0,
		0, 1, 3, 1, 0,
		0, 0, 0, 0, 0,
		0, 0, 0, 0, 0
	}
};



static std::vector<uint32_t> GetDeflectArea(uint32_t targets) {
	switch (targets) {
	case 1:
		return Deflect1xArea;
	case 2:
		return Deflect2xAreas[uniform_random(0, Deflect2xAreas.size() - 1)];
	case 3:
		return Deflect3xArea;
	case 4:
		return Deflect4xAreas[uniform_random(0, Deflect4xAreas.size() - 1)];
	case 5:
		return Deflect5xAreas[uniform_random(0, Deflect5xAreas.size() - 1)];
	default:
		return Deflect6xAreas[uniform_random(0, Deflect6xAreas.size() - 1)];
	}
}

static std::vector<uint32_t> GetDiaganolDeflectArea(uint32_t targets) {
	switch (targets) {
	case 1:
		return Deflect1xArea;
	case 2:
		return DeflectDiagonal2xAreas[uniform_random(0, DeflectDiagonal2xAreas.size() - 1)];
	case 3:
		return DeflectDiagonal3xAreas[uniform_random(0, DeflectDiagonal3xAreas.size() - 1)];
	case 4:
		return DeflectDiagonal4xAreas[uniform_random(0, DeflectDiagonal4xAreas.size() - 1)];
	case 5:
		return DeflectDiagonal5xAreas[uniform_random(0, DeflectDiagonal5xAreas.size() - 1)];
	default:
		return DeflectDiagonal6xAreas[uniform_random(0, DeflectDiagonal6xAreas.size() - 1)];
	}
}


namespace {

ContainerPtr CreateSystemContainer(uint16_t itemId, uint16_t size, bool unlocked, bool pagination, ContainerSubType subtype)
{
	std::pmr::polymorphic_allocator<Item> allocator(&g_game.getItemPool());
	auto item = std::allocate_shared<Item>(allocator, itemId);
	item->attachContainer(size, unlocked, pagination, subtype);
	return item->getContainer();
}

}

Player::Player(ProtocolGame_ptr p) :
	lastPing(OTSYS_TIME()), lastPong(lastPing), client(std::move(p)),
	inbox(CreateSystemContainer(ITEM_INBOX, 30, false, true, ContainerSubType::Inbox)),
	storeInbox(CreateSystemContainer(ITEM_STORE_INBOX, 20, true, true, ContainerSubType::StoreInbox))
{
	creature_subtype = CreatureSubType::Player;
}

Player::~Player()
{
	for (const auto& item : inventory) {
		if (item) {
			item->clearParent();
		}
	}

	if (depotLocker) {
		depotLocker->removeInbox(inbox->getOwner());
	}

	storeInbox->getOwner()->clearParent();

	setWriteItem(nullptr);
	setEditHouse(nullptr);
	setNextWalkActionTask(nullptr);
}

bool Player::setVocation(const uint16_t vocId)
{
	const auto& voc = g_vocations.getVocation(vocId);
	if (!voc) {
		return false;
	}
	vocation = voc;
	
	// todo, add custom skills to player if they don't have them already
	// if they do have them, compare multiplier, difficculty, and threshold
	// decide if that should be updated or not...

	updateRegeneration();
	setBaseSpeed(voc->getBaseSpeed());
	updateBaseSpeed();
	g_game.changeSpeed(this->getPlayer(), 0);
	return true;
}

bool Player::isPushable() const
{
	if (hasFlag(PlayerFlag_CannotBePushed)) {
		return false;
	}
	return Creature::isPushable();
}

std::string Player::getDescription(const int32_t lookDistance)
{
	std::ostringstream s;

	if (lookDistance == -1) {
		s << "yourself.";

		if (group->access) {
			s << " You are " << group->name << '.';
		} else if (vocation->getId() != VOCATION_NONE) {
			s << " You are " << vocation->getVocDescription() << '.';
		} else {
			s << " You have no vocation.";
		}
	} else {
		s << name;
		if (!group->access) {
			s << " (Level " << level << ')';
		}
		s << '.';

		if (sex == PLAYERSEX_FEMALE) {
			s << " She";
		} else {
			s << " He";
		}

		if (group->access) {
			s << " is " << group->name << '.';
		} else if (vocation->getId() != VOCATION_NONE) {
			s << " is " << vocation->getVocDescription() << '.';
		} else {
			s << " has no vocation.";
		}
	}

	if (party > 0) {
		if (lookDistance == -1) {
			s << " Your party has ";
		} else if (sex == PLAYERSEX_FEMALE) {
			s << " She is in a party with ";
		} else {
			s << " He is in a party with ";
		}

		size_t memberCount = getParty()->getMemberCount() + 1;
		if (memberCount == 1) {
			s << "1 member and ";
		} else {
			s << memberCount << " members and ";
		}

		size_t invitationCount = getParty()->getInvitationCount();
		if (invitationCount == 1) {
			s << "1 pending invitation.";
		} else {
			s << invitationCount << " pending invitations.";
		}
	}

	if (!guild || !guildRank) {
		return s.str();
	}

	if (lookDistance == -1) {
		s << " You are ";
	} else if (sex == PLAYERSEX_FEMALE) {
		s << " She is ";
	} else {
		s << " He is ";
	}

	s << guildRank->name << " of the " << guild->getName();
	if (!guildNick.empty()) {
		s << " (" << guildNick << ')';
	}

	size_t memberCount = guild->getMemberCount();
	if (memberCount == 1) {
		s << ", which has 1 member, " << guild->getMembersOnline().size() << " of them online.";
	} else {
		s << ", which has " << memberCount << " members, " << guild->getMembersOnline().size() << " of them online.";
	}
	return s.str();
}

ItemPtr Player::getInventoryItem(const slots_t slot) const
{
	if (slot < CONST_SLOT_FIRST || slot > CONST_SLOT_LAST) {
		return nullptr;
	}
	return inventory[slot];
}

ItemPtr Player::getInventoryItem(const uint32_t slot) const
{
	if (slot < CONST_SLOT_FIRST || slot > CONST_SLOT_LAST) {
		return nullptr;
	}
	return inventory[slot];
}

const ItemPtr& Player::getInventoryItemRef(const slots_t slot) const noexcept
{
	static const ItemPtr empty;
	if (slot < CONST_SLOT_FIRST or slot > CONST_SLOT_LAST)
		return empty;

	return inventory[slot];
}

bool Player::isInventorySlot(const slots_t slot)
{
	return slot >= CONST_SLOT_FIRST && slot <= CONST_SLOT_LAST;
}	

void Player::addConditionSuppressions(const uint32_t conditions)
{
	conditionSuppressions |= conditions;
}

void Player::removeConditionSuppressions(const uint32_t conditions)
{
	conditionSuppressions &= ~conditions;
}

ItemPtr Player::getWeapon(const slots_t slot, const bool ignoreAmmo) const
{
	auto item = inventory[slot];
	if (!item) {
		return nullptr;
	}

	WeaponType_t weaponType = item->getWeaponType();
	if (weaponType == WEAPON_NONE || weaponType == WEAPON_SHIELD || weaponType == WEAPON_AMMO || weaponType == WEAPON_QUIVER) {
		return nullptr;
	}

	if (!ignoreAmmo && weaponType == WEAPON_DISTANCE) {
		const ItemType& itemType = Item::items[item->getID()];
		if (itemType.ammoType != AMMO_NONE) {
			const auto& ammoItem = inventory[CONST_SLOT_AMMO];
			if (!ammoItem || ammoItem->getAmmoType() != itemType.ammoType) {
				// no ammo item was found, search for quiver instead
				const auto& quiver = inventory[CONST_SLOT_RIGHT] ? inventory[CONST_SLOT_RIGHT]->getContainer() : nullptr;
				if (not quiver or quiver->getOwner()->getWeaponType() != WEAPON_QUIVER)
				{
					// no quiver equipped
					return nullptr;
				}

				for (ContainerIterator containerItem = quiver->iterator(); containerItem.hasNext();
					containerItem.advance()) {
					if (itemType.ammoType == (*containerItem)->getAmmoType()) {
						if (g_itemEvents->hasWeaponBehavior(*containerItem) and g_itemEvents->ammoCheck(*containerItem, this->getPlayer())) {
							return *containerItem;
						}
					}
				}

				// no valid ammo was found in quiver
				return nullptr;
			}
			item = ammoItem;
		}
	}
	return item;
}

ItemPtr Player::getWeapon(bool ignoreAmmo/* = false*/) const
{
	if (const auto& leftHandItem = getWeapon(CONST_SLOT_LEFT, ignoreAmmo)) {
		return leftHandItem;
	}
	
	if (const auto& rightHandItem = getWeapon(CONST_SLOT_RIGHT, ignoreAmmo)) {
		return rightHandItem;
	}
	return nullptr;
}

WeaponType_t Player::getWeaponType() const
{
	const auto& item = getWeapon();
	if (!item) {
		return WEAPON_NONE;
	}
	return item->getWeaponType();
}

int32_t Player::getWeaponSkill(const ItemConstPtr& item) const
{
	if (!item) {
		return getSkillLevel(SKILL_FIST);
	}

	int32_t attackSkill;

	const WeaponType_t weaponType = item->getWeaponType();
	switch (weaponType) {
		case WEAPON_SWORD: {
			attackSkill = getSkillLevel(SKILL_SWORD);
			break;
		}

		case WEAPON_CLUB: {
			attackSkill = getSkillLevel(SKILL_CLUB);
			break;
		}

		case WEAPON_AXE: {
			attackSkill = getSkillLevel(SKILL_AXE);
			break;
		}

		case WEAPON_DISTANCE: {
			attackSkill = getSkillLevel(SKILL_DISTANCE);
			break;
		}

		default: {
			attackSkill = 0;
			break;
		}
	}
	return attackSkill;
}

int32_t Player::getArmor() const
{
	int32_t armor = 0;

	static constexpr slots_t armorSlots[] = {CONST_SLOT_HEAD, CONST_SLOT_NECKLACE, CONST_SLOT_ARMOR, CONST_SLOT_LEGS, CONST_SLOT_FEET, CONST_SLOT_RING};
	for (slots_t slot : armorSlots) {
		if (const auto& inventoryItem = inventory[slot]) {
			armor += inventoryItem->getArmor();
		}
	}
	return static_cast<int32_t>(armor * vocation->armorMultiplier);
}

int32_t Player::getDefense() const
{
	int32_t defenseSkill = getSkillLevel(SKILL_FIST);
	int32_t defenseValue = 7;

	ItemPtr leftHand = getInventoryItem(CONST_SLOT_LEFT);
	ItemPtr rightHand = getInventoryItem(CONST_SLOT_RIGHT);
	ItemPtr shield;
	ItemPtr weapon;

	// We aren't going to waste precious CPU cycles or memory trying to determine which item
	// has highest defense if you happen to have two shields, two quivers, or a shield
	// and a quiver in each hand... in this case we are just gonna end up using left hand
	// So if this is something that concerns you, you can go back to looping and using switches
	// and storing variables to keep track of highest defense and do the math and all that yourself.
	if (leftHand and (leftHand->getWeaponType() == WEAPON_SHIELD or leftHand->getWeaponType() == WEAPON_QUIVER))
	{
		shield = leftHand;
		if (rightHand)
		{
			weapon = rightHand;
		}
	}
	else if (rightHand and (rightHand->getWeaponType() == WEAPON_SHIELD or rightHand->getWeaponType() == WEAPON_QUIVER))
	{
		shield = rightHand;
		if (leftHand)
		{
			weapon = leftHand;
		}
	}
	else 
	{
		if (rightHand and rightHand->getWeaponType() != WEAPON_SHIELD and rightHand->getWeaponType() != WEAPON_QUIVER)
		{
			weapon = rightHand;
		} 
		else if (leftHand and leftHand->getWeaponType() != WEAPON_SHIELD and leftHand->getWeaponType() != WEAPON_QUIVER)
		{
			weapon = leftHand;
		}
	}
	
	if (weapon) {
		defenseValue = weapon->getDefense() + weapon->getExtraDefense();
		defenseSkill = getWeaponSkill(weapon);
	}

	if (shield) {
		defenseValue = weapon != nullptr ? shield->getDefense() + weapon->getExtraDefense() : shield->getDefense();
		defenseSkill = getSkillLevel(SKILL_SHIELD);
	}

	if (defenseSkill == 0) {
		switch (fightMode) {
			case FIGHTMODE_ATTACK:
			case FIGHTMODE_BALANCED:
				return 1;

			case FIGHTMODE_DEFENSE:
				return 2;
		}
	}

	return (defenseSkill / 4. + 2.23) * defenseValue * 0.15 * getDefenseFactor() * vocation->defenseMultiplier;
}

uint32_t Player::getAttackSpeed() const
{
	const auto& weapon = getWeapon(true);
	if (!weapon || weapon->getAttackSpeed() == 0) {
		return vocation->getAttackSpeed();
	}

	return weapon->getAttackSpeed();
}

float Player::getAttackFactor() const
{
	switch (fightMode) {
		case FIGHTMODE_ATTACK: return 1.0f;
		case FIGHTMODE_BALANCED: return 1.2f;
		case FIGHTMODE_DEFENSE: return 2.0f;
		default: return 1.0f;
	}
}

float Player::getDefenseFactor() const
{
	switch (fightMode) {
		case FIGHTMODE_ATTACK: return (OTSYS_TIME() - lastAttack) < getAttackSpeed() ? 0.5f : 1.0f;
		case FIGHTMODE_BALANCED: return (OTSYS_TIME() - lastAttack) < getAttackSpeed() ? 0.75f : 1.0f;
		case FIGHTMODE_DEFENSE: return 1.0f;
		default: return 1.0f;
	}
}

uint16_t Player::getClientIcons() const
{
	uint16_t icons = 0;
	for (const auto& condition : conditions) {
		if (!isSuppress(condition->getType())) {
			icons |= condition->getIcons();
		}
	}

	if (pzLocked) {
		icons |= ICON_REDSWORDS;
	}

	if (tile.lock() and Zones::ZoneManager::HasWorldFlag(tile.lock()->getPosition(), Zones::ZoneFlag::Protection))
	{
		icons |= ICON_PIGEON;

		// Don't show ICON_SWORDS if player is in protection zone.
		icons &= ~ICON_SWORDS;
	}

	// Game client debugs with 10 or more icons
	// so let's prevent that from happening.
	std::bitset<20> icon_bitset(static_cast<uint64_t>(icons));
	for (size_t pos = 0, bits_set = icon_bitset.count(); bits_set >= 10; ++pos) {
		if (icon_bitset[pos]) {
			icon_bitset.reset(pos);
			--bits_set;
		}
	}
	return icon_bitset.to_ulong();
}

void Player::updateInventoryWeight()
{
	if (hasFlag(PlayerFlag_HasInfiniteCapacity)) {
		return;
	}

	inventoryWeight = 0;
	for (int i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; ++i) {
		if (const auto& item = inventory[i]) {
			inventoryWeight += item->getWeight();
		}
	}

	if (const auto& storeInbox = getStoreInbox()) {
		inventoryWeight += storeInbox->getOwner()->getWeight();
	}
}

void Player::addSkillAdvance(skills_t skill, uint64_t count)
{
	if (static_cast<size_t>(skill) > SKILL_LAST)
	{
		return;
	}

	uint64_t currReqTries = vocation->getReqSkillTries(skill, skills[skill].level);
	uint64_t nextReqTries = vocation->getReqSkillTries(skill, skills[skill].level + 1);
	if (currReqTries >= nextReqTries) {
		//player has reached max skill
		return;
	}

	g_events->eventPlayerOnGainSkillTries(this->getPlayer(), skill, count);
	if (count == 0) {
		return;
	}

	bool sendUpdateSkills = false;
	while ((skills[skill].tries + count) >= nextReqTries) {
		count -= nextReqTries - skills[skill].tries;
		skills[skill].level++;
		skills[skill].tries = 0;
		skills[skill].percent = 0;

		sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You advanced to {:s} level {:d}.", getSkillName(skill), skills[skill].level));

		g_creatureEvents->playerAdvance(this->getPlayer(), skill, (skills[skill].level - 1), skills[skill].level);

		sendUpdateSkills = true;
		currReqTries = nextReqTries;
		nextReqTries = vocation->getReqSkillTries(skill, skills[skill].level + 1);
		if (currReqTries >= nextReqTries) {
			count = 0;
			break;
		}
	}

	skills[skill].tries += count;

	uint32_t newPercent;
	if (nextReqTries > currReqTries) {
		newPercent = Player::getPercentLevel(skills[skill].tries, nextReqTries);
	} else {
		newPercent = 0;
	}

	if (skills[skill].percent != newPercent) {
		skills[skill].percent = newPercent;
		sendUpdateSkills = true;
	}

	if (sendUpdateSkills) {
		sendSkills();
	}
}

void Player::removeSkillTries(const skills_t skill, uint64_t count, const bool notify/* = false*/)
{
	if (static_cast<size_t>(skill) > SKILL_LAST)
	{
		return;
	}

	uint16_t oldLevel = skills[skill].level;
	uint8_t oldPercent = skills[skill].percent;

	while (count > skills[skill].tries) {
		count -= skills[skill].tries;

		if (skills[skill].level <= MINIMUM_SKILL_LEVEL) {
			skills[skill].level = MINIMUM_SKILL_LEVEL;
			skills[skill].tries = 0;
			count = 0;
			break;
		}

		skills[skill].tries = vocation->getReqSkillTries(skill, skills[skill].level);
		skills[skill].level--;
	}

	skills[skill].tries = (count >= skills[skill].tries) ? 0 : (skills[skill].tries - count);
	skills[skill].percent = Player::getPercentLevel(skills[skill].tries, vocation->getReqSkillTries(skill, skills[skill].level + 1));

	if (notify) {
		bool sendUpdateSkills = false;
		if (oldLevel != skills[skill].level) {
			sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You were downgraded to {:s} level {:d}.", getSkillName(skill), skills[skill].level));
			sendUpdateSkills = true;
		}

		if (sendUpdateSkills || oldPercent != skills[skill].percent) {
			sendSkills();
		}
	}
}

void Player::setVarStats(const stats_t stat, const int32_t modifier)
{
	varStats[stat] += modifier;

	switch (stat) {
		case STAT_MAXHITPOINTS: {
			if (getHealth() > getMaxHealth()) {
				Creature::changeHealth(getMaxHealth() - getHealth());
			} else {
				g_game.addCreatureHealth(this->getPlayer());
			}
			break;
		}

		case STAT_MAXMANAPOINTS: {
			if (getMana() > getMaxMana()) {
				changeMana(getMaxMana() - getMana());
			}
			break;
		}

		default: {
			break;
		}
	}
}

int32_t Player::getDefaultStats(const stats_t stat) const
{
	switch (stat) {
		case STAT_MAXHITPOINTS: return healthMax;
		case STAT_MAXMANAPOINTS: return manaMax;
		case STAT_MAGICPOINTS: return getBaseMagicLevel();
		default: return 0;
	}
}

void Player::addContainer(const uint8_t cid, const ContainerPtr& container)
{
	if (cid > 0xF)
		return;

	auto& oc = getOpenContainers();

	if (const auto& it = oc.find(cid); it != oc.end())
	{
		OpenContainer& openContainer = it->second;
		openContainer.container = container;
		openContainer.index = 0;
	}
	else
	{
		OpenContainer openContainer;
		openContainer.container = container;
		openContainer.index = 0;
		oc[cid] = openContainer;
	}
}

void Player::closeContainer(const uint8_t cid)
{
	if (not openContainers)
		return;

	const auto& it = openContainers->find(cid);

	if (it == openContainers->end())
		return;

	OpenContainer openContainer = it->second;
	ContainerPtr container = openContainer.container;
	openContainers->erase(it);
}

void Player::setContainerIndex(const uint8_t cid, const uint16_t index)
{
	if (not openContainers)
		return;

	const auto& it = openContainers->find(cid);

	if (it == openContainers->end())
		return;

	it->second.index = index;
}

ContainerPtr Player::getContainerByID(const uint8_t cid)
{
	if (not openContainers)
		return nullptr;

	const auto& it = openContainers->find(cid);

	if (it == openContainers->end())
		return nullptr;

	return it->second.container;
}

int8_t Player::getContainerID(const ContainerConstPtr& container) const
{
	if (not openContainers)
		return -1;

	for (const auto& it : *openContainers)
	{
		if (it.second.container == container)
			return it.first;
	}
	return -1;
}

uint16_t Player::getContainerIndex(const uint8_t cid) const
{
	if (not openContainers)
		return 0;

	const auto& it = openContainers->find(cid);

	if (it == openContainers->end())
		return 0;

	return it->second.index;
}

void Player::autoOpenContainers()
{
    std::vector<std::pair<uint8_t, ContainerPtr>> openContainersList;
    openContainersList.reserve(8);

    for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; i++)
    {
        auto& item = inventory[i];
        if (not item)
        {
            continue;
        }

        auto itemContainer = item->getContainer();
        if (itemContainer)
        {

            uint8_t cid = item->getIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER);
            if (cid > 0)
            {
                openContainersList.emplace_back(cid, itemContainer);
            }

            for (ContainerIterator it = itemContainer->iterator(); it.hasNext(); it.advance())
            {
                auto subContainer = (*it)->getContainer();
                if (subContainer)
                {
                    uint8_t subcid = (*it)->getIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER);
                    if (subcid > 0)
                    {
                        openContainersList.emplace_back(subcid, subContainer);
                    }
                }
            }
        }
    }

    std::sort(openContainersList.begin(), openContainersList.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    for (auto& it : openContainersList)
    {
        addContainer(it.first - 1, it.second);
        onSendContainer(it.second);
        it.second->getOwner()->setIntAttr(ITEM_ATTRIBUTE_OPENCONTAINER, 0);
    }
}

bool Player::canOpenCorpse(const uint32_t ownerId) const
{
	return getID() == ownerId or (party > 0 and getParty()->canOpenCorpse(ownerId));
}

uint16_t Player::getLookCorpse() const
{
	if (sex == PLAYERSEX_FEMALE) {
		return ITEM_FEMALE_CORPSE;
	} else {
		return ITEM_MALE_CORPSE;
	}
}

void Player::addStorageValue(const uint32_t key, const int32_t value, const bool isLogin/* = false*/)
{
	if (IS_IN_KEYRANGE(key, RESERVED_RANGE)) {
		if (IS_IN_KEYRANGE(key, OUTFITS_RANGE)) {
			getOutfits().emplace_back(
				value >> 16,
				value & 0xFF
			);
			return;
		} else if (IS_IN_KEYRANGE(key, MOUNTS_RANGE)) {
			// do nothing
		} else {
			std::cout << "Warning: unknown reserved key: " << key << " player: " << getName() << std::endl;
			return;
		}
	}

	if (value != -1) {
		int32_t oldValue;
		getStorageValue(key, oldValue);

		storageMap[key] = value;

		if (!isLogin) {
			auto currentFrameTime = g_dispatcher.getDispatcherCycle();
			if (lastQuestlogUpdate != currentFrameTime && g_game.quests.isQuestStorage(key, value, oldValue)) {
				lastQuestlogUpdate = currentFrameTime;
				sendTextMessage(MESSAGE_EVENT_ADVANCE, "Your questlog has been updated.");
			}
		}
	} else {
        auto it = storageMap.find(key);
        if (it != storageMap.end()) {
            storageMap.erase(it);
        }
    }
}

bool Player::getStorageValue(const uint32_t key, int32_t& value) const
{
	const auto it = storageMap.find(key);
	if (it == storageMap.end()) {
		value = -1;
		return false;
	}

	value = it->second;
	return true;
}

bool Player::canSee(const Position& pos) const
{
	if (!client) {
		return false;
	}
	return client->canSee(pos);
}

bool Player::canSeeCreature(const CreatureConstPtr& creature) const
{
	if (creature == getCreature()) {
		return true;
	}

	if (creature->isInGhostMode() && !canSeeGhostMode(creature)) {
		return false;
	}

	if (!creature->getPlayer() && !canSeeInvisibility() && creature->isInvisible()) {
		return false;
	}

	return true;
}

bool Player::canSeeGhostMode(const CreatureConstPtr&) const
{
	return group->access;
}

bool Player::canWalkthrough(const CreatureConstPtr& creature) const
{
	if (group->access || creature->isInGhostMode() || (g_config.GetBoolean(ConfigManager::ALLOW_WALKTHROUGH) && creature->getPlayer() && creature->getPlayer()->isAccessPlayer())) {
		return true;
	}

	const auto& player = creature->getPlayer();
	if (!player || !g_config.GetBoolean(ConfigManager::ALLOW_WALKTHROUGH)) {
		return false;
	}

	const auto& playerTile = player->getTile();
	if (not playerTile or (not Zones::ZoneManager::HasWorldFlag(playerTile->getPosition(), Zones::ZoneFlag::Protection) && player->getLevel() > static_cast<uint32_t>(g_config.GetNumber(ConfigManager::PROTECTION_LEVEL))))
		return false;

	const auto& playerTileGround = playerTile->getGround();
	if (!playerTileGround || !playerTileGround->hasWalkStack()) {
		return false;
	}

	auto thisPlayer = std::static_pointer_cast<Player>(std::const_pointer_cast<SharedObject>(shared_from_this()));
	if ((OTSYS_TIME() - lastWalkthroughAttempt) > 2000) {
		thisPlayer->setLastWalkthroughAttempt(OTSYS_TIME());
		return false;
	}

	if (creature->getPosition() != lastWalkthroughPosition) {
		thisPlayer->setLastWalkthroughPosition(creature->getPosition());
		return false;
	}

	thisPlayer->setLastWalkthroughPosition(creature->getPosition());
	return true;
}

bool Player::canWalkthroughEx(const CreatureConstPtr& creature) const
{
	if (group->access) {
		return true;
	}

	const auto& player = creature->getPlayer();
	if (!player || !g_config.GetBoolean(ConfigManager::ALLOW_WALKTHROUGH)) {
		return false;
	}

	const auto& playerTile = player->getTile();
	return playerTile and (Zones::ZoneManager::HasWorldFlag(playerTile->getPosition(), Zones::ZoneFlag::Protection) or player->getLevel() <= static_cast<uint32_t>(g_config.GetNumber(ConfigManager::PROTECTION_LEVEL)));
}

void Player::onReceiveMail() const
{
	if (isNearDepotBox()) {
		sendTextMessage(MESSAGE_EVENT_ADVANCE, "New mail has arrived.");
	}
}

bool Player::isNearDepotBox() const
{
	const Position& pos = getPosition();
	for (int32_t cx = -NOTIFY_DEPOT_BOX_RANGE; cx <= NOTIFY_DEPOT_BOX_RANGE; ++cx) {
		for (int32_t cy = -NOTIFY_DEPOT_BOX_RANGE; cy <= NOTIFY_DEPOT_BOX_RANGE; ++cy) {
			const auto& tile = g_game.map.getTile(pos.x + cx, pos.y + cy, pos.z);
			if (!tile) {
				continue;
			}

			if (tile->hasFlag(TILESTATE_DEPOT)) {
				return true;
			}
		}
	}
	return false;
}

ContainerPtr Player::getDepotChest(uint32_t depotId, const bool autoCreate)
{
	if (depotChests)
	{
		auto it = depotChests->find(depotId);

		if (it != depotChests->end())
			return it->second;
	}

	if (not autoCreate)
		return nullptr;

	uint16_t depotItemId = getDepotBoxId(depotId);

	if (depotItemId == 0)
		return nullptr;

	auto it = getDepotChests().emplace(depotId, CreateSystemContainer(depotItemId, Item::items[depotItemId].maxItems, true, true, ContainerSubType::DepotChest)).first;
	it->second->setMaxDepotItems(getMaxDepotItems());
	return it->second;
}

ContainerPtr& Player::getDepotLocker()
{
	if (!depotLocker) {
		depotLocker = CreateSystemContainer(ITEM_LOCKER1, Item::items[ITEM_LOCKER1].maxItems, true, false, ContainerSubType::DepotLocker);
		depotLocker->addItemSilently(Item::CreateItem(ITEM_MARKET));
		depotLocker->addItemSilently(inbox->getOwner());
		if (const ContainerPtr depotChest = CreateSystemContainer(ITEM_DEPOT, Item::items[ITEM_DEPOT].maxItems, true, false, ContainerSubType::DepotLocker))
		{
			// adding in reverse to align them from first to last
			for (int16_t depotId = depotChest->capacity(); depotId >= 0; --depotId) {
				if (ContainerPtr box = getDepotChest(depotId, true))
				{
					depotChest->addItemSilently(box->getOwner());
				}
			}

			depotLocker->addItemSilently(depotChest->getOwner());
		}
	}
	return depotLocker;
}

uint32_t Player::getDepotItemCount()
{
	uint32_t counter = 0;

	const auto& locker = getDepotLocker();
	if (not locker)
	{
		return 0;
	}

	for (const auto& lockerItem : locker->getItemList())
	{
		const auto subContainer = lockerItem->getContainer();
		if (not subContainer or not subContainer->isDepotChest())
		{
			continue;
		}

		for (ContainerIterator it = subContainer->iterator(); it.hasNext(); it.advance())
		{
			const auto item = *it;
			if (const auto itemContainer = item->getContainer();
				itemContainer and (itemContainer->isDepotChest() or itemContainer->isDepotLocker() or itemContainer->isInbox() or itemContainer->isStoreInbox()))
			{
				continue;
			}
			if (item->getID() == ITEM_MARKET)
			{
				continue;
			}
			++counter;
		}
	}
	return counter;
}

ContainerPtr& Player::getRewardChest()
{
	if (!rewardChest) {
		rewardChest = CreateSystemContainer(ITEM_REWARD_CHEST, Item::items[ITEM_REWARD_CHEST].maxItems, true, true, ContainerSubType::RewardChest);
	}
	return rewardChest;
}

void Player::sendCancelMessage(ReturnValue message) const
{
	sendCancelMessage(getReturnMessage(message));
}

void Player::sendStats()
{
	if (client) {
		client->sendStats();
		lastStatsTrainingTime = getOfflineTrainingTime() / 60 / 1000;
	}
}

void Player::sendPing()
{
	int64_t timeNow = OTSYS_TIME();

	bool hasLostConnection = false;

	if ((timeNow - lastPing) >= 5000)
	{
		lastPing = timeNow;

		if (client)
			client->sendPing();

		else
			hasLostConnection = true;
	}

	int64_t noPongTime = timeNow - lastPong;

	if ((hasLostConnection or noPongTime >= 7000) and getAttackedCreature() and getAttackedCreature()->getPlayer())
		setAttackedCreature(nullptr);

	int32_t noPongKickTime = vocation->getNoPongKickTime();

	if (pzLocked and noPongKickTime < 60000)
		noPongKickTime = 60000;

	if (noPongTime >= noPongKickTime) 
	{
		if (isConnecting or Zones::ZoneManager::HasWorldFlag(getPosition(), Zones::ZoneFlag::NoLogout))
			return;

		if (not g_creatureEvents->playerLogout(this->getPlayer()))
			return;

		if (client)
			client->logout(true, true);

		g_game.removeCreature(this->getPlayer(), true);
	}
}

ItemPtr Player::getWriteItem(uint32_t& windowTextId, uint16_t& maxWriteLen)
{
	windowTextId = this->windowTextId;
	maxWriteLen = this->maxWriteLen;
	return writeItem;
}

void Player::setWriteItem(const ItemPtr& item, uint16_t maxWriteLen /*= 0*/)
{
	windowTextId++;
	if (item) {
		writeItem = item;
		this->maxWriteLen = maxWriteLen;
	} else {
		writeItem = nullptr;
		this->maxWriteLen = 0;
	}
}

House* Player::getEditHouse(uint32_t& windowTextId, uint32_t& listId) const
{
	windowTextId = this->windowTextId;
	listId = this->editListId;
	return editHouse;
}

void Player::setEditHouse(House* house, uint32_t listId /*= 0*/)
{
	windowTextId++;
	editHouse = house;
	editListId = listId;
}

void Player::sendHouseWindow(House* house, uint32_t listId) const
{
	if (!client) {
		return;
	}

	std::string text;
	if (house->getAccessList(listId, text)) {
		client->sendHouseWindow(windowTextId, text);
	}
}

//container
void Player::sendAddContainerItem(const ContainerConstPtr& container, const ItemPtr& item) const
{
	if (not client)
		return;

	if (not openContainers)
		return;

	for (const auto& it : *openContainers)
	{
		const OpenContainer& openContainer = it.second;
		// should be a predicate + filter to apply as view above
		if (openContainer.container != container)
			continue;

		ItemPtr displayItem = item;
		uint16_t slot = openContainer.index;

		if (container->getOwner()->getID() == ITEM_BROWSEFIELD)
		{
			if (container->empty())
				continue;

			uint16_t containerSize = container->size() - 1;
			uint16_t pageEnd = openContainer.index + container->capacity() - 1;

			if (containerSize > pageEnd)
			{
				slot = pageEnd;
				displayItem = container->getItemByIndex(pageEnd);
			}
			else
			{
				slot = containerSize;
			}
		}
		else if (openContainer.index >= container->capacity())
		{
			displayItem = container->getItemByIndex(openContainer.index);
		}

		if (displayItem)
		{
			client->sendAddContainerItem(it.first, slot, displayItem);
		}
	}
}

void Player::sendUpdateContainerItem(const ContainerConstPtr& container, uint16_t slot, const ItemConstPtr& newItem) const
{
	if (not client)
		return;

	if (not openContainers)
		return;

	for (const auto& it : *openContainers)
	{
		const OpenContainer& openContainer = it.second;
		// same as other function above.. predicate, filter, view
		if (openContainer.container != container)
			continue;

		if (slot < openContainer.index)
			continue;

		if (const uint16_t pageEnd = openContainer.index + container->capacity(); slot >= pageEnd)
			continue;

		client->sendUpdateContainerItem(it.first, slot, newItem);
	}
}

void Player::sendRemoveContainerItem(const ContainerConstPtr& container, const uint16_t slot)
{
	if (not client)
		return;

	if (not openContainers)
		return;

	for (auto& it : *openContainers)
	{
		OpenContainer& openContainer = it.second;

		if (openContainer.container != container)
			continue;

		uint16_t& firstIndex = openContainer.index;
		const size_t containerSize = container->size();

		if (firstIndex > 0 and (containerSize == 0 or firstIndex >= containerSize - 1))
		{
			const uint16_t capacity = container->capacity();
			firstIndex = (firstIndex >= capacity) ? static_cast<uint16_t>(firstIndex - capacity) : 0;
			sendContainer(it.first, container, false, firstIndex);
		}

		client->sendRemoveContainerItem(it.first, std::max<uint16_t>(slot, firstIndex), container->getItemByIndex(container->capacity() + firstIndex));
	}
}

void Player::onUpdateTileItem
(
	const TilePtr& tile,
	const Position& pos,
	const ItemPtr& oldItem,
	const ItemType& oldType,
	const ItemPtr& newItem,
	const ItemType& newType
)
{
	if (oldItem != newItem)
	{
		onRemoveTileItem(tile, pos, oldType, oldItem);
	}

	if (tradeState != TRADE_TRANSFER)
	{
		if (tradeItem and oldItem == tradeItem)
			g_game.internalCloseTrade(this->getPlayer());
	}
}

void Player::onRemoveTileItem(const TilePtr& tile, const Position& pos, const ItemType& iType,
                              const ItemPtr& item)
{
	if (tradeState != TRADE_TRANSFER) {
		checkTradeState(item);

		if (tradeItem) {
			const auto& container = item->getContainer();
			if (container && container->isHoldingItem(tradeItem)) {
				g_game.internalCloseTrade(this->getPlayer());
			}
		}
	}
}

void Player::onCreatureAppear(const CreaturePtr& creature, bool isLogin)
{
	Creature::onCreatureAppear(creature, isLogin);

	if (isLogin and creature == getCreature()) {
		if (not isAccountManager()) {

			sendItems();
			for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
				if (const auto& item = inventory[slot]) {
					item->startDecaying();
					g_itemEvents->fireEquip(this->getPlayer(), item, static_cast<slots_t>(slot), false);
					setSlotCombatHookMask(static_cast<slots_t>(slot), g_itemEvents->getCombatHookMask(item));
				}
			}

			updateRegeneration();
			if (const auto& bed = g_game.getBedBySleeper(guid)) {
				bed->wakeUp(this->getPlayer());
			}

			if (guild) {
				guild->addMember(this->getPlayer());
			}

			int32_t offlineTime;
			if (getLastLogout() != 0) {
				// Not counting more than 21 days to prevent overflow when multiplying with 1000 (for milliseconds).
				offlineTime = std::min<int32_t>(time(nullptr) - getLastLogout(), 86400 * 21);
			} else {
				offlineTime = 0;
			}

			for (const auto& condition : getMuteConditions()) {
				condition->setTicks(condition->getTicks() - (offlineTime * 1000));
				if (condition->getTicks() <= 0) {
					removeCondition(condition);
				}
			}
			g_game.checkPlayersRecord();
			IOLoginData::updateOnlineStatus(guid, true);
		}
		else {
			const auto& acc_manager = getPlayer();
			g_game.doAccountManagerLogin(acc_manager);
		}

		if (g_config.GetBoolean(ConfigManager::PLAYER_CONSOLE_LOGS)) {
			std::cout << name << " has logged in." << std::endl;
		}
	}
}

void Player::onAttackedCreatureDisappear(const bool isLogout)
{
	sendCancelTarget();

	if (!isLogout) {
		sendTextMessage(MESSAGE_STATUS_SMALL, "Target lost.");
	}
}

void Player::onFollowCreatureDisappear(const bool isLogout)
{
	sendCancelTarget();

	if (!isLogout) {
		sendTextMessage(MESSAGE_STATUS_SMALL, "Target lost.");
	}
}

void Player::onChangeZone(const ZoneType_t zone)
{
	if (zone == ZONE_PROTECTION) {
		if (getAttackedCreature() && !hasFlag(PlayerFlag_IgnoreProtectionZone)) {
			setAttackedCreature(nullptr);
			onAttackedCreatureDisappear(false);
		}

		if (!group->access && isMounted()) {
			dismount();
			g_game.internalCreatureChangeOutfit(this->getPlayer(), defaultOutfit);
			wasMounted = true;
		}
	} else {
		if (wasMounted) {
			toggleMount(true);
			wasMounted = false;
		}
	}

	g_game.updateCreatureWalkthrough(this->getPlayer());
	sendIcons();
}

void Player::onAttackedCreatureChangeZone(const ZoneType_t zone)
{
	if (zone == ZONE_PROTECTION) {
		if (!hasFlag(PlayerFlag_IgnoreProtectionZone)) {
			setAttackedCreature(nullptr);
			onAttackedCreatureDisappear(false);
		}
	} else if (zone == ZONE_NOPVP) {
		if (getAttackedCreature()->getPlayer()) {
			if (!hasFlag(PlayerFlag_IgnoreProtectionZone)) {
				setAttackedCreature(nullptr);
				onAttackedCreatureDisappear(false);
			}
		}
	} else if (zone == ZONE_NORMAL) {
		//attackedCreature can leave a pvp zone if not pzlocked
		if (g_game.getWorldType() == WORLD_TYPE_NO_PVP) {
			if (getAttackedCreature()->getPlayer()) {
				setAttackedCreature(nullptr);
				onAttackedCreatureDisappear(false);
			}
		}
	}
}

void Player::onRemoveCreature(const CreaturePtr& creature, bool isLogout)
{
	Creature::onRemoveCreature(creature, isLogout);

	if (creature == getCreature()) {
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
			if (const auto& item = inventory[slot]) {
				g_itemEvents->fireDeEquip(this->getPlayer(), item, static_cast<slots_t>(slot));
				clearSlotCombatHookMask(static_cast<slots_t>(slot));
			}
		}
		if (isLogout) {
			loginPosition = getPosition();
		}

		lastLogout = time(nullptr);

		if (eventWalk != 0) {
			setFollowCreature(nullptr);
		}

		if (tradePartner) {
			g_game.internalCloseTrade(this->getPlayer());
		}

		closeShopWindow();

		clearPartyInvitations();

		if (party > 0) {
			getParty()->leaveParty(this->getPlayer(), true);
		}

		g_chat->removeUserFromAllChannels(this->getPlayer());

		if (g_config.GetBoolean(ConfigManager::PLAYER_CONSOLE_LOGS)) {
			std::cout << getName() << " has logged out." << std::endl;
		}

		if (guild) {
			guild->removeMember(this->getPlayer());
		}

		if (not isAccountManager()) {
			IOLoginData::updateOnlineStatus(guid, false);
		}

		bool saved = false;
		for (uint32_t tries = 0; tries < 3; ++tries) {
			if (IOLoginData::savePlayer(this->getPlayer())) {
				saved = true;
				break;
			}
		}

		if (!saved) {
			std::cout << "Error while saving player: " << getName() << std::endl;
		}
	}
}

void Player::openShopWindow(const NpcPtr& npc, const std::list<ShopInfo>& shop)
{
	if (client)
		client->shopItemList = shop;

	sendShop(npc);
	sendSaleItemList();
}

bool Player::closeShopWindow(bool sendCloseShopWindow /*= true*/)
{
	//unreference callbacks
	int32_t onBuy;
	int32_t onSell;

	const auto& npc = getShopOwner(onBuy, onSell);

	if (not npc)
	{
		if (client)
			client->shopItemList.clear();

		return false;
	}

	setShopOwner(nullptr, -1, -1);
	npc->onPlayerEndTrade(this->getPlayer(), onBuy, onSell);

	if (sendCloseShopWindow)
		sendCloseShop();

	if (client)
		client->shopItemList.clear();

	return true;
}

void Player::onWalk(Direction& dir)
{
	Creature::onWalk(dir);
	setNextActionTask(nullptr);
	setNextAction(OTSYS_TIME() + getStepDuration(dir));
}

void Player::onCreatureMove(const CreaturePtr& creature, const TilePtr& newTile, const Position& newPos,
                            const TilePtr& oldTile, const Position& oldPos, bool teleport)
{
	Creature::onCreatureMove(creature, newTile, newPos, oldTile, oldPos, teleport);

	if (hasFollowPath && (creature == getFollowCreature() || (creature == this->getPlayer() && getFollowCreature()))) {
		isUpdatingPath = false;
		g_game.updateCreatureWalk(getID());
	}

	if (creature != this->getPlayer()) {
		return;
	}

	if (tradeState != TRADE_TRANSFER) {
		//check if we should close trade
		if (tradeItem && !Position::areInRange<1, 1, 0>(tradeItem->getPosition(), getPosition())) {
			g_game.internalCloseTrade(this->getPlayer());
		}

		if (tradePartner && !Position::areInRange<2, 2, 0>(tradePartner->getPosition(), getPosition())) {
			g_game.internalCloseTrade(this->getPlayer());
		}
	}

	// close modal windows
	if (!modalWindows.empty()) {
		// TODO: This shouldn't be hard-coded
		for (uint32_t modalWindowId : modalWindows) {
			if (modalWindowId == std::numeric_limits<uint32_t>::max()) {
				sendTextMessage(MESSAGE_EVENT_ADVANCE, "Offline training aborted.");
				break;
			}
		}
		modalWindows.clear();
	}

	// leave market
	if (inMarket) {
		inMarket = false;
	}

	if (party > 0) {
		getParty()->updateSharedExperience();
	}

	if (teleport || oldPos.z != newPos.z) {
		int32_t ticks = g_config.GetNumber(ConfigManager::STAIRHOP_DELAY);
		if (ticks > 0) {
			if (auto condition = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_PACIFIED, ticks, 0)) {
				addCondition(std::move(condition));
			}
		}
	}
}

//container
void Player::onAddContainerItem(ItemPtr item)
{
	checkTradeState(item);
}

void Player::onUpdateContainerItem(ContainerPtr container, ItemPtr oldItem, ItemPtr newItem)
{
	if (oldItem != newItem) {
		onRemoveContainerItem(container, oldItem);
	}

	if (tradeState != TRADE_TRANSFER) {
		checkTradeState(oldItem);
	}
}

void Player::onRemoveContainerItem(ContainerPtr container, ItemPtr item)
{
	if (tradeState != TRADE_TRANSFER)
	{
		checkTradeState(item);
		if (container)
			checkTradeState(container->getOwner());

		if (tradeItem)
		{
			const auto containerParentItem = tradeItem->getContainerParent();
			const auto parent_container = containerParentItem ? containerParentItem->getContainer() : nullptr;

			if (parent_container and parent_container != container and container->isHoldingItem(tradeItem))
				g_game.internalCloseTrade(getPlayer());
		}
	}
}

void Player::onCloseContainer(ContainerPtr container)
{
	if (not client)
		return;

	if (not openContainers)
		return;

	for (auto& it : *openContainers)
	{
		if (it.second.container == container)
			client->sendCloseContainer(it.first);
	}
}

void Player::onSendContainer(ContainerPtr container)
{
	if (not client)
		return;

	if (not openContainers)
		return;

	const bool hasParent = container->hasParent();

	for (auto& it : *openContainers)
	{
		OpenContainer openContainer = it.second;

		if (openContainer.container == container)
			client->sendContainer(it.first, container, hasParent, openContainer.index);
	}
}

//inventory
void Player::onUpdateInventoryItem(ItemPtr oldItem, ItemPtr newItem)
{
	if (oldItem != newItem)
		onRemoveInventoryItem(oldItem);

	if (tradeState != TRADE_TRANSFER)
		checkTradeState(oldItem);
}

void Player::onRemoveInventoryItem(ItemPtr item)
{
	if (tradeState != TRADE_TRANSFER)
	{
		checkTradeState(item);

		if (tradeItem)
		{
			const auto& container = item->getContainer();

			if (container and container->isHoldingItem(tradeItem))
				g_game.internalCloseTrade(this->getPlayer());
		}
	}
}

void Player::checkTradeState(const ItemPtr& item)
{
	if (not item or not tradeItem or tradeState == TRADE_TRANSFER)
		return;

	if (tradeItem == item)
	{
		g_game.internalCloseTrade(this->getPlayer());
	}
	else
	{
		auto containerItem = item->getContainerParent();

		while (containerItem)
		{
			if (containerItem == tradeItem)
			{
				g_game.internalCloseTrade(this->getPlayer());
				break;
			}

			containerItem = containerItem->getContainerParent();
		}
	}
}

void Player::setNextWalkActionTask(SchedulerTask* task)
{
	if (walkTaskEvent != 0)
	{
		g_scheduler.stopEvent(walkTaskEvent);
		walkTaskEvent = 0;
	}

	delete walkTask;
	walkTask = task;
}

void Player::setNextActionTask(SchedulerTask* task, bool resetIdleTime /*= true */)
{
	++attack_schedule_generation;

	if (actionTaskEvent != 0)
	{
		g_scheduler.stopEvent(actionTaskEvent);
		actionTaskEvent = 0;
	}

	if (task)
	{
		actionTaskEvent = g_scheduler.addEvent(task);

		if (resetIdleTime)
			this->resetIdleTime();
	}
}

uint32_t Player::getNextActionTime() const
{
	return std::max<int64_t>(SCHEDULER_MINTICKS, nextAction - OTSYS_TIME());
}

void Player::onThink(const uint32_t interval)
{
	Creature::onThink(interval);

	modifier_charge_ticks += interval;
	const uint32_t mod_interval = get_defense_charge_interval();
	if (mod_interval > 0 and modifier_charge_ticks >= mod_interval)
	{
		const uint32_t gained = modifier_charge_ticks / mod_interval;
		modifier_charge_ticks %= mod_interval;

		const uint32_t defense_modifier_cap = get_def_modifier_charges_cap();
		if (defense_modifier_cap > 0)
			def_modifier_charges = std::min<uint32_t>(def_modifier_charges + gained, defense_modifier_cap);

		const uint32_t attack_modifier_cap = get_atk_modifier_charges_cap();
		if (attack_modifier_cap > 0)
			atk_modifier_charges = std::min<uint32_t>(atk_modifier_charges + gained, attack_modifier_cap);
	}

	sendPing();
	MessageBufferTicks += interval;

	if (MessageBufferTicks >= 1500)
	{
		MessageBufferTicks = 0;
		addMessageBuffer();
	}

	if (not Zones::ZoneManager::HasWorldFlag(getPosition(), Zones::ZoneFlag::NoLogout) and not isAccessPlayer())
	{
		idleTime += interval;
		const int32_t kickAfterMinutes = g_config.GetNumber(ConfigManager::KICK_AFTER_MINUTES);

		if (idleTime > (kickAfterMinutes * 60000) + 60000)
			kickPlayer(true);
		else if (client and idleTime == 60000 * kickAfterMinutes)
			client->sendTextMessage(TextMessage(MESSAGE_STATUS_WARNING, fmt::format("There was no variation in your behaviour for {:d} minutes. You will be disconnected in one minute if there is no change in your actions until then.", kickAfterMinutes)));
	}

	if (g_game.getWorldType() != WORLD_TYPE_PVP_ENFORCED)
		checkSkullTicks(interval / 1000);

	addOfflineTrainingTime(interval);

	if (lastStatsTrainingTime != getOfflineTrainingTime() / 60 / 1000)
		sendStats();
}

uint32_t Player::get_defense_charge_interval() const noexcept
{
	if (vocation && vocation->getDefenseChargeInterval() > 0)
		return vocation->getDefenseChargeInterval();
	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::PLAYER_DEFENSE_CHARGE_INTERVAL));
}

uint32_t Player::get_defense_charges_cap() const noexcept
{
	if (vocation && vocation->getDefenseChargesCap() > 0)
		return vocation->getDefenseChargesCap();
	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::PLAYER_DEFENSE_CHARGES_CAP));
}

uint32_t Player::get_armor_charges_cap() const noexcept
{
	if (vocation && vocation->getArmorChargesCap() > 0)
		return vocation->getArmorChargesCap();
	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::PLAYER_ARMOR_CHARGES_CAP));
}

uint32_t Player::get_def_modifier_charges_cap() const noexcept
{
	if (vocation && vocation->getDefModifierChargesCap() > 0)
		return vocation->getDefModifierChargesCap();
	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::PLAYER_DEF_MODIFIER_CHARGES_CAP));
}

uint32_t Player::get_atk_modifier_charges_cap() const noexcept
{
	if (vocation && vocation->getAtkModifierChargesCap() > 0)
		return vocation->getAtkModifierChargesCap();
	return static_cast<uint32_t>(g_config.GetNumber(ConfigManager::PLAYER_ATK_MODIFIER_CHARGES_CAP));
}

float Player::get_defense_charge_cost_multiplier() const noexcept
{
	if (vocation)
		return vocation->getDefenseChargeCostMultiplier();
	return 1.0f;
}

float Player::get_armor_charge_cost_multiplier() const noexcept
{
	if (vocation)
		return vocation->getArmorChargeCostMultiplier();
	return 1.0f;
}

float Player::get_def_modifier_charge_cost_multiplier() const noexcept
{
	if (vocation)
		return vocation->getDefModifierChargeCostMultiplier();
	return 1.0f;
}

float Player::get_atk_modifier_charge_cost_multiplier() const noexcept
{
	if (vocation)
		return vocation->getAtkModifierChargeCostMultiplier();
	return 1.0f;
}

uint32_t Player::isMuted() const
{
	if (hasFlag(PlayerFlag_CannotBeMuted))
		return 0;

	int32_t muteTicks = 0;

	for (const auto& condition : conditions)
	{
		if (condition->getType() == CONDITION_MUTED and condition->getTicks() > muteTicks)
			muteTicks = condition->getTicks();
	}
	return static_cast<uint32_t>(muteTicks) / 1000;
}

void Player::addMessageBuffer()
{
	if (MessageBufferCount > 0 and g_config.GetNumber(ConfigManager::MAX_MESSAGEBUFFER) != 0 and not hasFlag(PlayerFlag_CannotBeMuted))
		--MessageBufferCount;
}

void Player::removeMessageBuffer()
{
	if (hasFlag(PlayerFlag_CannotBeMuted)) {
		return;
	}

	const int32_t maxMessageBuffer = g_config.GetNumber(ConfigManager::MAX_MESSAGEBUFFER);
	if (maxMessageBuffer != 0 && MessageBufferCount <= maxMessageBuffer + 1) {
		if (++MessageBufferCount > maxMessageBuffer) {
			uint32_t muteCount = 1;
			if (const auto& it = muteCountMap.find(guid); it != muteCountMap.end()) {
				muteCount = it->second;
			}

			uint32_t muteTime = 5 * muteCount * muteCount;
			muteCountMap[guid] = muteCount + 1;
			auto condition = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_MUTED, muteTime * 1000, 0);
			addCondition(std::move(condition));

			sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("You are muted for {:d} seconds.", muteTime));
		}
	}
}

void Player::drainHealth(const CreaturePtr& attacker, const int32_t damage)
{
	Creature::drainHealth(attacker, damage);
	sendStats();

	if (not attacker)
		return;

	const auto& monster = attacker->getMonster();

	if (not monster or not monster->isRewardBoss())
		return;

	g_game.rewardBossTracking[monster->getID()].playerScoreTable[getGUID()].damageTaken += damage;
}

void Player::drainMana(const CreaturePtr& attacker, const int32_t manaLoss)
{
	onAttacked();
	changeMana(-manaLoss);

	if (attacker) {
		addDamagePoints(attacker, manaLoss);
	}

	sendStats();
}

void Player::addManaSpent(uint64_t amount)
{
	if (hasFlag(PlayerFlag_NotGainMana)) {
		return;
	}

	uint64_t currReqMana = vocation->getReqMana(magLevel);
	uint64_t nextReqMana = vocation->getReqMana(magLevel + 1);
	if (currReqMana >= nextReqMana) {
		//player has reached max magic level
		return;
	}

	g_events->eventPlayerOnGainSkillTries(this->getPlayer(), SKILL_MAGLEVEL, amount);
	if (amount == 0) {
		return;
	}

	bool sendUpdateStats = false;
	while ((manaSpent + amount) >= nextReqMana) {
		amount -= nextReqMana - manaSpent;

		magLevel++;
		manaSpent = 0;

		sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You advanced to magic level {:d}.", magLevel));

		g_creatureEvents->playerAdvance(this->getPlayer(), SKILL_MAGLEVEL, magLevel - 1, magLevel);

		sendUpdateStats = true;
		currReqMana = nextReqMana;
		nextReqMana = vocation->getReqMana(magLevel + 1);
		if (currReqMana >= nextReqMana) {
			amount = 0;
			break;
		}
	}

	manaSpent += amount;

	uint8_t oldPercent = magLevelPercent;
	if (nextReqMana > currReqMana) {
		magLevelPercent = Player::getPercentLevel(manaSpent, nextReqMana);
	} else {
		magLevelPercent = 0;
	}

	if (oldPercent != magLevelPercent) {
		sendUpdateStats = true;
	}

	if (sendUpdateStats) {
		sendStats();
	}
}

void Player::removeManaSpent(uint64_t amount, const bool notify/* = false*/)
{
	if (amount == 0) {
		return;
	}

	const uint32_t oldLevel = magLevel;
	const uint8_t oldPercent = magLevelPercent;

	while (amount > manaSpent && magLevel > 0) {
		amount -= manaSpent;
		manaSpent = vocation->getReqMana(magLevel);
		magLevel--;
	}

	manaSpent = (amount >= manaSpent) ? 0 : (manaSpent - amount);

	uint64_t nextReqMana = vocation->getReqMana(magLevel + 1);
	if (nextReqMana > vocation->getReqMana(magLevel)) {
		magLevelPercent = Player::getPercentLevel(manaSpent, nextReqMana);
	} else {
		magLevelPercent = 0;
	}

	if (notify) {
		bool sendUpdateStats = false;
		if (oldLevel != magLevel) {
			sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You were downgraded to magic level {:d}.", magLevel));
			sendUpdateStats = true;
		}

		if (sendUpdateStats || oldPercent != magLevelPercent) {
			sendStats();
		}
	}
}

void Player::addExperience(const CreaturePtr& source, uint64_t exp, bool sendText/* = false*/)
{
	uint64_t currLevelExp = Player::getExpForLevel(level);
	uint64_t nextLevelExp = Player::getExpForLevel(level + 1);
	uint64_t rawExp = exp;
	if (currLevelExp >= nextLevelExp) {
		//player has reached max level
		levelPercent = 0;
		sendStats();
		return;
	}

	g_events->eventPlayerOnGainExperience(this->getPlayer(), source, exp, rawExp);
	if (exp == 0) {
		return;
	}

	experience += exp;

	if (sendText) {
		const std::string expString = std::to_string(exp) + (exp != 1 ? " experience points." : " experience point.");

		TextMessage message(MESSAGE_EXPERIENCE, "You gained " + expString);
		message.position = position;
		message.primary.value = exp;
		message.primary.color = TEXTCOLOR_WHITE_EXP;
		sendTextMessage(message);

		SpectatorVec spectators;
		g_game.map.getSpectators(spectators, position, false, true);
		spectators.erase(this->getPlayer());
		if (not spectators.empty())
		{
			message.type = MESSAGE_EXPERIENCE_OTHERS;
			message.text = getName() + " gained " + expString;

			for (const auto& spectator : spectators.players())
				std::static_pointer_cast<Player>(spectator)->sendTextMessage(message);
		}
	}

	uint32_t prevLevel = level;
	while (experience >= nextLevelExp) {
		++level;
		healthMax += vocation->getHPGain();
		health += vocation->getHPGain();
		manaMax += vocation->getManaGain();
		mana += vocation->getManaGain();
		capacity += vocation->getCapGain();

		currLevelExp = nextLevelExp;
		nextLevelExp = Player::getExpForLevel(level + 1);
		if (currLevelExp >= nextLevelExp) {
			//player has reached max level
			break;
		}
	}

	if (prevLevel != level) {
		health = getMaxHealth();
		mana = getMaxMana();

		updateBaseSpeed();
		setBaseSpeed(getBaseSpeed());

		g_game.changeSpeed(this->getPlayer(), 0);
		g_game.addCreatureHealth(this->getPlayer());

		const uint32_t protectionLevel = static_cast<uint32_t>(g_config.GetNumber(ConfigManager::PROTECTION_LEVEL));
		if (prevLevel < protectionLevel && level >= protectionLevel) {
			g_game.updateCreatureWalkthrough(this->getPlayer());
		}

		if (party > 0) {
			getParty()->updateSharedExperience();
		}

		g_creatureEvents->playerAdvance(this->getPlayer(), SKILL_LEVEL, prevLevel, level);

		sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You advanced from Level {:d} to Level {:d}.", prevLevel, level));
	}

	if (nextLevelExp > currLevelExp) {
		levelPercent = Player::getPercentLevel(experience - currLevelExp, nextLevelExp - currLevelExp);
	} else {
		levelPercent = 0;
	}
	sendStats();
}

void Player::removeExperience(uint64_t exp, const bool sendText/* = false*/)
{
	if (experience == 0 || exp == 0) {
		return;
	}

	g_events->eventPlayerOnLoseExperience(this->getPlayer(), exp);
	if (exp == 0) {
		return;
	}

	uint64_t lostExp = experience;
	experience = (exp >= experience) ? 0 : (experience - exp);

	if (sendText) {
		lostExp -= experience;

		const std::string expString = std::to_string(lostExp) + (lostExp != 1 ? " experience points." : " experience point.");

		TextMessage message(MESSAGE_EXPERIENCE, "You lost " + expString);
		message.position = position;
		message.primary.value = lostExp;
		message.primary.color = TEXTCOLOR_RED;
		sendTextMessage(message);

		SpectatorVec spectators;
		g_game.map.getSpectators(spectators, position, false, true);
		spectators.erase(this->getPlayer());
		if (!spectators.empty()) {
			message.type = MESSAGE_EXPERIENCE_OTHERS;
			message.text = getName() + " lost " + expString;

			for (const auto& spectator : spectators.players())
			{
				std::static_pointer_cast<Player>(spectator)->sendTextMessage(message);
			}
		}
	}

	uint32_t oldLevel = level;
	uint64_t currLevelExp = Player::getExpForLevel(level);

	while (level > 1 && experience < currLevelExp) {
		--level;
		const int64_t newHealthMax = static_cast<int64_t>(healthMax) - static_cast<int64_t>(vocation->getHPGain());
		healthMax = static_cast<int32_t>(std::max<int64_t>(1, newHealthMax));
		manaMax = (manaMax > vocation->getManaGain()) ? (manaMax - vocation->getManaGain()) : 0;
		capacity = (capacity > vocation->getCapGain()) ? (capacity - vocation->getCapGain()) : 0;
		currLevelExp = Player::getExpForLevel(level);
	}

	if (oldLevel != level) {
		health = getMaxHealth();
		mana = getMaxMana();

		updateBaseSpeed();
		setBaseSpeed(getBaseSpeed());

		g_game.changeSpeed(this->getPlayer(), 0);
		g_game.addCreatureHealth(this->getPlayer());

		const uint32_t protectionLevel = static_cast<uint32_t>(g_config.GetNumber(ConfigManager::PROTECTION_LEVEL));
		if (oldLevel >= protectionLevel && level < protectionLevel) {
			g_game.updateCreatureWalkthrough(this->getPlayer());
		}

		if (party > 0) {
			getParty()->updateSharedExperience();
		}

		sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You were downgraded from Level {:d} to Level {:d}.", oldLevel, level));
	}

	uint64_t nextLevelExp = Player::getExpForLevel(level + 1);
	if (nextLevelExp > currLevelExp) {
		levelPercent = Player::getPercentLevel(experience - currLevelExp, nextLevelExp - currLevelExp);
	} else {
		levelPercent = 0;
	}
	sendStats();
}

uint8_t Player::getPercentLevel(const uint64_t count, uint64_t nextLevelCount)
{
	if (nextLevelCount == 0) {
		return 0;
	}

	uint8_t result = (count * 100) / nextLevelCount;
	if (result > 100) {
		return 0;
	}
	return result;
}

void Player::onBlockHit()
{
	if (shieldBlockCount > 0) {
		--shieldBlockCount;

		if (hasShield()) {
			addSkillAdvance(SKILL_SHIELD, 1);
		}
	}
}

void Player::onAttackedCreatureBlockHit(BlockType_t blockType)
{
	lastAttackBlockType = blockType;

	switch (blockType) {
		case BLOCK_NONE: {
			addAttackSkillPoint = true;
			bloodHitCount = 30;
			shieldBlockCount = 30;
			break;
		}

		case BLOCK_DEFENSE:
		case BLOCK_ARMOR: {
			//need to draw blood every 30 hits
			if (bloodHitCount > 0) {
				addAttackSkillPoint = true;
				--bloodHitCount;
			} else {
				addAttackSkillPoint = false;
			}
			break;
		}

		default: {
			addAttackSkillPoint = false;
			break;
		}
	}
}

bool Player::hasShield() const
{
	auto item = inventory[CONST_SLOT_LEFT];
	if (item && item->getWeaponType() == WEAPON_SHIELD) {
		return true;
	}

	item = inventory[CONST_SLOT_RIGHT];
	if (item && item->getWeaponType() == WEAPON_SHIELD) {
		return true;
	}
	return false;
}

BlockType_t Player::blockHit(const CreaturePtr& attacker, CombatType_t combatType, int32_t& damage,
                             bool checkDefense /* = false*/, bool checkArmor /* = false*/, bool field /* = false*/, bool ignoreResistances /* = false*/)
{
	BlockType_t blockType = Creature::blockHit(attacker, combatType, damage, checkDefense, checkArmor, field, ignoreResistances);

	if (attacker && combatType != COMBAT_HEALING) {
		sendCreatureSquare(attacker, SQ_COLOR_BLACK);
	}

	if (damage <= 0) {
		damage = 0;
		blockType = BLOCK_ARMOR;
	}
	return blockType;
}

uint32_t Player::getIP() const
{
	if (client) {
		return client->getIP();
	}

	return 0;
}

void Player::death(const CreaturePtr& lastHitCreature)
{
	loginPosition = town->getTemplePosition();

	if (skillLoss) {
		uint8_t unfairFightReduction = 100;
		const bool lastHitPlayer = Player::lastHitIsPlayer(lastHitCreature);

		if (lastHitPlayer) {
			uint32_t sumLevels = 0;
			uint32_t inFightTicks = g_config.GetNumber(ConfigManager::PZ_LOCKED);
			for (const auto& it : damageMap) {
				CountBlock_t cb = it.second;
				if ((OTSYS_TIME() - cb.ticks) <= inFightTicks) {
					if (const auto& damageDealer = g_game.getPlayerByID(it.first)) {
						sumLevels += damageDealer->getLevel();
					}
				}
			}

			if (sumLevels > level) {
				double reduce = level / static_cast<double>(sumLevels);
				unfairFightReduction = std::max<uint8_t>(20, std::floor((reduce * 100) + 0.5));
			}
		}

		//Magic level loss
		uint64_t sumMana = 0;
		for (uint32_t i = 1; i <= magLevel; ++i) {
			sumMana += vocation->getReqMana(i);
		}

		double deathLossPercent = Zones::ZoneManager::HasWorldFlag(getPosition(), Zones::ZoneFlag::NoDeathPenalty) ? 0.0 : getLostPercent() * (unfairFightReduction / 100.);
		removeManaSpent(static_cast<uint64_t>((sumMana + manaSpent) * deathLossPercent), false);

		//Skill loss
		for (uint8_t i = SKILL_FIRST; i <= SKILL_LAST; ++i) { //for each skill
			uint64_t sumSkillTries = 0;
			for (uint16_t c = MINIMUM_SKILL_LEVEL + 1; c <= skills[i].level; ++c) { //sum up all required tries for all skill levels
				sumSkillTries += vocation->getReqSkillTries(i, c);
			}

			sumSkillTries += skills[i].tries;

			removeSkillTries(static_cast<skills_t>(i), sumSkillTries * deathLossPercent, false);
		}

		//Level loss
		uint64_t expLoss = static_cast<uint64_t>(experience * deathLossPercent);
		g_events->eventPlayerOnLoseExperience(this->getPlayer(), expLoss);

		if (expLoss != 0) {
			uint32_t oldLevel = level;

			if (vocation->getId() == VOCATION_NONE || level > 7) {
				experience = (expLoss >= experience) ? 0 : (experience - expLoss);
			}

			while (level > 1 && experience < Player::getExpForLevel(level)) {
				--level;
				const int64_t newHealthMax = static_cast<int64_t>(healthMax) - static_cast<int64_t>(vocation->getHPGain());
				healthMax = static_cast<int32_t>(std::max<int64_t>(1, newHealthMax));
				manaMax = (manaMax > vocation->getManaGain()) ? (manaMax - vocation->getManaGain()) : 0;
				capacity = (capacity > vocation->getCapGain()) ? (capacity - vocation->getCapGain()) : 0;
			}

			if (oldLevel != level) {
				sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You were downgraded from Level {:d} to Level {:d}.", oldLevel, level));
			}

			uint64_t currLevelExp = Player::getExpForLevel(level);
			uint64_t nextLevelExp = Player::getExpForLevel(level + 1);
			if (nextLevelExp > currLevelExp) {
				levelPercent = Player::getPercentLevel(experience - currLevelExp, nextLevelExp - currLevelExp);
			} else {
				levelPercent = 0;
			}
		}

		if (blessings.test(5)) {
			if (lastHitPlayer) {
				blessings.reset(5);
			} else {
				blessings.reset();
				blessings.set(5);
			}
		} else {
			blessings.reset();
		}

		sendStats();
		sendSkills();
		sendReLoginWindow(unfairFightReduction);

		if (getSkull() == SKULL_BLACK) {
			health = 40;
			mana = 0;
		} else {
			health = std::max<int32_t>(1, getMaxHealth());
			mana = manaMax;
		}

		auto it = conditions.begin(), end = conditions.end();
		while (it != end) {
			if ((*it)->isPersistent()) {
				ConditionHandle cond = std::move(*it);
				cond->markRemoved();
				it = conditions.erase(it);
				cond->endCondition(this->getPlayer());
				onEndCondition(cond->getType());
			} else {
				++it;
			}
		}
	} else {
		setSkillLoss(true);

		auto it = conditions.begin(), end = conditions.end();
		while (it != end) {
			if ((*it)->isPersistent()) {
				ConditionHandle cond = std::move(*it);
				cond->markRemoved();
				it = conditions.erase(it);
				cond->endCondition(this->getPlayer());
				onEndCondition(cond->getType());
			} else {
				++it;
			}
		}

		health = healthMax;
		g_game.internalTeleport(this->getPlayer(), getTemplePosition(), true);
		g_game.addCreatureHealth(this->getPlayer());
		onThink(EVENT_CREATURE_THINK_INTERVAL);
		onIdleStatus();
		sendStats();
	}
}

bool Player::dropCorpse(const CreaturePtr& lastHitCreature, const CreaturePtr& mostDamageCreature, bool lastHitUnjustified, bool mostDamageUnjustified)
{
	if (getZone() != ZONE_PVP || !Player::lastHitIsPlayer(lastHitCreature)) {
		return Creature::dropCorpse(lastHitCreature, mostDamageCreature, lastHitUnjustified, mostDamageUnjustified);
	}

	setDropLoot(true);
	return false;
}

ItemPtr Player::getCorpse(const CreaturePtr& lastHitCreature, const CreaturePtr& mostDamageCreature)
{
	const auto& corpse = Creature::getCorpse(lastHitCreature, mostDamageCreature);
	if (corpse && corpse->getContainer()) {
		size_t killersSize = getKillerCount();

		if (lastHitCreature) {
			if (!mostDamageCreature) {
				corpse->setSpecialDescription(fmt::format("You recognize {:s}. {:s} was killed by {:s}{:s}", getNameDescription(), getSex() == PLAYERSEX_FEMALE ? "She" : "He", lastHitCreature->getNameDescription(), killersSize > 1 ? " and others." : "."));
			} else if (lastHitCreature != mostDamageCreature) {
				corpse->setSpecialDescription(fmt::format("You recognize {:s}. {:s} was killed by {:s}, {:s}{:s}", getNameDescription(), getSex() == PLAYERSEX_FEMALE ? "She" : "He", mostDamageCreature->getNameDescription(), lastHitCreature->getNameDescription(), killersSize > 2 ? " and others." : "."));
			} else {
				corpse->setSpecialDescription(fmt::format("You recognize {:s}. {:s} was killed by {:s} and others.", getNameDescription(), getSex() == PLAYERSEX_FEMALE ? "She" : "He", mostDamageCreature->getNameDescription()));
			}
		} else if (mostDamageCreature) {
			if (killersSize > 1) {
				corpse->setSpecialDescription(fmt::format("You recognize {:s}. {:s} was killed by something evil, {:s}, and others", getNameDescription(), getSex() == PLAYERSEX_FEMALE ? "She" : "He", mostDamageCreature->getNameDescription()));
			} else {
				corpse->setSpecialDescription(fmt::format("You recognize {:s}. {:s} was killed by something evil and others", getNameDescription(), getSex() == PLAYERSEX_FEMALE ? "She" : "He", mostDamageCreature->getNameDescription()));
			}
		} else {
			corpse->setSpecialDescription(fmt::format("You recognize {:s}. {:s} was killed by something evil {:s}", getNameDescription(), getSex() == PLAYERSEX_FEMALE ? "She" : "He", killersSize ? " and others." : "."));
		}
	}
	return corpse;
}

void Player::addInFightTicks(const bool pzlock /*= false*/)
{
	if (hasFlag(PlayerFlag_NotGainInFight)) {
		return;
	}

	if (pzlock) {
		pzLocked = true;

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::GainPzLock);
	}

	auto condition = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_INFIGHT, g_config.GetNumber(ConfigManager::PZ_LOCKED), 0);
	addCondition(std::move(condition));
}

void Player::removeList()
{
	g_game.removePlayer(this->getPlayer());

	for (const auto& it : g_game.getPlayers()) {
		it.second->notifyStatusChange(this->getPlayer(), VIPSTATUS_OFFLINE);
	}
}

void Player::addList()
{
	for (const auto& it : g_game.getPlayers()) {
		it.second->notifyStatusChange(this->getPlayer(), VIPSTATUS_ONLINE);
	}

	g_game.addPlayer(this->getPlayer());
}

void Player::kickPlayer(bool displayEffect)
{
	g_creatureEvents->playerLogout(this->getPlayer());
	if (client) {
		client->logout(displayEffect, true);
	} else {
		g_game.removeCreature(this->getPlayer());
	}
}

void Player::notifyStatusChange(const PlayerPtr& loginPlayer, VipStatus_t status)
{
	if (not client)
		return;

	if (not VIPList or VIPList->find(loginPlayer->guid) == VIPList->end())
		return;

	client->sendUpdatedVIPStatus(loginPlayer->guid, status);

	if (status == VIPSTATUS_ONLINE)
		client->sendTextMessage(TextMessage(MESSAGE_STATUS_SMALL, loginPlayer->getName() + " has logged in."));
	else if (status == VIPSTATUS_OFFLINE)
		client->sendTextMessage(TextMessage(MESSAGE_STATUS_SMALL, loginPlayer->getName() + " has logged out."));
}

bool Player::removeVIP(const uint32_t vipGuid)
{
	if (not VIPList or VIPList->erase(vipGuid) == 0)
		return false;

	IOLoginData::removeVIPEntry(accountNumber, vipGuid);
	return true;
}

bool Player::addVIP(const uint32_t vipGuid, const std::string& vipName, VipStatus_t status)
{
	if (getVIPList().size() >= getMaxVIPEntries())
	{
		sendTextMessage(MESSAGE_STATUS_SMALL, "You cannot add more buddies.");
		return false;
	}

	if (const auto result = getVIPList().insert(vipGuid); not result.second)
	{
		sendTextMessage(MESSAGE_STATUS_SMALL, "This player is already in your list.");
		return false;
	}

	IOLoginData::addVIPEntry(accountNumber, vipGuid, "", 0, false);

	if (client)
		client->sendVIP(vipGuid, vipName, "", 0, false, status);

	return true;
}

bool Player::addVIPInternal(const uint32_t vipGuid)
{
	if (getVIPList().size() >= getMaxVIPEntries())
		return false;

	return getVIPList().insert(vipGuid).second;
}

bool Player::editVIP(const uint32_t vipGuid, const std::string& description, const uint32_t icon, const bool notify)
{
	if (not VIPList or VIPList->find(vipGuid) == VIPList->end())
		return false;

	IOLoginData::editVIPEntry(accountNumber, vipGuid, description, icon, notify);
	return true;
}

//close container and its child containers
void Player::autoCloseContainers(const ContainerPtr container)
{
	if (not openContainers)
		return;

	std::vector<uint32_t> closeList;
	for (const auto& it : *openContainers)
	{
		auto tmpContainer = it.second.container;

		while (tmpContainer)
		{
			if (tmpContainer->getOwner()->isRemoved() or tmpContainer == container)
			{
				closeList.push_back(it.first);
				break;
			}

			auto outerItem = tmpContainer->getOwner()->getContainerParent();
			tmpContainer = outerItem ? outerItem->getContainer() : nullptr;
		}
	}

	for (uint32_t containerId : closeList)
	{
		closeContainer(containerId);

		if (client)
			client->sendCloseContainer(containerId);
	}
}

bool Player::hasCapacity(const ItemPtr& item, uint32_t count) const
{
	if (hasFlag(PlayerFlag_CannotPickupItem))
		return false;

	if (hasFlag(PlayerFlag_HasInfiniteCapacity) or item->getLocation().player == getPlayer())
		return true;

	uint32_t itemWeight = item->getContainer() != nullptr ? item->getWeight() : item->getBaseWeight();

	if (item->isStackable())
		itemWeight *= count;

	return itemWeight <= getFreeCapacity();
}

ReturnValue Player::canAddItem(const int32_t index, const ItemPtr& item, const uint32_t count, const uint32_t flags, CreaturePtr) const noexcept
{
	constexpr auto equipable_mask = SLOTP_HEAD | SLOTP_NECKLACE | SLOTP_BACKPACK | SLOTP_ARMOR | SLOTP_LEGS | SLOTP_FEET | SLOTP_RING;

	if (not item->isPickupable())
		return RETURNVALUE_CANNOTPICKUP;

	if (item->isStoreItem())
		return RETURNVALUE_ITEMCANNOTBEMOVEDTHERE;

	if (const bool childIsOwner = hasBitSet(FLAG_CHILDISOWNER, flags))
	{
		const bool skipLimit = hasBitSet(FLAG_NOLIMIT, flags);

		if (skipLimit or hasCapacity(item, count))
			return RETURNVALUE_NOERROR;

		return RETURNVALUE_NOTENOUGHCAPACITY;
	}

	ReturnValue ret = RETURNVALUE_NOTPOSSIBLE;
	const int32_t& slotPosition = item->getSlotPosition();
	const bool isInventorySlot = (slotPosition & equipable_mask) != 0;
	const auto usingClassicSlots = g_config.GetBoolean(ConfigManager::CLASSIC_EQUIPMENT_SLOTS);

	if (isInventorySlot)
		ret = RETURNVALUE_CANNOTBEDRESSED;

	else if (slotPosition & SLOTP_TWO_HAND)
		ret = RETURNVALUE_PUTTHISOBJECTINBOTHHANDS;

	else if ((slotPosition & SLOTP_RIGHT) or (slotPosition & SLOTP_LEFT))
		ret = usingClassicSlots ? RETURNVALUE_PUTTHISOBJECTINYOURHAND : RETURNVALUE_CANNOTBEDRESSED;

	auto isDualWieldCompatible = [&](const ItemConstPtr& candidate) -> bool
	{
		if (not vocation or not vocation->dualWield.enabled or not candidate)
			return false;

		if (candidate->getSlotPosition() & SLOTP_TWO_HAND)
			return false;

		const WeaponType_t wt = candidate->getWeaponType();
		if (wt == WEAPON_NONE or wt == WEAPON_SHIELD or wt == WEAPON_AMMO or wt == WEAPON_QUIVER)
			return false;

		const auto& cfg = vocation->dualWield;
		if (cfg.allowed_weapon_mask != 0 and not (cfg.allowed_weapon_mask & (1u << static_cast<uint8_t>(wt))))
			return false;

		if (wt == WEAPON_DISTANCE and cfg.throwable_only)
		{
			const ItemType& it = Item::items[candidate->getID()];
			return it.ammoType == AMMO_NONE;
		}
		return true;
	};

	auto isWeaponType = [](WeaponType_t wt) noexcept -> bool
	{
		return wt != WEAPON_NONE and wt != WEAPON_SHIELD and wt != WEAPON_AMMO and wt != WEAPON_QUIVER;
	};

	switch (index)
	{
		case CONST_SLOT_HEAD:
		case CONST_SLOT_NECKLACE:
		case CONST_SLOT_BACKPACK:
		case CONST_SLOT_ARMOR:
		case CONST_SLOT_LEGS:
		case CONST_SLOT_FEET:
		case CONST_SLOT_RING:
			if (slotPosition & (1 << (index - 1)))
				ret = RETURNVALUE_NOERROR; // once we remove the event call, we can early return here.
			break;

		case CONST_SLOT_RIGHT:
		{
			if ((slotPosition & SLOTP_RIGHT) or (isDualWieldCompatible(item) and (slotPosition & SLOTP_LEFT)))
			{
				ret = RETURNVALUE_NOERROR;

				if (not usingClassicSlots)
				{
					const WeaponType_t type = item->getWeaponType();
					const bool dualWieldItem = isDualWieldCompatible(item);
					if (type != WEAPON_SHIELD and type != WEAPON_QUIVER and not dualWieldItem)
						return RETURNVALUE_CANNOTBEDRESSED;

					const auto& leftItem = inventory[CONST_SLOT_LEFT];

					if ((leftItem and (leftItem->getSlotPosition() | slotPosition) & SLOTP_TWO_HAND) and (leftItem->getWeaponType() != WEAPON_DISTANCE or type != WEAPON_QUIVER))
						return RETURNVALUE_BOTHHANDSNEEDTOBEFREE;

					if (dualWieldItem and leftItem and leftItem != item and isWeaponType(leftItem->getWeaponType()) and not isDualWieldCompatible(leftItem))
						return RETURNVALUE_CANONLYUSEONEWEAPON;
				}
				else if (slotPosition & SLOTP_TWO_HAND)
				{
					const auto& leftItem = inventory[CONST_SLOT_LEFT];

					if (leftItem and leftItem != item)
						return RETURNVALUE_BOTHHANDSNEEDTOBEFREE;
				}
				else if (inventory[CONST_SLOT_LEFT])
				{
					const auto& leftItem = inventory[CONST_SLOT_LEFT];
					WeaponType_t type = item->getWeaponType(), leftType = leftItem->getWeaponType();

					if (leftItem->getSlotPosition() & SLOTP_TWO_HAND)
					{
						if (leftItem->getWeaponType() != WEAPON_DISTANCE or type != WEAPON_QUIVER)
							return RETURNVALUE_DROPTWOHANDEDITEM;
					}
					else if (item != leftItem or count != item->getItemCount())
					{
						if (leftType == WEAPON_SHIELD and type == WEAPON_SHIELD)
							return RETURNVALUE_CANONLYUSEONESHIELD;

						else if (isWeaponType(leftType) and isWeaponType(type) and not (isDualWieldCompatible(item) and isDualWieldCompatible(leftItem)))
							return RETURNVALUE_CANONLYUSEONEWEAPON;
					}
				}
			}
			break;
		}

		case CONST_SLOT_LEFT:
		{
			if ((slotPosition & SLOTP_LEFT) or (isDualWieldCompatible(item) and (slotPosition & SLOTP_RIGHT)))
			{
				ret = RETURNVALUE_NOERROR;

				if (not usingClassicSlots)
				{
					WeaponType_t type = item->getWeaponType();
					const auto& rightItem = inventory[CONST_SLOT_RIGHT];

					if (type == WEAPON_NONE or type == WEAPON_SHIELD or type == WEAPON_AMMO or type == WEAPON_QUIVER)
						return RETURNVALUE_CANNOTBEDRESSED;

					if ((rightItem and (slotPosition & SLOTP_TWO_HAND)) and (type != WEAPON_DISTANCE or rightItem->getWeaponType() != WEAPON_QUIVER))
						return RETURNVALUE_BOTHHANDSNEEDTOBEFREE;

					if (rightItem and rightItem != item and isWeaponType(rightItem->getWeaponType()) and not (isDualWieldCompatible(item) and isDualWieldCompatible(rightItem)))
						return RETURNVALUE_CANONLYUSEONEWEAPON;
				}
				else if (slotPosition & SLOTP_TWO_HAND)
				{
					const auto& rightItem = inventory[CONST_SLOT_RIGHT];

					if ((rightItem and rightItem != item) and (item->getWeaponType() != WEAPON_DISTANCE or rightItem->getWeaponType() != WEAPON_QUIVER))
						return RETURNVALUE_BOTHHANDSNEEDTOBEFREE;
				}
				else if (inventory[CONST_SLOT_RIGHT])
				{
					const auto& rightItem = inventory[CONST_SLOT_RIGHT];
					WeaponType_t type = item->getWeaponType(), rightType = rightItem->getWeaponType();

					if (rightItem->getSlotPosition() & SLOTP_TWO_HAND)
					{
						if (type != WEAPON_DISTANCE or rightItem->getWeaponType() != WEAPON_QUIVER)
							return RETURNVALUE_DROPTWOHANDEDITEM;
					}
					else if (item != rightItem or count != item->getItemCount())
					{
						if (rightType == WEAPON_SHIELD and type == WEAPON_SHIELD)
							return RETURNVALUE_CANONLYUSEONESHIELD;

						else if (isWeaponType(rightType) and isWeaponType(type) and not (isDualWieldCompatible(item) and isDualWieldCompatible(rightItem)))
							return RETURNVALUE_CANONLYUSEONEWEAPON;
					}
				}
			}
			break;
		}

		case CONST_SLOT_AMMO:

			if ((slotPosition & SLOTP_AMMO) or usingClassicSlots)
				ret = RETURNVALUE_NOERROR;
			break;

		case CONST_SLOT_WHEREEVER:
		case -1:
			ret = RETURNVALUE_NOTENOUGHROOM;
			break;

		default:
			return RETURNVALUE_NOTPOSSIBLE;
	}

	if (ret != RETURNVALUE_NOERROR and ret != RETURNVALUE_NOTENOUGHROOM)
		return ret;

	if (not hasCapacity(item, count))
		return RETURNVALUE_NOTENOUGHCAPACITY;

	const auto& inventoryItem = getInventoryItem(static_cast<slots_t>(index));
	const bool needsSwap = inventoryItem and (not inventoryItem->isStackable() or inventoryItem->getID() != item->getID());

	if (needsSwap) 
	{
		if (usingClassicSlots)
			return RETURNVALUE_NEEDEXCHANGE;

		ItemPtr topContainerItem = item;

		while (auto owner = topContainerItem->getContainerParent())
		{
			topContainerItem = owner;
		}

		const bool nested = (topContainerItem != item);
		const auto topContainer = nested ? topContainerItem->getContainer() : nullptr;

		const bool isDepotOrPlayer = (topContainer and topContainer->getContainerSubType() == ContainerSubType::DepotChest)
			or (not nested and static_cast<bool>(item->getLocation().player));

		return isDepotOrPlayer ? RETURNVALUE_NEEDEXCHANGE : RETURNVALUE_NOTENOUGHROOM;
	}

	return ret;
}

// change to std::expected<count, returnvalue>
ReturnValue Player::checkAddCapacity(int32_t index, const ItemPtr& item, uint32_t count, uint32_t& acceptedCount, uint32_t flags)
{
	if (index == INDEX_ANYWHERE)
	{
		uint32_t n = 0;
		const auto item_count = item->getItemCount();

		for (int32_t slotIndex = CONST_SLOT_FIRST; slotIndex <= CONST_SLOT_LAST; ++slotIndex)
		{
			if (const auto& inventoryItem = inventory[slotIndex])
			{
				if (auto subContainer = inventoryItem->getContainer())
				{
					uint32_t subAcceptedCount = 0;
					subContainer->checkAddCapacity(INDEX_ANYWHERE, item, item_count, subAcceptedCount, flags);
					n += subAcceptedCount;

					// iterate through all items, including sub-containers (deep search)
					for (ContainerIterator it = subContainer->iterator(); it.hasNext(); it.advance())
					{
						if (auto tmpContainer = (*it)->getContainer())
						{
							subAcceptedCount = 0;
							tmpContainer->checkAddCapacity(INDEX_ANYWHERE, item, item_count, subAcceptedCount, flags);
							n += subAcceptedCount;
						}
					}
				}
				else if (inventoryItem->isStackable() and item->equals(inventoryItem) and inventoryItem->getItemCount() < 100) // here is a hardcoded "limit" of 100, it likely exists elsewhere, should be a config
				{
					const uint32_t remainder = (100 - inventoryItem->getItemCount()); // here is a hardcoded "limit" of 100, it likely exists elsewhere, should be a config

					if (canAddItem(slotIndex, item, remainder, flags) == RETURNVALUE_NOERROR)
						n += remainder;
				}
			}

			else if (canAddItem(slotIndex, item, item_count, flags) == RETURNVALUE_NOERROR)
				n += item->isStackable() ? 100 : 1; // here is a hardcoded "limit" of 100, it likely exists elsewhere, should be a config
		}
		acceptedCount = n;
	}
	else
	{
		const auto& destItem = getInventoryItem(static_cast<slots_t>(index));

		if (destItem)
		{
			acceptedCount = (destItem->isStackable() and item->equals(destItem) and destItem->getItemCount() < 100) ? 100 - destItem->getItemCount() : 0;
		}
		else if (canAddItem(index, item, count, flags) == RETURNVALUE_NOERROR)
		{
			acceptedCount = item->isStackable() ? 100 : 1; // here is a hardcoded "limit" of 100, it likely exists elsewhere, should be a config
			return RETURNVALUE_NOERROR;
		}
	}

	return acceptedCount < count ? RETURNVALUE_NOTENOUGHROOM : RETURNVALUE_NOERROR;
}

ReturnValue Player::canRemoveItem(const ItemPtr& item, uint32_t count, uint32_t flags, CreaturePtr /*= nullptr*/)
{
	if (item == nullptr)
		return RETURNVALUE_NOTPOSSIBLE;

	const int32_t index = getItemSlotIndex(item);

	if (index == -1 or count == 0 or (item->isStackable() and count > item->getItemCount()))
		return RETURNVALUE_NOTPOSSIBLE;

	if (not item->isMoveable() and not hasBitSet(FLAG_IGNORENOTMOVEABLE, flags))
		return RETURNVALUE_NOTMOVEABLE;

	return RETURNVALUE_NOERROR;
}

BlackTek::ItemLocation Player::resolveItemDestination(int32_t& index, const ItemPtr& item, ItemPtr& destItem, uint32_t& flags)
{
	auto admitsItem = [this](int32_t slotIndex, const ItemPtr& candidateItem, uint32_t candidateFlags)
	{
		ReturnValue ret = canAddItem(slotIndex, candidateItem, candidateItem->getItemCount(), candidateFlags);

		if (ret == RETURNVALUE_NOERROR)
			ret = g_itemEvents->fireEquip(getPlayer(), candidateItem, static_cast<slots_t>(slotIndex), true);

		return ret;
	};

	if (index == 0 /*drop to capacity window*/ or index == INDEX_ANYWHERE)
	{
		destItem.reset();

		if (not item)
			return { .player = getPlayer() };

		const bool autoStack = not (flags & FLAG_IGNOREAUTOSTACK);
		const bool isStackable = item->isStackable();

		thread_local std::vector<ContainerPtr> containers;
		containers.clear();

		for (uint32_t slotIndex = CONST_SLOT_FIRST; slotIndex <= CONST_SLOT_LAST; ++slotIndex)
		{
			if (auto& inventoryItem = inventory[slotIndex])
			{
				if (inventoryItem == tradeItem or inventoryItem == item)
					continue;

				if (autoStack and isStackable and admitsItem(slotIndex, item, 0) == RETURNVALUE_NOERROR
					and inventoryItem->equals(item) and inventoryItem->getItemCount() < 100) // here is a hardcoded "limit" of 100, it likely exists elsewhere, should be a config
				{
					index = slotIndex;
					destItem = inventoryItem;
					return { .player = getPlayer() };
				}

				if (auto subContainer = inventoryItem->getContainer())
					containers.push_back(subContainer);
			}
			else if (admitsItem(slotIndex, item, flags) == RETURNVALUE_NOERROR)
			{
				index = slotIndex;
				destItem.reset();
				return { .player = getPlayer() };
			}
		}

		size_t i = 0;

		while (i < containers.size())
		{
			const auto tmpContainer = containers[i++];

			if (not autoStack or not isStackable)
			{
				uint32_t n = tmpContainer->capacity() - std::min(tmpContainer->capacity(), static_cast<uint32_t>(tmpContainer->size()));
				while (n)
				{
					if (tmpContainer->canAddItem(tmpContainer->capacity() - n, item, item->getItemCount(), flags) == RETURNVALUE_NOERROR)
					{
						index = tmpContainer->capacity() - n;
						destItem.reset();
						return { .containerItem = tmpContainer->getOwner() };
					}
					--n;
				}
			}

			for (const auto& tmpContainerItem : tmpContainer->getItemList())
			{
				if (tmpContainerItem == tradeItem or tmpContainerItem == item)
					continue;

				if (autoStack and isStackable and tmpContainerItem->equals(item) and tmpContainerItem->getItemCount() < 100) // here is a hardcoded "limit" of 100, it likely exists elsewhere, should be a config
				{
					index = tmpContainer->size();
					destItem = tmpContainerItem;
					return { .containerItem = tmpContainer->getOwner() };
				}

				if (auto subContainer = tmpContainerItem->getContainer())
					containers.push_back(subContainer);
			}

			if (tmpContainer->size() < tmpContainer->capacity() and tmpContainer->canAddItem(tmpContainer->size(), item, item->getItemCount(), flags) == RETURNVALUE_NOERROR)
			{
				index = tmpContainer->size();
				destItem.reset();
				return { .containerItem = tmpContainer->getOwner() };
			}
		}

		return { .player = getPlayer() };
	}

	const auto& slotItem = getInventoryItem(static_cast<slots_t>(index));
	if (slotItem)
	{
		destItem = slotItem;

		if (auto subContainer = slotItem->getContainer())
		{
			index = INDEX_ANYWHERE;
			destItem.reset();
			return { .containerItem = subContainer->getOwner() };
		}
	}

	return { .player = getPlayer() };
}

void Player::addInventoryItem(int32_t slot, const ItemPtr& item)
{
	if (slot < CONST_SLOT_FIRST or slot > CONST_SLOT_LAST)
	{
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	item->setInventoryOwner(getPlayer());
	if (auto itemContainer = item->getContainer())
	{
		itemContainer->setHoldingCreature(getPlayer());
	}
	inventory[slot] = item;

	//send to client
	sendInventoryItem(static_cast<slots_t>(slot), item);
}

void Player::updateInventoryItem(const ItemPtr& item, uint16_t itemId, uint32_t count)
{
	int32_t slot = getItemSlotIndex(item);
	if (slot == -1)
	{
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	item->setID(itemId);
	item->setSubType(count);

	//send to client
	sendInventoryItem(static_cast<slots_t>(slot), item);

	//event methods
	onUpdateInventoryItem(item, item);
}

void Player::replaceInventoryItem(uint32_t slot, const ItemPtr& item)
{
	if (slot > CONST_SLOT_LAST)
	{
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	const auto& oldItem = getInventoryItem(static_cast<slots_t>(slot));
	if (not oldItem)
	{
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	//send to client
	sendInventoryItem(static_cast<slots_t>(slot), item);

	//event methods
	onUpdateInventoryItem(oldItem, item);
	if (oldItem != item)
	{
		oldItem->clearParent();
		if (auto oldContainer = oldItem->getContainer())
		{
			oldContainer->setHoldingCreature(nullptr);
		}
	}
	item->setInventoryOwner(getPlayer());
	if (auto itemContainer = item->getContainer())
	{
		itemContainer->setHoldingCreature(getPlayer());
	}

	inventory[slot] = item;
}

void Player::removeInventoryItem(const ItemPtr& item, uint32_t count)
{
	int32_t slot = getItemSlotIndex(item);
	if (slot == -1)
	{
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	if (item->isStackable())
	{
		if (count == item->getItemCount())
		{
			//send change to client
			sendInventoryItem(static_cast<slots_t>(slot), nullptr);

			//event methods
			onRemoveInventoryItem(item);

			if (auto itemContainer = item->getContainer())
			{
				itemContainer->setHoldingCreature(nullptr);
			}
			item->clearParent();
			inventory[slot] = nullptr;
		}
		else
		{
			uint8_t newCount = static_cast<uint8_t>(std::max<int32_t>(0, item->getItemCount() - count));
			item->setItemCount(newCount);

			//send change to client
			sendInventoryItem(static_cast<slots_t>(slot), item);

			//event methods
			onUpdateInventoryItem(item, item);
		}
	}
	else
	{
		//send change to client
		sendInventoryItem(static_cast<slots_t>(slot), nullptr);

		//event methods
		onRemoveInventoryItem(item);
		if (auto itemContainer = item->getContainer())
		{
			itemContainer->setHoldingCreature(nullptr);
		}
		item->clearParent();
		inventory[slot] = nullptr;
	}
}

int32_t Player::getItemSlotIndex(const ItemConstPtr& item) const
{
	for (int i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; ++i)
	{
		if (inventory[i] == item)
		{
			return i;
		}
	}
	return -1;
}

uint32_t Player::getItemTypeCount(const uint16_t itemId, int32_t subType /*= -1*/) const
{
	uint32_t count = 0;
	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; i++) {
		const auto& item = inventory[i];
		if (!item) {
			continue;
		}

		if (item->getID() == itemId) {
			count += Item::countByType(item, subType);
		}

		if (const auto& container = item->getContainer()) {
			for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
				if ((*it)->getID() == itemId) {
					count += Item::countByType(*it, subType);
				}
			}
		}
	}
	return count;
}

bool Player::removeItemOfType(const uint16_t itemId, uint32_t amount, int32_t subType, bool ignoreEquipped/* = false*/) const
{
	if (amount == 0) {
		return true;
	}

	std::vector<ItemPtr> itemList;

	uint32_t count = 0;
	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; i++) {
		const auto& item = inventory[i];
		if (!item) {
			continue;
		}

		if (!ignoreEquipped && item->getID() == itemId) {
			uint32_t itemCount = Item::countByType(item, subType);
			if (itemCount == 0) {
				continue;
			}

			itemList.push_back(item);

			count += itemCount;
			if (count >= amount) {
				g_game.internalRemoveItems(std::move(itemList), amount, Item::items[itemId].stackable);
				return true;
			}
		} else if (const auto& container = item->getContainer()) {
			for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
				const auto& containerItem = *it;
				if (containerItem->getID() == itemId) {
					const uint32_t itemCount = Item::countByType(containerItem, subType);
					if (itemCount == 0) {
						continue;
					}

					itemList.push_back(containerItem);

					count += itemCount;
					if (count >= amount) {
						g_game.internalRemoveItems(std::move(itemList), amount, Item::items[itemId].stackable);
						return true;
					}
				}
			}
		}
	}
	return false;
}

gtl::btree_map<uint32_t, uint32_t>& Player::getAllItemTypeCount(gtl::btree_map<uint32_t, uint32_t>& countMap) const
{
	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; i++) {
		const auto& item = inventory[i];
		if (!item) {
			continue;
		}

		countMap[item->getID()] += Item::countByType(item, -1);

		if (const auto& container = item->getContainer()) {
			for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
				countMap[(*it)->getID()] += Item::countByType(*it, -1);
			}
		}
	}
	return countMap;
}

void Player::notifyItemAdded(const ItemPtr& item, const BlackTek::ItemLocation& oldLocation, int32_t index, NotifyLink link /*= LINK_OWNER*/)
{
	if (link == LINK_OWNER)
	{
		//calling movement scripts
		g_itemEvents->fireEquip(this->getPlayer(), item, static_cast<slots_t>(index), false);
		g_events->eventPlayerOnInventoryUpdate(this->getPlayer(), item, static_cast<slots_t>(index), true);

		if (isInventorySlot(static_cast<slots_t>(index)))
		{
			if (item)
				setSlotCombatHookMask(static_cast<slots_t>(index), g_itemEvents->getCombatHookMask(item));

			if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
				spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::Equip);

			if (item and item->isAugmented())
			{
				attack_modifier_count += item->getAttackModifierCount();
				defense_modifier_count += item->getDefenseModifierCount();
				conversion_modifier_count += item->getConversionModifierCount();
				reform_modifier_count += item->getReformModifierCount();
				healing_modifier_count += item->getHealingModifierCount();

				for (const auto& augment : *item->getAugments())
					for (const auto& modifier : augment->getModifiers())
						cacheModifier(modifier);
			}
		}
	}

	bool requireListUpdate = false;

	if (link == LINK_OWNER or link == LINK_TOPPARENT)
	{
		requireListUpdate = oldLocation.player != getPlayer();

		updateInventoryWeight();
		updateItemsLight();
		sendStats();
	}

	if (item)
	{
		if (auto container = item->getContainer())
			onSendContainer(container);

		if (shopOwner and requireListUpdate)
			updateSaleShopList(item);

	}
}

void Player::onNearbyCreatureMoved(const CreaturePtr& creature)
{
	if (creature == getCreature())
	{
		//check containers
		std::vector<ContainerPtr> containers;

		if (openContainers)
		{
			for (auto& val : *openContainers | std::views::values)
			{
				if (not Position::areInRange<1, 1, 0>(val.container->getOwner()->getPosition(), getPosition()))
				{
					containers.push_back(val.container);
				}
			}
		}

		for (auto& container : containers)
			autoCloseContainers(container);
	}
}

void Player::notifyItemRemoved(const ItemPtr& item, const BlackTek::ItemLocation& newLocation, int32_t index, NotifyLink link /*= LINK_OWNER*/)
{
	if (link == LINK_OWNER)
	{
		//calling movement scripts
		g_itemEvents->fireDeEquip(this->getPlayer(), item, static_cast<slots_t>(index));
		g_events->eventPlayerOnInventoryUpdate(this->getPlayer(), item, static_cast<slots_t>(index), false);

		if (isInventorySlot(static_cast<slots_t>(index)))
		{
			clearSlotCombatHookMask(static_cast<slots_t>(index));

			if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
				spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::DeEquip);

			if (item and item->isAugmented())
			{
				attack_modifier_count -= item->getAttackModifierCount();
				defense_modifier_count -= item->getDefenseModifierCount();
				conversion_modifier_count -= item->getConversionModifierCount();
				reform_modifier_count -= item->getReformModifierCount();
				healing_modifier_count -= item->getHealingModifierCount();

				for (const auto& augment : *item->getAugments())
					for (const auto& modifier : augment->getModifiers())
						uncacheModifier(modifier);
			}
		}
	}

	bool requireListUpdate = false;

	if (link == LINK_OWNER or link == LINK_TOPPARENT)
	{
		requireListUpdate = newLocation.player != getPlayer();

		updateInventoryWeight();
		updateItemsLight();
		sendStats();
	}

	if (item)
	{
		if (auto container = item->getContainer())
		{
			if (container->getOwner()->isRemoved() or not Position::areInRange<1, 1, 0>(getPosition(), container->getOwner()->getPosition()))
			{
				autoCloseContainers(container);
			}
			else
			{
				ItemPtr topContainerItem = container->getOwner();

				while (auto owner = topContainerItem->getContainerParent())
				{
					topContainerItem = owner;
				}

				const bool nested = (topContainerItem != container->getOwner());

				if (not nested and topContainerItem->getLocation().player == this->getPlayer())
				{
					onSendContainer(container);
				}
				else if (auto topContainer = nested ? topContainerItem->getContainer() : nullptr)
				{
					if (topContainer->getContainerSubType() == ContainerSubType::DepotChest)
					{
						const auto& depotChest = topContainer;
						bool isOwner = false;

						if (depotChests)
						{
							for (const auto& it : *depotChests)
							{
								if (it.second == depotChest)
								{
									isOwner = true;
									onSendContainer(container);
								}
							}
						}

						if (not isOwner)
							autoCloseContainers(container);

					}
					else if (topContainer->getContainerSubType() == ContainerSubType::Inbox)
					{
						const auto& inboxContainer = topContainer;

						if (inboxContainer == inbox)
						{
							onSendContainer(container);
						}
						else
						{
							autoCloseContainers(container);
						}
					}
					else
					{
						onSendContainer(container);
					}
				}
				else
				{
					autoCloseContainers(container);
				}
			}
		}

		if (shopOwner and requireListUpdate)
			updateSaleShopList(item);
	}
}

bool Player::updateSaleShopList(const ItemConstPtr& item)
{
	if (not client)
		return false;

	uint16_t itemId = item->getID();
	bool isCurrency = false;

	for (const auto& it : Item::items.currencyItems)
	{
		if (it.second == itemId)
		{
			isCurrency = true;
			break;
		}
	}

	if (not isCurrency)
	{
		const auto it = std::ranges::find_if(client->shopItemList, [itemId](const ShopInfo& shopInfo) { return shopInfo.itemId == itemId and shopInfo.sellPrice != 0; });

		if (it == client->shopItemList.end())
		{
			const auto& container = item->getContainer();

			if (not container)
				return false;

			const auto& items = container->getItemList();

			return std::any_of(items.begin(), items.end(), [this](const ItemPtr& containerItem)
			{
				return updateSaleShopList(containerItem);
			});
		}
	}

	client->sendSaleItemList(client->shopItemList);
	return true;
}

bool Player::hasShopItemForSale(uint32_t itemId, uint8_t subType) const
{
	if (not client)
		return false;

	const ItemType& itemType = Item::items[itemId];

	return std::any_of(client->shopItemList.begin(), client->shopItemList.end(), [&](const ShopInfo& shopInfo)
	{
		return shopInfo.itemId == itemId and shopInfo.buyPrice != 0 and (not itemType.isFluidContainer() or shopInfo.subType == subType);
	});
}

void Player::addInventoryItemSilently(uint32_t slot, const ItemPtr& item)
{
	if (slot > CONST_SLOT_WHEREEVER and slot <= CONST_SLOT_LAST)
	{
		if (inventory[slot])
		{
			return;
		}

		inventory[slot] = item;
		item->setInventoryOwner(getPlayer());
		if (auto itemContainer = item->getContainer())
		{
			itemContainer->setHoldingCreature(getPlayer());
		}
	}
}

bool Player::setFollowCreature(const CreaturePtr& creature)
{
	if (!Creature::setFollowCreature(creature)) {
		setFollowCreature(nullptr);
		setAttackedCreature(nullptr);

		sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		sendCancelTarget();
		stopWalk();
		return false;
	}
	return true;
}

bool Player::setAttackedCreature(const CreaturePtr& creature)
{
	if (!Creature::setAttackedCreature(creature)) {
		sendCancelTarget();
		return false;
	}

	if (chaseMode && creature) {
		if (getFollowCreature() != creature) {
			//chase opponent
			setFollowCreature(creature);
		}
	} else if (getFollowCreature()) {
		setFollowCreature(nullptr);
	}

	if (creature) {
		g_game.checkCreatureAttack(getID());
	}
	return true;
}

void Player::goToFollowCreature()
{
	if (!walkTask) {
		if ((OTSYS_TIME() - lastFailedFollow) < 2000) {
			return;
		}

		Creature::goToFollowCreature();

		if (getFollowCreature() && !hasFollowPath) {
			lastFailedFollow = OTSYS_TIME();
		}
	}
}

void Player::getPathSearchParams(const CreatureConstPtr& creature, FindPathParams& fpp) const
{
	Creature::getPathSearchParams(creature, fpp);
	fpp.fullPathSearch = true;
}

bool Player::canDualWield() const noexcept
{
	const auto* voc = getVocation();
	if (not voc or not voc->dualWield.enabled)
		return false;

	const auto& rightItem = inventory[CONST_SLOT_RIGHT];
	const auto& leftItem  = inventory[CONST_SLOT_LEFT];
	if (not rightItem or not leftItem)
		return false;

	const auto& cfg = voc->dualWield;
	auto isAllowed = [&](const ItemPtr& item) -> bool
	{
		const WeaponType_t wt = item->getWeaponType();
		if (wt == WEAPON_AMMO or wt == WEAPON_QUIVER)
			return false;
		if (cfg.allowed_weapon_mask != 0 and not (cfg.allowed_weapon_mask & (1u << static_cast<uint8_t>(wt))))
			return false;
		if (wt == WEAPON_DISTANCE and cfg.throwable_only)
		{
			const ItemType& it = Item::items[item->getID()];
			return it.ammoType == AMMO_NONE;
		}
		return true;
	};

	return isAllowed(rightItem) and isAllowed(leftItem);
}

void Player::doSecondaryAttack(const CreaturePtr& target)
{
	if (hasCondition(CONDITION_PACIFIED))
		return;

	const auto* voc = getVocation();
	if (not voc or not voc->dualWield.enabled)
		return;

	// Distance weapons: ignoreAmmo=false returns the ammo item, enabling proper ammo consumption.
	// All other types: ignoreAmmo=true since ammo checks don't apply.
	const bool isDistanceSecondary = inventory[m_secondary_attack_slot] and
		inventory[m_secondary_attack_slot]->getWeaponType() == WEAPON_DISTANCE;

	const auto& secondaryTool = getWeapon(m_secondary_attack_slot, not isDistanceSecondary);
	if (not secondaryTool)
		return;

	m_is_secondary_attack = true;
	setDualWieldMultiplier(voc->dualWield.secondaryMultiplier);

	if (g_itemEvents->hasWeaponBehavior(secondaryTool))
	{
		g_itemEvents->useAsWeapon(getPlayer(), secondaryTool, target);
	}
	else
	{
		const WeaponType_t wt = secondaryTool->getWeaponType();
		if (wt == WEAPON_SWORD or wt == WEAPON_CLUB or wt == WEAPON_AXE)
		{
			if (Position::areInRange<1, 1>(getPosition(), target->getPosition()))
			{
				const int32_t attackSkill = getWeaponSkill(secondaryTool);
				const int32_t attackValue = std::max<int32_t>(0, secondaryTool->getAttack());
				const float attackFactor = getAttackFactor();
				const int32_t maxDmg = static_cast<int32_t>(
					ItemEvents::getMaxWeaponDamage(getLevel(), attackSkill, attackValue, attackFactor)
					* voc->meleeDamageMultiplier
					* getDualWieldMultiplier()
				);
				if (maxDmg > 0)
				{
					auto strike = BlackTek::g_combat_registry.Create(
						static_cast<uint16_t>(BlackTek::Combat::DamageType::Physical),
						static_cast<uint32_t>(normal_random(0, maxDmg))
					);
					strike->SetConfig(BlackTek::Combat::Config::BlockedByArmor);
					strike->SetConfig(BlackTek::Combat::Config::BlockedByDefense);
					strike->SetConfig(BlackTek::Combat::Config::Aggressive);
					strike->SetConfig(BlackTek::Combat::Config::SecondaryAttack);
					strike->setOrigin(BlackTek::Combat::Origin::Melee);
					strike->strike_target(getPlayer(), target);

					if (not hasFlag(PlayerFlag_NotGainSkill) and getAddAttackSkill())
					{
						const skills_t skill = wt == WEAPON_SWORD ? SKILL_SWORD
						                     : wt == WEAPON_AXE   ? SKILL_AXE
						                                           : SKILL_CLUB;
						addSkillAdvance(skill, 1);
					}
				}
			}
		}
		else if (wt == WEAPON_DISTANCE)
		{
			// Self-contained throwable (ammoType == AMMO_NONE) — basic stat-derived distance attack.
			// Note: item charges are not consumed here; register the weapon in Lua for full behaviour.
			const ItemType& itemType = Item::items[secondaryTool->getID()];
			if (itemType.ammoType == AMMO_NONE)
			{
				const int32_t attackSkill = getSkillLevel(SKILL_DISTANCE);
				const int32_t attackValue = std::max<int32_t>(0, secondaryTool->getAttack());
				const float attackFactor  = getAttackFactor();
				const int32_t maxDmg = static_cast<int32_t>(
					ItemEvents::getMaxWeaponDamage(getLevel(), attackSkill, attackValue, attackFactor)
					* voc->distDamageMultiplier
					* getDualWieldMultiplier()
				);
				if (maxDmg > 0)
				{
					auto strike = BlackTek::g_combat_registry.Create(
						static_cast<uint16_t>(BlackTek::Combat::DamageType::Physical),
						static_cast<uint32_t>(normal_random(0, maxDmg))
					);
					strike->SetConfig(BlackTek::Combat::Config::BlockedByArmor);
					strike->SetConfig(BlackTek::Combat::Config::Aggressive);
					strike->SetConfig(BlackTek::Combat::Config::SecondaryAttack);
					strike->SetDistanceEffect(static_cast<uint8_t>(itemType.shootType));
					strike->setOrigin(BlackTek::Combat::Origin::Throwable);
					strike->strike_target(getPlayer(), target);

					if (not hasFlag(PlayerFlag_NotGainSkill) and getAddAttackSkill())
						addSkillAdvance(SKILL_DISTANCE, 1);
				}
			}
		}
		// Wands and other types require Lua weapon registration — skip unregistered
	}

	setDualWieldMultiplier(1.0f);
	m_is_secondary_attack = false;
}

void Player::doAttacking(uint32_t)
{
	if (lastAttack == 0) {
		lastAttack = OTSYS_TIME() - getAttackSpeed() - 1;
	}

	if (hasCondition(CONDITION_PACIFIED)) {
		return;
	}

	if ((OTSYS_TIME() - lastAttack) >= getAttackSpeed()) {
		bool result = false;

		const bool dualWielding = canDualWield();
		uint32_t delay = getAttackSpeed();
		bool classicSpeed = g_config.GetBoolean(ConfigManager::CLASSIC_ATTACK_SPEED);

		ItemPtr tool;
		if (dualWielding)
		{
			slots_t primarySlot     = CONST_SLOT_RIGHT;
			m_secondary_attack_slot = CONST_SLOT_LEFT;

			// When both hands carry distance weapons, whichever has ammo is primary.
			const auto& rightItem = inventory[CONST_SLOT_RIGHT];
			const auto& leftItem  = inventory[CONST_SLOT_LEFT];
			if (rightItem and leftItem and
				rightItem->getWeaponType() == WEAPON_DISTANCE and
				leftItem->getWeaponType()  == WEAPON_DISTANCE)
			{
				if (not getWeapon(CONST_SLOT_RIGHT, false) and getWeapon(CONST_SLOT_LEFT, false))
				{
					primarySlot             = CONST_SLOT_LEFT;
					m_secondary_attack_slot = CONST_SLOT_RIGHT;
				}
			}

			// Distance weapons: ignoreAmmo=false so the ammo item is returned and consumed normally.
			// All other types: ignoreAmmo=true since ammo checks don't apply to melee/wands.
			const ItemPtr& primaryItem = (primarySlot == CONST_SLOT_RIGHT) ? rightItem : leftItem;
			tool = getWeapon(primarySlot, primaryItem->getWeaponType() != WEAPON_DISTANCE);
			setDualWieldMultiplier(getVocation()->dualWield.primaryMultiplier);
		}
		else
		{
			tool = getWeapon();
		}

		if (g_itemEvents->hasWeaponBehavior(tool))
		{
			if (not ItemEvents::interruptSwing(tool))
				result = g_itemEvents->useAsWeapon(this->getPlayer(), tool, getAttackedCreature());

			else if (not classicSpeed and not canDoAction())
				delay = getNextActionTime();

			else
				result = g_itemEvents->useAsWeapon(this->getPlayer(), tool, getAttackedCreature());
		} 
		else 
		{
			result = ItemEvents::useFist(this->getPlayer(), getAttackedCreature());
		}

		setDualWieldMultiplier(1.0f);

		const uint32_t armDelay = std::max<uint32_t>(SCHEDULER_MINTICKS, delay);
		if (not classicSpeed)
		{
			++attack_schedule_generation;
			armNextAttackCheck(armDelay, attack_schedule_generation, false);
		}
		else
		{
			++classic_attack_schedule_generation;
			armNextAttackCheck(armDelay, classic_attack_schedule_generation, true);
		}

		if (result)
		{
			lastAttack = OTSYS_TIME();

			if (dualWielding)
			{
				const auto target = getAttackedCreature();
				if (target)
				{
					const auto secondaryDelay = std::max<uint32_t>(SCHEDULER_MINTICKS, getVocation()->dualWield.delay);
					g_scheduler.addEvent(createSchedulerTask(secondaryDelay,
						[playerId = getID(), targetId = target->getID()]() {
							g_game.playerSecondaryAttack(playerId, targetId);
						}
					));
				}
			}
		}
	}
}

BlackTek::Common::CoroTask Player::armNextAttackCheck(uint32_t delay, uint32_t generation, bool useClassicSchedule) noexcept
{
	const uint32_t id = getID();
	co_await SleepFor{ delay, [id]() { return static_cast<bool>(g_game.getPlayerByID(id)); }, true };

	const uint32_t currentGeneration = useClassicSchedule ? classic_attack_schedule_generation : attack_schedule_generation;
	if (generation == currentGeneration)
		g_game.checkCreatureAttack(id);
}

uint64_t Player::getGainedExperience(const CreaturePtr& attacker) const
{
	if (g_config.GetBoolean(ConfigManager::EXPERIENCE_FROM_PLAYERS)) {
		const auto attackerPlayer = attacker->getPlayer();
		if (attackerPlayer && attackerPlayer != this->getPlayer() && skillLoss && std::abs(static_cast<int32_t>(attackerPlayer->getLevel() - level)) <= g_config.GetNumber(ConfigManager::EXP_FROM_PLAYERS_LEVEL_RANGE)) {
			return std::max<uint64_t>(0, std::floor(getLostExperience() * getDamageRatio(attacker) * 0.75));
		}
	}
	return 0;
}

void Player::onFollowCreature(const CreatureConstPtr& creature)
{
	if (!creature) {
		stopWalk();
	}
}

void Player::setChaseMode(const bool mode)
{
	bool prevChaseMode = chaseMode;
	chaseMode = mode;

	if (prevChaseMode != chaseMode) {
		if (chaseMode) {
			if (!getFollowCreature() && getAttackedCreature()) {
				//chase opponent
				setFollowCreature(getAttackedCreature());
			}
		} else if (getAttackedCreature()) {
			setFollowCreature(nullptr);
			cancelNextWalk = true;
		}
	}
}

void Player::onWalkAborted()
{
	setNextWalkActionTask(nullptr);
	sendCancelWalk();
}

void Player::onWalkComplete()
{
	if (walkTask) {
		walkTaskEvent = g_scheduler.addEvent(walkTask);
		walkTask = nullptr;
	}
}

void Player::stopWalk()
{
	cancelNextWalk = true;
}

LightInfo Player::getCreatureLight() const
{
	if (internalLight.level > itemsLight.level) {
		return internalLight;
	}
	return itemsLight;
}

void Player::updateItemsLight(bool internal /*=false*/)
{
	LightInfo maxLight;

	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; ++i) {
		if (const auto& item = inventory[i]) {
			LightInfo curLight = item->getLightInfo();

			if (curLight.level > maxLight.level) {
				maxLight = std::move(curLight);
			}
		}
	}

	if (itemsLight.level != maxLight.level || itemsLight.color != maxLight.color) {
		itemsLight = maxLight;

		if (!internal) {
			g_game.changeLight(this->getPlayer());
		}
	}
}

void Player::onAddCondition(const ConditionType_t type)
{
	Creature::onAddCondition(type);

	if (type == CONDITION_OUTFIT && isMounted()) {
		dismount();
	}

	sendIcons();
}

void Player::onAddCombatCondition(const ConditionType_t type)
{
	switch (type) {
		case CONDITION_POISON:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are poisoned.");
			break;

		case CONDITION_DROWN:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are drowning.");
			break;

		case CONDITION_PARALYZE:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are paralyzed.");
			break;

		case CONDITION_DRUNK:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are drunk.");
			break;

		case CONDITION_CURSED:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are cursed.");
			break;

		case CONDITION_FREEZING:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are freezing.");
			break;

		case CONDITION_DAZZLED:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are dazzled.");
			break;

		case CONDITION_BLEEDING:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are bleeding.");
			break;

		default:
			break;
	}
}

void Player::onEndCondition(const ConditionType_t type)
{
	Creature::onEndCondition(type);

	if (type == CONDITION_INFIGHT) {
		onIdleStatus();
		pzLocked = false;
		clearAttacked();

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::LosePzLock);

		if (getSkull() != SKULL_RED && getSkull() != SKULL_BLACK) {
			setSkull(SKULL_NONE);
		}
	}

	sendIcons();
}

void Player::onCombatRemoveCondition(Condition* condition)
{
	//Creature::onCombatRemoveCondition(condition);
	if (condition->getId() > 0) {
		//Means the condition is from an item, id == slot
		if (g_game.getWorldType() == WORLD_TYPE_PVP_ENFORCED) {
			if (const auto& item = getInventoryItem(static_cast<slots_t>(condition->getId()))) {
				//25% chance to destroy the item
				if (25 >= uniform_random(1, 100)) {
					g_game.internalRemoveItem(item);
				}
			}
		}
	} else {
		if (!canDoAction()) {
			const uint32_t delay = getNextActionTime();
			const int32_t ticks = delay - (delay % EVENT_CREATURE_THINK_INTERVAL);
			if (ticks < 0) {
				removeCondition(condition);
			} else {
				condition->setTicks(ticks);
			}
		} else {
			removeCondition(condition);
		}
	}
}

void Player::onAttackedCreature(const CreaturePtr& target, bool addFightTicks /* = true */)
{
	Creature::onAttackedCreature(target);

	if (target->getZone() == ZONE_PVP) {
		return;
	}

	if (target == getCreature()) {
		if (addFightTicks) {
			addInFightTicks();
		}
		return;
	}

	if (hasFlag(PlayerFlag_NotGainInFight)) {
		return;
	}

	const auto& targetPlayer = target->getPlayer();
	if (targetPlayer && !isPartner(targetPlayer) && !isGuildMate(targetPlayer)) {
		if (!pzLocked && g_game.getWorldType() == WORLD_TYPE_PVP_ENFORCED) {
			pzLocked = true;
			sendIcons();

			if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
				spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::GainPzLock);
		}

		targetPlayer->addInFightTicks();

		if (getSkull() == SKULL_NONE && getSkullClient(targetPlayer) == SKULL_YELLOW) {
			addAttacked(targetPlayer);
			targetPlayer->sendCreatureSkull(this->getPlayer());
		} else if (!targetPlayer->hasAttacked(this->getPlayer())) {
			if (!pzLocked) {
				pzLocked = true;
				sendIcons();

				if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
					spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::GainPzLock);
			}

			if (g_game.getWorldType() == WORLD_TYPE_PVP and not isInWar(targetPlayer))
			{
				addAttacked(targetPlayer);

				if (targetPlayer->getSkull() == SKULL_NONE and getSkull() == SKULL_NONE)
					setSkull(SKULL_WHITE);

				if (getSkull() == SKULL_NONE)
					targetPlayer->sendCreatureSkull(getPlayer());
			}
		}
	}

	if (addFightTicks) {
		addInFightTicks();
	}
}

void Player::onAttacked()
{
	Creature::onAttacked();

	addInFightTicks();
}

void Player::onIdleStatus()
{
	Creature::onIdleStatus();

	if (party > 0) {
		getParty()->clearPlayerPoints(this->getPlayer());
	}
}

void Player::onPlacedCreature()
{
	//scripting event - onLogin
	if (not g_creatureEvents->playerLogin(this->getPlayer())) 
	{
		kickPlayer(true);
	}
}

void Player::onAttackedCreatureDrainHealth(const CreaturePtr& target, int32_t points)
{
	Creature::onAttackedCreatureDrainHealth(target, points);

	if (not target)
		return;

	const auto& monster = target->getMonster();

	if (not monster or not monster->isRewardBoss())
		return;

	g_game.rewardBossTracking[monster->getID()].playerScoreTable[getGUID()].damageDone += points;
}

void Player::onTargetCreatureGainHealth(const CreaturePtr& target, int32_t points)
{
	if (not target)
		return;

	PlayerPtr tmpPlayer = nullptr;

	if (target->getPlayer())
	{
		tmpPlayer = target->getPlayer();
	}
	else if (const auto& targetMaster = target->getMaster())
	{
		if (const auto& targetMasterPlayer = targetMaster->getPlayer())
			tmpPlayer = targetMasterPlayer;
	}

	if (tmpPlayer and party > 0 and isPartner(tmpPlayer))
	{
		getParty()->updatePlayerTicks(this->getPlayer(), points);
	}

	if (not tmpPlayer or tmpPlayer == this->getPlayer())
		return;

	const uint32_t healedGuid = tmpPlayer->getGUID();
	for (auto& [bossId, bossInfo] : g_game.rewardBossTracking)
	{
		if (bossInfo.playerScoreTable.count(healedGuid))
			bossInfo.playerScoreTable[getGUID()].healingDone += points;
	}
}

bool Player::onKilledCreature(const CreaturePtr& target, bool lastHit/* = true*/)
{
	bool unjustified = false;

	if (hasFlag(PlayerFlag_NotGenerateLoot)) {
		target->setDropLoot(false);
	}

	Creature::onKilledCreature(target, lastHit);

	PlayerPtr targetPlayer = target->getPlayer();
	if (!targetPlayer) {
		return false;
	}

	if (targetPlayer->getZone() == ZONE_PVP)
	{
		targetPlayer->setDropLoot(false);
		targetPlayer->setSkillLoss(false);
	}
	else if (g_game.getWorldType() == WORLD_TYPE_PVP and hasAttacked(targetPlayer)
			and not targetPlayer->hasAttacked(getPlayer()) and not isPartner(targetPlayer) and not isGuildMate(targetPlayer))
	{
		if (targetPlayer->getSkull() == SKULL_NONE and not isInWar(targetPlayer))
		{
			unjustified = true;
			addUnjustifiedDead(targetPlayer);
		}

		if (lastHit and hasCondition(CONDITION_INFIGHT))
		{
			pzLocked = true;
			addCondition(Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_INFIGHT,
				g_config.GetNumber(ConfigManager::WHITE_SKULL_TIME) * 1000, 0));
		}
	}

	return unjustified;
}

void Player::gainExperience(uint64_t gainExp, const CreaturePtr& source)
{
	if (hasFlag(PlayerFlag_NotGainExperience) || gainExp == 0 || staminaMinutes == 0) {
		return;
	}

	if (Zones::ZoneManager::HasWorldFlag(getPosition(), Zones::ZoneFlag::NoExperience))
		return;

	addExperience(source, gainExp, true);
}

void Player::onGainExperience(uint64_t gainExp, const CreaturePtr& target)
{
	if (hasFlag(PlayerFlag_NotGainExperience)) {
		return;
	}

	if (target && !target->getPlayer() && party > 0 && getParty()->isSharedExperienceActive() && getParty()->isSharedExperienceEnabled()) {
		getParty()->shareExperience(gainExp, target);
		//We will get a share of the experience through the sharing mechanism
		return;
	}

	Creature::onGainExperience(gainExp, target);
	gainExperience(gainExp, target);
}

void Player::onGainSharedExperience(uint64_t gainExp, const CreaturePtr& source)
{
	gainExperience(gainExp, source);
}

bool Player::isImmune(CombatType_t type) const
{
	if (hasFlag(PlayerFlag_CannotBeAttacked)) {
		return true;
	}
	return Creature::isImmune(type);
}

bool Player::isImmune(ConditionType_t type) const
{
	if (hasFlag(PlayerFlag_CannotBeAttacked)) {
		return true;
	}
	return Creature::isImmune(type);
}

bool Player::isAttackable() const
{
	return !hasFlag(PlayerFlag_CannotBeAttacked);
}

bool Player::lastHitIsPlayer(const CreaturePtr& lastHitCreature)
{
	if (!lastHitCreature) {
		return false;
	}

	if (lastHitCreature->getPlayer()) {
		return true;
	}

	const auto& lastHitMaster = lastHitCreature->getMaster();
	return lastHitMaster && lastHitMaster->getPlayer();
}

void Player::changeHealth(int32_t healthChange, bool sendHealthChange/* = true*/, std::optional<std::span<const CreaturePtr>> spectators/* = std::nullopt*/)
{
	Creature::changeHealth(healthChange, sendHealthChange, spectators);
	sendStats();
}

void Player::changeMana(int32_t manaChange)
{
	if (!hasFlag(PlayerFlag_HasInfiniteMana)) {
		if (manaChange > 0) {
			mana += std::min<int32_t>(manaChange, getMaxMana() - mana);
		} else {
			mana = std::max<int32_t>(0, mana + manaChange);
		}

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::ManaChange);
	}

	sendStats();
}

void Player::changeSoul(int32_t soulChange)
{
	if (soulChange > 0) {
		soul += std::min<int32_t>(soulChange, vocation->getSoulMax() - soul);
	} else {
		soul = std::max<int32_t>(0, soul + soulChange);
	}

	if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
		spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::SoulChange);

	sendStats();
}

void Player::addSoul(uint8_t gain)
{
	const uint8_t maxSoul = vocation ? vocation->getSoulMax() : 0;
	if (gain > 0 and soul < maxSoul)
	{
		soul = static_cast<uint8_t>(std::min<uint32_t>(static_cast<uint32_t>(soul) + gain, maxSoul));

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::SoulChange);
	}
	sendStats();
}

void Player::addStamina(uint16_t gain)
{
	static constexpr uint16_t MAX_STAMINA = 2520;
	if (gain > 0 and staminaMinutes < MAX_STAMINA)
	{
		staminaMinutes = static_cast<uint16_t>(std::min<uint32_t>(static_cast<uint32_t>(staminaMinutes) + gain, MAX_STAMINA));

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
			spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::StaminaChange);
	}
	sendStats();
}

void Player::changeStamina(int32_t amount)
{
	static constexpr int32_t MAX_STAMINA = 2520;
	if (amount > 0)
	{
		const int32_t headroom = std::max<int32_t>(0, MAX_STAMINA - static_cast<int32_t>(staminaMinutes));
		staminaMinutes += static_cast<uint16_t>(std::min<int32_t>(amount, headroom));
	}
	else
	{
		staminaMinutes = static_cast<uint16_t>(std::max<int32_t>(0, static_cast<int32_t>(staminaMinutes) + amount));
	}

	if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(getPosition()))
		spawnOverlay->Trigger(getPlayer(), Zones::SpawnTrigger::StaminaChange);
}

bool Player::canWear(uint32_t lookType, uint8_t addons) const
{
	if (group->access)
		return true;

	const Outfit* outfit = Outfits::getInstance().getOutfitByLookType(sex, lookType);

	if (not outfit)
		return false;

	if (outfit->premium and not isPremium())
		return false;

	if (not outfit->locked and addons == 0)
		return true;

	if (outfits)
	{
		for (const OutfitEntry& outfitEntry : *outfits)
		{
			if (outfitEntry.lookType == lookType)
			{
				if (outfitEntry.addons == addons or outfitEntry.addons == 3 or addons == 0)
				{
					return true;
				}
				return false; //have lookType on list and addons don't match
			}
		}
	}
	return false;
}

bool Player::hasOutfit(uint32_t lookType, uint8_t addons) const
{
	const Outfit* outfit = Outfits::getInstance().getOutfitByLookType(sex, lookType);

	if (not outfit)
		return false;

	if (not outfit->locked and addons == 0)
		return true;

	if (outfits)
	{
		for (const OutfitEntry& outfitEntry : *outfits)
		{
			if (outfitEntry.lookType == lookType)
			{
				if (outfitEntry.addons == addons or outfitEntry.addons == 3 or addons == 0)
				{
					return true;
				}
				return false; // have lookType on list and addons don't match
			}
		}
	}
	return false;
}

void Player::genReservedStorageRange()
{
	// generate outfits range
	uint32_t base_key = PSTRG_OUTFITS_RANGE_START;

	if (outfits)
	{
		for (const OutfitEntry& entry : *outfits)
			storageMap[++base_key] = (entry.lookType << 16) | entry.addons;
	}
}

void Player::addOutfit(uint16_t lookType, uint8_t addons)
{
	auto& ov = getOutfits();

	for (OutfitEntry& outfitEntry : ov)
	{
		if (outfitEntry.lookType == lookType)
		{
			outfitEntry.addons |= addons;
			return;
		}
	}
	ov.emplace_back(lookType, addons);
}

bool Player::removeOutfit(uint16_t lookType)
{
	if (not outfits)
		return false;

	for (auto it = outfits->begin(), end = outfits->end(); it != end; ++it)
	{
		auto& entry = *it;

		if (entry.lookType == lookType)
		{
			outfits->erase(it);
			return true;
		}
	}
	return false;
}

bool Player::removeOutfitAddon(uint16_t lookType, uint8_t addons)
{
	if (not outfits)
		return false;

	for (OutfitEntry& outfitEntry : *outfits)
	{
		if (outfitEntry.lookType == lookType)
		{
			outfitEntry.addons &= ~addons;
			return true;
		}
	}
	return false;
}

bool Player::getOutfitAddons(const Outfit& outfit, uint8_t& addons) const
{
	if (group->access)
	{
		addons = 3;
		return true;
	}

	if (outfit.premium and not isPremium())
		return false;

	if (outfits)
	{
		for (const OutfitEntry& outfitEntry : *outfits)
		{
			// todo: predicate + filtered view for above
			if (outfitEntry.lookType != outfit.lookType)
				continue;

			addons = outfitEntry.addons;
			return true;
		}
	}

	if (outfit.locked)
		return false;

	addons = 0;
	return true;
}

void Player::setSex(const PlayerSex_t newSex)
{
	sex = newSex;
}

Skulls_t Player::getSkull() const
{
	if (hasFlag(PlayerFlag_NotGainInFight))
		return SKULL_NONE;

	return skull;
}

Skulls_t Player::getSkullClient(const CreatureConstPtr& creature) const
{
	if (not creature or g_game.getWorldType() != WORLD_TYPE_PVP)
		return SKULL_NONE;

	const auto& player = creature->getPlayer();

	if (not player or player->getSkull() != SKULL_NONE)
		return Creature::getSkullClient(creature);

	if (player->hasAttacked(this->getPlayer()))
		return SKULL_YELLOW;

	if (party and party == player->party)
		return SKULL_GREEN;

	return Creature::getSkullClient(creature);
}

bool Player::hasAttacked(const PlayerConstPtr& attacked) const
{
	if (hasFlag(PlayerFlag_NotGainInFight) or not attacked)
		return false;

	return attackedSet and attackedSet->contains(attacked->guid);
}

void Player::addAttacked(const PlayerConstPtr& attacked)
{
	if (hasFlag(PlayerFlag_NotGainInFight) or not attacked or attacked == this->getPlayer())
		return;

	getAttackedSet().insert(attacked->guid);
}

void Player::removeAttacked(const PlayerConstPtr& attacked)
{
	if (not attacked or attacked == this->getPlayer())
		return;

	if (attackedSet)
	{
		auto it = attackedSet->find(attacked->guid);

		if (it != attackedSet->end())
			attackedSet->erase(it);
	}
}

void Player::clearAttacked()
{
	if (attackedSet)
		attackedSet->clear();
}

void Player::addUnjustifiedDead(const PlayerConstPtr& attacked)
{
	if (hasFlag(PlayerFlag_NotGainInFight) or attacked == this->getPlayer() or g_game.getWorldType() == WORLD_TYPE_PVP_ENFORCED)
		return;

	sendTextMessage(MESSAGE_EVENT_ADVANCE, "Warning! The murder of " + attacked->getName() + " was not justified.");

	skullTicks += g_config.GetNumber(ConfigManager::FRAG_TIME);

	if (getSkull() != SKULL_BLACK)
	{
		if (g_config.GetNumber(ConfigManager::KILLS_TO_BLACK) != 0 and skullTicks > (g_config.GetNumber(ConfigManager::KILLS_TO_BLACK) - 1) * static_cast<int64_t>(g_config.GetNumber(ConfigManager::FRAG_TIME)))
		{
			setSkull(SKULL_BLACK);
		}
		else if (getSkull() != SKULL_RED and g_config.GetNumber(ConfigManager::KILLS_TO_RED) != 0 and skullTicks > (g_config.GetNumber(ConfigManager::KILLS_TO_RED) - 1) * static_cast<int64_t>(g_config.GetNumber(ConfigManager::FRAG_TIME)))
		{
			setSkull(SKULL_RED);
		}
	}
	sendUnjustifiedStats();
	sendPvpSituations();
}

void Player::checkSkullTicks(const int64_t ticks)
{
	int64_t oldTicks = skullTicks;
	if (const int64_t newTicks = skullTicks - ticks; newTicks < 0)
		skullTicks = 0;
	else
		skullTicks = newTicks;

	if ((skull == SKULL_RED or skull == SKULL_BLACK) and skullTicks < 1 and not hasCondition(CONDITION_INFIGHT))
		setSkull(SKULL_NONE);

	int64_t fragTime = g_config.GetNumber(ConfigManager::FRAG_TIME);

	if (fragTime > 0 and oldTicks != skullTicks)
	{
		int64_t oldDays = oldTicks / fragTime;
		int64_t newDays = skullTicks / fragTime;
		if (oldDays != newDays)
		{
			sendUnjustifiedStats();
		}
	}
}

bool Player::isPromoted() const
{
	uint16_t promotedVocation = g_vocations.getPromotedVocation(vocation->getId());
	return promotedVocation == VOCATION_NONE && vocation->getId() != promotedVocation;
}

double Player::getLostPercent() const
{
	int32_t deathLosePercent = g_config.GetNumber(ConfigManager::DEATH_LOSE_PERCENT);
	if (deathLosePercent != -1) {
		if (isPromoted()) {
			deathLosePercent -= 3;
		}

		deathLosePercent -= blessings.count();
		return std::max<int32_t>(0, deathLosePercent) / 100.;
	}

	double lossPercent;
	if (level >= 25) {
		const double tmpLevel = level + (levelPercent / 100.);
		lossPercent = static_cast<double>((tmpLevel + 50) * 50 * ((tmpLevel * tmpLevel) - (5 * tmpLevel) + 8)) / experience;
	} else {
		lossPercent = 10;
	}

	double percentReduction = 0;
	if (isPromoted()) {
		percentReduction += 30;
	}
	percentReduction += blessings.count() * 8;
	return lossPercent * (1 - (percentReduction / 100.)) / 100.;
}

void Player::learnInstantSpell(const std::string& spellName)
{
	if (!hasLearnedInstantSpell(spellName)) {
		learnedInstantSpellList.push_front(spellName);
	}
}

void Player::forgetInstantSpell(const std::string& spellName)
{
	learnedInstantSpellList.remove(spellName);
}

bool Player::hasLearnedInstantSpell(const std::string& spellName) const
{
	if (hasFlag(PlayerFlag_CannotUseSpells)) {
		return false;
	}

	if (hasFlag(PlayerFlag_IgnoreSpellCheck)) {
		return true;
	}

	for (const auto& learnedSpellName : learnedInstantSpellList) {
		if (caseInsensitiveEqual(learnedSpellName, spellName)) {
			return true;
		}
	}
	return false;
}

bool Player::isPremium() const
{
	if (g_config.GetBoolean(ConfigManager::FREE_PREMIUM) || hasFlag(PlayerFlag_IsAlwaysPremium)) {
		return true;
	}

	return premiumEndsAt > time(nullptr);
}

void Player::setPremiumTime(const time_t premiumEndsAt)
{
	this->premiumEndsAt = premiumEndsAt;
	sendBasicData();
}

PartyShields_t Player::getPartyShield(const PlayerConstPtr& player) const
{
	if (!player) {
		return SHIELD_NONE;
	}

	if (party > 0) {
		auto my_party = getParty();
		if (my_party->getLeader() == player) {
			if (my_party->isSharedExperienceActive()) {
				if (my_party->isSharedExperienceEnabled()) {
					return SHIELD_YELLOW_SHAREDEXP;
				}

				if (my_party->canUseSharedExperience(player)) {
					return SHIELD_YELLOW_NOSHAREDEXP;
				}

				return SHIELD_YELLOW_NOSHAREDEXP_BLINK;
			}

			return SHIELD_YELLOW;
		}

		if (player->party == party) {
			if (my_party->isSharedExperienceActive()) {
				if (my_party->isSharedExperienceEnabled()) {
					return SHIELD_BLUE_SHAREDEXP;
				}

				if (my_party->canUseSharedExperience(player)) {
					return SHIELD_BLUE_NOSHAREDEXP;
				}

				return SHIELD_BLUE_NOSHAREDEXP_BLINK;
			}

			return SHIELD_BLUE;
		}

		if (isInviting(player)) {
			return SHIELD_WHITEBLUE;
		}
	}

	if (player->isInviting(this->getPlayer())) {
		return SHIELD_WHITEYELLOW;
	}

	if (player->party > 0) {
		return SHIELD_GRAY;
	}

	return SHIELD_NONE;
}

bool Player::isInviting(const PlayerConstPtr& player) const
{
	if (not player or not getParty() or (getParty() and getParty()->getLeader() != this->getPlayer()))
		return false;

	return getParty()->isPlayerInvited(player);
}

bool Player::isPartner(const PlayerConstPtr& player) const
{
	if (not player or party == 0 or player == this->getPlayer())
		return false;

	return party == player->getPartyId();
}

void Player::sendPlayerPartyIcons(const PlayerPtr& player) const
{
	sendCreatureShield(player);
	sendCreatureSkull(player);
}

bool Player::addPartyInvitation(PartyPtr passed_party)
{
	if (const auto it = std::ranges::find(invitePartyList, passed_party); it != invitePartyList.end()) {
		return false;
	}

	invitePartyList.push_front(passed_party);
	return true;
}

void Player::removePartyInvitation(PartyPtr party)
{
	invitePartyList.remove(party);
}

void Player::clearPartyInvitations()
{
	for (auto invitingParty : invitePartyList) {
		invitingParty->removeInvite(this->getPlayer(), false);
	}
	invitePartyList.clear();
}

GuildEmblems_t Player::getGuildEmblem(const PlayerConstPtr& player) const
{
	if (!player) {
		return GUILDEMBLEM_NONE;
	}

	const Guild_ptr playerGuild = player->getGuild();
	if (!playerGuild) {
		return GUILDEMBLEM_NONE;
	}

	if (!playerGuild->isInAnyWar()) {
		if (guild == playerGuild) {
			return GUILDEMBLEM_MEMBER;
		}
		return GUILDEMBLEM_OTHER;
	} else if (guild == playerGuild) {
		return GUILDEMBLEM_ALLY;
	} else if (isInWar(player)) {
		return GUILDEMBLEM_ENEMY;
	}

	return GUILDEMBLEM_NEUTRAL;
}

bool Player::isGuildMate(const PlayerConstPtr player) const
{
	if (!player || !guild) {
		return false;
	}
	return guild == player->guild;
}

bool Player::isGuildWarEnemy(const PlayerConstPtr player, bool alliesAsEnemies) const
{
	if (!player || !guild) {
		return false;
	}

	const auto& playerGuild = player->getGuild();
	if (!playerGuild) {
		return false;
	}

	if (getGuild()->getId() == playerGuild->getId()) {
		return alliesAsEnemies;
	}

	return guild->isInWar(playerGuild->getId()) && playerGuild->isInWar(guild->getId());
}

bool Player::isInWar(const PlayerConstPtr player) const
{
	if (!player || !guild) {
		return false;
	}

	const auto& playerGuild = player->getGuild();
	if (!playerGuild) {
		return false;
	}

	return guild->isInWar(playerGuild->getId()) && playerGuild->isInWar(guild->getId());
}

uint8_t Player::getCurrentMount() const
{
	int32_t value;
	if (getStorageValue(PSTRG_MOUNTS_CURRENTMOUNT, value)) {
		return value;
	}
	return 0;
}

void Player::setCurrentMount(const uint8_t mountId)
{
	addStorageValue(PSTRG_MOUNTS_CURRENTMOUNT, mountId);
}

bool Player::toggleMount(const bool mount)
{
	if ((OTSYS_TIME() - lastToggleMount) < 3000 && !wasMounted) {
		sendCancelMessage(RETURNVALUE_YOUAREEXHAUSTED);
		return false;
	}

	if (mount) {
		if (isMounted()) {
			return false;
		}

		if (not group->access and Zones::ZoneManager::HasWorldFlag(getPosition(), Zones::ZoneFlag::Protection))
		{
			sendCancelMessage(RETURNVALUE_ACTIONNOTPERMITTEDINPROTECTIONZONE);
			return false;
		}

		const auto& playerOutfit = Outfits::getInstance().getOutfitByLookType(getSex(), defaultOutfit.lookType);
		if (!playerOutfit) {
			return false;
		}

		const uint8_t currentMountId = getCurrentMount();
		if (currentMountId == 0) {
			sendOutfitWindow();
			return false;
		}

		const auto& currentMount = g_game.mounts.getMountByID(currentMountId);
		if (!currentMount) {
			return false;
		}

		if (!hasMount(currentMount)) {
			setCurrentMount(0);
			sendOutfitWindow();
			return false;
		}

		if (currentMount->premium && !isPremium()) {
			sendCancelMessage(RETURNVALUE_YOUNEEDPREMIUMACCOUNT);
			return false;
		}

		if (hasCondition(CONDITION_OUTFIT)) {
			sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return false;
		}

		defaultOutfit.lookMount = currentMount->clientId;

		if (currentMount->speed != 0) {
			g_game.changeSpeed(this->getPlayer(), currentMount->speed);
		}
	} else {
		if (!isMounted()) {
			return false;
		}

		dismount();
	}

	g_game.internalCreatureChangeOutfit(this->getPlayer(), defaultOutfit);
	lastToggleMount = OTSYS_TIME();
	return true;
}

bool Player::tameMount(const uint8_t mountId)
{
	if (!g_game.mounts.getMountByID(mountId)) {
		return false;
	}

	const uint8_t tmpMountId = mountId - 1;
	const uint32_t key = PSTRG_MOUNTS_RANGE_START + (tmpMountId / 31);

	int32_t value;
	if (getStorageValue(key, value)) {
		value |= (1 << (tmpMountId % 31));
	} else {
		value = (1 << (tmpMountId % 31));
	}

	addStorageValue(key, value);
	return true;
}

bool Player::untameMount(const uint8_t mountId)
{
	if (!g_game.mounts.getMountByID(mountId)) {
		return false;
	}

	const uint8_t tmpMountId = mountId - 1;
	const uint32_t key = PSTRG_MOUNTS_RANGE_START + (tmpMountId / 31);

	int32_t value;
	if (!getStorageValue(key, value)) {
		return true;
	}

	value &= ~(1 << (tmpMountId % 31));
	addStorageValue(key, value);

	if (getCurrentMount() == mountId) {
		if (isMounted()) {
			dismount();
			g_game.internalCreatureChangeOutfit(this->getPlayer(), defaultOutfit);
		}

		setCurrentMount(0);
	}

	return true;
}

bool Player::hasMount(const Mount* mount) const
{
	if (isAccessPlayer()) {
		return true;
	}

	if (mount->premium && !isPremium()) {
		return false;
	}

	const uint8_t tmpMountId = mount->id - 1;

	int32_t value;
	if (!getStorageValue(PSTRG_MOUNTS_RANGE_START + (tmpMountId / 31), value)) {
		return false;
	}

	return ((1 << (tmpMountId % 31)) & value) != 0;
}

void Player::dismount()
{
	const auto& mount = g_game.mounts.getMountByID(getCurrentMount());
	if (mount && mount->speed > 0) {
		g_game.changeSpeed(this->getPlayer(), -mount->speed);
	}

	defaultOutfit.lookMount = 0;
}

bool Player::addOfflineTrainingTries(skills_t skill, uint64_t tries)
{
	if (tries == 0 || skill == SKILL_LEVEL) {
		return false;
	}

	bool sendUpdate = false;
	uint32_t oldSkillValue, newSkillValue;
	long double oldPercentToNextLevel, newPercentToNextLevel;

	if (skill == SKILL_MAGLEVEL) {
		uint64_t currReqMana = vocation->getReqMana(magLevel);
		uint64_t nextReqMana = vocation->getReqMana(magLevel + 1);

		if (currReqMana >= nextReqMana) {
			return false;
		}

		oldSkillValue = magLevel;
		oldPercentToNextLevel = static_cast<long double>(manaSpent * 100) / nextReqMana;

		g_events->eventPlayerOnGainSkillTries(this->getPlayer(), SKILL_MAGLEVEL, tries);
		uint32_t currMagLevel = magLevel;

		while ((manaSpent + tries) >= nextReqMana) {
			tries -= nextReqMana - manaSpent;

			magLevel++;
			manaSpent = 0;

			g_creatureEvents->playerAdvance(this->getPlayer(), SKILL_MAGLEVEL, magLevel - 1, magLevel);

			sendUpdate = true;
			currReqMana = nextReqMana;
			nextReqMana = vocation->getReqMana(magLevel + 1);

			if (currReqMana >= nextReqMana) {
				tries = 0;
				break;
			}
		}

		manaSpent += tries;

		if (magLevel != currMagLevel) {
			sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You advanced to magic level {:d}.", magLevel));
		}

		uint8_t newPercent;
		if (nextReqMana > currReqMana) {
			newPercent = Player::getPercentLevel(manaSpent, nextReqMana);
			newPercentToNextLevel = static_cast<long double>(manaSpent * 100) / nextReqMana;
		} else {
			newPercent = 0;
			newPercentToNextLevel = 0;
		}

		if (newPercent != magLevelPercent) {
			magLevelPercent = newPercent;
			sendUpdate = true;
		}

		newSkillValue = magLevel;
	} else {
		uint64_t currReqTries = vocation->getReqSkillTries(skill, skills[skill].level);
		uint64_t nextReqTries = vocation->getReqSkillTries(skill, skills[skill].level + 1);
		if (currReqTries >= nextReqTries) {
			return false;
		}

		oldSkillValue = skills[skill].level;
		oldPercentToNextLevel = static_cast<long double>(skills[skill].tries * 100) / nextReqTries;

		g_events->eventPlayerOnGainSkillTries(this->getPlayer(), skill, tries);
		uint32_t currSkillLevel = skills[skill].level;

		while ((skills[skill].tries + tries) >= nextReqTries) {
			tries -= nextReqTries - skills[skill].tries;

			skills[skill].level++;
			skills[skill].tries = 0;
			skills[skill].percent = 0;

			g_creatureEvents->playerAdvance(this->getPlayer(), skill, (skills[skill].level - 1), skills[skill].level);

			sendUpdate = true;
			currReqTries = nextReqTries;
			nextReqTries = vocation->getReqSkillTries(skill, skills[skill].level + 1);

			if (currReqTries >= nextReqTries) {
				tries = 0;
				break;
			}
		}

		skills[skill].tries += tries;

		if (currSkillLevel != skills[skill].level) {
			sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You advanced to {:s} level {:d}.", getSkillName(skill), skills[skill].level));
		}

		uint8_t newPercent;
		if (nextReqTries > currReqTries) {
			newPercent = Player::getPercentLevel(skills[skill].tries, nextReqTries);
			newPercentToNextLevel = static_cast<long double>(skills[skill].tries * 100) / nextReqTries;
		} else {
			newPercent = 0;
			newPercentToNextLevel = 0;
		}

		if (skills[skill].percent != newPercent) {
			skills[skill].percent = newPercent;
			sendUpdate = true;
		}

		newSkillValue = skills[skill].level;
	}

	if (sendUpdate) {
		sendSkills();
	}

	sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("Your {:s} skill changed from level {:d} (with {:.2f}% progress towards level {:d}) to level {:d} (with {:.2f}% progress towards level {:d})", ucwords(getSkillName(skill)), oldSkillValue, oldPercentToNextLevel, (oldSkillValue + 1), newSkillValue, newPercentToNextLevel, (newSkillValue + 1)));
	return sendUpdate;
}

bool Player::hasModalWindowOpen(const uint32_t modalWindowId) const
{
	return std::ranges::find(modalWindows, modalWindowId) != modalWindows.end();
}

void Player::onModalWindowHandled(const uint32_t modalWindowId)
{
	modalWindows.remove(modalWindowId);
}

void Player::sendModalWindow(const ModalWindow& modalWindow)
{
	if (!client) {
		return;
	}

	modalWindows.push_front(modalWindow.id);
	client->sendModalWindow(modalWindow);
}

void Player::clearModalWindows()
{
	modalWindows.clear();
}

uint16_t Player::getHelpers() const
{
	uint16_t helpers;

	if (guild and party > 0) {
		std::unordered_set<PlayerPtr> helperSet;

		const auto& my_party = getParty();

		auto guildMembers = guild->getMembersOnline();
		helperSet.insert(guildMembers.begin(), guildMembers.end());

		auto partyMembers = my_party->getMembers();
		helperSet.insert(partyMembers.begin(), partyMembers.end());

		auto partyInvitees = my_party->getInvitees();
		helperSet.insert(partyInvitees.begin(), partyInvitees.end());

		helperSet.insert(my_party->getLeader());

		helpers = helperSet.size();
	} else if (guild) {
		helpers = guild->getMembersOnline().size();
	} else if (party > 0) {
		helpers = getParty()->getMemberCount() + getParty()->getInvitationCount() + 1;
	} else {
		helpers = 0;
	}

	return helpers;
}

void Player::sendClosePrivate(const uint16_t channelId)
{
	if (channelId == CHANNEL_GUILD || channelId == CHANNEL_PARTY) {
		g_chat->removeUserFromChannel(this->getPlayer(), channelId);
	}

	if (client) {
		client->sendClosePrivate(channelId);
	}
}

uint64_t Player::getMoney() const
{
	std::vector<ContainerPtr> containers;
	uint64_t moneyCount = 0;

	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; ++i) {
		const auto& item = inventory[i];
		if (!item) {
			continue;
		}

		if (const auto& container = item->getContainer()) {
			containers.push_back(container);
		} else {
			moneyCount += item->getWorth();
		}
	}

	size_t i = 0;
	while (i < containers.size()) {
		const auto& container = containers[i++];
		for (const auto& item : container->getItemList()) {
			if (auto tmpContainer = item->getContainer()) {
				containers.push_back(tmpContainer);
			} else {
				moneyCount += item->getWorth();
			}
		}
	}
	return moneyCount;
}

size_t Player::getMaxVIPEntries() const
{
	if (group->maxVipEntries != 0) {
		return group->maxVipEntries;
	}

	return g_config.GetNumber(isPremium() ? ConfigManager::VIP_PREMIUM_LIMIT : ConfigManager::VIP_FREE_LIMIT);
}

size_t Player::getMaxDepotItems() const
{
	if (group->maxDepotItems != 0) {
		return group->maxDepotItems;
	}

	return g_config.GetNumber(isPremium() ? ConfigManager::DEPOT_PREMIUM_LIMIT : ConfigManager::DEPOT_FREE_LIMIT);
}

void Player::setSlotCombatHookMask(slots_t slot, uint16_t mask) noexcept
{
	combatHookMasks[slot] = mask;
	combatHookMask |= mask;
}

void Player::clearSlotCombatHookMask(slots_t slot) noexcept
{
	if (combatHookMasks[slot] == 0)
		return;

	combatHookMasks[slot] = 0;

	uint16_t recomputed = 0;
	for (const auto slotMask : combatHookMasks)
		recomputed |= slotMask;

	combatHookMask = recomputed;
}

void Player::cacheModifier(const BlackTek::DamageModifier& modifier) noexcept
{
	if (not m_modifier_cache)
		m_modifier_cache = std::make_unique<BlackTek::ModifierCache>();

	auto& cache  = *m_modifier_cache;
	const auto filter = modifier.getFilterIndex();

	if (filter & BlackTek::DamageModifier::Flag::Converted)
	{
		cache.conversion.push(modifier);
		return;
	}

	if (filter & BlackTek::DamageModifier::Flag::Reformed)
	{
		cache.reform.push(modifier);
		return;
	}

	const bool isProbabilistic = modifier.getChance() > 0 and modifier.getChance() < 100;

	if (filter & BlackTek::DamageModifier::Flag::HealBoost)
	{
		if (filter & BlackTek::DamageModifier::Flag::Named)
			cache.named_healing.push(modifier);

		else if ((filter & MODIFIER_CONDITIONAL_MASK) or isProbabilistic)
			cache.filtered_healing.push(modifier);
		else
		{
			const auto index = modifier.getType() - BlackTek::ModifierCache::HealFirst;
			if (index < BlackTek::ModifierCache::HealTypes)
				cache.main_healing[index].add(modifier);
		}
		return;
	}

	if (modifier.isAttackStance())
	{
		const bool post = isPostDamageAttack(modifier.getType());

		if (filter & BlackTek::DamageModifier::Flag::Named)
		{
			post ? cache.post_named_attack.push(modifier)
				 : cache.during_named_attack.push(modifier);
		}
		else if ((filter & MODIFIER_CONDITIONAL_MASK) or isProbabilistic)
		{
			post ? cache.post_filtered_attack.push(modifier)
				 : cache.during_filtered_attack.push(modifier);
		}
		else if (modifier.getType() < BlackTek::ModifierCache::AttackMods)
		{
			if (post)
			{
				if (modifier.true_leech)
					cache.post_main_attack_steal[modifier.getType()].add(modifier);

				else
					cache.post_main_attack[modifier.getType()].add(modifier);
			}
			else
			{
				cache.during_main_attack[modifier.getType()].add(modifier);
			}
		}
	}
	else
	{
		if (filter & BlackTek::DamageModifier::Flag::Named)
		{
			cache.named_defense.push(modifier);
		}
		else if ((filter & MODIFIER_CONDITIONAL_MASK) or isProbabilistic)
		{
			cache.filted_defense.push(modifier);
		}
		else if (modifier.getType() < BlackTek::ModifierCache::DefenseMods)
		{
			cache.main_defense[modifier.getType()].add(modifier);
		}
	}
}

void Player::uncacheModifier(const BlackTek::DamageModifier& modifier) noexcept
{
	if (not m_modifier_cache)
		return;

	auto& cache  = *m_modifier_cache;
	const auto filter = modifier.getFilterIndex();
	const auto guid   = modifier.getGUID();

	if (filter & BlackTek::DamageModifier::Flag::Converted)
	{
		cache.conversion.eraseBySourceGuid(guid);
		return;
	}

	if (filter & BlackTek::DamageModifier::Flag::Reformed)
	{
		cache.reform.eraseBySourceGuid(guid);
		return;
	}

	const bool isProbabilistic = modifier.getChance() > 0 and modifier.getChance() < 100;

	if (filter & BlackTek::DamageModifier::Flag::HealBoost)
	{
		if (filter & BlackTek::DamageModifier::Flag::Named)
			cache.named_healing.eraseBySourceGuid(guid);

		else if ((filter & MODIFIER_CONDITIONAL_MASK) or isProbabilistic)
			cache.filtered_healing.eraseBySourceGuid(guid);
		else
		{
			const auto index = modifier.getType() - BlackTek::ModifierCache::HealFirst;
			if (index < BlackTek::ModifierCache::HealTypes)
				cache.main_healing[index].subtract(modifier);
		}
		return;
	}

	if (modifier.isAttackStance())
	{
		const bool post = isPostDamageAttack(modifier.getType());

		if (filter & BlackTek::DamageModifier::Flag::Named)
		{
			auto& bucket = post ? cache.post_named_attack : cache.during_named_attack;
			bucket.eraseBySourceGuid(guid);
		}
		else if ((filter & MODIFIER_CONDITIONAL_MASK) or isProbabilistic)
		{
			auto& bucket = post ? cache.post_filtered_attack : cache.during_filtered_attack;
			bucket.eraseBySourceGuid(guid);
		}
		else if (modifier.getType() < BlackTek::ModifierCache::AttackMods)
		{
			if (post)
			{
				if (modifier.true_leech)
					cache.post_main_attack_steal[modifier.getType()].subtract(modifier);

				else
					cache.post_main_attack[modifier.getType()].subtract(modifier);
			}
			else
			{
				cache.during_main_attack[modifier.getType()].subtract(modifier);
			}
		}
	}
	else
	{
		if (filter & BlackTek::DamageModifier::Flag::Named)
		{
			cache.named_defense.eraseBySourceGuid(guid);
		}
		else if ((filter & MODIFIER_CONDITIONAL_MASK) or isProbabilistic)
		{
			cache.filted_defense.eraseBySourceGuid(guid);
		}
		else if (modifier.getType() < BlackTek::ModifierCache::DefenseMods)
		{
			cache.main_defense[modifier.getType()].subtract(modifier);
		}
	}
}

const bool Player::addAugment(const std::shared_ptr<BlackTek::Augment>& augment)
{
	if (not augment)
		return false;

	auto& augments = getAugments();
	if (std::ranges::find(augments, augment) == augments.end())
	{
		augment_count += 1;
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

		for (const auto& modifier : augment->getModifiers())
			cacheModifier(modifier);

		augments.push_back(augment);
		g_events->eventPlayerOnAugment(this->getPlayer(), augment);
		return true;
	}
	return false;
}

const bool Player::addAugment(const std::string_view augmentName)
{
	if (auto augment = BlackTek::Augments::GetAugment(augmentName))
	{
		auto& augments = getAugments();
		if (std::ranges::find_if(augments, [&augment](const auto& a) { return *a == *augment; }) != augments.end())
			return false;

		augment_count += 1;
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

		for (const auto& modifier : augment->getModifiers())
			cacheModifier(modifier);

		getAugments().emplace_back(augment);

		g_events->eventPlayerOnAugment(this->getPlayer(), augment);
		return true;
	}
	return false;
}

const bool Player::removeAugment(const std::shared_ptr<BlackTek::Augment>& augment)
{
	if (not augment or not augments)
		return false;

	if (const auto it = std::ranges::find(*augments, augment); it != augments->end())
	{
		const auto removed = *it;
		augment_count -= 1;
		attack_modifier_count -= removed->attack_mod_count();
		defense_modifier_count -= removed->defense_mod_count();
		conversion_modifier_count -= removed->conversion_count();
		reform_modifier_count -= removed->reform_count();
		healing_modifier_count -= removed->healing_mod_count();
		damage_modifiers_count -= removed->damage_triggers();
		origin_modifiers_count -= removed->origin_triggers();
		creature_modifiers_count -= removed->creature_triggers();
		race_modifiers_count -= removed->race_triggers();
		named_modifiers_count -= removed->name_count();

		for (const auto& modifier : removed->getModifiers())
			uncacheModifier(modifier);

		augments->erase(it);
		g_events->eventPlayerOnRemoveAugment(this->getPlayer(), removed);
		return true;
	}
	return false;
}

void Player::applyEquippedAugment(const std::shared_ptr<BlackTek::Augment>& augment) noexcept
{
	attack_modifier_count += augment->attack_mod_count();
	defense_modifier_count += augment->defense_mod_count();
	conversion_modifier_count += augment->conversion_count();
	reform_modifier_count += augment->reform_count();
	healing_modifier_count += augment->healing_mod_count();

	for (const auto& modifier : augment->getModifiers())
		cacheModifier(modifier);
}

void Player::withdrawEquippedAugment(const std::shared_ptr<BlackTek::Augment>& augment) noexcept
{
	attack_modifier_count -= augment->attack_mod_count();
	defense_modifier_count -= augment->defense_mod_count();
	conversion_modifier_count -= augment->conversion_count();
	reform_modifier_count -= augment->reform_count();
	healing_modifier_count -= augment->healing_mod_count();

	for (const auto& modifier : augment->getModifiers())
		uncacheModifier(modifier);
}

const bool Player::isAugmented() const
{
	return augments and not augments->empty();
}

const bool Player::hasAugment(const std::string_view augmentName, bool checkItems)
{
	if (augments) {
		for (const auto& augment : *augments)
		{
			if (augment->getName() == augmentName)
			{
				return true;
			}
		}
	}

	if (checkItems) 
	{
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) 
		{
            if (const auto& item = inventory[slot]; item) 
			{
				if (item->isAugmented()) 
				{
					const auto& itemAugments = item->getAugments();
					for (const auto& aug : *itemAugments) 
					{
						if (aug->getName() == augmentName) 
						{
							return true;
						}
					}
				}
            }
		}
	}

	return false;
}

const bool Player::hasAugment(const std::shared_ptr<BlackTek::Augment>& augment, bool checkItems)
{
	if (augments) {
		for (const auto& aug : *augments) {
			if (aug == augment) {
				return true;
			}
		}
	}

	if (checkItems) 
	{
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) 
		{
            if (const auto& item = inventory[slot]; item) 
			{
                if (item->isAugmented()) 
				{
					const auto& itemAugments = item->getAugments();
					for (const auto& aug : *itemAugments) 
					{
                        if (aug == augment) 
						{
                            return true;
                        }
                    }
                }
            }
        }
	}

	return false;
}

const std::vector<std::shared_ptr<BlackTek::Augment>>& Player::getPlayerAugments() const
{
	if (not augments)
	{
		static const std::vector<std::shared_ptr<BlackTek::Augment>> empty;
		return empty;
	}
	return *augments;
}

const bool Player::removeAugment(std::string_view augmentName)
{
	if (not augments)
		return false;

	std::vector<std::shared_ptr<BlackTek::Augment>> removed;

	std::erase_if(*augments, [&](const std::shared_ptr<BlackTek::Augment>& augment)
	{
		if (augment->getName() != augmentName)
			return false;

		augment_count -= 1;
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

		for (const auto& modifier : augment->getModifiers())
			uncacheModifier(modifier);

		removed.push_back(augment);
		return true;
	});

	for (const auto& augment : removed)
		g_events->eventPlayerOnRemoveAugment(this->getPlayer(), augment);

	return not removed.empty();
}


std::forward_list<Condition*> Player::getMuteConditions() const
{
	std::forward_list<Condition*> muteConditions;

	for (const auto& cond : conditions)
	{
		// todo: turn both continue checks into predicated filters for views
		if (cond->getTicks() <= 0)
			continue;

		const ConditionType_t type = cond->getType();

		if (type != CONDITION_MUTED and type != CONDITION_CHANNELMUTEDTICKS and type != CONDITION_YELLTICKS)
			continue;

		muteConditions.push_front(cond.get());
	}
	return muteConditions;
}

void Player::setGuild(Guild_ptr guild)
{
	if (guild == this->guild)
		return;

	GuildRank_ptr rank;
	if (guild)
	{
		rank = guild->getRankByLevel(1);
		if (not rank)
			return;
	}

	Guild_ptr oldGuild = this->guild;

	this->guildNick.clear();
	this->guild = nullptr;
	this->guildRank = nullptr;

	if (guild)
	{
		this->guild = guild;
		this->guildRank = rank;
		guild->addMember(this->getPlayer());
	}

	if (oldGuild)
		oldGuild->removeMember(this->getPlayer());
}

void Player::updateRegeneration() const
{
	if (!vocation) {
		return;
	}

	Condition* condition = getCondition(CONDITION_REGENERATION, CONDITIONID_DEFAULT);
	if (condition) {
		condition->setParam(CONDITION_PARAM_HEALTHGAIN, vocation->getHealthGainAmount());
		condition->setParam(CONDITION_PARAM_HEALTHTICKS, vocation->getHealthGainTicks() * 1000);
		condition->setParam(CONDITION_PARAM_MANAGAIN, vocation->getManaGainAmount());
		condition->setParam(CONDITION_PARAM_MANATICKS, vocation->getManaGainTicks() * 1000);
		condition->setParam(CONDITION_PARAM_SOULGAIN, vocation->getSoulGainAmount());
		condition->setParam(CONDITION_PARAM_SOULTICKS, vocation->getSoulGainTicks() * 1000);
	}
}

CreatureType_t Player::getCreatureType(const MonsterPtr& monster) const
{
	auto creatureType = CREATURETYPE_MONSTER;

	if (const auto master = monster->getMaster())
	{
		if (master->getID() == getID())
			return CREATURETYPE_SUMMON_OWN;

		if (const auto masterPlayer = master->getPlayer())
		{
			if (const auto selfParty = getParty(); selfParty and masterPlayer->getParty() == selfParty)
				return CREATURETYPE_SUMMON_PARTY;

			if (const auto selfGuild = getGuild(); selfGuild and masterPlayer->getGuild() == selfGuild)
				return CREATURETYPE_SUMMON_GUILD;

			if (const auto* view = BlackTek::MonsterAi::g_registry.View(monster->getID()); view and view->HasTarget(getID()))
				return CREATURETYPE_SUMMON_HOSTILE;

			return CREATURETYPE_SUMMON_OTHER;
		}
	}

	if (const auto* view = BlackTek::MonsterAi::g_registry.View(monster->getID()))
	{
		if (view->HasFriend(getID()))
			creatureType = CREATURETYPE_SUMMON_PARTY;
	}

	return creatureType;
}

void Player::getOpenPositionsInRadius(int radius, std::vector<Position>& out) const {
	const auto& center = getPosition();
	for (int x = -radius; x <= radius; ++x) {
		for (int y = -radius; y <= radius; ++y) {
			Position pos(center.x + x, center.y + y, center.z);
			if (pos.z != center.z) {
				continue; // make sure its same floor, maybe in future we remove this check XD
			}

			auto tile = g_game.map.getTile(pos);
			const bool isValid = tile
			and g_game.canThrowObjectTo(center, pos)
			and not Zones::ZoneManager::HasWorldFlag(pos, Zones::ZoneFlag::Protection)
			and not Zones::ZoneManager::HasWorldFlag(pos, Zones::ZoneFlag::NoPvp)
			and not tile->hasFlag(TILESTATE_FLOORCHANGE
				| TILESTATE_TELEPORT
				| TILESTATE_IMMOVABLEBLOCKSOLID
				| TILESTATE_IMMOVABLEBLOCKPATH
				| TILESTATE_IMMOVABLENOFIELDBLOCKPATH);

			if (isValid) {
				out.push_back(pos);
			}
		}
	}
}

void Player::getEquipment(std::vector<ItemPtr>& out, bool validateSlot) const
{
	const bool usingClassicSlots = g_config.GetBoolean(ConfigManager::CLASSIC_EQUIPMENT_SLOTS);
	for (uint8_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot)
	{
		if (const auto& item = inventory[slot])
		{
			if (validateSlot)
			{
				if ((item->getEquipSlot() & getPositionForSlot(static_cast<slots_t>(slot))) != 0)
				{
					if (usingClassicSlots)
					{
						if (slot == CONST_SLOT_RIGHT or slot == CONST_SLOT_LEFT)
						{
							if (item->getWeaponType() != WEAPON_NONE and item->getWeaponType() != WEAPON_AMMO)
							{
								out.push_back(item);
							}
						}
						else if (slot == CONST_SLOT_AMMO)
						{
							if (item->getWeaponType() == WEAPON_AMMO or item->getLightInfo().level > 0)
							{
								out.push_back(item);
							}
						}
						else
						{
							out.push_back(item);
						}
					}
					else
					{
						out.push_back(item);
					}
				}
			}
			else
			{
				out.push_back(item);
			}
		}
	}
}

Position Player::generateAttackPosition(std::optional<CreaturePtr> attacker, Position& defensePosition, uint8_t origin) {

	const Direction attackDirection = (attacker.has_value())
		? getDirectionTo(defensePosition, attacker.value()->getPosition())
		: getOppositeDirection(this->getDirection());
	
	// Offsets
	static constexpr std::array<std::array<int, 4>, 8> DIRECTION_PATTERNS = { {
			// x_start, x_end, y_start, y_end
			{-1, 1, -2, -1},	// NORTH:
			{1, 2, -1, 1},	// EAST:
			{-1, 1, 1, 2},	// SOUTH:
			{-2, -1, -1, 1},	// WEST:
			{-2, -1, 1, 2},	// SOUTHWEST:
			{1, 2, 1, 2},		// SOUTHEAST:
			{-2, -1, -2, -1},	// NORTHWEST:
			{1, 2, -2, -1}	// NORTHEAST:
		} };

	std::vector<Position> possibleTargets;
	possibleTargets.reserve(9);

	const auto& pattern = DIRECTION_PATTERNS[attackDirection & 0x7]; // Mask to handle diagonal directions

	auto addLocationInline = [&](int x, int y) {
		Position targetLocation{
			static_cast<uint16_t>(defensePosition.x + x),
			static_cast<uint16_t>(defensePosition.y + y),
			defensePosition.z
		};

		const auto& tile = g_game.map.getTile(targetLocation);
		const bool isValid = tile
			and g_game.canThrowObjectTo(defensePosition, targetLocation)
			and not Zones::ZoneManager::HasWorldFlag(targetLocation, Zones::ZoneFlag::Protection)
			and not Zones::ZoneManager::HasWorldFlag(targetLocation, Zones::ZoneFlag::NoPvp)
			and not tile->hasFlag(TILESTATE_FLOORCHANGE
				| TILESTATE_TELEPORT
				| TILESTATE_IMMOVABLEBLOCKSOLID
				| TILESTATE_IMMOVABLEBLOCKPATH
				| TILESTATE_IMMOVABLENOFIELDBLOCKPATH);

		if (isValid) {
			possibleTargets.emplace_back(targetLocation);
		}
	};
	
	for (int x = pattern[0]; x <= pattern[1]; ++x) {
		for (int y = pattern[2]; y <= pattern[3]; ++y) {
			addLocationInline(x, y);
		}
	}

	const size_t vectorSize = possibleTargets.size();
	const size_t index = vectorSize ? (std::rand() % vectorSize) : 0;
	return vectorSize ? possibleTargets[index] : Spells::getCasterPosition(this->getPlayer(), getOppositeDirection(this->getDirection()));
} 

std::unique_ptr<BlackTek::AreaCombat> Player::generateDeflectArea(std::optional<CreaturePtr> attacker, int32_t targetCount) const
{
	auto combatArea = std::make_unique<BlackTek::AreaCombat>();
	const auto& defendersPosition = this->getPosition();

	switch (const auto direction = (attacker.has_value()) ? getDirectionTo(defendersPosition, attacker.value()->getPosition()) : getOppositeDirection(this->getDirection())) {
	case DIRECTION_NORTH:
	case DIRECTION_EAST:
	case DIRECTION_SOUTH:
	case DIRECTION_WEST: {
		const auto targetAreas = _StandardDeflectionMap.find(targetCount)->second;
			if (!targetAreas.empty()) {
				const auto index = std::rand() % targetAreas.size();
				const auto& area = targetAreas[index];
				combatArea->setupArea(area, 5);
			}
		break;
	}
	case DIRECTION_SOUTHWEST:
	case DIRECTION_SOUTHEAST:
	case DIRECTION_NORTHWEST:
	case DIRECTION_NORTHEAST: {
		if (const auto targetAreas = _DiagonalDeflectionMap.find(targetCount)->second; !targetAreas.empty()) {
			const auto index = std::rand() % targetAreas.size();
			const auto& area = targetAreas[index];
			combatArea->setupExtArea(area, 5);
		}
		break;
	}
	[[unlikely]]
	default:
		std::cerr << "Deflection area attempted to be generated from unknown direction!" << std::endl;
		break;
	}

	return combatArea;
}


