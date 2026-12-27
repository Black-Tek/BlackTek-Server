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

#include "combat.h"
#include "game.h"
#include "creaturecontainer.h"
#include "console.h"
#include "scheduler.h"
#include "configmanager.h"
#include "events.h"
#include "itemevents.h"
#include "monster.h"
#include "spells.h"
#include "metrics.h"
#include "metrics_format.h"

#include <optional>
#include <immintrin.h>
#include "simd_dispatch.h"
#include "simd_kernels.h"

using namespace BlackTek::Constant;
using BlackTek::MatrixArea;
using BlackTek::CreateArea;

extern Game g_game;
extern ConfigManager g_config;
extern Events* g_events;
extern ItemEvents* g_itemEvents;

namespace BlackTek
{
	// Formula maps defined BEFORE g_combat_registry so they are destroyed AFTER it.
	// Combat destructors (triggered by registry teardown) still reference these maps,
	// so they must remain alive for the full lifetime of the registry.
	// new_delete_resource() avoids any dependency on the registry allocator.
	std::array<SituationFormulas, SituationFormulas::Total> g_default_situation_formulas = {};
	// Defined before g_combat_registry so they outlive the registry (destructors reference them).
	std::unordered_map<int64_t, std::unique_ptr<CombatFormulaCache>> combat_formula_cache_map;
	std::pmr::unordered_map<int64_t, CombatAreaPair> combat_area_pair_map{ std::pmr::new_delete_resource() };

	static int64_t lua_formula_id_counter_{ -2 };

    CombatRegistry g_combat_registry;

	void intrusive_ptr_release(const Combat* p) noexcept
	{
		if (--p->ref_count == 0)
		{
			BlackTek::g_combat_registry.Release(p->combat_id);
		}
	}

	CombatHandle CombatRegistry::Create()
	{
		const int64_t newId = next_id_++;
		auto [it, ok] = table_.try_emplace(newId);
		it->second.set_id(newId);
		return CombatHandle(&it->second);
	}

	CombatHandle CombatRegistry::Create(uint16_t type, uint32_t damage)
	{
		auto handle = Create();
		handle->damage_type = type;
		handle->damage = damage;
		return handle;
	}

	void CombatRegistry::Release(int64_t id)
	{
		table_.erase(id);
	}

	Combat* CombatRegistry::Get(int64_t id) noexcept
	{
		auto it = table_.find(id);
		return (it != table_.end()) ? &it->second : nullptr;
	}

	const Combat* CombatRegistry::Get(int64_t id) const noexcept
	{
		auto it = table_.find(id);
		return (it != table_.end()) ? &it->second : nullptr;
	}

	Combat::~Combat()
	{
		if (combat_id == -1)
			return;

		combat_formula_cache_map.erase(combat_id);
		combat_area_pair_map.erase(combat_id);
	}

	int64_t Combat::ensureFormulaId() noexcept
	{
		if (combat_id == -1)
			combat_id = lua_formula_id_counter_--;
		return combat_id;
	}

	void Combat::SetSituationFormulas(uint8_t situation_index, SituationFormulas&& formulas) noexcept
	{
		if (situation_index >= 4)
			return;

		const int64_t formula_id = ensureFormulaId();

		if (not formula_cache)
		{
			auto [it, ok] = combat_formula_cache_map.emplace(formula_id, std::make_unique<CombatFormulaCache>());
			formula_cache = it->second.get();
			config.set(Config::HasFormulaCache);
		}

		formula_cache->situations[situation_index] = std::move(formulas);

		config.set(k_formula_flags[situation_index]);
	}

	void Combat::RegisterCompiledFormula(uint8_t situation_index, FormulaStage stage, CompiledFormula formula) noexcept
	{
		if (situation_index >= 4 or not formula)
			return;

		if (not formula_cache)
		{
			const int64_t formula_id = ensureFormulaId();
			auto [it, ok] = combat_formula_cache_map.emplace(formula_id, std::make_unique<CombatFormulaCache>());
			formula_cache = it->second.get();
			config.set(Config::HasFormulaCache);
		}

		if (not formula_cache->compiled)
		{
			formula_cache->compiled = std::make_unique<CompiledFormulaSlots>();
			config.set(Config::HasCompiledFormula);
		}

		formula_cache->compiled->set(situation_index, static_cast<uint8_t>(stage), std::move(formula));
	}

	int32_t resolve_bind_key(Combat::BindKey key, const CreaturePtr& creature) noexcept
	{
		if (not creature)
			return 0;

		const bool is_player = creature->is_player();
		const PlayerPtr player = is_player ? creature->getPlayer() : nullptr;

		switch (key)
		{
			case Combat::BindKey::Level:
				return player ? static_cast<int32_t>(player->getLevel()) : 1;

			case Combat::BindKey::MagicLevel:
				return player ? static_cast<int32_t>(player->getMagicLevel()) : 0;

			case Combat::BindKey::SkillLevel:
				return player ? static_cast<int32_t>(player->getSkillLevel(SKILL_FIST)) : 0;

			case Combat::BindKey::Attack:
			{
				if (not player)
					return 0;
				const auto weapon = player->getWeapon(CONST_SLOT_RIGHT, false);
				return weapon ? static_cast<int32_t>(weapon->getAttack()) : static_cast<int32_t>(player->getSkillLevel(SKILL_FIST));
			}

			case Combat::BindKey::Defense:
				return static_cast<int32_t>(creature->getDefense());

			case Combat::BindKey::WeaponAttack:
			{
				if (not player)
					return 0;
				const auto weapon = player->getWeapon(CONST_SLOT_RIGHT, false);
				return weapon ? static_cast<int32_t>(weapon->getAttack()) : 0;
			}

			case Combat::BindKey::WeaponDefense:
			{
				if (not player)
					return static_cast<int32_t>(creature->getDefense());
				const auto leftHand = player->getInventoryItem(CONST_SLOT_LEFT);
				const auto rightHand = player->getInventoryItem(CONST_SLOT_RIGHT);
				if (leftHand and leftHand->getWeaponType() == WEAPON_SHIELD)
					return static_cast<int32_t>(leftHand->getDefense());
				if (rightHand and rightHand->getWeaponType() == WEAPON_SHIELD)
					return static_cast<int32_t>(rightHand->getDefense());
				if (rightHand)
					return static_cast<int32_t>(rightHand->getDefense());
				return leftHand ? static_cast<int32_t>(leftHand->getDefense()) : 0;
			}

			case Combat::BindKey::WeaponSkill:
			{
				if (not player)
					return 0;
				const auto weapon = player->getWeapon(CONST_SLOT_RIGHT, false);
				if (not weapon)
					return static_cast<int32_t>(player->getSkillLevel(SKILL_FIST));
				switch (weapon->getWeaponType())
				{
					case WEAPON_SWORD:    return static_cast<int32_t>(player->getSkillLevel(SKILL_SWORD));
					case WEAPON_AXE:      return static_cast<int32_t>(player->getSkillLevel(SKILL_AXE));
					case WEAPON_CLUB:     return static_cast<int32_t>(player->getSkillLevel(SKILL_CLUB));
					case WEAPON_DISTANCE: return static_cast<int32_t>(player->getSkillLevel(SKILL_DISTANCE));
					default:              return static_cast<int32_t>(player->getSkillLevel(SKILL_FIST));
				}
			}

			case Combat::BindKey::Health:
				return static_cast<int32_t>(creature->getHealth());

			case Combat::BindKey::MaxHealth:
				return static_cast<int32_t>(creature->getMaxHealth());

			case Combat::BindKey::Mana:
				return player ? static_cast<int32_t>(player->getMana()) : 0;

			case Combat::BindKey::MaxMana:
				return player ? static_cast<int32_t>(player->getMaxMana()) : 0;

			case Combat::BindKey::Soul:
				return player ? static_cast<int32_t>(player->getSoul()) : 0;

			case Combat::BindKey::MaxSoul:
				return player ? static_cast<int32_t>(player->getVocation()->getSoulMax()) : 0;

			case Combat::BindKey::Stamina:
				return player ? static_cast<int32_t>(player->getStaminaMinutes()) : 0;

			default: [[unlikely]]
				return 0;
		}
	}

	void Combat::AddCondition(ConditionHandle cond)
	{
		if (cond)
		{
			if (not condition_list)
				condition_list = std::make_unique<std::vector<ConditionHandle>>();
			condition_list->push_back(std::move(cond));
			config.set(Config::HasCondition);
		}
	}

	void Combat::ClearConditions() noexcept
	{
		condition_list.reset();
		config.set(Config::HasCondition, false);
	}

	void ApplyOutputPreset(Combat::OutputFactors& output, std::string_view preset) noexcept
	{
		if      (preset == "Classic")		output = Combat::ClassicOutput;
		else if (preset == "Scaled")		output = Combat::ScaledOutput;
		else if (preset == "Balanced")		output = Combat::BalancedOutput;
		else if (preset == "Absorption")	output = Combat::AbsorptionOutput;
		else if (preset == "Tabletop")		output = Combat::TabletopOutput;
		else if (preset == "Exponential")	output = Combat::ExponentialOutput;
		else
			Console::Warn("ApplyOutputPreset: unknown output formula preset '{}', retaining current preset", preset);
	}

	void ApplyDefensePreset(Combat::ResistanceFactors& output, std::string_view preset) noexcept
	{
		if      (preset == "Classic")		output = Combat::ClassicDefense;
		else if (preset == "Scaled")		output = Combat::ScaledResistance;
		else if (preset == "Balanced")		output = Combat::BalancedResistance;
		else if (preset == "Absorption")	output = Combat::AbsorptionResistance;
		else
			Console::Warn("ApplyDefensePreset: unknown defense formula preset '{}', retaining current preset", preset);
	}

	void ApplyArmorPreset(Combat::ResistanceFactors& output, std::string_view preset) noexcept
	{
		if      (preset == "Classic")		output = Combat::ClassicArmor;
		else if (preset == "Absorption")	output = Combat::AbsorptionResistance;
		else
			Console::Warn("ApplyArmorPreset: unknown armor formula preset '{}', retaining current preset", preset);
	}

	void ApplyResolutionPreset(Combat::ResolutionFactors& output, std::string_view preset) noexcept
	{
		if      (preset == "Classic")       output = Combat::ClassicResolution;
		else if (preset == "Scaled")        output = Combat::ScaledResolution;
		else if (preset == "Balanced")      output = Combat::BalancedResolution;
		else if (preset == "Absorption")    output = Combat::AbsorptionResolution;
		else if (preset == "Proportional")  output = Combat::ProportionalResolution;
		else if (preset == "Gradual")       output = Combat::GradualResolution;
		else
			Console::Warn("ApplyResolutionPreset: unknown resolution formula preset '{}', retaining current preset", preset);
	}

	void LoadFormulaDefaults(uint8_t situation_index, std::string_view output_preset, std::string_view defense_preset, std::string_view armor_preset, std::string_view resolution_preset) noexcept
	{
		if (situation_index >= 4)
			return;

		auto& sf = g_default_situation_formulas[situation_index];
		ApplyOutputPreset(sf.output, output_preset);
		ApplyDefensePreset(sf.defense, defense_preset);
		ApplyArmorPreset(sf.armor, armor_preset);
		ApplyResolutionPreset(sf.resolution, resolution_preset);
	}

	thread_local std::vector<TilePtr>			area_tile_buffer;
	thread_local std::vector<Position>			area_position_buffer;
	thread_local std::vector<CreaturePtr>		area_creature_buffer;
	thread_local std::vector<TilePtr>			area_valid_tile_buffer;
	thread_local std::vector<uint16_t>			area_xs_buffer;
	thread_local std::vector<uint16_t>			area_ys_buffer;

	struct AreaChunkBucket
	{
		const BlackTek::World::Chunk* chunk = nullptr;
		uint16_t tileCount = 0;
		std::array<uint64_t, BlackTek::World::MaxLayers> mask = {};
	};
	thread_local std::vector<AreaChunkBucket> area_chunk_buckets;
	thread_local std::vector<const BlackTek::World::Chunk*> area_position_chunks;
	thread_local std::vector<uint32_t>			batch_damage_scratch;
	thread_local std::vector<Combat::BlockType> batch_block_type_scratch;
	thread_local std::vector<int32_t>			batch_stats_scratch; // we reuse for defense/armor stats per target
	thread_local std::vector<int32_t>			batch_resistance_scratch;
	thread_local std::vector<int32_t>			batch_rng_scratch;

	struct BatchStrikeContext
	{
		const Combat*					owner	= nullptr;
		std::span<const CreaturePtr>	targets;
		size_t							base	= 0;
		size_t							index	= 0;
		bool							active	= false;
	};
	thread_local BatchStrikeContext g_batch_context;

	struct BatchSlot
	{
		uint32_t			damage;
		Combat::BlockType	block_type;
	};

	[[nodiscard]] std::optional<BatchSlot> ClaimBatchSlot(const Combat* combat, const Creature* target) noexcept
	{
		if (not g_batch_context.active or g_batch_context.owner != combat)
			return std::nullopt;

		const auto remaining = g_batch_context.targets.subspan(g_batch_context.index);
		const auto found = std::ranges::find_if(remaining, [target](const CreaturePtr& candidate) { return candidate.get() == target; });

		if (found == remaining.end())
			return std::nullopt;

		const size_t offset = g_batch_context.index + static_cast<size_t>(found - remaining.begin());
		const size_t slot = g_batch_context.base + offset;
		g_batch_context.index = offset + 1;

		return BatchSlot{ batch_damage_scratch[slot], batch_block_type_scratch[slot] };
	}

	class BatchStrikeScope
	{
	public:
		BatchStrikeScope(const Combat* combat, std::span<const CreaturePtr> targets) noexcept
			: saved(g_batch_context)
			, base(saved.base + saved.targets.size())
			, count(targets.size())
		{
			if (batch_damage_scratch.size() < base + count)
				batch_damage_scratch.resize(base + count);

			if (batch_block_type_scratch.size() < base + count)
				batch_block_type_scratch.resize(base + count);

			g_batch_context = BatchStrikeContext{ .owner = combat, .targets = targets, .base = base };
		}

		~BatchStrikeScope() { g_batch_context = saved; }

		BatchStrikeScope(const BatchStrikeScope&) = delete;
		BatchStrikeScope& operator=(const BatchStrikeScope&) = delete;

		[[nodiscard]] std::span<uint32_t>			Damages() noexcept		{ return { batch_damage_scratch.data() + base, count }; }
		[[nodiscard]] std::span<Combat::BlockType>	BlockTypes() noexcept	{ return { batch_block_type_scratch.data() + base, count }; }

		void Activate() noexcept { g_batch_context.active = true; }

	private:
		BatchStrikeContext	saved;
		size_t				base;
		size_t				count;
	};

	template<typename T>
	concept ByteLike = std::is_integral_v<T> or std::is_enum_v<T>;

	struct NoticeData
	{
		TextColor_t color = TEXTCOLOR_NONE;
		MagicEffectClasses effect = CONST_ME_NONE;
		FluidTypes_t fluid = FLUID_NONE;
		uint8_t padding = 0;
	};

	template<ByteLike T1, ByteLike T2, ByteLike T3 = FluidTypes_t>
	[[nodiscard]] constexpr uint32_t PackNotice(T1 color, T2 effect, T3 fluid = FLUID_NONE)
	{
		NoticeData data
		{
			.color = static_cast<TextColor_t>(color),
			.effect = static_cast<MagicEffectClasses>(effect),
			.fluid = static_cast<FluidTypes_t>(fluid),
			.padding = 0
		};
		return std::bit_cast<uint32_t>(data);
	}

	static NoticeData UnPackNotice(uint32_t packedValue) { return std::bit_cast<NoticeData>(packedValue); }

	struct HealNoticeData
	{
		TextColor_t        color   = TEXTCOLOR_NONE;
		MagicEffectClasses effect  = CONST_ME_NONE;
		Combat::Config     stat    = Combat::Config::PlaceHolder;
		uint8_t            padding = 0;
	};

	struct HealNotice
	{
		TextColor_t        color;
		MagicEffectClasses effect;
		std::string_view   stat_name;
	};

	template<ByteLike T1, ByteLike T2, ByteLike T3>
	[[nodiscard]] constexpr uint32_t PackHealNotice(T1 color, T2 effect, T3 stat)
	{
		HealNoticeData data
		{
			.color   = static_cast<TextColor_t>(color),
			.effect  = static_cast<MagicEffectClasses>(effect),
			.stat    = static_cast<Combat::Config>(stat),
			.padding = 0
		};
		return std::bit_cast<uint32_t>(data);
	}

	static HealNotice UnPackHealNotice(uint32_t packed)
	{
		const auto data = std::bit_cast<HealNoticeData>(packed);
		const std::string_view stat_name =
		    data.stat == Combat::Config::HealthTarget  ? "health"  :
		    data.stat == Combat::Config::ManaTarget    ? "mana"    :
		    data.stat == Combat::Config::StaminaTarget ? "stamina" :
		    data.stat == Combat::Config::SoulTarget    ? "soul"    : "";
		return { data.color, data.effect, stat_name };
	}

	namespace
	{
		const DeflectionEffectMap _StandardDeflectionMap =
		{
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

		const DeflectionEffectMap _DiagonalDeflectionMap =
		{
			{1,  {{0, 0, 0, 0, 0,
				  0, 0, 0, 0, 0,
				  0, 0, 3, 0, 0,
				  0, 0, 0, 0, 0,
				  0, 0, 0, 0, 0}}},
			{2, {{0, 0, 0, 0, 0,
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
				  0, 0, 0, 0, 0}}},
			{3, {{0, 0, 0, 0, 0,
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
				  0, 0, 0, 0, 0}}},
			{4, {{0, 0, 0, 0, 0,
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
				  0, 0, 0, 0, 0}}},
			{5, {{0, 0, 1, 0, 0,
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
				  0, 0, 0, 0, 0}}},
			{6, {{0, 0, 1, 0, 0,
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
				  0, 0, 0, 0, 0}}}
		};

		const RawArea Deflect1xArea =
		{
			0, 0, 0, 0, 0,
			0, 0, 0, 0, 0,
			0, 0, 3, 0, 0,
			0, 0, 0, 0, 0,
			0, 0, 0, 0, 0
		};

		const RawAreaVec Deflect2xAreas =
		{
			{0, 0, 0, 0, 0,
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
			 0, 0, 0, 0, 0}
		};

		const RawArea Deflect3xArea =
		{
			0, 0, 0, 0, 0,
			0, 0, 0, 0, 0,
			0, 1, 3, 1, 0,
			0, 0, 0, 0, 0,
			0, 0, 0, 0, 0
		};

		const RawAreaVec Deflect4xAreas =
		{
			{0, 0, 0, 0, 0,
			 0, 0, 1, 0, 0,
			 0, 1, 3, 1, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 1, 1, 1, 0,
			 0, 0, 3, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0}
		};

		const RawAreaVec Deflect5xAreas =
		{
			{0, 0, 0, 0, 0,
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
			 0, 0, 0, 0, 0}
		};

		const RawAreaVec Deflect6xAreas =
		{
			{0, 0, 0, 0, 0,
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
			 0, 0, 0, 0, 0}
		};

		const RawAreaVec DeflectDiagonal2xAreas =
		{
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
		};

		const RawAreaVec DeflectDiagonal3xAreas =
		{
			{0, 0, 0, 0, 0,
			 0, 0, 1, 0, 0,
			 0, 1, 3, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0},
			{0, 0, 0, 0, 0,
			 0, 0, 0, 0, 0,
			 0, 0, 3, 1, 0,
			 0, 0, 1, 0, 0,
			 0, 0, 0, 0, 0}
		};

		const RawAreaVec DeflectDiagonal4xAreas =
		{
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
		};

		const RawAreaVec DeflectDiagonal5xAreas =
		{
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
		};

		const RawAreaVec DeflectDiagonal6xAreas =
		{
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
		};

	}

	namespace
	{
		constexpr uint32_t kScatterRejectFlags = TILESTATE_FLOORCHANGE
			| TILESTATE_TELEPORT
			| TILESTATE_IMMOVABLEBLOCKSOLID
			| TILESTATE_IMMOVABLEBLOCKPATH
			| TILESTATE_IMMOVABLENOFIELDBLOCKPATH;

		[[nodiscard]] bool isValidScatterTile(const TilePtr& tile, const Position& origin, const Position& dest) noexcept
		{
			return tile
				and g_game.canThrowObjectTo(origin, dest)
				and not Zones::ZoneManager::HasWorldFlag(dest, Zones::ZoneFlag::Protection)
				and not Zones::ZoneManager::HasWorldFlag(dest, Zones::ZoneFlag::NoPvp)
				and not tile->hasFlag(kScatterRejectFlags);
		}
	}

	Position Combat::generateAttackPosition(const CreaturePtr& attacker, const PlayerPtr& defender) noexcept
	{
		const auto defense_position = defender->getPosition();
		const Direction attackDirection = attacker
			? getDirectionTo(defense_position, attacker->getPosition())
			: getOppositeDirection(defender->getDirection());

		static constexpr std::array<std::array<int, 4>, 8> DIRECTION_PATTERNS = 
		{ {
				// x_start, x_end, y_start, y_end
				{-1, 1, -2, -1},		// NORTH:
				{1, 2, -1, 1},			// EAST:
				{-1, 1, 1, 2},			// SOUTH:
				{-2, -1, -1, 1},		// WEST:
				{-2, -1, 1, 2},			// SOUTHWEST:
				{1, 2, 1, 2},			// SOUTHEAST:
				{-2, -1, -2, -1},		// NORTHWEST:
				{1, 2, -2, -1}			// NORTHEAST:
		} };

		std::vector<Position> possibleTargets;
		possibleTargets.reserve(9);

		const auto& pattern = DIRECTION_PATTERNS[attackDirection & 0x7]; // this is a mask to handle diagonal directions

		auto addLocationInline = [&](int x, int y)
		{
			const Position targetLocation
			{
				static_cast<uint16_t>(defense_position.x + x),
				static_cast<uint16_t>(defense_position.y + y),
				defense_position.z
			};
			const auto& tile = g_game.map.getTile(targetLocation);
			if (isValidScatterTile(tile, defense_position, targetLocation))
				possibleTargets.emplace_back(targetLocation);
		};

		for (int x = pattern[0]; x <= pattern[1]; ++x)
			for (int y = pattern[2]; y <= pattern[3]; ++y)
				addLocationInline(x, y);

		const size_t vectorSize = possibleTargets.size();
		const size_t index = vectorSize ? static_cast<size_t>(uniform_random(0, static_cast<int32_t>(vectorSize) - 1)) : 0;
		return vectorSize ? possibleTargets[index] : Spells::getCasterPosition(defender, getOppositeDirection(defender->getDirection()));
	}

	std::unique_ptr<AreaCombat> Combat::generateDeflectArea(const CreaturePtr& attacker, const PlayerPtr& defender, int32_t targetCount) noexcept
	{
		auto combatArea = std::make_unique<AreaCombat>();
		const auto& defendersPosition = defender->getPosition();

		switch (const auto direction = attacker
			? getDirectionTo(defendersPosition, attacker->getPosition())
			: getOppositeDirection(defender->getDirection()))
		{
			case DIRECTION_NORTH:		[[fallthrough]];
			case DIRECTION_EAST:		[[fallthrough]];
			case DIRECTION_SOUTH:		[[fallthrough]];
			case DIRECTION_WEST:
			{
				if (const auto it = _StandardDeflectionMap.find(targetCount); it != _StandardDeflectionMap.end() and not it->second.empty())
				{
					const auto& targetAreas = it->second;
					const auto index = static_cast<size_t>(uniform_random(0, static_cast<int32_t>(targetAreas.size()) - 1));
					combatArea->setupArea(targetAreas[index], 5);
				}
				break;
			}
			case DIRECTION_SOUTHWEST:	[[fallthrough]];
			case DIRECTION_SOUTHEAST:	[[fallthrough]];
			case DIRECTION_NORTHWEST:	[[fallthrough]];
			case DIRECTION_NORTHEAST:
			{
				if (const auto it = _StandardDeflectionMap.find(targetCount); it != _StandardDeflectionMap.end() and not it->second.empty())
				{
					const auto& targetAreas = it->second;
					const auto index = static_cast<size_t>(uniform_random(0, static_cast<int32_t>(targetAreas.size()) - 1));
					combatArea->setupArea(targetAreas[index], 5);
				}
				if (const auto it = _DiagonalDeflectionMap.find(targetCount); it != _DiagonalDeflectionMap.end() and not it->second.empty())
				{
					const auto& targetAreas = it->second;
					const auto index = static_cast<size_t>(uniform_random(0, static_cast<int32_t>(targetAreas.size()) - 1));
					combatArea->setupExtArea(targetAreas[index], 5);
				}
				break;
			}
					
			default:[[unlikely]]
				Console::Warn("Combat::generateDeflectArea: encountered direction outside expected enum range, deflect area not generated");
				break;
		}

		return combatArea;
	}

	void Combat::getOpenPositionsInRadius(const PlayerPtr& defender, int radius, std::vector<Position>& output) noexcept
	{
		const auto& center = defender->getPosition();
		for (int x = -radius; x <= radius; ++x)
		{
			for (int y = -radius; y <= radius; ++y)
			{
				Position position(center.x + x, center.y + y, center.z);
				const auto tile = g_game.map.getTile(position);
				if (isValidScatterTile(tile, center, position))
					output.push_back(position);
			}
		}
	}
	
	// Note: We chose not to reduce the damage on the combat object calling this method, inside this method,
	// we chose to handle it this way so that we can make this a static method which is only responsible
	// for creating and executing new damages
	void Combat::deflect_damage(const CreaturePtr& attacker, const PlayerPtr& defender, uint32_t amount, uint16_t damageType, uint8_t distanceEffect, uint8_t impactEffect) noexcept
	{
		constexpr int32_t DAMAGE_DIVIDER = 50;
		constexpr int32_t MAX_TARGETS = 6;
		const int32_t calculatedTargets = std::min<int32_t>(static_cast<int32_t>(std::round(static_cast<double>(amount) / DAMAGE_DIVIDER)) + 1, MAX_TARGETS);

		const auto attackPos = generateAttackPosition(attacker, defender);
		auto damageArea = generateDeflectArea(attacker, defender, calculatedTargets);

		auto deflect = g_combat_registry.Create(damageType, static_cast<uint32_t>(std::round(static_cast<double>(amount) / calculatedTargets)));
		deflect->config.set(Config::Aggressive);
		deflect->config.set(Config::TopTargetOnly);
		deflect->config.set(Config::TrueDamage);
		deflect->config.set(Config::HasArea);
		deflect->config.set(Config::IsDeflect);
		deflect->config.set(Config::AttackModified);
		deflect->config.set(Config::DefenseModified);
		deflect->distanceEffect = distanceEffect;
		deflect->origin = Origin::Deflect;
		deflect->impactEffect = (impactEffect == CONST_ME_NONE)	? CombatTypeToAreaEffect(static_cast<CombatType_t>(damageType)) : impactEffect;
		deflect->setArea(std::move(damageArea));
		deflect->execute(defender, attackPos);
	}

	uint32_t Combat::ricochetDamage(const PlayerPtr& defender, uint32_t amount, uint16_t damageType, uint8_t distanceEffect, uint8_t impactEffect) noexcept
	{
		std::vector<Position> targetList;
		getOpenPositionsInRadius(defender, 3, targetList);

		if (targetList.empty())
			return 0;

		const auto& targetPos = targetList[uniform_random(0, targetList.size() - 1)];

		auto damageArea = std::make_unique<AreaCombat>();
		damageArea->setupArea(Deflect1xArea, 5);

		auto ricochet = g_combat_registry.Create(damageType, amount);
		ricochet->config.set(Config::Aggressive);
		ricochet->config.set(Config::TopTargetOnly);
		ricochet->config.set(Config::TrueDamage);
		ricochet->config.set(Config::HasArea);
		ricochet->config.set(Config::IsRicochet);
		ricochet->config.set(Config::AttackModified);
		ricochet->config.set(Config::DefenseModified);
		ricochet->distanceEffect = distanceEffect;
		ricochet->origin = Origin::Ricochet;
		ricochet->impactEffect = (impactEffect == CONST_ME_NONE) ? CombatTypeToAreaEffect(static_cast<CombatType_t>(damageType)) : impactEffect;
		ricochet->setArea(std::move(damageArea));
		ricochet->execute(defender, targetPos);
		return amount;
	}




	struct DamageLocationSoA
	{
		std::vector<int16_t> spreads;
		std::vector<int16_t> forwards;
		int32_t              max_extent = 0;
	};

	static DamageLocationSoA CreateDamageLocations(const MatrixArea& area)
	{
		if (area.GetRows() == 0 or area.GetCols() == 0)
			return {};

		const auto [cx, cy] = area.GetCenter();

		DamageLocationSoA result;
		int32_t max_extent = 0;

		for (uint32_t row = 0; row < area.GetRows(); ++row)
		{
			for (uint32_t col = 0; col < area.GetCols(); ++col)
			{
				if (area(row, col))
				{
					const int16_t spread  = static_cast<int16_t>(static_cast<int32_t>(col) - static_cast<int32_t>(cx));
					const int16_t forward = static_cast<int16_t>(static_cast<int32_t>(row) - static_cast<int32_t>(cy));
					result.spreads.push_back(spread);
					result.forwards.push_back(forward);
					max_extent = std::max(max_extent, std::max(std::abs(static_cast<int32_t>(spread)), std::abs(static_cast<int32_t>(forward))));
				}
			}
		}

		result.max_extent = max_extent;
		return result;
	}

	void Combat::setArea(std::unique_ptr<AreaCombat> const area)
	{
		if (not area)
			return;

		CombatArea cardinal  = area->GetCombatArea();
		CombatArea extended  = area->GetExtCombatArea();

		const bool hasCard     = std::ranges::any_of(cardinal.spreads, [](const auto& d) { return not d.empty(); });
		const bool hasExtended = std::ranges::any_of(extended.spreads, [](const auto& d) { return not d.empty(); });

		if (hasCard or hasExtended)
		{
			auto& pair = combat_area_pair_map[ensureFormulaId()];
			if (hasCard)     pair.area          = std::move(cardinal);
			if (hasExtended) pair.extended_area  = std::move(extended);
			cached_areas = &pair;
			config.set(Config::HasArea);
			if (hasExtended) config.set(Config::HasExtArea);
		}
	}


	ValidatedArea Combat::buildValidatedArea(
		const Position& caster_position,
		const Position& center,
		const uint32_t  flag_reject,
		const bool      config_ignore_barriers,
		const bool      reject_protection_zone) const noexcept
	{
		area_position_buffer.clear();
		area_tile_buffer.clear();

		const int32_t dx = Position::getOffsetX(center, caster_position);
		const int32_t dy = Position::getOffsetY(center, caster_position);
		const int16_t* spreads_ptr   = nullptr;
		const int16_t* forwards_ptr  = nullptr;
		size_t         loc_count     = 0;
		int32_t        stored_max_extent = 0;

		if (config.test(Config::HasArea))
		{
			if ((dx != 0) and (dy != 0) and config.test(Config::HasExtArea))
			{
				Direction diagonalDirection;
				if (dx < 0 and dy < 0) diagonalDirection = DIRECTION_NORTHWEST;
				else if (dx > 0 and dy < 0) diagonalDirection = DIRECTION_NORTHEAST;
				else if (dx < 0)            diagonalDirection = DIRECTION_SOUTHWEST;
				else                        diagonalDirection = DIRECTION_SOUTHEAST;

				const uint8_t slot = static_cast<uint8_t>(diagonalDirection) ^ DIRECTION_DIAGONAL_MASK;
				spreads_ptr  = cached_areas->extended_area.spreads[slot].data();
				forwards_ptr = cached_areas->extended_area.forwards[slot].data();
				loc_count    = cached_areas->extended_area.spreads[slot].size();
				stored_max_extent = cached_areas->extended_area.max_extent;
			}

			if (not spreads_ptr)
			{
				Direction cardinalDirection;
				if (dx < 0) cardinalDirection = DIRECTION_WEST;
				else if (dx > 0) cardinalDirection = DIRECTION_EAST;
				else if (dy < 0) cardinalDirection = DIRECTION_NORTH;
				else             cardinalDirection = DIRECTION_SOUTH;

				spreads_ptr  = cached_areas->area.spreads[cardinalDirection].data();
				forwards_ptr = cached_areas->area.forwards[cardinalDirection].data();
				loc_count    = cached_areas->area.spreads[cardinalDirection].size();
				stored_max_extent = cached_areas->area.max_extent;
			}
		}

		const int32_t distance = std::max(std::abs(dx), std::abs(dy));

		const auto try_emit = [&](const TilePtr& tile, const Position& position) noexcept
			{
				if ((tile->getFlags() & flag_reject) != 0u)
					return;
				if (reject_protection_zone and Zones::ZoneManager::HasWorldFlag(*tile, Zones::ZoneFlag::Protection))
					return;
				if (not config_ignore_barriers and not Combat::IsAreaSightClear(center, position))
					return;
				area_position_buffer.push_back(position);
				area_tile_buffer.push_back(tile);
			};

		if (not spreads_ptr or loc_count == 0)
		{
			if (not config.test(Config::HasArea))
			{
				if (const auto& tile = g_game.map.getTile(center))
					try_emit(tile, center);
			}
			return { area_position_buffer, area_tile_buffer, distance, 0 };
		}

		const uint16_t base_x = center.x;
		const uint16_t base_y = center.y;

		area_xs_buffer.resize(loc_count);
		area_ys_buffer.resize(loc_count);
		SIMD::gen_positions(spreads_ptr, forwards_ptr, loc_count, base_x, base_y,
			area_xs_buffer.data(), area_ys_buffer.data());

		BlackTek::World::ChunkCoord lastChunkCoord{};
		const BlackTek::World::Chunk* lastChunk = nullptr;
		bool haveLastChunk = false;

		const auto resolveChunk = [&](const uint16_t wx, const uint16_t wy) noexcept -> const BlackTek::World::Chunk*
			{
				const BlackTek::World::ChunkCoord coord = BlackTek::World::ToChunkCoord(wx, wy);
				if (not haveLastChunk or coord != lastChunkCoord)
				{
					lastChunk = g_game.map.getChunk(wx, wy);
					lastChunkCoord = coord;
					haveLastChunk = true;
				}
				return lastChunk;
			};

		if (config.test(Config::MultiLevel))
		{
			const int  casterZ = static_cast<int>(caster_position.z);
			const bool ignore_ground = config.test(Config::IgnoreGround);

			const int floor_range = g_config.GetNumber(ConfigManager::MULTILEVEL_FLOOR_RANGE);

			const uint8_t minZ = ignore_ground
				? static_cast<uint8_t>(std::max(0, casterZ - floor_range))
				: static_cast<uint8_t>(casterZ);
			const uint8_t maxZ = static_cast<uint8_t>(std::min(BlackTek::World::MaxLayers - 1, casterZ + floor_range));

			const size_t upper = loc_count * static_cast<size_t>(maxZ - minZ + 1);
			area_position_buffer.reserve(upper);
			area_tile_buffer.reserve(upper);

			if (ignore_ground)
			{
				for (uint8_t z = minZ; z <= maxZ; ++z)
				{
					for (size_t k = 0; k < loc_count; ++k)
					{
						const uint16_t wx = area_xs_buffer[k];
						const uint16_t wy = area_ys_buffer[k];
						const auto& tile = g_game.map.getTileInChunk(resolveChunk(wx, wy), wx, wy, z);

						if (not tile)
							continue;

						try_emit(tile, Position(wx, wy, z));
					}
				}
			}
			else
			{
				for (size_t k = 0; k < loc_count; ++k)
				{
					const uint16_t wx = area_xs_buffer[k];
					const uint16_t wy = area_ys_buffer[k];
					const auto* chunk = resolveChunk(wx, wy);

					for (uint8_t z = minZ; z <= maxZ; ++z)
					{
						const auto& tile = g_game.map.getTileInChunk(chunk, wx, wy, z);
						if (tile and tile->getGround())
						{
							try_emit(tile, Position(wx, wy, z));
							break;
						}
					}
				}
			}
		}
		else
		{
			area_position_buffer.reserve(loc_count);
			area_tile_buffer.reserve(loc_count);

			const uint8_t z = center.z;
			for (size_t k = 0; k < loc_count; ++k)
			{
				const uint16_t wx = area_xs_buffer[k];
				const uint16_t wy = area_ys_buffer[k];
				const auto& tile = g_game.map.getTileInChunk(resolveChunk(wx, wy), wx, wy, z);

				if (not tile)
					continue;

				try_emit(tile, Position(wx, wy, z));
			}
		}

		return { area_position_buffer, area_tile_buffer, distance, stored_max_extent };
	}

	const DamageArea Combat::getAreaPositions(const Position& caster_position, const Position& targetPos)
	{
		area_position_buffer.clear();
		area_tile_buffer.clear();

		const int32_t dx = Position::getOffsetX(targetPos, caster_position);
		const int32_t dy = Position::getOffsetY(targetPos, caster_position);
		const int16_t* spreads_ptr  = nullptr;
		const int16_t* forwards_ptr = nullptr;
		size_t         loc_count    = 0;
		int32_t stored_max_extent   = 0;

		if (config.test(Config::HasArea))
		{
			if ((dx != 0) and (dy != 0) and config.test(Config::HasExtArea))
			{
				Direction diagonalDirection;
				if      (dx < 0 and dy < 0) diagonalDirection = DIRECTION_NORTHWEST;
				else if (dx > 0 and dy < 0) diagonalDirection = DIRECTION_NORTHEAST;
				else if (dx < 0)            diagonalDirection = DIRECTION_SOUTHWEST;
				else                        diagonalDirection = DIRECTION_SOUTHEAST;

				const uint8_t slot = static_cast<uint8_t>(diagonalDirection) ^ DIRECTION_DIAGONAL_MASK;
				spreads_ptr  = cached_areas->extended_area.spreads[slot].data();
				forwards_ptr = cached_areas->extended_area.forwards[slot].data();
				loc_count    = cached_areas->extended_area.spreads[slot].size();
				stored_max_extent = cached_areas->extended_area.max_extent;
			}

			if (not spreads_ptr)
			{
				Direction cardinalDirection;
				if      (dx < 0) cardinalDirection = DIRECTION_WEST;
				else if (dx > 0) cardinalDirection = DIRECTION_EAST;
				else if (dy < 0) cardinalDirection = DIRECTION_NORTH;
				else             cardinalDirection = DIRECTION_SOUTH;

				spreads_ptr  = cached_areas->area.spreads[cardinalDirection].data();
				forwards_ptr = cached_areas->area.forwards[cardinalDirection].data();
				loc_count    = cached_areas->area.spreads[cardinalDirection].size();
				stored_max_extent = cached_areas->area.max_extent;
			}
		}

		if (not spreads_ptr or loc_count == 0)
		{
			if (not config.test(Config::HasArea))
				area_position_buffer.push_back(targetPos);

			const int32_t noAreaDistance = std::max(std::abs(dx), std::abs(dy));
			return { std::move(area_position_buffer), noAreaDistance, 0 };
		}

		const uint16_t base_x = targetPos.x;
		const uint16_t base_y = targetPos.y;

		// Pre-compute all positions via SIMD gen_positions
		area_xs_buffer.resize(loc_count);
		area_ys_buffer.resize(loc_count);
		SIMD::gen_positions(spreads_ptr, forwards_ptr, loc_count, base_x, base_y,
			area_xs_buffer.data(), area_ys_buffer.data());

		if (config.test(Config::MultiLevel))
		{
			const int casterZ          = static_cast<int>(caster_position.z);
			const bool ignore_ground   = config.test(Config::IgnoreGround);
			static const int floor_range = g_config.GetNumber(ConfigManager::MULTILEVEL_FLOOR_RANGE);

			const uint8_t minZ = ignore_ground
				? static_cast<uint8_t>(std::max(0, casterZ - floor_range))
				: static_cast<uint8_t>(casterZ);
			const uint8_t maxZ = static_cast<uint8_t>(std::min(BlackTek::World::MaxLayers - 1, casterZ + floor_range));

			if (ignore_ground)
			{
				const size_t total = loc_count * static_cast<size_t>(maxZ - minZ + 1);
				area_position_buffer.resize(total);
				Position* dst = area_position_buffer.data();

				for (uint8_t z = minZ; z <= maxZ; ++z)
				{
					for (size_t k = 0; k < loc_count; ++k)
						*dst++ = Position(area_xs_buffer[k], area_ys_buffer[k], z);
				}
			}
			else
			{
				area_position_buffer.reserve(loc_count);
				area_tile_buffer.reserve(loc_count);

				BlackTek::World::ChunkCoord lastChunkCoord{};
				const BlackTek::World::Chunk* lastChunk = nullptr;
				bool haveLastChunk = false;

				for (size_t k = 0; k < loc_count; ++k)
				{
					const uint16_t wx = area_xs_buffer[k];
					const uint16_t wy = area_ys_buffer[k];

					const BlackTek::World::ChunkCoord coord = BlackTek::World::ToChunkCoord(wx, wy);
					if (not haveLastChunk or coord != lastChunkCoord)
					{
						lastChunk = g_game.map.getChunk(wx, wy);
						lastChunkCoord = coord;
						haveLastChunk = true;
					}

					for (uint8_t z = minZ; z <= maxZ; ++z)
					{
						const auto& tile = g_game.map.getTileInChunk(lastChunk, wx, wy, z);
						if (tile and tile->getGround())
						{
							area_position_buffer.emplace_back(wx, wy, z);
							area_tile_buffer.push_back(tile);
							break;
						}
					}
				}
			}
		}
		else
		{
			area_position_buffer.resize(loc_count);
			const uint8_t z = targetPos.z;
			for (size_t k = 0; k < loc_count; ++k)
				area_position_buffer[k] = Position(area_xs_buffer[k], area_ys_buffer[k], z);
		}

		const int32_t distance = std::max(std::abs(dx), std::abs(dy));
		return { std::move(area_position_buffer), distance, stored_max_extent };
	}

	bool Combat::isProtected(const PlayerConstPtr& attacker, const PlayerConstPtr& target)
	{
		uint32_t protectionLevel = g_config.GetNumber(ConfigManager::PROTECTION_LEVEL);
		if (target->getLevel() < protectionLevel or attacker->getLevel() < protectionLevel) 
		{
			return true;
		}

		if (not attacker->getVocation()->allowsPvp() or not target->getVocation()->allowsPvp()) 
		{
			return true;
		}

		if (attacker->getSkull() == SKULL_BLACK and attacker->getSkullClient(target) == SKULL_NONE) 
		{
			return true;
		}

		return false;
	}

	namespace
	{
		[[nodiscard]] constexpr uint16_t resolve_persistent_item(uint16_t itemId) noexcept
		{
			switch (itemId)
			{
				case ITEM_FIREFIELD_PERSISTENT_FULL:   return ITEM_FIREFIELD_PVP_FULL;
				case ITEM_FIREFIELD_PERSISTENT_MEDIUM: return ITEM_FIREFIELD_PVP_MEDIUM;
				case ITEM_FIREFIELD_PERSISTENT_SMALL:  return ITEM_FIREFIELD_PVP_SMALL;
				case ITEM_ENERGYFIELD_PERSISTENT:      return ITEM_ENERGYFIELD_PVP;
				case ITEM_POISONFIELD_PERSISTENT:      return ITEM_POISONFIELD_PVP;
				case ITEM_MAGICWALL_PERSISTENT:        return ITEM_MAGICWALL;
				case ITEM_WILDGROWTH_PERSISTENT:       return ITEM_WILDGROWTH;
				default:                               return itemId;
			}
		}

		[[nodiscard]] constexpr uint16_t resolve_nopvp_item(uint16_t itemId) noexcept
		{
			switch (itemId)
			{
				case ITEM_FIREFIELD_PVP_FULL: return ITEM_FIREFIELD_NOPVP;
				case ITEM_POISONFIELD_PVP:    return ITEM_POISONFIELD_NOPVP;
				case ITEM_ENERGYFIELD_PVP:    return ITEM_ENERGYFIELD_NOPVP;
				case ITEM_MAGICWALL:          return ITEM_MAGICWALL_NOPVP;
				case ITEM_WILDGROWTH:         return ITEM_WILDGROWTH_NOPVP;
				default:                      return itemId;
			}
		}

		[[nodiscard]] constexpr bool triggers_in_fight(uint16_t itemId) noexcept
		{
			return itemId == ITEM_FIREFIELD_PVP_FULL
				or itemId == ITEM_POISONFIELD_PVP
				or itemId == ITEM_ENERGYFIELD_PVP;
		}

[[nodiscard]] constexpr std::string resolve_target_code(Combat::TargetCode code) noexcept
		{
			switch (code)
			{
				case Combat::TargetCode::UnknownFailure:			return "Failure";
				case Combat::TargetCode::Valid:						return "Valid";
				case Combat::TargetCode::YouAreInProtectionZone:	return "You are in protection zone";
				case Combat::TargetCode::CanNotAttackThisPlayer:	return "You can not attack this player";
				case Combat::TargetCode::TargetIsInProtectionZone:	return "Target is in protection zone";
				case Combat::TargetCode::CanNotAttackThisMonster:	return "Can not attack this monster";
				case Combat::TargetCode::PlayerIsUnMarked:			return "Player is UnMarked";
				case Combat::TargetCode::CanNotWieldWeapon:			return "You are unable to wield this weapon";
				case Combat::TargetCode::NotEnoughRoom:				return "There is not enough room";
				case Combat::TargetCode::FirstGoUpStairs:			return "First go upstairs";
				case Combat::TargetCode::FirstGoDownStairs:			return "First go downstairs";
				default:											return "Failure";
			}
		}
	}

	void Combat::apply_effects(const SpectatorVec& spectators, const CreaturePtr& caster, std::span<const TilePtr> tiles)
	{
		if (tiles.empty()) [[unlikely]]
			return;

		const uint16_t baseItemId	= (itemId != 0) ? resolve_persistent_item(itemId) : 0;
		const bool hasItem			= baseItemId != 0;
		//const bool hasCallback		= tileCallback != nullptr;
		const bool hasEffect		= impactEffect != CONST_ME_NONE;
		const bool canFight			= hasItem and triggers_in_fight(baseItemId);

		PlayerPtr casterPlayer;
		bool isNoPvpWorld			= false;
		bool inFightConsumed		= false;
		uint32_t casterID			= 0;

		isNoPvpWorld      = (g_game.getWorldType() == WORLD_TYPE_NO_PVP);
		if (caster)
		{
			const auto master = caster->isSummon() ? caster->getMaster() : nullptr;
			casterPlayer = master ? master->getPlayer() : caster->getPlayer();
			casterID = caster->getID();
		}

		for (const auto& tile : tiles)
		{
			if (hasItem)
			{
				uint16_t itemId = baseItemId;

				if (casterPlayer)
				{
					if (isNoPvpWorld or Zones::ZoneManager::HasWorldFlag(*tile, Zones::ZoneFlag::NoPvp)) [[unlikely]]
					{
						itemId = resolve_nopvp_item(itemId);
					}
					else if (canFight and not inFightConsumed) [[unlikely]]
					{
						casterPlayer->addInFightTicks();
						inFightConsumed = true;
					}
				}

				auto item = Item::CreateItem(itemId);

				if (not item) [[unlikely]]
				{
					Console::Error("Combat::apply_effects: Item::CreateItem returned null for item id {}", itemId);
					continue;
				}

				item->setOwner(casterID);

				ReturnValue return_value = g_game.internalAddItem({ .tile = tile }, item);
				auto decay = (return_value == RETURNVALUE_NOERROR) and item->canDecay();

				if (decay) [[likely]]
					g_game.startDecay(item);
			}

			if (hasEffect)
				Game::addMagicEffect(spectators, tile->getPosition(), impactEffect);
		}
	}

	Combat::TargetCode Combat::target(const PlayerPtr& caster, const PlayerPtr& victim) const noexcept
	{
		// for now we will still hardcode all of these restrictions, but eventually, they can all be moved to lua.
		if (damage_type == DamageType::Healing)
			return Combat::TargetCode::Valid;

		const bool attack_blocked = caster->hasFlag(PlayerFlag_CannotAttackPlayer) or isProtected(caster, victim) or victim->hasFlag(PlayerFlag_CannotBeAttacked);

		if (attack_blocked)
			return Combat::TargetCode::CanNotAttackThisPlayer;

		const auto casterTile = caster->getTile();
		const auto victimTile = victim->getTile();
		const bool attacker_blocked = Zones::ZoneManager::HasWorldFlag(casterTile, Zones::ZoneFlag::NoPvp) or Zones::ZoneManager::HasWorldFlag(casterTile, Zones::ZoneFlag::Protection);
		const bool target_protected = Zones::ZoneManager::HasWorldFlag(victimTile, Zones::ZoneFlag::NoPvp) or Zones::ZoneManager::HasWorldFlag(victimTile, Zones::ZoneFlag::Protection);

		if (attacker_blocked)
			return Combat::TargetCode::YouAreInProtectionZone;

		if (target_protected)
			return Combat::TargetCode::TargetIsInProtectionZone;

		// if (victim has creature event tryTargetCombat() ) then

		return Combat::TargetCode::Valid;
	}

	Combat::TargetCode Combat::target(const PlayerPtr& caster, const MonsterPtr& victim) const noexcept
	{
		if (damage_type == DamageType::Healing)
			return Combat::TargetCode::Valid;

		if (caster->hasFlag(PlayerFlag_CannotAttackMonster))
			return Combat::TargetCode::CanNotAttackThisMonster;

		if (not caster->hasFlag(PlayerFlag_IgnoreProtectionZone))
		{
			if (Zones::ZoneManager::HasWorldFlag(caster->getTile(), Zones::ZoneFlag::Protection))
				return Combat::TargetCode::YouAreInProtectionZone;

			if (Zones::ZoneManager::HasWorldFlag(victim->getTile(), Zones::ZoneFlag::Protection))
				return Combat::TargetCode::TargetIsInProtectionZone;
		}

		if (victim->isSummon() and victim->getMaster()->getPlayer() and victim->getZone() == ZONE_NOPVP)
			return Combat::TargetCode::TargetIsInProtectionZone;

		return Combat::TargetCode::Valid;
	}

	Combat::TargetCode Combat::target(const MonsterPtr& attacker, const PlayerPtr& victim) const noexcept
	{
		if (damage_type == DamageType::Healing)
			return Combat::TargetCode::Valid;

		if (victim->hasFlag(PlayerFlag_CannotBeAttacked))
			return Combat::TargetCode::CanNotAttackThisPlayer;

		const auto& master = attacker->getMaster();
		const auto& commander = (master) ? ((master->is_player()) ? master->getPlayer() : nullptr) : nullptr;

		if (not (commander and commander->hasFlag(PlayerFlag_IgnoreProtectionZone)))
		{
			if (Zones::ZoneManager::HasWorldFlag(attacker->getTile(), Zones::ZoneFlag::Protection))
				return Combat::TargetCode::YouAreInProtectionZone;

			if (Zones::ZoneManager::HasWorldFlag(victim->getTile(), Zones::ZoneFlag::Protection))
				return Combat::TargetCode::TargetIsInProtectionZone;
		}

		if (commander)
		{
			const bool attack_blocked = commander->hasFlag(PlayerFlag_CannotAttackPlayer) or isProtected(commander, victim);

			if (attack_blocked)
				return Combat::TargetCode::CanNotAttackThisPlayer;

			if (Zones::ZoneManager::HasWorldFlag(victim->getTile(), Zones::ZoneFlag::NoPvp))
				return Combat::TargetCode::TargetIsInProtectionZone;

		}
		return Combat::TargetCode::Valid;
	}

	Combat::TargetCode Combat::target(const MonsterPtr& attacker, const MonsterPtr& victim) const noexcept
	{
		if (damage_type == DamageType::Healing) // probably instances a monster shouldn't be able to heal a monster?
			return Combat::TargetCode::Valid;

		if (attacker == victim)
			return isAggressive() ? Combat::TargetCode::CanNotAttackThisMonster : Combat::TargetCode::Valid;

		const bool commander = attacker->getMaster() and attacker->getMaster()->is_player();
		const bool ward = victim->getMaster() and victim->getMaster()->is_player();

		if (not commander and not ward)
			return Combat::TargetCode::CanNotAttackThisMonster;
		// this is classic style rules, monsters don't harm other monsters in general, we will want this to be the users decision
		// todo: this prevention on targetting doesn't stop aoe's from damaging, so that needs to be addressed

		return Combat::TargetCode::Valid;
	}

	Combat::TargetCode Combat::target(const CreaturePtr& attacker, const CreaturePtr& defender) const noexcept
	{
		if (not attacker or not defender)
			return TargetCode::UnknownFailure;

		using namespace BlackTek;
		auto switch_mask = (static_cast<uint32_t>(attacker->getCreatureSubType()) << 16 | static_cast<uint32_t>(defender->getCreatureSubType()) << 8);

		switch (switch_mask)
		{
			case Constant::Player_Vs_Player:	return target(PlayerCast(attacker), PlayerCast(defender));
			case Constant::Player_Vs_Monster:	return target(PlayerCast(attacker), MonsterCast(defender));
			case Constant::Monster_Vs_Player:	return target(MonsterCast(attacker), PlayerCast(defender));
			case Constant::Monster_Vs_Monster:	return target(MonsterCast(attacker), MonsterCast(defender));
			default: [[unlikely]]
				Console::Warn("Combat::target: unrecognized creature sub-type combination (mask={:#x})", switch_mask);
				break;
		}
		return TargetCode::UnknownFailure;
	}

	Combat::TargetCode Combat::target(const PlayerPtr& attacker, const Position& target_location) const noexcept
	{
		const auto tile = g_game.map.getTile(target_location);

		if (not tile)
			return Combat::TargetCode::NotEnoughRoom;

		if (tile->hasProperty(CONST_PROP_BLOCKPROJECTILE) or tile->hasFlag(TILESTATE_FLOORCHANGE) or tile->getTeleportItem())
			return Combat::TargetCode::NotEnoughRoom;

		const auto& attacker_pos = attacker->getPosition();

		if (attacker_pos.z < target_location.z)
			return Combat::TargetCode::FirstGoDownStairs;

		if (attacker_pos.z > target_location.z)
			return Combat::TargetCode::FirstGoUpStairs;

		if (attacker->hasFlag(PlayerFlag_IgnoreProtectionZone))
			return Combat::TargetCode::Valid;

		if (config.test(Config::Aggressive) and Zones::ZoneManager::HasWorldFlag(target_location, Zones::ZoneFlag::Protection))
			return Combat::TargetCode::TargetIsInProtectionZone;

		return Combat::TargetCode::Valid;
	}

	Combat::TargetCode Combat::target(const MonsterPtr& attacker, const Position& target_location) const noexcept
	{
		const auto tile = g_game.map.getTile(target_location);

		if (not tile)
			return Combat::TargetCode::NotEnoughRoom;

		if (tile->hasProperty(CONST_PROP_BLOCKPROJECTILE) or tile->hasFlag(TILESTATE_FLOORCHANGE) or tile->getTeleportItem())
			return Combat::TargetCode::NotEnoughRoom;

		const auto& attacker_pos = attacker->getPosition();

		if (attacker_pos.z < target_location.z)
			return Combat::TargetCode::FirstGoDownStairs;

		if (attacker_pos.z > target_location.z)
			return Combat::TargetCode::FirstGoUpStairs;

		if (config.test(Config::Aggressive) and Zones::ZoneManager::HasWorldFlag(target_location, Zones::ZoneFlag::Protection))
			return Combat::TargetCode::TargetIsInProtectionZone;

		return Combat::TargetCode::Valid;
	}

	CombatHandle Combat::transformDamage(const uint16_t damage_type, const uint32_t amount) noexcept
	{
		auto handle = g_combat_registry.Create(damage_type, amount);
		handle->config.set(Config::AttackModified);
		if (damage_type == static_cast<uint16_t>(DamageType::Healing))
			handle->config.set(Config::HealthTarget);
		return handle;
	}

	static bool rollModifierChance(const DamageModifier& modifier) noexcept
	{
		const uint8_t chance = modifier.getChance();
		return chance == 0 or chance >= 100 or static_cast<uint8_t>(uniform_random(1, 100)) <= chance;
	}

	uint32_t Combat::applyCrit(uint32_t currentDamage, const uint32_t percent, const uint32_t flat, bool& isCritical) const noexcept
	{
		if (percent > 0)
			currentDamage += currentDamage * percent / 100u;

		if (flat > 0)
			currentDamage += flat;

		if (percent or flat)
			isCritical = true;

		return currentDamage;
	}

	std::pair<CombatHandle, uint32_t> Combat::penetrateDamage(uint32_t currentDamage, const uint32_t percent, const uint32_t flat) noexcept
	{
		uint32_t penetration_damage = 0;

		if (percent > 0)
			penetration_damage += currentDamage * percent / 100u;

		if (flat > 0)
			penetration_damage += flat;

		penetration_damage = (penetration_damage > currentDamage) ? currentDamage : penetration_damage;
		currentDamage -= penetration_damage;

		auto handle = g_combat_registry.Create(std::to_underlying(DamageType::Undefined), penetration_damage);
		handle->origin = Origin::Piercing;
		handle->config.set(Config::TrueDamage);
		handle->config.set(Config::AttackModified);
		return { std::move(handle), currentDamage };
	}

	// Todo: Currently the way all the damage modifiers work in the augment and combat systems, is that it's percent is based on
	// the damage value, and that is actually not the most common, or at least not the only top common path... People will often
	// choose to target percent based on victim's stats.. example, 10 percent lifesteal would steal 10 percent of the victims overall health
	// rather than just 10 percent of the damage output. I don't know how I have never really realized this huge fallacy before now.
	// The 'Todo' here is to build another cache system strictly bound by "damage output" or "victim stat", and to do so, we must first change
	// damagemodifier so that it stores such data for us... and then, we also have to rework everywhere augments are applied to again follow the same chain
	// or priority order we have established already... this is a massive additional feature for damage modifiers/augments and combat that will have to come later

	uint32_t Combat::process_steal(const PlayerPtr& caster, const CreaturePtr& victim, const LeechData& steal, uint32_t currentDamage) noexcept
	{
		const auto totalDamage = currentDamage;

		if (steal.percent_health > 0 or steal.flat_health > 0)
		{
			uint32_t life = 0;

			if (steal.percent_health)
				life += totalDamage * steal.percent_health / 100;

			if (steal.flat_health)
				life += steal.flat_health;

			if (life)
			{
				const uint32_t stolen = std::min(life, currentDamage);
				currentDamage -= stolen;

				auto lifesteal = g_combat_registry.Create(DamageType::LifeDrain, stolen);
				lifesteal->origin = Origin::LifeSteal;
				lifesteal->config.set(Config::Leech);
				lifesteal->config.set(Config::TopTargetOnly);
				lifesteal->config.set(Config::AttackModified);
				lifesteal->config.set(Config::TrueDamage);		// This is our new path for setting damage values directly
				lifesteal->damage = stolen;						// by setting it as true damage it skips the "block" call which does the callbacks for damage calculation
				lifesteal->strike_target(caster, victim, true);	// and calling the strike_target directly if we are not executing an area combat. Use execute() if it is indeed an area combat for your use case
			}
		}

		if (steal.percent_mana > 0 or steal.flat_mana > 0)
		{
			uint32_t mana = 0;

			if (steal.percent_mana)
				mana += totalDamage * steal.percent_mana / 100;

			if (steal.flat_mana)
				mana += steal.flat_mana;

			if (mana)
			{
				const uint32_t stolen = std::min(mana, currentDamage);
				currentDamage -= stolen;

				auto manasteal = g_combat_registry.Create(DamageType::ManaDrain, stolen);
				manasteal->origin = Origin::ManaSteal;
				manasteal->config.set(Config::Leech);
				manasteal->config.set(Config::TopTargetOnly);
				manasteal->config.set(Config::AttackModified);
				manasteal->config.set(Config::TrueDamage);
				manasteal->damage = stolen;
				manasteal->strike_target(caster, victim, true);
			}
		}

		if (steal.percent_stamina > 0 or steal.flat_stamina > 0)
		{
			uint32_t stamina = 0;

			if (steal.percent_stamina)
				stamina += totalDamage * steal.percent_stamina / 100;

			if (steal.flat_stamina)
				stamina += steal.flat_stamina;

			if (stamina)
			{
				const uint32_t stolen = std::min(stamina, currentDamage);
				currentDamage -= stolen;

				auto staminasteal = g_combat_registry.Create(DamageType::Undefined, stolen);
				staminasteal->origin = Origin::StaminaSteal;
				staminasteal->config.set(Config::Leech);
				staminasteal->config.set(Config::TopTargetOnly);
				staminasteal->config.set(Config::AttackModified);
				staminasteal->config.set(Config::TrueDamage);
				staminasteal->damage = stolen;
				staminasteal->strike_target(caster, victim, true);
			}
		}

		if (steal.percent_soul > 0 or steal.flat_soul > 0)
		{
			uint32_t soul = 0;

			if (steal.percent_soul)
				soul += totalDamage * steal.percent_soul / 100;

			if (steal.flat_soul)
				soul += steal.flat_soul;

			if (soul)
			{
				const uint32_t stolen = std::min(soul, currentDamage);
				currentDamage -= stolen;

				auto soulsteal = g_combat_registry.Create(DamageType::Undefined, stolen);
				soulsteal->origin = Origin::SoulSteal;
				soulsteal->config.set(Config::Leech);
				soulsteal->config.set(Config::TopTargetOnly);
				soulsteal->config.set(Config::AttackModified);
				soulsteal->config.set(Config::TrueDamage);
				soulsteal->damage = stolen;
				soulsteal->strike_target(caster, victim, true);
			}
		}

		return currentDamage;
	}

	void Combat::post_damage(const PlayerPtr& caster, const CreaturePtr& victim, uint32_t currentDamage, LeechData&& leech, bool isCritical, const std::optional<std::span<const CreaturePtr>> spectators) noexcept
	{
		if (impactEffect != CONST_ME_NONE)
		{
			if (spectators)
				g_game.addMagicEffect(victim->getPosition(), impactEffect, *spectators);
			else
				g_game.addMagicEffect(victim->getPosition(), impactEffect);
		}

		if (isCritical or config.test(Config::Critical))
		{
			if ((config.test(Config::AttackModified) and g_config.GetBoolean(ConfigManager::AUGMENT_CRITICAL_ANIMATION)) or not config.test(Config::AttackModified))
			{
				if (spectators)
					g_game.addMagicEffect(victim->getPosition(), CONST_ME_CRITICAL_DAMAGE, *spectators);
				else
					g_game.addMagicEffect(victim->getPosition(), CONST_ME_CRITICAL_DAMAGE);
			}
		}

		auto primary_conditions = (not config.test(Config::Leech) and damage_type != DamageType::Healing and caster->is_player() and origin != Origin::Condition);

		if (primary_conditions)
		{
			const auto totalDamage = currentDamage;

			std::optional<SpectatorVec> leechSpectatorStorage;
			auto leechSpectatorSpan = [&]() -> std::optional<std::span<const CreaturePtr>>
			{
				if (not leechSpectatorStorage)
					leechSpectatorStorage = g_game.map.fetchSpectators(caster->getPosition(), true, true);

				return std::span<const CreaturePtr>(leechSpectatorStorage->begin(), leechSpectatorStorage->end());
			};

			if (leech.percent_health > 0 or leech.flat_health > 0)
			{
				uint32_t life = 0;

				if (leech.percent_health)
					life += totalDamage * leech.percent_health / 100;

				if (leech.flat_health)
					life += leech.flat_health;

				if (life)
				{
					auto hp_gain = g_combat_registry.Create(DamageType::Healing, life);
					hp_gain->origin = Origin::LifeSteal;
					hp_gain->config.set(Config::HealthTarget);
					hp_gain->config.set(Config::Leech);
					hp_gain->config.set(Config::TopTargetOnly);
					hp_gain->config.set(Config::TrueDamage);
					hp_gain->heal_target(caster, caster, true, leechSpectatorSpan());
				}
			}

			if (leech.percent_mana > 0 or leech.flat_mana > 0)
			{
				uint32_t mana = 0;

				if (leech.percent_mana)
					mana += totalDamage * leech.percent_mana / 100;

				if (leech.flat_mana)
					mana += leech.flat_mana;

				if (mana)
				{
					auto mana_gain = g_combat_registry.Create(DamageType::Healing, mana);
					mana_gain->origin = Origin::ManaSteal;
					mana_gain->config.set(Config::ManaTarget);
					mana_gain->config.set(Config::Leech);
					mana_gain->config.set(Config::TopTargetOnly);
					mana_gain->config.set(Config::TrueDamage);
					mana_gain->heal_target(caster, caster, true, leechSpectatorSpan());
				}
			}

			if (leech.percent_stamina > 0 or leech.flat_stamina > 0)
			{
				uint32_t stamina = 0;

				if (leech.percent_stamina)
					stamina += totalDamage * leech.percent_stamina / 100;

				if (leech.flat_stamina)
					stamina += leech.flat_stamina;

				if (stamina)
				{
					auto stamina_gain = g_combat_registry.Create(DamageType::Healing, stamina);
					stamina_gain->origin = Origin::StaminaSteal;
					stamina_gain->config.set(Config::StaminaTarget);
					stamina_gain->config.set(Config::Leech);
					stamina_gain->config.set(Config::TopTargetOnly);
					stamina_gain->config.set(Config::TrueDamage);
					stamina_gain->heal_target(caster, caster, true, leechSpectatorSpan());
				}
			}

			if (leech.percent_soul > 0 or leech.flat_soul > 0)
			{
				uint32_t soul = 0;

				if (leech.percent_soul)
					soul += totalDamage * leech.percent_soul / 100;

				if (leech.flat_soul)
					soul += leech.flat_soul;

				if (soul)
				{
					auto soul_gain = g_combat_registry.Create(DamageType::Healing, soul);
					soul_gain->origin = Origin::SoulSteal;
					soul_gain->config.set(Config::SoulTarget);
					soul_gain->config.set(Config::Leech);
					soul_gain->config.set(Config::TopTargetOnly);
					soul_gain->config.set(Config::TrueDamage);
					soul_gain->heal_target(caster, caster, true, leechSpectatorSpan());
				}
			}
		}
	}


	// ATTENTION 
	// ----------
	// This method does not care about conversion output damage being more than 
	// it's input damage. IT WILL PRODUCE MORE DAMAGE if you do not manage the usage
	// of convesion in either value or quantaties (ways to get it, or eq it's on, ect)
	// writing a version which caps this would actually be extreme congestive for this
	// particular call stack and I prefer to keep it streamlined while allowing
	// end users like yourself the ability to abuse this as a feature if desired
	template <std::ranges::input_range R>
		requires std::same_as<std::ranges::range_value_t<R>, DamageModifier>
	uint32_t Combat::handle_conversion(R&& modifiers, const CreaturePtr& attacker, const CreaturePtr& victim, uint32_t currentDamage, std::optional<std::span<const CreaturePtr>> spectators)
	{
		uint32_t accumulated[DamageType::DamageTypes] = {};
		uint32_t total = 0;

		for (const auto& modifier : modifiers)
		{
			const uint32_t index = std::countr_zero(modifier.to_damage_type);
			const uint32_t value = modifier.isFlatValue() ? static_cast<uint32_t>(modifier.value)
			                                              : static_cast<uint32_t>(static_cast<uint64_t>(currentDamage) * modifier.value / 100u);
			if (index < DamageType::DamageTypes) [[likely]]
				accumulated[index] += value;
			total += value;
		}

		for (uint32_t i = 0; i < DamageType::DamageTypes; ++i)
		{
			if (accumulated[i] == 0) continue;
			const auto type = static_cast<uint16_t>(1u << i);
			if (type == DamageType::Healing)
				Combat::transformDamage(type, accumulated[i])->heal_target(attacker, victim, true, spectators);
			else
				Combat::transformDamage(type, accumulated[i])->strike_target(attacker, victim, true, spectators);
		}

		return total;
	}

	uint32_t Combat::reform_augment(const CreaturePtr& attacker, const PlayerPtr& victim, uint32_t currentDamage) noexcept
	{
		const auto& reform_mods = victim->getReformMods();
		if (reform_mods.empty())
			return currentDamage;

		const auto attacker_type = attacker->getType();
		const auto attacker_race = attacker->getRace();
		const auto& attacker_name = attacker->getName();

		auto applied = [&](const auto& modifier)
		{
			return modifier.applies(damage_type, attacker_type, origin, attacker_race, attacker_name) and rollModifierChance(modifier);
		};

		uint32_t to_amounts[DamageType::DamageTypes] = {};
		uint32_t total_converted = 0;

		auto reform_view = reform_mods | std::views::filter(applied);
		for (const auto& modifier : reform_view)
		{
			const uint32_t index = std::countr_zero(static_cast<uint32_t>(modifier.to_damage_type));
			if (index >= DamageType::DamageTypes) [[unlikely]]
				continue;

			const uint32_t value = modifier.isFlatValue()
				? modifier.getValue()
				: static_cast<uint32_t>(static_cast<uint64_t>(currentDamage) * modifier.getValue() / 100u);

			to_amounts[index] += value;
			total_converted += value;
		}

		if (total_converted == 0)
			return currentDamage;

		total_converted = std::min(total_converted, currentDamage);
		currentDamage -= total_converted;

		for (uint32_t i = 0; i < DamageType::DamageTypes; ++i)
		{
			if (to_amounts[i] == 0)
				continue;

			auto reformed = g_combat_registry.Create(static_cast<uint16_t>(1u << i), to_amounts[i]);
			reformed->origin = Origin::Augment;
			reformed->config.set(Config::AttackModified);
			reformed->config.set(Config::DefenseModified);
			reformed->strike_target(attacker, victim, true);
		}

		return currentDamage;
	}

	[[nodiscard]] uint8_t MetricsVocationOf(const CreaturePtr& creature) noexcept
	{
		if (not creature or creature->getCreatureSubType() != CreatureSubType::Player)
			return 0;
		const auto* vocation = creature->getPlayer()->getVocation();
		return vocation ? static_cast<uint8_t>(vocation->getId()) : 0;
	}

	[[nodiscard]] uint8_t MetricsSituationOf(const CreaturePtr& a, const CreaturePtr& b) noexcept
	{
		const bool aPlayer = a and a->getCreatureSubType() == CreatureSubType::Player;
		const bool bPlayer = b and b->getCreatureSubType() == CreatureSubType::Player;

		if (aPlayer)
			return bPlayer ? Combat::Situation::PlayerVsPlayer : Combat::Situation::PlayerVsMonster;
		return bPlayer ? Combat::Situation::MonsterVsPlayer : Combat::Situation::MonsterVsMonster;
	}

	[[nodiscard]] uint16_t MetricsLevelOf(const CreaturePtr& creature) noexcept
	{
		if (not creature or creature->getCreatureSubType() != CreatureSubType::Player)
			return 0;
		return static_cast<uint16_t>(creature->getPlayer()->getLevel());
	}

	void Combat::ApplyConditions(const CreaturePtr& caster, const CreaturePtr& target) noexcept
	{
		for (const auto& cond : *condition_list)
		{
			if (caster != target and target->isImmune(cond->getType()))
				continue;

			auto cloned = cond->clone();
			if (not cloned)
				continue;

			if (caster)
				cloned->setParam(CONDITION_PARAM_OWNER, caster->getID());

			target->addCombatCondition(std::move(cloned));
		}
	}

	void Combat::TrackConditionApplications(const CreaturePtr& applier, const CreaturePtr& target) noexcept
	{
		for (const auto& cond : *condition_list)
		{
			if (applier != target and target->isImmune(cond->getType()))
				continue;

			if (const auto* asDamage = dynamic_cast<const ConditionDamage*>(cond.Get()))
			{
				Metrics::ConditionRecord record{};
				record.timestamp_ms = static_cast<uint64_t>(OTSYS_TIME());
				record.instance_guid = DamageModifier::generateGUID();
				record.applier_id = applier ? applier->getID() : 0;
				record.target_id = target->getID();
				record.source_combat_id = combat_id;
				record.record_type = std::to_underlying(Metrics::ConditionRecordType::Application);
				record.condition_type = static_cast<uint32_t>(asDamage->getType());
				record.combat_type = damage_type;

				const uint16_t expectedTicks = asDamage->getExpectedTicks();
				record.expected_ticks = expectedTicks;
				record.total_expected_dmg = static_cast<uint32_t>(asDamage->getTotalDamage());
				record.per_tick_amount = (expectedTicks > 0)
					? record.total_expected_dmg / std::max<uint16_t>(expectedTicks, 1)
					: asDamage->getPeriodDamage();

				record.applier_vocation = MetricsVocationOf(applier);
				record.target_vocation  = MetricsVocationOf(target);
				record.situation        = MetricsSituationOf(applier, target);

				Metrics::RecordCondition(record);
				Metrics::RegisterConditionSource(target->getID(), record.condition_type,
					{ record.applier_id, record.source_combat_id, record.instance_guid, 0, 0,
						record.situation, record.applier_vocation, record.target_vocation, record.combat_type });
			}
		}
	}

	void Combat::CommitStrike(const CreaturePtr& attacker, const CreaturePtr& victim, uint32_t damageDealt, bool wasFatal) noexcept
	{
		if constexpr (not Metrics::ENABLED)
			return;

		Metrics::StrikeRecord record{};
		record.timestamp_ms    = static_cast<uint64_t>(OTSYS_TIME());
		record.caster_id       = attacker ? attacker->getID() : 0;
		record.target_id       = victim->getID();
		record.combat_id       = combat_id;
		record.situation       = MetricsSituationOf(attacker, victim);
		record.origin          = origin;
		record.damage_type     = damage_type;
		record.caster_vocation = MetricsVocationOf(attacker);
		record.target_vocation = MetricsVocationOf(victim);
		record.caster_level    = MetricsLevelOf(attacker);
		record.target_level    = MetricsLevelOf(victim);
		record.raw_output      = metrics_cap.raw_output;
		record.defense_value   = metrics_cap.defense_value;
		record.armor_value     = metrics_cap.armor_value;
		record.post_defense    = metrics_cap.post_defense;
		record.post_armor      = metrics_cap.post_armor;
		record.formula         = metrics_cap.formula;
		record.block_type      = metrics_cap.block_type;
		record.flags           = metrics_cap.flags;

		const bool isManaDrain = (damage_type == DamageType::ManaDrain);
		record.final_damage   = isManaDrain ? 0 : damageDealt;
		record.mana_drained   = isManaDrain ? damageDealt : 0;
		record.modifier_delta = static_cast<int32_t>(damageDealt) - static_cast<int32_t>(metrics_cap.post_armor);

		if (wasFatal)
			record.flags |= static_cast<uint8_t>(Metrics::StrikeFlag::WasFatal);

		Metrics::RecordStrike(record, metrics_cap.modifier_procs,
			attacker ? attacker->getName() : "", victim->getName());
	}

	// We use the TrueDamage config for all defensive modifiers in order to set the exact damage
	// which is used for the new combats.. in other words, so it's not affected by the formula's
	// which normally dictate how damage is generated and reduced, or calculated
	// It's also worth realizing that with our chosen path of controlled order of defensive modifier
	// application, we are reducing damage each step of the way, and so the damage value the later modifiers
	// are basing their values against will be reduced... this can result in something like 100 percent absorb blocking
	// any and all restore, resist and deflects for example. If this is not a desired behavior for you, raise hell about it
	// in the blactkek discord community, and I will pay attention. It's possible to write an entirely different version of this method
	// and in that method, it's handled where they are all based on "originating" damage, so you can have 100 percent absorb, 100 percent restore, and more
	// but since that seems illogical and unconventional to me, I am not doing it that way at this time
	uint32_t Combat::defense_augment(const CreaturePtr& attacker, const PlayerPtr& victim, uint32_t currentDamage, const std::optional<std::span<const CreaturePtr>> spectators) noexcept
	{
		const auto attacker_type = attacker->getType();
		const auto attacker_race = attacker->getRace();
		const auto& attacker_name = attacker->getName();

		auto emitDefenseMod = [&](DamageModifier::DefenseType type, uint32_t before, uint32_t after, uint32_t secondary)
		{
			Metrics::ModifierRecord record{};
			record.timestamp_ms = static_cast<uint64_t>(OTSYS_TIME());
			record.caster_id = attacker ? attacker->getID() : 0;
			record.target_id = victim->getID();
			record.stance = std::to_underlying(DamageModifier::Stance::Defense);
			record.mod_type = std::to_underlying(type);
			record.damage_type = damage_type;
			record.damage_before = before;
			record.damage_after = after;
			record.secondary_amount = secondary;
			Metrics::RecordModifier(record);

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
			{
				++metrics_cap.modifier_procs;
				metrics_cap.flags |= static_cast<uint8_t>(Metrics::StrikeFlag::HadAugmentMods);
			}
		};

		auto applied = [&](const auto& modifier)
		{
			return modifier.applies(damage_type, attacker_type, origin, attacker_race, attacker_name) and rollModifierChance(modifier);
		};

		const auto& main_sums = victim->getMainDefenseModSums();

		using DefenseType = DamageModifier::DefenseType;

		auto percent_resist    = main_sums[std::to_underlying(DefenseType::Resist)].percent;
		auto flat_resist       = main_sums[std::to_underlying(DefenseType::Resist)].flat;
		auto percent_weak      = main_sums[std::to_underlying(DefenseType::Weakness)].percent;
		auto flat_weak         = main_sums[std::to_underlying(DefenseType::Weakness)].flat;
		auto percent_absorb    = main_sums[std::to_underlying(DefenseType::Absorb)].percent;
		auto flat_absorb       = main_sums[std::to_underlying(DefenseType::Absorb)].flat;
		auto percent_restore   = main_sums[std::to_underlying(DefenseType::Restore)].percent;
		auto flat_restore      = main_sums[std::to_underlying(DefenseType::Restore)].flat;
		auto percent_replenish = main_sums[std::to_underlying(DefenseType::Replenish)].percent;
		auto flat_replenish    = main_sums[std::to_underlying(DefenseType::Replenish)].flat;
		auto percent_revive    = main_sums[std::to_underlying(DefenseType::Revive)].percent;
		auto flat_revive       = main_sums[std::to_underlying(DefenseType::Revive)].flat;
		auto percent_reflect   = main_sums[std::to_underlying(DefenseType::Reflect)].percent;
		auto flat_reflect      = main_sums[std::to_underlying(DefenseType::Reflect)].flat;
		auto percent_deflect   = main_sums[std::to_underlying(DefenseType::Deflect)].percent;
		auto flat_deflect      = main_sums[std::to_underlying(DefenseType::Deflect)].flat;
		auto percent_ricochet  = main_sums[std::to_underlying(DefenseType::Ricochet)].percent;
		auto flat_ricochet     = main_sums[std::to_underlying(DefenseType::Ricochet)].flat;

		auto accumulate = [&](const DamageModifier& modifier)
		{
			const auto defense_type = static_cast<DefenseType>(modifier.mod_type);
			const bool is_flat      = modifier.isFlatValue();
			const uint32_t val      = modifier.getValue();

			switch (defense_type)
			{
				case DefenseType::Resist:    (is_flat ? flat_resist    : percent_resist)    += val; break;
				case DefenseType::Weakness:  (is_flat ? flat_weak      : percent_weak)      += val; break;
				case DefenseType::Absorb:    (is_flat ? flat_absorb    : percent_absorb)    += val; break;
				case DefenseType::Restore:   (is_flat ? flat_restore   : percent_restore)   += val; break;
				case DefenseType::Replenish: (is_flat ? flat_replenish : percent_replenish) += val; break;
				case DefenseType::Revive:    (is_flat ? flat_revive    : percent_revive)    += val; break;
				case DefenseType::Reflect:   (is_flat ? flat_reflect   : percent_reflect)   += val; break;
				case DefenseType::Deflect:   (is_flat ? flat_deflect   : percent_deflect)   += val; break;
				case DefenseType::Ricochet:  (is_flat ? flat_ricochet  : percent_ricochet)  += val; break;
				default: [[unlikely]] break;
			}
		};

		if (victim->hasFilteredDefenseMods())
		{
			auto filtered_view = victim->getFilteredDefenseMods() | std::views::filter(applied);
			for (const auto& modifier : filtered_view)
				accumulate(modifier);
		}

		if (victim->hasNamedDefenseMods())
		{
			auto filtered_view = victim->getNamedDefenseMods() | std::views::filter(applied);
			for (const auto& modifier : filtered_view)
				accumulate(modifier);
		}

		uint32_t before = currentDamage;

		if (percent_weak)
		{
			const uint64_t added = (uint64_t)currentDamage * percent_weak / 100;
			currentDamage = static_cast<uint32_t>(std::min<uint64_t>((uint64_t)currentDamage + added, std::numeric_limits<uint32_t>::max()));
		}

		if (flat_weak)
			currentDamage += flat_weak;

		if (percent_weak or flat_weak)
		{
			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
				emitDefenseMod(DamageModifier::DefenseType::Weakness, before, currentDamage, 0);
		}

		before = currentDamage;

		if (percent_resist)
		{
			const uint32_t reduction = static_cast<uint32_t>(std::min<uint64_t>((uint64_t)currentDamage * percent_resist / 100, currentDamage));
			currentDamage -= reduction;
		}

		if (flat_resist)
			currentDamage = (flat_resist >= currentDamage) ? 0 : currentDamage - flat_resist;

		if (percent_resist or flat_resist)
		{
			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
				emitDefenseMod(DamageModifier::DefenseType::Resist, before, currentDamage, 0);
		}

		if (percent_absorb or flat_absorb)
		{
			before = currentDamage;
			const uint32_t absorbed = static_cast<uint32_t>(std::min<uint64_t>((percent_absorb ? (uint64_t)currentDamage * percent_absorb / 100 : 0) + flat_absorb, currentDamage));
			currentDamage -= absorbed;

			auto heal = g_combat_registry.Create(DamageType::Healing, absorbed);
			heal->origin = Origin::Absorb;
			heal->config.set(Config::TrueDamage);
			heal->config.set(Config::HealthTarget);
			heal->config.set(Config::DefenseModified);
			heal->heal_target(victim, victim, true, spectators);

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
				emitDefenseMod(DamageModifier::DefenseType::Absorb, before, currentDamage, absorbed);
		}

		if (percent_restore or flat_restore)
		{
			before = currentDamage;
			const uint32_t restored = static_cast<uint32_t>(std::min<uint64_t>((percent_restore ? (uint64_t)currentDamage * percent_restore / 100 : 0) + flat_restore, currentDamage));
			currentDamage -= restored;

			auto mana = g_combat_registry.Create(DamageType::Healing, restored);
			mana->origin = Origin::Restore;
			mana->config.set(Config::TrueDamage);
			mana->config.set(Config::ManaTarget);
			mana->config.set(Config::DefenseModified);
			mana->heal_target(victim, victim, true, spectators);

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
				emitDefenseMod(DamageModifier::DefenseType::Restore, before, currentDamage, restored);
		}

		if (percent_replenish or flat_replenish)
		{
			before = currentDamage;
			const uint32_t replenished = static_cast<uint32_t>(std::min<uint64_t>((percent_replenish ? (uint64_t)currentDamage * percent_replenish / 100 : 0) + flat_replenish, currentDamage));
			currentDamage -= replenished;

			auto stamina = g_combat_registry.Create(DamageType::Healing, replenished);
			stamina->origin = Origin::Replenish;
			stamina->config.set(Config::TrueDamage);
			stamina->config.set(Config::StaminaTarget);
			stamina->config.set(Config::DefenseModified);
			stamina->heal_target(victim, victim, true, spectators);

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
				emitDefenseMod(DamageModifier::DefenseType::Replenish, before, currentDamage, replenished);
		}

		if (percent_revive or flat_revive)
		{
			before = currentDamage;
			const uint32_t revived = static_cast<uint32_t>(std::min<uint64_t>((percent_revive ? (uint64_t)currentDamage * percent_revive / 100 : 0) + flat_revive, currentDamage));
			currentDamage -= revived;

			auto soul = g_combat_registry.Create(DamageType::Healing, revived);
			soul->origin = Origin::Revive;
			soul->config.set(Config::TrueDamage);
			soul->config.set(Config::SoulTarget);
			soul->config.set(Config::DefenseModified);
			soul->heal_target(victim, victim, true, spectators);

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
				emitDefenseMod(DamageModifier::DefenseType::Revive, before, currentDamage, revived);
		}

		const bool is_bounce = config.test(Config::IsReflect) or config.test(Config::IsDeflect) or config.test(Config::IsRicochet);

		if (not is_bounce and (percent_reflect or flat_reflect) and attacker)
		{
			before = currentDamage;
			const uint32_t reflected = static_cast<uint32_t>(std::min<uint64_t>((percent_reflect ? (uint64_t)currentDamage * percent_reflect / 100 : 0) + flat_reflect, currentDamage));
			currentDamage -= reflected;

			auto reflect = g_combat_registry.Create(damage_type, reflected);
			reflect->origin = Origin::Reflect;
			reflect->config.set(Config::TrueDamage);
			reflect->config.set(Config::TopTargetOnly);
			reflect->config.set(Config::IsReflect);
			reflect->config.set(Config::AttackModified);
			reflect->config.set(Config::DefenseModified);
			reflect->strike_target(victim, attacker, true);

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
			{
				emitDefenseMod(DamageModifier::DefenseType::Reflect, before, currentDamage, reflected);
				metrics_cap.flags |= static_cast<uint8_t>(Metrics::StrikeFlag::HadBounce);
			}
		}

		if (not is_bounce and (percent_deflect or flat_deflect))
		{
			before = currentDamage;
			const uint32_t deflected = static_cast<uint32_t>(std::min<uint64_t>((percent_deflect ? (uint64_t)currentDamage * percent_deflect / 100 : 0) + flat_deflect, currentDamage));
			currentDamage -= deflected;
			deflect_damage(attacker, victim, deflected, damage_type, distanceEffect, impactEffect);

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
			{
				emitDefenseMod(DamageModifier::DefenseType::Deflect, before, currentDamage, deflected);
				metrics_cap.flags |= static_cast<uint8_t>(Metrics::StrikeFlag::HadBounce);
			}
		}

		if (not is_bounce and (percent_ricochet or flat_ricochet))
		{
			before = currentDamage;
			const uint32_t ricocheted_dmg = ricochetDamage(victim, static_cast<uint32_t>(std::min<uint64_t>((percent_ricochet ? (uint64_t)currentDamage * percent_ricochet / 100 : 0) + flat_ricochet, currentDamage)), damage_type, distanceEffect, impactEffect);
			currentDamage -= ricocheted_dmg;

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
			{
				emitDefenseMod(DamageModifier::DefenseType::Ricochet, before, currentDamage, ricocheted_dmg);
				metrics_cap.flags |= static_cast<uint8_t>(Metrics::StrikeFlag::HadBounce);
			}
		}

		return currentDamage;
	}

	template <typename VictimT>
	void Combat::accumulate_attack_mods(const PlayerPtr& caster, const VictimT& victim, uint32_t& currentDamage, LeechData& leech_data, LeechData& steal_data, bool& isCritical, const std::optional<std::span<const CreaturePtr>>& spectators) noexcept
	{
		auto emitAttackMod = [&](DamageModifier::AttackType type, uint32_t before, uint32_t after)
		{
			Metrics::ModifierRecord record{};
			record.timestamp_ms = static_cast<uint64_t>(OTSYS_TIME());
			record.caster_id = caster->getID();
			record.target_id = victim->getID();
			record.stance = std::to_underlying(DamageModifier::Stance::Attack);
			record.mod_type = std::to_underlying(type);
			record.damage_type = damage_type;
			record.damage_before = before;
			record.damage_after = after;
			Metrics::RecordModifier(record);

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
			{
				++metrics_cap.modifier_procs;
				metrics_cap.flags |= static_cast<uint8_t>(Metrics::StrikeFlag::HadAugmentMods);
				if (type == DamageModifier::AttackType::Critical)
					metrics_cap.flags |= static_cast<uint8_t>(Metrics::StrikeFlag::WasCritical);
			}
		};

		if (not caster->hasAttackModifiers() or config.test(Config::AttackModified))
			return;

		const float attack_multiplier    = caster->get_atk_modifier_charge_cost_multiplier();
		const uint32_t attack_cost = static_cast<uint32_t>(std::round(static_cast<float>(attack_modifier_charge_cost) * attack_multiplier));

		if (attack_cost != 0 and caster->get_atk_modifier_charges() < attack_cost)
			return;

		if (attack_cost > 0)
			caster->set_atk_modifier_charges(caster->get_atk_modifier_charges() - attack_cost);

		const auto conversion_count = caster->conversion_mod_count();
		const auto victim_race      = victim->getRace();
		const auto& victim_name     = victim->getName();
		const auto moddable         = damage_type != DamageType::ManaDrain and damage_type != DamageType::Healing;

		auto applied = [&](const auto& modifier)
		{
			return modifier.applies(damage_type, victim->getType(), origin, victim_race, victim_name) and rollModifierChance(modifier);
		};

		if (conversion_count > 0)
		{
			const auto& conversion_modifiers = caster->getConversionMods();
			auto conversion_view = conversion_modifiers | std::views::filter(applied);
			const auto converted_damage = handle_conversion(conversion_view, caster, victim, currentDamage, spectators);

			if (converted_damage)
			{
				currentDamage = converted_damage >= currentDamage ? 0 : currentDamage - converted_damage;
				if (currentDamage == 0)
					return;
			}
		}

		if (not moddable or caster->attack_mod_count() <= conversion_count)
			return;

		const auto& main_attack_sums = caster->getMainAttackModSums();

		auto percent_crit   = main_attack_sums[std::to_underlying(DamageModifier::AttackType::Critical)].percent;
		auto flat_crit      = main_attack_sums[std::to_underlying(DamageModifier::AttackType::Critical)].flat;
		auto percent_pierce = main_attack_sums[std::to_underlying(DamageModifier::AttackType::Piercing)].percent;
		auto flat_pierce    = main_attack_sums[std::to_underlying(DamageModifier::AttackType::Piercing)].flat;

		auto addPostSums = [](const auto& sums, LeechData& target_data) noexcept
		{
			const auto& life = sums[std::to_underlying(DamageModifier::AttackType::Lifesteal)];
			const auto& mana = sums[std::to_underlying(DamageModifier::AttackType::Manasteal)];
			const auto& stamina = sums[std::to_underlying(DamageModifier::AttackType::Staminasteal)];
			const auto& soul = sums[std::to_underlying(DamageModifier::AttackType::Soulsteal)];

			target_data.percent_health += static_cast<int32_t>(life.percent);
			target_data.flat_health += static_cast<int32_t>(life.flat);
			target_data.percent_mana += static_cast<int32_t>(mana.percent);
			target_data.flat_mana += static_cast<int32_t>(mana.flat);
			target_data.percent_stamina += static_cast<int32_t>(stamina.percent);
			target_data.flat_stamina += static_cast<int32_t>(stamina.flat);
			target_data.percent_soul += static_cast<int32_t>(soul.percent);
			target_data.flat_soul += static_cast<int32_t>(soul.flat);
		};

		addPostSums(caster->getMainAttackModPostSums(), leech_data);
		addPostSums(caster->getMainAttackModPostStealSums(), steal_data);

		auto accumulateDuring = [&](std::span<const DamageModifier> mods) noexcept
		{
			for (const auto& modifier : mods | std::views::filter(applied))
			{
				const auto mod_type = static_cast<DamageModifier::AttackType>(modifier.mod_type);
				if (mod_type == DamageModifier::AttackType::Critical)
				{
					percent_crit += modifier.isFlatValue() ? 0 : modifier.getValue();
					flat_crit    += modifier.isFlatValue() ? modifier.getValue() : 0;
				}
				else if (mod_type == DamageModifier::AttackType::Piercing)
				{
					percent_pierce += modifier.isFlatValue() ? 0 : modifier.getValue();
					flat_pierce    += modifier.isFlatValue() ? modifier.getValue() : 0;
				}
			}
		};

		auto accumulatePost = [&](std::span<const DamageModifier> mods) noexcept
		{
			for (const auto& modifier : mods | std::views::filter(applied))
			{
				const auto mod_type = static_cast<DamageModifier::AttackType>(modifier.mod_type);
				auto& target_data = modifier.true_leech ? steal_data : leech_data;

				switch (mod_type)
				{
					case DamageModifier::AttackType::Lifesteal:
						target_data.percent_health += modifier.isFlatValue() ? 0 : modifier.getValue();
						target_data.flat_health    += modifier.isFlatValue() ? modifier.getValue() : 0;
						break;
					case DamageModifier::AttackType::Manasteal:
						target_data.percent_mana   += modifier.isFlatValue() ? 0 : modifier.getValue();
						target_data.flat_mana      += modifier.isFlatValue() ? modifier.getValue() : 0;
						break;
					case DamageModifier::AttackType::Staminasteal:
						target_data.percent_stamina += modifier.isFlatValue() ? 0 : modifier.getValue();
						target_data.flat_stamina    += modifier.isFlatValue() ? modifier.getValue() : 0;
						break;
					case DamageModifier::AttackType::Soulsteal:
						target_data.percent_soul += modifier.isFlatValue() ? 0 : modifier.getValue();
						target_data.flat_soul    += modifier.isFlatValue() ? modifier.getValue() : 0;
						break;
					default: [[unlikely]]
						break;
				}
			}
		};

		if (caster->hasFilteredAttackMods())
			accumulateDuring(caster->getFilteredAttackMods());

		if (caster->hasNamedAttackMods())
			accumulateDuring(caster->getNamedAttackMods());

		if (caster->hasFilteredAttackPostMods())
			accumulatePost(caster->getFilteredAttackPostMods());

		if (caster->hasNamedAttackPostMods())
			accumulatePost(caster->getNamedAttackPostMods());

		if (not config.test(Config::TrueDamage) and (percent_pierce or flat_pierce))
		{
			const uint32_t before = currentDamage;
			auto [trueHandle, remaining] = penetrateDamage(currentDamage, percent_pierce, flat_pierce);
			trueHandle->strike_target(caster, victim, true, spectators);
			currentDamage = remaining;
			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
				emitAttackMod(DamageModifier::AttackType::Piercing, before, currentDamage);
		}

		if (percent_crit or flat_crit)
		{
			const uint32_t before = currentDamage;
			currentDamage = applyCrit(currentDamage, percent_crit, flat_crit, isCritical);
			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_MODIFIERS)
				emitAttackMod(DamageModifier::AttackType::Critical, before, currentDamage);
		}
	}

	template void Combat::accumulate_attack_mods<PlayerPtr>(const PlayerPtr&, const PlayerPtr&, uint32_t&, LeechData&, LeechData&, bool&, const std::optional<std::span<const CreaturePtr>>&);
	template void Combat::accumulate_attack_mods<MonsterPtr>(const PlayerPtr&, const MonsterPtr&, uint32_t&, LeechData&, LeechData&, bool&, const std::optional<std::span<const CreaturePtr>>&);

	bool Combat::HasLeechEffect(const LeechData& data) noexcept
	{
		return data.percent_health != 0
			or data.percent_mana != 0
			or data.percent_stamina != 0
			or data.percent_soul != 0
			or data.flat_health != 0
			or data.flat_mana != 0
			or data.flat_stamina != 0
			or data.flat_soul != 0;
	}

	void Combat::FireItemCombatHooks(bool isAttack, const PlayerPtr& holder, const CreaturePtr& other, uint32_t currentDamage, bool leechedDamage, bool isCritical) const noexcept
	{
		const auto attackHook = isAttack ? BlackTek::ItemEvents::HookType::OnAttack : BlackTek::ItemEvents::HookType::OnDefend;
		const auto modifierHook = isAttack ? BlackTek::ItemEvents::HookType::OnAttackMod : BlackTek::ItemEvents::HookType::OnDefenseMod;

		const bool wantsAttackHook = g_itemEvents->hasHook(attackHook);
		const bool wantsModifierHook = g_itemEvents->hasHook(modifierHook);
		if (not wantsAttackHook and not wantsModifierHook)
			return;

		const uint16_t attackBit = wantsAttackHook ? BlackTek::ItemEvents::ToHookMask(attackHook) : uint16_t{ 0 };
		const uint16_t modBit = wantsModifierHook ? BlackTek::ItemEvents::ToHookMask(modifierHook) : uint16_t{ 0 };
		const uint16_t neededMask = attackBit | modBit;

		if ((holder->getCombatHookMask() & neededMask) == 0)
			return;

		const auto blockTypeT = static_cast<BlockType_t>(blockType);
		const auto combatTypeT = static_cast<CombatType_t>(damage_type);
		const auto originT = static_cast<Origin>(origin);

		const uint8_t otherType = other ? static_cast<uint8_t>(other->getType()) : 0;
		const uint8_t otherRace = other ? static_cast<uint8_t>(other->getRace()) : RACE_NONE;
		static const std::string emptyCreatureName;
		const std::string& otherName = other ? other->getName() : emptyCreatureName;

		for (uint32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot)
		{
			const uint16_t slotMask = holder->getSlotCombatHookMask(static_cast<slots_t>(slot));
			if ((slotMask & neededMask) == 0)
				continue;

			const ItemPtr item = holder->getInventoryItemRef(static_cast<slots_t>(slot));
			if (not item)
				continue;

			if (wantsAttackHook and (slotMask & attackBit))
			{
				const bool strikeCritical = isCritical or config.test(Config::Critical);
				if (isAttack)
					g_itemEvents->fireAttack(item, holder, other, blockTypeT, combatTypeT, originT, strikeCritical, leechedDamage);
				else
					g_itemEvents->fireDefend(item, holder, other, blockTypeT, combatTypeT, originT, strikeCritical, leechedDamage);
			}

			if (wantsModifierHook and (slotMask & modBit) and item->isAugmented())
			{
				size_t totalModifiers = 0;
				for (const auto& augment : *item->getAugments())
				{
					totalModifiers += augment->getModifiers().size();
				}

				std::vector<DamageModifier> matchedModifiers;
				matchedModifiers.reserve(totalModifiers);
				for (const auto& augment : *item->getAugments())
				{
					for (const auto& modifier : augment->getModifiers())
					{
						const bool stanceMatches = isAttack ? modifier.isAttackStance() : modifier.isDefenseStance();
						if (stanceMatches and modifier.applies(combatTypeT, otherType, origin, otherRace, otherName))
							matchedModifiers.push_back(modifier);
					}
				}

				for (const auto& modifier : matchedModifiers)
				{
					auto modifierPtr = std::make_shared<DamageModifier>(modifier);
					if (isAttack)
						g_itemEvents->fireAttackMod(item, holder, other, modifierPtr, currentDamage);
					else
						g_itemEvents->fireDefenseMod(item, holder, other, modifierPtr, currentDamage);
				}
			}
		}
	}

	void Combat::strike_target(const PlayerPtr& caster, const PlayerPtr& victim, bool skip_validation, const std::optional<std::span<const CreaturePtr>> spectators) noexcept
	{
		const bool config_has_condition = config.test(Config::HasCondition);

		[[maybe_unused]] std::optional<StrikeCaptureScope> metricsScope;
		if constexpr (Metrics::ENABLED)
			metricsScope.emplace();

		if (damage_type == DamageType::Unknown)
		{
			if (config_has_condition)
			{
				if (not skip_validation)
				{
					const auto targetCode = target(caster, victim);
					if (targetCode != TargetCode::Valid)
					{
						auto message = resolve_target_code(targetCode);
						caster->sendTextMessage(MessageClasses::MESSAGE_INFO_DESCR, message);
						return;
					}
				}

				if constexpr (Metrics::ENABLED and Metrics::CAPTURE_CONDITIONS)
					TrackConditionApplications(caster, victim);
				ApplyConditions(caster, victim);
				if (impactEffect != CONST_ME_NONE)
				{
					if (spectators)
						g_game.addMagicEffect(victim->getPosition(), impactEffect, *spectators);
					else
						g_game.addMagicEffect(victim->getPosition(), impactEffect);
				}
			}
			return;
		}

		if (damage_type == DamageType::Healing)
		{
			heal_target(caster, victim, skip_validation, spectators);
			return;
		}

		const auto target_code = target(caster, victim);

		if (not skip_validation and target_code != TargetCode::Valid)
		{
			auto message = resolve_target_code(target_code);
			caster->sendTextMessage(MessageClasses::MESSAGE_INFO_DESCR, message);
			return;
		}

		// Area strikes (Combat::execute's per-target loop, skip_validation = true) already send
		// a single distance effect toward the center tile; don't fire another one per creature hit.
		if (not skip_validation and distanceEffect != CONST_ANI_NONE)
			addDistanceEffect(caster, caster->getPosition(), victim->getPosition(), distanceEffect, spectators);

		uint32_t currentDamage = damage;

		if (not config.test(Config::TrueDamage))
		{
			const auto blockResult = block(caster, victim);

			if (not blockResult)
			{
				const auto blocked = blockResult.error();
				if (blocked == BlockType::Defensive)
					defense_block_effect(victim->getPosition(), spectators);
				else if (blocked == BlockType::Armor)
					armor_block_effect(victim->getPosition(), spectators);
				if constexpr (Metrics::ENABLED) CommitStrike(caster, victim, 0, false);
				return;
			}
			currentDamage = blockResult.value();
		}

		LeechData leech_data {};
		LeechData steal_data {};
		bool isCritical = config.test(Config::Critical);

		accumulate_attack_mods(caster, victim, currentDamage, leech_data, steal_data, isCritical, spectators);
		if (currentDamage == 0 or victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED) CommitStrike(caster, victim, 0, false);
			return;
		}

		if (victim->hasDefenseModifiers() and not config.test(Config::DefenseModified))
		{
			const float defense_multiplier = victim->get_def_modifier_charge_cost_multiplier();
			const uint32_t defense_cost = static_cast<uint32_t>(std::round(static_cast<float>(defense_modifier_charge_cost) * defense_multiplier));

			if (defense_cost == 0 or victim->get_def_modifier_charges() >= defense_cost)
			{
				if (defense_cost > 0)
					victim->set_def_modifier_charges(victim->get_def_modifier_charges() - defense_cost);

				const auto reform_count = victim->reform_mod_count();

				if (reform_count > 0)
					currentDamage = reform_augment(caster, victim, currentDamage);

				if (victim->defense_mod_count() > reform_count and not victim->isRemoved() and victim->getHealth() > 0)
					currentDamage = defense_augment(caster, victim, currentDamage, std::nullopt);
			}
		}

		if (victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED)
				CommitStrike(caster, victim, 0, false);
			return;
		}

		FireItemCombatHooks(true, caster, victim, currentDamage, HasLeechEffect(leech_data) or HasLeechEffect(steal_data), isCritical);
		if (victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED)
				CommitStrike(caster, victim, 0, false);
			return;
		}

		FireItemCombatHooks(false, victim, caster, currentDamage, HasLeechEffect(leech_data) or HasLeechEffect(steal_data), isCritical);
		if (victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED)
				CommitStrike(caster, victim, 0, false);
			return;
		}

		currentDamage = process_steal(caster, victim, steal_data, currentDamage);

		if (victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED)
				CommitStrike(caster, victim, 0, false);
			return;
		}

		const uint32_t damageDealt = apply_damage(caster, victim, currentDamage, spectators);
		if (damageDealt == 0)
		{
			Console::Debug("Combat::strike_target(player,player): apply_damage returned 0 (caster={}, victim={}, damage={})", caster->getName(), victim->getName(), currentDamage);
			if constexpr (Metrics::ENABLED) CommitStrike(caster, victim, 0, false);
		}
		else
		{
			post_damage(caster, victim, currentDamage, std::move(leech_data), isCritical, spectators);
			if constexpr (Metrics::ENABLED) CommitStrike(caster, victim, damageDealt, victim->getHealth() <= 0);
		}

		if (config_has_condition and not victim->isRemoved() and victim->getHealth() > 0)
		{
			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_CONDITIONS)
				TrackConditionApplications(caster, victim);

			ApplyConditions(caster, victim);
		}

		if (config.test(Config::UseCharges))
		{
			const slots_t weaponSlot = config.test(Config::SecondaryAttack) ? CONST_SLOT_LEFT : CONST_SLOT_RIGHT;
			if (const auto& weaponItem = caster->getWeapon(weaponSlot, false))
			{
				const uint16_t charges = weaponItem->getCharges();

				if (charges != 0)
				{
					if (g_config.GetBoolean(ConfigManager::REMOVE_WEAPON_CHARGES))
						g_game.transformItem(weaponItem, weaponItem->getID(), charges - 1);
				}
				else if (weaponItem->isStackable())
				{
					if (weaponItem->getItemCount() > 1)
						g_game.transformItem(weaponItem, weaponItem->getID(), weaponItem->getItemCount() - 1);

					else
						g_game.internalRemoveItem(weaponItem);
				}
			}
		}
	}

	void Combat::strike_target(const PlayerPtr& caster, const MonsterPtr& victim, bool skip_validation, const std::optional<std::span<const CreaturePtr>> spectators) noexcept
	{
		const bool config_has_condition = config.test(Config::HasCondition);

		[[maybe_unused]] std::optional<StrikeCaptureScope> metricsScope;
		if constexpr (Metrics::ENABLED)
			metricsScope.emplace();

		if (damage_type == DamageType::Unknown)
		{
			if (config_has_condition)
			{
				if (not skip_validation)
				{
					const auto targetCode = target(caster, victim);
					if (targetCode != TargetCode::Valid)
					{
						auto message = resolve_target_code(targetCode);
						caster->sendTextMessage(MessageClasses::MESSAGE_INFO_DESCR, message);
						return;
					}
				}

				if constexpr (Metrics::ENABLED and Metrics::CAPTURE_CONDITIONS)
					TrackConditionApplications(caster, victim);
				ApplyConditions(caster, victim);
				if (impactEffect != CONST_ME_NONE)
				{
					if (spectators)
						g_game.addMagicEffect(victim->getPosition(), impactEffect, *spectators);
					else
						g_game.addMagicEffect(victim->getPosition(), impactEffect);
				}
			}
			return;
		}

		if (damage_type == DamageType::Healing)
		{
			heal_target(caster, victim, skip_validation, spectators);
			return;
		}

		const auto target_code = target(caster, victim);

		if (not skip_validation and target_code != TargetCode::Valid)
		{
			auto message = resolve_target_code(target_code);
			caster->sendTextMessage(MessageClasses::MESSAGE_INFO_DESCR, message);
			return;
		}

		// Area strikes (Combat::execute's per-target loop, skip_validation = true) already send
		// a single distance effect toward the center tile; don't fire another one per creature hit.
		if (not skip_validation and distanceEffect != CONST_ANI_NONE)
			addDistanceEffect(caster, caster->getPosition(), victim->getPosition(), distanceEffect, spectators);

		uint32_t currentDamage = damage;

		if (not config.test(Config::TrueDamage))
		{
			const auto blockResult = block(caster, victim);

			if (not blockResult)
			{
				const auto blocked = blockResult.error();

				if (blocked == BlockType::Defensive)
					defense_block_effect(victim->getPosition(), spectators);

				else if (blocked == BlockType::Armor)
					armor_block_effect(victim->getPosition(), spectators);

				if constexpr (Metrics::ENABLED) CommitStrike(caster, victim, 0, false);
				return;
			}
			currentDamage = blockResult.value();
		}

		LeechData leech_data {};
		LeechData steal_data {};
		bool isCritical = config.test(Config::Critical);

		accumulate_attack_mods(caster, victim, currentDamage, leech_data, steal_data, isCritical, spectators);
		if (currentDamage == 0 or victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED) CommitStrike(caster, victim, 0, false);
			return;
		}

		FireItemCombatHooks(true, caster, victim, currentDamage, HasLeechEffect(leech_data) or HasLeechEffect(steal_data), isCritical);
		if (victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED)
				CommitStrike(caster, victim, 0, false);
			return;
		}

		currentDamage = process_steal(caster, victim, steal_data, currentDamage);

		if (victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED)
				CommitStrike(caster, victim, 0, false);
			return;
		}

		const uint32_t damageDealt = apply_damage(caster, victim, currentDamage, spectators);
		if (damageDealt == 0)
		{
			Console::Debug("Combat::strike_target(player,monster): apply_damage returned 0 (caster={}, victim={}, damage={})", caster->getName(), victim->getName(), currentDamage);
			if constexpr (Metrics::ENABLED) CommitStrike(caster, victim, 0, false);
		}
		else
		{
			post_damage(caster, victim, currentDamage, std::move(leech_data), isCritical, spectators);
			if constexpr (Metrics::ENABLED) CommitStrike(caster, victim, damageDealt, victim->getHealth() <= 0);
		}

		if (config_has_condition and not victim->isRemoved() and victim->getHealth() > 0)
		{
			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_CONDITIONS)
				TrackConditionApplications(caster, victim);

			ApplyConditions(caster, victim);
		}

		if (config.test(Config::UseCharges))
		{
			const slots_t weaponSlot = config.test(Config::SecondaryAttack) ? CONST_SLOT_LEFT : CONST_SLOT_RIGHT;
			if (const auto& weaponItem = caster->getWeapon(weaponSlot, false))
			{
				const uint16_t charges = weaponItem->getCharges();

				if (charges != 0)
				{
					if (g_config.GetBoolean(ConfigManager::REMOVE_WEAPON_CHARGES))
						g_game.transformItem(weaponItem, weaponItem->getID(), charges - 1);
				}
				else if (weaponItem->isStackable())
				{
					if (weaponItem->getItemCount() > 1)
						g_game.transformItem(weaponItem, weaponItem->getID(), weaponItem->getItemCount() - 1);

					else
						g_game.internalRemoveItem(weaponItem);
				}
			}
		}
	}

	void Combat::strike_target(const MonsterPtr& attacker, const PlayerPtr& victim, bool skip_validation, const std::optional<std::span<const CreaturePtr>> spectators) noexcept
	{
		const bool config_has_condition = config.test(Config::HasCondition);

		[[maybe_unused]] std::optional<StrikeCaptureScope> metricsScope;
		if constexpr (Metrics::ENABLED)
			metricsScope.emplace();

		if (damage_type == DamageType::Unknown)
		{
			if (not skip_validation and target(attacker, victim) != TargetCode::Valid)
				return;

			if (config_has_condition)
			{
				if constexpr (Metrics::ENABLED and Metrics::CAPTURE_CONDITIONS)
					TrackConditionApplications(attacker, victim);

				ApplyConditions(attacker, victim);
			}

			if (not skip_validation)
			{
				if (distanceEffect != CONST_ANI_NONE)
					addDistanceEffect(attacker, attacker->getPosition(), victim->getPosition(), distanceEffect, spectators);

				if (impactEffect != CONST_ME_NONE)
				{
					if (spectators)
						g_game.addMagicEffect(victim->getPosition(), impactEffect, *spectators);

					else
						g_game.addMagicEffect(victim->getPosition(), impactEffect);
				}
			}

			if (config_has_condition and config.test(Config::Aggressive))
				victim->onAttacked();

			return;
		}

		if (damage_type == DamageType::Healing)
		{
			heal_target(attacker, victim, skip_validation, spectators);
			return;
		}

		const auto target_code = target(attacker, victim);

		if (not skip_validation and target_code != TargetCode::Valid)
			return;

		// Area strikes (Combat::execute's per-target loop, skip_validation = true) already send
		// a single distance effect toward the center tile; don't fire another one per creature hit.
		if (not skip_validation and distanceEffect != CONST_ANI_NONE)
			addDistanceEffect(attacker, attacker->getPosition(), victim->getPosition(), distanceEffect, spectators);

		uint32_t currentDamage = damage;

		if (not config.test(Config::TrueDamage))
		{
			const auto blockResult = block(attacker, victim);

			if (not blockResult)
			{
				const auto blocked = blockResult.error();

				if (blocked == BlockType::Defensive)
					defense_block_effect(victim->getPosition(), spectators);

				else if (blocked == BlockType::Armor)
					armor_block_effect(victim->getPosition(), spectators);

				if constexpr (Metrics::ENABLED) CommitStrike(attacker, victim, 0, false);

				return;
			}
			currentDamage = blockResult.value();
		}

		if (victim->hasDefenseModifiers() and not config.test(Config::DefenseModified))
		{
			const float defense_multiplier = victim->get_def_modifier_charge_cost_multiplier();
			const uint32_t defense_cost = static_cast<uint32_t>(std::round(static_cast<float>(defense_modifier_charge_cost) * defense_multiplier));

			if (defense_cost == 0 or victim->get_def_modifier_charges() >= defense_cost)
			{
				if (defense_cost > 0)
					victim->set_def_modifier_charges(victim->get_def_modifier_charges() - defense_cost);

				const auto reform_count = victim->reform_mod_count();

				if (reform_count > 0)
					currentDamage = reform_augment(attacker, victim, currentDamage);

				if (victim->defense_mod_count() > reform_count and not victim->isRemoved() and victim->getHealth() > 0)
					currentDamage = defense_augment(attacker, victim, currentDamage, std::nullopt);
			}
		}

		if (victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED)
				CommitStrike(attacker, victim, 0, false);
			return;
		}

		FireItemCombatHooks(false, victim, attacker, currentDamage, false);

		if (victim->isRemoved() or victim->getHealth() <= 0)
		{
			if constexpr (Metrics::ENABLED)
				CommitStrike(attacker, victim, 0, false);
			return;
		}

		const uint32_t damageDealt = apply_damage(attacker, victim, currentDamage, spectators);

		if (damageDealt == 0)
		{
			Console::Debug("Combat::strike_target(monster,player): apply_damage returned 0 (attacker={}, victim={}, damage={})", attacker->getName(), victim->getName(), currentDamage);
			if constexpr (Metrics::ENABLED) CommitStrike(attacker, victim, 0, false);
		}
		else
		{
			if constexpr (Metrics::ENABLED) CommitStrike(attacker, victim, damageDealt, victim->getHealth() <= 0);
		}

		if (config_has_condition and not victim->isRemoved() and victim->getHealth() > 0)
		{
			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_CONDITIONS)
				TrackConditionApplications(attacker, victim);

			ApplyConditions(attacker, victim);
		}
	}

	void Combat::strike_target(const MonsterPtr& attacker, const MonsterPtr& victim, bool skip_validation, const std::optional<std::span<const CreaturePtr>> spectators) noexcept
	{
		const bool config_has_condition = config.test(Config::HasCondition);

		[[maybe_unused]] std::optional<StrikeCaptureScope> metricsScope;
		if constexpr (Metrics::ENABLED)
			metricsScope.emplace();

		if (damage_type == DamageType::Unknown)
		{
			if (not skip_validation and target(attacker, victim) != TargetCode::Valid)
				return;

			if (config_has_condition)
			{
				if constexpr (Metrics::ENABLED and Metrics::CAPTURE_CONDITIONS)
					TrackConditionApplications(attacker, victim);

				ApplyConditions(attacker, victim);
			}

			if (not skip_validation)
			{
				if (distanceEffect != CONST_ANI_NONE)
					addDistanceEffect(attacker, attacker->getPosition(), victim->getPosition(), distanceEffect, spectators);

				if (impactEffect != CONST_ME_NONE)
				{
					if (spectators)
						g_game.addMagicEffect(victim->getPosition(), impactEffect, *spectators);

					else
						g_game.addMagicEffect(victim->getPosition(), impactEffect);
				}
			}

			if (config_has_condition and config.test(Config::Aggressive))
				victim->onAttacked();

			return;
		}

		if (damage_type == DamageType::Healing)
		{
			heal_target(attacker, victim, skip_validation, spectators);
			return;
		}

		const auto target_code = target(attacker, victim);

		if (not skip_validation and target_code != TargetCode::Valid)
			return;

		// Area strikes (Combat::execute's per-target loop, skip_validation = true) already send
		// a single distance effect toward the center tile; don't fire another one per creature hit.
		if (not skip_validation and distanceEffect != CONST_ANI_NONE)
			addDistanceEffect(attacker, attacker->getPosition(), victim->getPosition(), distanceEffect, spectators);

		uint32_t currentDamage = damage;

		if (not config.test(Config::TrueDamage))
		{
			const auto blockResult = block(attacker, victim);

			if (not blockResult)
			{
				const auto blocked = blockResult.error();

				if (blocked == BlockType::Defensive)
					defense_block_effect(victim->getPosition(), spectators);

				else if (blocked == BlockType::Armor)
					armor_block_effect(victim->getPosition(), spectators);

				if constexpr (Metrics::ENABLED) CommitStrike(attacker, victim, 0, false);

				return;
			}
			currentDamage = blockResult.value();
		}

		const uint32_t damageDealt = apply_damage(attacker, victim, currentDamage, spectators);

		if (damageDealt == 0)
		{
			Console::Debug("Combat::strike_target(monster,monster): apply_damage returned 0 (attacker={}, victim={}, damage={})", attacker->getName(), victim->getName(), currentDamage);
			if constexpr (Metrics::ENABLED) CommitStrike(attacker, victim, 0, false);
		}
		else
		{
			if constexpr (Metrics::ENABLED) CommitStrike(attacker, victim, damageDealt, victim->getHealth() <= 0);
		}

		if (config_has_condition and not victim->isRemoved() and victim->getHealth() > 0)
		{
			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_CONDITIONS)
				TrackConditionApplications(attacker, victim);

			ApplyConditions(attacker, victim);
		}

	}

	void Combat::strike_target(const CreaturePtr& attacker, const CreaturePtr& defender, bool skip_validation, const std::optional<std::span<const CreaturePtr>> spectators) noexcept
	{
		if (damage_type == DamageType::Healing)
		{
			heal_target(attacker, defender, skip_validation, spectators);
			return;
		}

		// Some damage sources have no real attacker (traps, inventory explosions, etc.);
		// attribute the strike to the victim itself rather than dereferencing a null attacker,
		// matching the fallback used for ownerless field damage (see ConditionDamage::doDamage).
		const auto& source = attacker ? attacker : defender;

		if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(source->getTile()))
		{
			spawnOverlay->Trigger(source, Zones::SpawnTrigger::Attack);
		}

		using namespace BlackTek;
		auto switch_mask = (static_cast<uint32_t>(source->getCreatureSubType()) << 16 | static_cast<uint32_t>(defender->getCreatureSubType()) << 8);

		switch (switch_mask)
		{
			case Constant::Player_Vs_Player:	strike_target(PlayerCast(source), PlayerCast(defender), skip_validation, spectators);		break;
			case Constant::Player_Vs_Monster:	strike_target(PlayerCast(source), MonsterCast(defender), skip_validation, spectators);	break;
			case Constant::Monster_Vs_Player:	strike_target(MonsterCast(source), PlayerCast(defender), skip_validation, spectators);	break;
			case Constant::Monster_Vs_Monster:	strike_target(MonsterCast(source), MonsterCast(defender), skip_validation, spectators);	break;
			default: [[unlikely]]
				break;
		}
	}

	uint32_t Combat::apply_healing_modifiers(const PlayerPtr& caster, const auto& target, uint32_t amount) const noexcept
	{
		if (not caster->hasHealingModifiers())
			return amount;

		const auto heal_type =
			config.test(Config::HealthTarget)   ? DamageModifier::AttackType::Regeneration  :
			config.test(Config::ManaTarget)     ? DamageModifier::AttackType::Attunement    :
			config.test(Config::StaminaTarget)  ? DamageModifier::AttackType::Vigor         :
			config.test(Config::SoulTarget)     ? DamageModifier::AttackType::Transcendence :
			                                      DamageModifier::AttackType::None;

		if (heal_type == DamageModifier::AttackType::None)
			return amount;

		const auto& main_sum    = caster->getMainHealingModSum(heal_type);
		const auto target_type  = target->getType();
		const auto target_race  = target->getRace();
		const auto& target_name = target->getName();
		const auto type_val     = std::to_underlying(heal_type);

		auto applied = [&](const auto& modifier)
		{
			return modifier.getType() == type_val and modifier.applies(damage_type, target_type, origin, target_race, target_name) and rollModifierChance(modifier);
		};

		auto percent_boost = main_sum.percent;
		auto flat_boost    = main_sum.flat;

		if (caster->hasFilteredHealingMods())
		{
			auto filtered_view = caster->getFilteredHealingMods() | std::views::filter(applied);
			for (const auto& modifier : filtered_view)
			{
				percent_boost += modifier.isFlatValue() ? 0 : modifier.getValue();
				flat_boost    += modifier.isFlatValue() ? modifier.getValue() : 0;
			}
		}

		if (caster->hasNamedHealingMods())
		{
			auto filtered_view = caster->getNamedHealingMods() | std::views::filter(applied);
			for (const auto& modifier : filtered_view)
			{
				percent_boost += modifier.isFlatValue() ? 0 : modifier.getValue();
				flat_boost    += modifier.isFlatValue() ? modifier.getValue() : 0;
			}
		}

		const uint64_t percent_bonus = static_cast<uint64_t>(amount) * percent_boost / 100;
		const uint64_t boosted = static_cast<uint64_t>(amount) + percent_bonus + flat_boost;

		return static_cast<uint32_t>(std::min<uint64_t>(boosted, std::numeric_limits<uint32_t>::max()));
	}

	void Combat::heal_target(const CreaturePtr& caster, const CreaturePtr& target, bool skip_validation, const std::optional<std::span<const CreaturePtr>> spectators) noexcept
	{
		if (damage_type != DamageType::Healing)
			return;

		const bool caster_player = caster && caster->getCreatureSubType() == CreatureSubType::Player;
		const bool target_player = target && target->getCreatureSubType() == CreatureSubType::Player;
		const uint8_t situation_index = caster_player
			? (target_player ? 0u : 1u)
			: (target_player ? 2u : 3u);

		const CompiledFormulaSlots* compiled = config.test(Config::HasCompiledFormula)
			? formula_cache->compiled.get()
			: nullptr;

		FormulaContext context;
		context.caster = caster;
		context.target = target;

		uint32_t heal_amount = damage;
		if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Output)) : nullptr)
		{
			heal_amount = static_cast<uint32_t>(std::abs((*formula)(context)));
		}
		else if (config.test(Config::HasFormulaCache) && caster && caster->is_player())
		{
			const SituationFormulas& formulas = formula_cache->situations[situation_index];
			const int32_t stat = static_cast<int32_t>(caster->getPlayer()->getLevel())
			                   + static_cast<int32_t>(caster->getPlayer()->getMagicLevel()) * 3;
			heal_amount = static_cast<uint32_t>(std::abs(calculate_output(formulas.output, stat)));
		}
		else if (caster and caster->getCreatureSubType() == CreatureSubType::Monster)
		{
			int32_t min_value = 0, max_value = 0;
			if (const auto mon = caster->getMonster(); mon and mon->getCombatValues(min_value, max_value))
			{
				const int32_t lower = std::min(std::abs(min_value), std::abs(max_value));
				const int32_t upper = std::max(std::abs(min_value), std::abs(max_value));
				heal_amount = static_cast<uint32_t>(uniform_random(lower, upper));
			}
		}

		if (heal_amount == 0)
			return;

		auto commitHeal = [&](const CreaturePtr& healedCreature, uint8_t statTarget, uint32_t healed) noexcept
		{
			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_HEALING)
			{
				Metrics::HealRecord record{};
				record.timestamp_ms = static_cast<uint64_t>(OTSYS_TIME());
				record.caster_id = caster ? caster->getID() : 0;
				record.target_id = healedCreature->getID();
				record.combat_id = combat_id;
				record.origin = origin;
				record.stat_target = statTarget;
				record.amount_requested = heal_amount;
				record.amount_healed = healed;
				record.caster_vocation = MetricsVocationOf(caster);
				record.target_vocation = MetricsVocationOf(healedCreature);
				record.situation = MetricsSituationOf(caster, healedCreature);
				Metrics::RecordHeal(record);
			}
		};

		if (config.test(Config::HealthTarget))
		{
			const int32_t maxHeal = target->getMaxHealth() - target->getHealth();

			if (maxHeal <= 0)
			{
				if (spectators)
					g_game.addCreatureHealth(target, *spectators);
				else
					g_game.addCreatureHealth(target);
				commitHeal(target, 0, 0);
				return;
			}

			if (caster_player)
				heal_amount = apply_healing_modifiers(std::static_pointer_cast<Player>(caster), target, heal_amount);

			const uint32_t healed = std::min<uint32_t>(heal_amount, static_cast<uint32_t>(maxHeal));
			target->changeHealth(static_cast<int32_t>(healed), true, spectators);
			heal_notification(caster, target, healed, spectators);
			commitHeal(target, 0, healed);
		}
		else if (config.test(Config::ManaTarget))
		{
			const auto player = target->getPlayer();

			if (not player)
				return;

			const int32_t maxMana = player->getMaxMana() - player->getMana();

			if (maxMana <= 0)
			{
				commitHeal(player, 1, 0);
				return;
			}

			if (caster_player)
				heal_amount = apply_healing_modifiers(std::static_pointer_cast<Player>(caster), player, heal_amount);

			const uint32_t healed = std::min<uint32_t>(heal_amount, static_cast<uint32_t>(maxMana));
			player->changeMana(static_cast<int32_t>(healed));
			heal_notification(caster, player, healed, spectators);
			commitHeal(player, 1, healed);
		}
		else if (config.test(Config::StaminaTarget))
		{
			const auto player = target->getPlayer();

			if (not player)
				return;

			constexpr int32_t maxStaminaMinutes = 2520;
			const int32_t remaining = maxStaminaMinutes - static_cast<int32_t>(player->getStaminaMinutes());

			if (remaining <= 0)
			{
				commitHeal(player, 3, 0);
				return;
			}

			if (caster_player)
				heal_amount = apply_healing_modifiers(std::static_pointer_cast<Player>(caster), player, heal_amount);

			const uint32_t healed = std::min<uint32_t>(heal_amount, static_cast<uint32_t>(remaining));
			player->changeStamina(static_cast<int32_t>(healed));
			heal_notification(caster, player, healed, spectators);
			commitHeal(player, 3, healed);
		}
		else if (config.test(Config::SoulTarget))
		{
			const auto player = target->getPlayer();

			if (not player)
				return;

			const int32_t maxSoul = static_cast<int32_t>(player->getVocation()->getSoulMax()) - static_cast<int32_t>(player->getSoul());

			if (maxSoul <= 0)
			{
				commitHeal(player, 2, 0);
				return;
			}

			if (caster_player)
				heal_amount = apply_healing_modifiers(std::static_pointer_cast<Player>(caster), player, heal_amount);

			const uint32_t healed = std::min<uint32_t>(heal_amount, static_cast<uint32_t>(maxSoul));
			player->changeSoul(static_cast<int32_t>(healed));
			heal_notification(caster, player, healed, spectators);
			commitHeal(player, 2, healed);
		}
	}

	bool Combat::IsAreaTileClear(const uint16_t x, const uint16_t y, const uint8_t z) noexcept
	{
		const auto tile = g_game.map.getTile(x, y, z);
		if (not tile) return true;
		// mirrors the kBarrier fix in Combat::execute() (#253): exclude magic fields from the barrier
		constexpr uint32_t barrier = TILESTATE_IMMOVABLEBLOCKSOLID
			| TILESTATE_NOFIELDBLOCKPATH
			| TILESTATE_IMMOVABLENOFIELDBLOCKPATH;
		return (tile->getFlags() & barrier) == 0u;
	}

	bool Combat::CheckSteepLine(const uint16_t x0, const uint16_t y0, const uint16_t x1, const uint16_t y1, const uint8_t z) noexcept
	{
		const float dx    = x1 - x0;
		const float slope = (dx == 0.0f) ? 1.0f : (y1 - y0) / dx;
		float yi = y0 + slope;
		for (uint16_t x = x0 + 1; x < x1; ++x, yi += slope)
		{
			if (not IsAreaTileClear(static_cast<uint16_t>(std::floor(yi + 0.1f)), x, z))
				return false;
		}
		return true;
	}

	bool Combat::CheckSlightLine(const uint16_t x0, const uint16_t y0, const uint16_t x1, const uint16_t y1, const uint8_t z) noexcept
	{
		const float dx    = x1 - x0;
		const float slope = (dx == 0.0f) ? 1.0f : (y1 - y0) / dx;
		float yi = y0 + slope;
		for (uint16_t x = x0 + 1; x < x1; ++x, yi += slope)
		{
			if (not IsAreaTileClear(x, static_cast<uint16_t>(std::floor(yi + 0.1f)), z))
				return false;
		}
		return true;
	}

	bool Combat::IsAreaSightClear(const Position& from, const Position& to) noexcept
	{
		if (from == to or from.z != to.z) return true;
		if (std::abs(from.x - to.x) < 2 and std::abs(from.y - to.y) < 2) return true;

		if (std::abs(to.y - from.y) > std::abs(to.x - from.x))
		{
			if (to.y > from.y)
				return CheckSteepLine(from.y, from.x, to.y, to.x, from.z);
			return CheckSteepLine(to.y, to.x, from.y, from.x, from.z);
		}

		if (from.x > to.x)
			return CheckSlightLine(to.x, to.y, from.x, from.y, from.z);
		return CheckSlightLine(from.x, from.y, to.x, to.y, from.z);
	}

	void Combat::execute(const CreaturePtr& caster, const Position& center) noexcept
	{
		const bool config_aggressive = config.test(Config::Aggressive);
		const bool config_ignore_barriers = config.test(Config::IgnoreBarriers);
		const bool config_top_target_only = config.test(Config::TopTargetOnly);
		const bool config_self_only = config.test(Config::SelfOnly);
		const bool config_friendly_party = config.test(Config::FriendlyParty);
		const bool config_enemy_party = config.test(Config::EnemyParty);
		const bool config_fragged_only = config.test(Config::FraggedOnly);
		const bool config_any_party = config_friendly_party or config_enemy_party;

		const bool admin = caster and caster->getCreatureSubType() == CreatureSubType::Player and caster->getPlayer()->hasFlag(PlayerFlag_IgnoreProtectionZone);

		const Position& caster_position = caster ? caster->getPosition() : center;

		// TILESTATE_NOFIELDBLOCKPATH (unlike plain TILESTATE_BLOCKPATH) excludes magic fields,
		// so a non-blocking field (fire/poison/energy) on a tile doesn't reject it here.
		// Genuinely blocking fields (magic wall, wild growth) still reject via
		// TILESTATE_IMMOVABLEBLOCKSOLID.
		constexpr uint32_t kBarrier =
			TILESTATE_IMMOVABLEBLOCKSOLID |
			TILESTATE_NOFIELDBLOCKPATH |
			TILESTATE_IMMOVABLENOFIELDBLOCKPATH;

		const uint32_t flag_reject =
			TILESTATE_FLOORCHANGE |
			TILESTATE_TELEPORT |
			(config_ignore_barriers ? 0u : kBarrier);

		const bool reject_protection_zone = config_aggressive and not admin;

		const auto [positions, tiles, distance, stored_extent] = buildValidatedArea(caster_position, center, flag_reject, config_ignore_barriers, reject_protection_zone);

		if (tiles.empty())
			return;

		static constexpr size_t MAX_TILES = 256;
		const size_t n = std::min(tiles.size(), MAX_TILES);

		// Gather xs/ys from AoS positions into flat arrays for SIMD bbox
		alignas(32) uint16_t tmp_xs[MAX_TILES];
		alignas(32) uint16_t tmp_ys[MAX_TILES];
		for (size_t i = 0; i < n; ++i)
		{
			tmp_xs[i] = positions[i].x;
			tmp_ys[i] = positions[i].y;
		}
		uint16_t minX = 0, maxX = 0, minY = 0, maxY = 0;
		SIMD::compute_bbox(tmp_xs, tmp_ys, n, minX, maxX, minY, maxY);

		area_creature_buffer.clear();
		area_valid_tile_buffer.clear();
		area_creature_buffer.reserve(n);
		area_valid_tile_buffer.reserve(n);

		auto& valid_tile_list = area_valid_tile_buffer;

		const auto casterPlayer = caster ? caster->getPlayer() : nullptr;
		const auto casterTile = caster ? caster->getTile() : nullptr;

		auto isStrikeable = [=, &caster] (const CreaturePtr& creature, const CreaturePtr& topCreature, bool onCasterTile) -> bool
		{
			if (config_top_target_only)
			{
				if (not (onCasterTile ? (creature == caster) : (creature == topCreature)))
					return false;
			}

			if (config_self_only and (not caster or creature != caster))
				return false;

			const CreatureSubType subtype = creature->getCreatureSubType();

			if (config_fragged_only and subtype != CreatureSubType::Player)
				return false;

			if (config_aggressive)
			{
				if (caster)
				{
					if (not config_self_only and creature == caster)
						return false;

					switch (subtype)
					{
						case CreatureSubType::Player:
						{
							if (target(caster, PlayerCast(creature)) != Combat::TargetCode::Valid)
								return false;

							break;
						}

						case CreatureSubType::Monster:
						{
							if (target(caster, MonsterCast(creature)) != Combat::TargetCode::Valid)
								return false;

							break;
						}

						default:
							return false;
					}
				}
				else
				{
					switch (subtype)
					{
						case CreatureSubType::Player:
						{
							if (PlayerCast(creature)->hasFlag(PlayerFlag_CannotBeAttacked))
								return false;

							break;
						}

						case CreatureSubType::Monster:
							break;

						default:
							return false;
					}
				}
			}

			PlayerPtr targetPlayer = nullptr;

			if (config_any_party or config_fragged_only)
			{
				if (subtype == CreatureSubType::Player)
					targetPlayer = creature->getPlayer();
			}

			if (config_any_party)
			{
				const bool isCaster = creature == caster;

				if (config_friendly_party)
				{
					if (not isCaster and casterPlayer)
					{
						if (not targetPlayer or not casterPlayer->isPartner(targetPlayer))
							return false;
					}
				}

				if (config_enemy_party)
				{
					if (isCaster)
						return false;

					if (casterPlayer and targetPlayer and casterPlayer->isPartner(targetPlayer))
					{
						return false;
					}
				}
			}

			if (config_fragged_only)
			{
				if (not targetPlayer or targetPlayer->getSkull() == SKULL_NONE)
					return false;
			}

			return true;
		};

		for (size_t i = 0; i < n; ++i)
			valid_tile_list.push_back(tiles[i]);

		if (config_top_target_only)
		{
			for (size_t i = 0; i < n; ++i)
			{
				const auto& tile = tiles[i];
				const auto creaturesOnTile = tile->getCreatures();

				if (not creaturesOnTile)
					continue;

				const bool onCasterTile = (casterTile == tile);
				const CreaturePtr topCreature = tile->getTopCreature();

				for (const auto& creature : creaturesOnTile->getList())
				{
					if (isStrikeable(creature, topCreature, onCasterTile))
						area_creature_buffer.push_back(creature);
				}
			}
		}
		else
		{
			using BlackTek::World::Chunk;
			using BlackTek::World::Floor;

			area_chunk_buckets.clear();
			area_position_chunks.resize(n);

			for (size_t i = 0; i < n; ++i)
			{
				const Position& pos = positions[i];
				const auto* chunk = g_game.map.getChunk(pos.x, pos.y);
				area_position_chunks[i] = chunk;

				if (not chunk)
					continue;

				AreaChunkBucket* bucket = nullptr;
				for (auto& entry : area_chunk_buckets)
				{
					if (entry.chunk == chunk)
					{
						bucket = &entry;
						break;
					}
				}

				if (not bucket)
				{
					area_chunk_buckets.push_back(AreaChunkBucket{ chunk });
					bucket = &area_chunk_buckets.back();
				}

				++bucket->tileCount;
				bucket->mask[pos.z] |= (uint64_t{ 1 } << ((pos.y & Floor::Mask) * Floor::Size + (pos.x & Floor::Mask)));
			}

			for (const auto& bucket : area_chunk_buckets)
			{
				const Chunk* chunk = bucket.chunk;
				const size_t creatureScanCount = config_aggressive
					? static_cast<size_t>(chunk->player_count) + chunk->monster_count
					: chunk->creature_ptrs.size();

				if (creatureScanCount < bucket.tileCount)
				{
					for (size_t k = 0; k < creatureScanCount; ++k)
					{
						const uint64_t floorMask = bucket.mask[chunk->creature_z[k]];

						if (floorMask == 0)
							continue;

						const uint32_t bitIndex = (chunk->creature_y[k] & Floor::Mask) * Floor::Size + (chunk->creature_x[k] & Floor::Mask);

						if (((floorMask >> bitIndex) & 1u) == 0)
							continue;

						const auto& creature = chunk->creature_ptrs[k];
						if (isStrikeable(creature, nullptr, false))
							area_creature_buffer.push_back(creature);
					}
				}
				else
				{
					for (size_t i = 0; i < n; ++i)
					{
						if (area_position_chunks[i] != chunk)
							continue;

						const auto creaturesOnTile = tiles[i]->getCreatures();
						if (not creaturesOnTile)
							continue;

						for (const auto& creature : creaturesOnTile->getList())
							if (isStrikeable(creature, nullptr, false))
								area_creature_buffer.push_back(creature);
					}
				}
			}
		}

		const int32_t ex = std::max(static_cast<int32_t>(maxX) - static_cast<int32_t>(center.x), static_cast<int32_t>(center.x) - static_cast<int32_t>(minX));
		const int32_t ey = std::max(static_cast<int32_t>(maxY) - static_cast<int32_t>(center.y),static_cast<int32_t>(center.y) - static_cast<int32_t>(minY));

		auto spectators = g_game.map.fetchSpectators(center, true, true, ex + Map::maxViewportX, ex + Map::maxViewportX, ey + Map::maxViewportY, ey + Map::maxViewportY);

		const std::span<const CreaturePtr> spectators_span(spectators.begin(), spectators.size());

		if (distanceEffect != CONST_ANI_NONE)
			addDistanceEffect(caster, caster_position, center, distanceEffect, spectators_span);

		std::vector<TilePtr> valid_tiles = std::move(area_valid_tile_buffer);
		std::vector<CreaturePtr> toDamageCreatures = std::move(area_creature_buffer);
		area_valid_tile_buffer.clear();
		area_creature_buffer.clear();

		apply_effects(spectators, caster, valid_tiles);

		const size_t strike_n = toDamageCreatures.size();

		// Activate SIMD batch damage computation for qualifying AoE hits
		const bool use_batch = strike_n > 1
			and damage_type != DamageType::Unknown
			and damage_type != DamageType::Healing
			and not config.test(Config::TrueDamage)
			and not config.test(Config::HasCompiledFormula);

		std::optional<BatchStrikeScope> batchScope;

		if (use_batch)
		{
			const std::span<const CreaturePtr> batchTargets{ toDamageCreatures.data(), strike_n };
			batchScope.emplace(this, batchTargets);
			block_batch(caster, batchTargets, batchScope->Damages(), batchScope->BlockTypes());
			batchScope->Activate();
		}

		for (const auto& target_creature : toDamageCreatures)
			strike_target(caster, target_creature, true, spectators_span);
	}

	void AreaCombat::setupArea(const std::vector<uint32_t>& area_data, uint32_t rows)
	{
		auto area = CreateArea(area_data, rows);
		if (areas.size() == 0)
			areas.resize(4);

		areas[DIRECTION_EAST] = area.Rotate90();
		areas[DIRECTION_SOUTH] = area.Rotate180();
		areas[DIRECTION_WEST] = area.Rotate270();
		areas[DIRECTION_NORTH] = std::move(area);
	}

	void AreaCombat::setupExtArea(const std::vector<uint32_t>& area_data, uint32_t rows)
	{
		if (area_data.empty())
		{
			return;
		}

		hasExtendedArea = true;
		auto area = CreateArea(area_data, rows);
		areas.resize(8);
		areas[DIRECTION_NORTHEAST] = area.Rotate90();
		areas[DIRECTION_SOUTHEAST] = area.Rotate180();
		areas[DIRECTION_SOUTHWEST] = area.Rotate270();
		areas[DIRECTION_NORTHWEST] = std::move(area);
	}

	void AreaCombat::setupArea(int32_t radius)
	{
		if (radius < 0)
			return;

		const int32_t size = 2 * radius + 1;
		std::vector<uint32_t> area_data(static_cast<size_t>(size * size), 0u);
		for (int32_t y = 0; y < size; ++y)
		{
			for (int32_t x = 0; x < size; ++x)
			{
				const int32_t dx = x - radius;
				const int32_t dy = y - radius;
				if (dx * dx + dy * dy <= radius * radius)
					area_data[static_cast<size_t>(y * size + x)] = 1u;
			}
		}
		area_data[static_cast<size_t>(radius * size + radius)] = 3u;
		setupArea(area_data, static_cast<uint32_t>(size));
	}

	void AreaCombat::setupArea(int32_t length, int32_t spread)
	{
		if (length <= 0 or spread < 0)
			return;

		const int32_t cols = 2 * spread + 1;
		std::vector<uint32_t> area_data;
		area_data.reserve(static_cast<size_t>(length * cols));

		for (int32_t row = 0; row < length - 1; ++row)
		{
			const int32_t distFromCenter = length - 1 - row;
			const int32_t halfWidth = (spread > 0 and length > 1)
				? spread * distFromCenter / (length - 1)
				: 0;
			for (int32_t col = 0; col < cols; ++col)
				area_data.push_back(std::abs(col - spread) <= halfWidth ? 1u : 0u);
		}

		for (int32_t col = 0; col < cols; ++col)
			area_data.push_back(col == spread ? 3u : 0u);

		setupArea(area_data, static_cast<uint32_t>(length));
	}

	CombatArea AreaCombat::GetCombatArea() const
	{
		if (areas.size() < 4)
			return {};

		CombatArea result;
		auto assign = [&](size_t slot, const MatrixArea& src)
		{
			auto soa = CreateDamageLocations(src);
			result.spreads[slot]  = std::move(soa.spreads);
			result.forwards[slot] = std::move(soa.forwards);
			result.max_extent = std::max(result.max_extent, soa.max_extent);
		};
		assign(DIRECTION_NORTH, areas[DIRECTION_NORTH]);
		assign(DIRECTION_EAST,  areas[DIRECTION_EAST]);
		assign(DIRECTION_SOUTH, areas[DIRECTION_SOUTH]);
		assign(DIRECTION_WEST,  areas[DIRECTION_WEST]);
		return result;
	}

	CombatArea AreaCombat::GetExtCombatArea() const
	{
		if (not hasExtendedArea or areas.size() < 8)
			return {};

		CombatArea result;
		auto assign = [&](size_t slot, const MatrixArea& src)
		{
			auto soa = CreateDamageLocations(src);
			result.spreads[slot]  = std::move(soa.spreads);
			result.forwards[slot] = std::move(soa.forwards);
			result.max_extent = std::max(result.max_extent, soa.max_extent);
		};
		assign(DIRECTION_SOUTHWEST ^ DIRECTION_DIAGONAL_MASK, areas[DIRECTION_SOUTHWEST]);
		assign(DIRECTION_SOUTHEAST ^ DIRECTION_DIAGONAL_MASK, areas[DIRECTION_SOUTHEAST]);
		assign(DIRECTION_NORTHWEST ^ DIRECTION_DIAGONAL_MASK, areas[DIRECTION_NORTHWEST]);
		assign(DIRECTION_NORTHEAST ^ DIRECTION_DIAGONAL_MASK, areas[DIRECTION_NORTHEAST]);
		return result;
	}

	void Combat::postCombatEffects(const CreaturePtr& caster, const Position& position, const Combat& combat)
	{
		if (combat.impactEffect != CONST_ME_NONE)
			g_game.addMagicEffect(position, combat.impactEffect);
	}

	void Combat::addDistanceEffect(const CreaturePtr& caster, const Position& fromPosition, const Position& toPosition, uint8_t effect, const std::optional<std::span<const CreaturePtr>> spectators)
	{
		if (effect == CONST_ANI_NONE)
			return;

		if (spectators)
			g_game.addDistanceEffect(*spectators, fromPosition, toPosition, effect);
		else
			g_game.addDistanceEffect(fromPosition, toPosition, effect);
	}

	void Combat::defense_block_effect(const Position& target_position, const std::optional<std::span<const CreaturePtr>> spectators) const noexcept
	{
		if (spectators)
			g_game.addMagicEffect(target_position, CONST_ME_POFF, *spectators);
		else
			g_game.addMagicEffect(target_position, CONST_ME_POFF);
	}

	void Combat::armor_block_effect(const Position& target_position, const std::optional<std::span<const CreaturePtr>> spectators) const noexcept
	{
		if (spectators)
			g_game.addMagicEffect(target_position, CONST_ME_BLOCKHIT, *spectators);
		else
			g_game.addMagicEffect(target_position, CONST_ME_BLOCKHIT);
	}

	uint8_t Combat::immunity_block_effect() const noexcept
	{
		switch (damage_type)
		{
			case DamageType::Undefined:		return CONST_ME_NONE;
			case DamageType::Energy:		[[fallthrough]];
			case DamageType::Fire:			[[fallthrough]];
			case DamageType::Physical:		[[fallthrough]];
			case DamageType::Ice:			[[fallthrough]];
			case DamageType::Death:			return CONST_ME_BLOCKHIT;
			case DamageType::Earth:			return CONST_ME_GREEN_RINGS;
			case DamageType::Holy:			return CONST_ME_HOLYDAMAGE;
			default:						return CONST_ME_NONE;
		}
	}

	// Compares factors against the named presets declared in combat.h. ScaledOutput
	// and BalancedOutput (likewise ScaledResistance/BalancedResistance) hold identical
	// values, so this cannot distinguish Scaled from Balanced for the output/defense/
	// armor stages — both report as "Scaled" (index 1). DetectResolutionPreset is the
	// only stage where every named preset has a distinct fingerprint.
	[[nodiscard]] std::optional<uint8_t> DetectOutputPreset(const OutputFactors& f) noexcept
	{
		auto eq = [&](const OutputFactors& p) noexcept
		{
			return f.formula_type == p.formula_type and f.scaling == p.scaling and f.base == p.base
				and f.min_scale == p.min_scale and f.min_base == p.min_base
				and f.max_scale == p.max_scale and f.max_base == p.max_base
				and f.min_value == p.min_value and f.max_value == p.max_value
				and f.exponent == p.exponent;
		};

		if (eq(Combat::ClassicOutput))     return 0;
		if (eq(Combat::ScaledOutput))      return 1; // also matches BalancedOutput
		if (eq(Combat::AbsorptionOutput))  return 3;
		if (eq(Combat::TabletopOutput))    return 4;
		if (eq(Combat::ExponentialOutput)) return 5;
		return std::nullopt; // Custom
	}

	[[nodiscard]] std::optional<uint8_t> DetectResistancePreset(const ResistanceFactors& f, bool isArmor) noexcept
	{
		auto eq = [&](const ResistanceFactors& p) noexcept
		{
			return f.formula_type == p.formula_type and f.min_scale == p.min_scale and f.max_scale == p.max_scale
				and f.min_base == p.min_base and f.max_base == p.max_base and f.threshold == p.threshold
				and f.flat_amount == p.flat_amount and f.constant == p.constant and f.parity_offset == p.parity_offset;
		};

		if (isArmor)
		{
			// ApplyArmorPreset() only ever assigns Classic or Absorption (combat.cpp ~line
			// 269) — Scaled/Balanced are not valid armor presets, so they aren't checked here.
			if (eq(Combat::ClassicArmor))        return 0;
			if (eq(Combat::AbsorptionResistance)) return 3;
			return std::nullopt;
		}

		if (eq(Combat::ClassicDefense))       return 0;
		if (eq(Combat::ScaledResistance))     return 1; // also matches BalancedResistance
		if (eq(Combat::AbsorptionResistance)) return 3;
		return std::nullopt;
	}

	[[nodiscard]] std::optional<uint8_t> DetectResolutionPreset(const ResolutionFactors& f) noexcept
	{
		auto eq = [&](const ResolutionFactors& p) noexcept
		{
			return f.formula_type == p.formula_type and f.constant == p.constant and f.multiplier == p.multiplier
				and f.addend == p.addend and f.flat_reduction == p.flat_reduction and f.floor == p.floor;
		};

		if (eq(Combat::ClassicResolution))      return 0;
		if (eq(Combat::ScaledResolution))       return 1;
		if (eq(Combat::BalancedResolution))     return 2;
		if (eq(Combat::AbsorptionResolution))   return 3;
		if (eq(Combat::ProportionalResolution)) return 6;
		if (eq(Combat::GradualResolution))      return 7;
		return std::nullopt;
	}

	// Builds the per-strike formula fingerprint used by StrikeRecord/FormulaSignature.
	// `used_compiled` is true when a Lua-compiled closure (rather than the factor-based
	// formula) produced the output/defense/armor/resolution value for this strike.
	[[nodiscard]] Metrics::FormulaSnapshot BuildFormulaSnapshot(const Combat& combat, const SituationFormulas& formulas, uint8_t situation_index, bool used_compiled) noexcept
	{
		Metrics::FormulaSnapshot snap{};
		snap.output_formula     = std::to_underlying(formulas.output.formula_type);
		snap.defense_formula    = std::to_underlying(formulas.defense.formula_type);
		snap.armor_formula      = std::to_underlying(formulas.armor.formula_type);
		snap.resolution_formula = std::to_underlying(formulas.resolution.formula_type);

		// 0xFF ("Custom") when no named preset matches — see DetectOutputPreset's comment.
		snap.output_preset     = DetectOutputPreset(formulas.output).value_or(0xFF);
		snap.defense_preset    = DetectResistancePreset(formulas.defense, false).value_or(0xFF);
		snap.armor_preset      = DetectResistancePreset(formulas.armor, true).value_or(0xFF);
		snap.resolution_preset = DetectResolutionPreset(formulas.resolution).value_or(0xFF);

		if (const auto bind = Metrics::LookupFormulaBind(combat.id(), situation_index))
		{
			snap.bind_key    = bind->first;
			snap.bind_source = bind->second;
		}

		snap.has_per_combat_override = combat.GetConfig(Combat::Config::HasFormulaCache);
		snap.has_lua_override        = used_compiled;

		return snap;
	}

	std::expected<uint32_t, Combat::BlockType> Combat::block(const CreaturePtr& attacker, const PlayerPtr& target) noexcept
	{
		BlockType blockType = BlockType::NoBlock;

		bool apply_armor_reduction   = config.test(BlockedByArmor);
		bool apply_defense_reduction = config.test(Config::BlockedByDefense);

		const float defense_multiplier = target->get_defense_charge_cost_multiplier();
		const float armor_multiplier   = target->get_armor_charge_cost_multiplier();
		const float defense_base = static_cast<float>(defense_charge_cost != 0 ? defense_charge_cost : g_config.GetNumber(ConfigManager::DEFAULT_DEFENSE_CHARGE_COST));
		const float armor_base = static_cast<float>(armor_charge_cost != 0 ? armor_charge_cost : g_config.GetNumber(ConfigManager::DEFAULT_ARMOR_CHARGE_COST));

		const uint32_t defense_cost = static_cast<uint32_t>(std::round(defense_base * defense_multiplier));
		const uint32_t armor_cost   = static_cast<uint32_t>(std::round(armor_base   * armor_multiplier));

		const uint8_t situation_index = (attacker and attacker->getCreatureSubType() == CreatureSubType::Player) ? 0u : 2u;

		uint32_t computed_damage = damage;

		const auto batchSlot = ClaimBatchSlot(this, target.get());

		if (batchSlot)
		{
			// Batch path: formula already computed by block_batch; apply charges + side-effects
			computed_damage = batchSlot->damage;
			blockType       = batchSlot->block_type;

			if (apply_defense_reduction and target->can_use_defense()
			    and (defense_cost == 0 or target->get_defense_charges() >= defense_cost))
			{
				if (defense_cost > 0)
					target->set_defense_charges(target->get_defense_charges() - defense_cost);

				if (blockType == BlockType::Defensive)
				{
					apply_armor_reduction = false;
					if (attacker and not target->hasCondition(CONDITION_PACIFIED))
					{
						const auto* voc = target->getVocation();
						if (voc and voc->dualWield.enabled and voc->dualWield.parry_counter_multiplier > 0.0f)
						{
							const auto& shield = target->getInventoryItem(CONST_SLOT_LEFT);
							if (shield and shield->getWeaponType() == WEAPON_SHIELD
							    and Position::areInRange<1, 1>(target->getPosition(), attacker->getPosition()))
							{
								const auto counterDelay = std::max<uint32_t>(SCHEDULER_MINTICKS, voc->dualWield.parry_counter_delay);
								g_scheduler.addEvent(createSchedulerTask(counterDelay, [playerId = target->getID(), attackerId = attacker->getID()]()
									{ g_game.playerParryCounter(playerId, attackerId); }));
							}
						}
					}
				}

				target->onBlockHit();

				if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(target->getTile()))
				{
					spawnOverlay->Trigger(target, Zones::SpawnTrigger::Defend);
				}
			}

			if (apply_armor_reduction and (armor_cost == 0 or target->get_armor_charges() >= armor_cost))
			{
				if (armor_cost > 0)
					target->set_armor_charges(target->get_armor_charges() - armor_cost);
			}
		}
		else
		{
			const CompiledFormulaSlots* compiled = config.test(Config::HasCompiledFormula)
				? formula_cache->compiled.get()
				: nullptr;

			const SituationFormulas& formulas = config.test(Config::HasFormulaCache)
				? formula_cache->situations[situation_index]
				: g_default_situation_formulas[situation_index];

			FormulaContext context;
			context.caster = attacker;
			context.target = target;

			if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Output)) : nullptr)
			{
				computed_damage = static_cast<uint32_t>(std::abs((*formula)(context)));
			}
			else if (config.test(Config::HasFormulaCache) && attacker && attacker->is_player())
			{
				const int32_t stat = static_cast<int32_t>(attacker->getPlayer()->getLevel())
				                   + static_cast<int32_t>(attacker->getPlayer()->getMagicLevel()) * 3;
				computed_damage = static_cast<uint32_t>(std::abs(calculate_output(formulas.output, stat)));
			}
			else if (attacker and attacker->getCreatureSubType() == CreatureSubType::Monster)
			{
				int32_t min_value = 0, max_value = 0;
				if (const auto mon = attacker->getMonster(); mon and mon->getCombatValues(min_value, max_value))
				{
					const int32_t lower = std::min(std::abs(min_value), std::abs(max_value));
					const int32_t upper = std::max(std::abs(min_value), std::abs(max_value));
					computed_damage = static_cast<uint32_t>(uniform_random(lower, upper));
				}
			}

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_PIPELINE)
			{
				metrics_cap.raw_output    = computed_damage;
				metrics_cap.post_defense  = computed_damage;
				metrics_cap.post_armor    = computed_damage;
			}

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_FORMULAS)
			{
				metrics_cap.formula = BuildFormulaSnapshot(*this, formulas, situation_index, compiled != nullptr);
				Metrics::RecordFormulaUsage(combat_id, metrics_cap.formula, static_cast<uint64_t>(OTSYS_TIME()));
			}

			if (apply_defense_reduction and target->can_use_defense()
			    and (defense_cost == 0 or target->get_defense_charges() >= defense_cost))
			{
				if (defense_cost > 0)
					target->set_defense_charges(target->get_defense_charges() - defense_cost);

				int32_t defense_value = 0;
				if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Defense)) : nullptr)
				{
					context.pipeline_a = target->getDefense();
					defense_value = static_cast<int32_t>((*formula)(context));
				}
				else
				{
					defense_value = calculate_resistance(formulas.defense, target->getDefense());
				}

				if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Resolution)) : nullptr)
				{
					context.pipeline_a = static_cast<int32_t>(computed_damage);
					context.pipeline_b = defense_value;
					computed_damage = static_cast<uint32_t>(std::max(0.0, (*formula)(context)));
				}
				else
				{
					computed_damage = static_cast<uint32_t>(std::max<int32_t>(0, calculate_resolution(formulas.resolution, static_cast<int32_t>(computed_damage), defense_value)));
				}

				if constexpr (Metrics::ENABLED and Metrics::CAPTURE_PIPELINE)
				{
					metrics_cap.defense_value = static_cast<uint32_t>(std::max(defense_value, 0));
					metrics_cap.post_defense  = computed_damage;
					metrics_cap.post_armor    = computed_damage;
				}

				if (computed_damage == 0)
				{
					blockType = BlockType::Defensive;
					apply_armor_reduction = false;

					if (attacker and not target->hasCondition(CONDITION_PACIFIED))
					{
						const auto* voc = target->getVocation();
						if (voc and voc->dualWield.enabled and voc->dualWield.parry_counter_multiplier > 0.0f)
						{
							const auto& shield = target->getInventoryItem(CONST_SLOT_LEFT);
							if (shield and shield->getWeaponType() == WEAPON_SHIELD
							    and Position::areInRange<1, 1>(target->getPosition(), attacker->getPosition()))
							{
								const auto counterDelay = std::max<uint32_t>(SCHEDULER_MINTICKS, voc->dualWield.parry_counter_delay);
								g_scheduler.addEvent(createSchedulerTask(counterDelay, [playerId = target->getID(), attackerId = attacker->getID()]()
									{ g_game.playerParryCounter(playerId, attackerId); }));
							}
						}
					}
				}

				// reduces shield block count and awards shielding skill if shield is equipped
				target->onBlockHit();

				if (auto spawnOverlay = Zones::ZoneManager::GetSpawns(target->getTile()))
				{
					spawnOverlay->Trigger(target, Zones::SpawnTrigger::Defend);
				}
			}

			if (apply_armor_reduction and (armor_cost == 0 or target->get_armor_charges() >= armor_cost))
			{
				if (armor_cost > 0)
					target->set_armor_charges(target->get_armor_charges() - armor_cost);

				int32_t armor_value = 0;
				if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Armor)) : nullptr)
				{
					context.pipeline_a = target->getArmor();
					armor_value = static_cast<int32_t>((*formula)(context));
				}
				else
				{
					armor_value = calculate_resistance(formulas.armor, target->getArmor());
				}

				if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Resolution)) : nullptr)
				{
					context.pipeline_a = static_cast<int32_t>(computed_damage);
					context.pipeline_b = armor_value;
					computed_damage = static_cast<uint32_t>(std::max(0.0, (*formula)(context)));
				}
				else
				{
					computed_damage = static_cast<uint32_t>(std::max<int32_t>(0, calculate_resolution(formulas.resolution, static_cast<int32_t>(computed_damage), armor_value)));
				}

				if constexpr (Metrics::ENABLED and Metrics::CAPTURE_PIPELINE)
				{
					metrics_cap.armor_value = static_cast<uint32_t>(std::max(armor_value, 0));
					metrics_cap.post_armor  = computed_damage;
				}

				if (computed_damage == 0)
					blockType = BlockType::Armor;
			}
		}

		if constexpr (Metrics::ENABLED)
		{
			metrics_cap.block_type = static_cast<uint8_t>(blockType);
			if (batchSlot)
				metrics_cap.flags |= static_cast<uint8_t>(Metrics::StrikeFlag::WasBatched);
		}

		if (attacker and damage_type != DamageType::Healing)
		{
			attacker->onAttackedCreature(target);
			// Warning! We are using old blocktype here with a static cast to get rid of any errors, if we eliminate old blocktype this needs updated!
			attacker->onAttackedCreatureBlockHit(static_cast<BlockType_t>(blockType));

			if (attacker->getMaster() and attacker->getMaster()->getPlayer())
				attacker->getMaster()->getPlayer()->onAttackedCreature(target);
		}

		target->onAttacked();

		if (attacker and damage_type != DamageType::Healing)
			target->sendCreatureSquare(attacker, SQ_COLOR_BLACK);

		if (blockType != BlockType::NoBlock)
			return std::unexpected(blockType);
		return computed_damage;
	}

	std::expected<uint32_t, Combat::BlockType> Combat::block(const CreaturePtr& attacker, const MonsterPtr& target) noexcept
	{
		BlockType blockType = BlockType::NoBlock;

		bool apply_armor_reduction   = config.test(BlockedByArmor);
		const bool apply_defense_reduction = config.test(Config::BlockedByDefense);

		const float defense_multiplier = target->get_defense_charge_cost_multiplier();
		const float armor_multiplier   = target->get_armor_charge_cost_multiplier();
		const float defense_base = static_cast<float>(defense_charge_cost != 0 ? defense_charge_cost : g_config.GetNumber(ConfigManager::DEFAULT_DEFENSE_CHARGE_COST));
		const float armor_base = static_cast<float>(armor_charge_cost != 0 ? armor_charge_cost : g_config.GetNumber(ConfigManager::DEFAULT_ARMOR_CHARGE_COST));

		const uint32_t defense_cost = static_cast<uint32_t>(std::round(defense_base * defense_multiplier));
		const uint32_t armor_cost   = static_cast<uint32_t>(std::round(armor_base   * armor_multiplier));

		const uint8_t situation_index = (attacker and attacker->getCreatureSubType() == CreatureSubType::Player) ? 1u : 3u;

		uint32_t computed_damage = damage;

		const auto batchSlot = ClaimBatchSlot(this, target.get());

		if (batchSlot)
		{
			// Batch path: formula already computed by block_batch; apply charges + side-effects
			computed_damage = batchSlot->damage;
			blockType       = batchSlot->block_type;

			if (apply_defense_reduction and target->can_use_defense()
			    and (defense_cost == 0 or target->get_defense_charges() >= defense_cost))
			{
				if (defense_cost > 0)
					target->set_defense_charges(target->get_defense_charges() - defense_cost);
				// Monsters have no parry/onBlockHit logic
			}

			if (apply_armor_reduction and blockType != BlockType::Defensive
			    and (armor_cost == 0 or target->get_armor_charges() >= armor_cost))
			{
				if (armor_cost > 0)
					target->set_armor_charges(target->get_armor_charges() - armor_cost);
			}
		}
		else
		{
			const CompiledFormulaSlots* compiled = config.test(Config::HasCompiledFormula)
				? formula_cache->compiled.get()
				: nullptr;

			const SituationFormulas& formulas = config.test(Config::HasFormulaCache)
				? formula_cache->situations[situation_index]
				: g_default_situation_formulas[situation_index];

			FormulaContext context;
			context.caster = attacker;
			context.target = target;

			if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Output)) : nullptr)
			{
				computed_damage = static_cast<uint32_t>(std::abs((*formula)(context)));
			}
			else if (config.test(Config::HasFormulaCache) && attacker && attacker->is_player())
			{
				const int32_t stat = static_cast<int32_t>(attacker->getPlayer()->getLevel())
				                   + static_cast<int32_t>(attacker->getPlayer()->getMagicLevel()) * 3;
				computed_damage = static_cast<uint32_t>(std::abs(calculate_output(formulas.output, stat)));
			}
			else if (attacker and attacker->getCreatureSubType() == CreatureSubType::Monster)
			{
				int32_t min_value = 0, max_value = 0;
				if (const auto mon = attacker->getMonster(); mon and mon->getCombatValues(min_value, max_value))
				{
					const int32_t lower = std::min(std::abs(min_value), std::abs(max_value));
					const int32_t upper = std::max(std::abs(min_value), std::abs(max_value));
					computed_damage = static_cast<uint32_t>(uniform_random(lower, upper));
				}
			}

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_PIPELINE)
			{
				metrics_cap.raw_output   = computed_damage;
				metrics_cap.post_defense = computed_damage;
				metrics_cap.post_armor   = computed_damage;
			}

			if constexpr (Metrics::ENABLED and Metrics::CAPTURE_FORMULAS)
			{
				metrics_cap.formula = BuildFormulaSnapshot(*this, formulas, situation_index, compiled != nullptr);
				Metrics::RecordFormulaUsage(combat_id, metrics_cap.formula, static_cast<uint64_t>(OTSYS_TIME()));
			}

			if (apply_defense_reduction and target->can_use_defense()
				and (defense_cost == 0 or target->get_defense_charges() >= defense_cost))
			{
				if (defense_cost > 0)
					target->set_defense_charges(target->get_defense_charges() - defense_cost);

				int32_t defense_value = 0;
				if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Defense)) : nullptr)
				{
					context.pipeline_a = target->getDefense();
					defense_value = static_cast<int32_t>((*formula)(context));
				}
				else
				{
					defense_value = calculate_resistance(formulas.defense, target->getDefense());
				}

				if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Resolution)) : nullptr)
				{
					context.pipeline_a = static_cast<int32_t>(computed_damage);
					context.pipeline_b = defense_value;
					computed_damage = static_cast<uint32_t>(std::max(0.0, (*formula)(context)));
				}
				else
				{
					computed_damage = static_cast<uint32_t>(std::max<int32_t>(0, calculate_resolution(formulas.resolution, static_cast<int32_t>(computed_damage), defense_value)));
				}

				if constexpr (Metrics::ENABLED and Metrics::CAPTURE_PIPELINE)
				{
					metrics_cap.defense_value = static_cast<uint32_t>(std::max(defense_value, 0));
					metrics_cap.post_defense  = computed_damage;
					metrics_cap.post_armor    = computed_damage;
				}

				if (computed_damage == 0)
				{
					blockType = BlockType::Defensive;
					apply_armor_reduction = false;
				}
			}

			if (apply_armor_reduction and (armor_cost == 0 or target->get_armor_charges() >= armor_cost))
			{
				if (armor_cost > 0)
					target->set_armor_charges(target->get_armor_charges() - armor_cost);

				int32_t armor_value = 0;
				if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Armor)) : nullptr)
				{
					context.pipeline_a = target->getArmor();
					armor_value = static_cast<int32_t>((*formula)(context));
				}
				else
				{
					armor_value = calculate_resistance(formulas.armor, target->getArmor());
				}

				if (const auto* formula = compiled ? compiled->get(situation_index, static_cast<uint8_t>(FormulaStage::Resolution)) : nullptr)
				{
					context.pipeline_a = static_cast<int32_t>(computed_damage);
					context.pipeline_b = armor_value;
					computed_damage = static_cast<uint32_t>(std::max(0.0, (*formula)(context)));
				}
				else
				{
					computed_damage = static_cast<uint32_t>(std::max<int32_t>(0, calculate_resolution(formulas.resolution, static_cast<int32_t>(computed_damage), armor_value)));
				}

				if constexpr (Metrics::ENABLED and Metrics::CAPTURE_PIPELINE)
				{
					metrics_cap.armor_value = static_cast<uint32_t>(std::max(armor_value, 0));
					metrics_cap.post_armor  = computed_damage;
				}

				if (computed_damage == 0)
					blockType = BlockType::Armor;
			}
		}

		if constexpr (Metrics::ENABLED)
		{
			metrics_cap.block_type = static_cast<uint8_t>(blockType);
			if (batchSlot)
				metrics_cap.flags |= static_cast<uint8_t>(Metrics::StrikeFlag::WasBatched);
		}

		if (attacker and damage_type != DamageType::Healing)
		{
			attacker->onAttackedCreature(target);
			// Warning! We are using old blocktype here with a static cast to get rid of any errors, if we eliminate old blocktype this needs updated!
			attacker->onAttackedCreatureBlockHit(static_cast<BlockType_t>(blockType));

			if (attacker->isSummon() and attacker->getMaster()->getPlayer())
				attacker->getMaster()->getPlayer()->onAttackedCreature(target);
		}

		target->onAttacked();

		if (blockType != BlockType::NoBlock)
			return std::unexpected(blockType);
		return computed_damage;
	}

	void Combat::block_batch(
		const CreaturePtr&              attacker,
		std::span<const CreaturePtr>    targets,
		std::span<uint32_t>             out_damages,
		std::span<BlockType>            out_block_types) noexcept
	{
		const size_t n = targets.size();

		// TrueDamage fast-path: no mitigation
		if (config.test(Config::TrueDamage))
		{
			std::fill(out_damages.begin(), out_damages.end(), damage);
			std::fill(out_block_types.begin(), out_block_types.end(), BlockType::NoBlock);
			return;
		}

		// CompiledFormula scalar fallback: std::function is not vectorizable
		if (config.test(Config::HasCompiledFormula))
		{
			const bool prev_active = g_batch_context.active;
			g_batch_context.active = false;
			for (size_t k = 0; k < n; ++k)
			{
				const auto& tc      = targets[k];
				const auto  subtype = tc->getCreatureSubType();
				std::expected<uint32_t, BlockType> result;
				if (subtype == CreatureSubType::Player)
					result = block(attacker, PlayerCast(tc));
				else if (subtype == CreatureSubType::Monster)
					result = block(attacker, MonsterCast(tc));
				if (result)
				{
					out_damages[k]     = result.value();
					out_block_types[k] = BlockType::NoBlock;
				}
				else
				{
					out_damages[k]     = 0;
					out_block_types[k] = result.error();
				}
			}
			g_batch_context.active = prev_active;
			return;
		}

		const bool attackerIsPlayer = attacker and attacker->getCreatureSubType() == CreatureSubType::Player;
		const uint8_t playerSituation = attackerIsPlayer ? 0u : 2u;
		const uint8_t monsterSituation = attackerIsPlayer ? 1u : 3u;

		const bool apply_def = config.test(Config::BlockedByDefense);
		const bool apply_arm = config.test(BlockedByArmor);

		const float defense_base = static_cast<float>(defense_charge_cost != 0 ? defense_charge_cost : g_config.GetNumber(ConfigManager::DEFAULT_DEFENSE_CHARGE_COST));
		const float armor_base = static_cast<float>(armor_charge_cost != 0 ? armor_charge_cost : g_config.GetNumber(ConfigManager::DEFAULT_ARMOR_CHARGE_COST));

		std::vector<size_t> playerIndices;
		std::vector<size_t> monsterIndices;
		playerIndices.reserve(n);
		monsterIndices.reserve(n);

		for (size_t k = 0; k < n; ++k)
		{
			const auto subtype = targets[k]->getCreatureSubType();
			if (subtype == CreatureSubType::Player)
			{
				playerIndices.push_back(k);
			}
			else if (subtype == CreatureSubType::Monster)
			{
				monsterIndices.push_back(k);
			}
			else
			{
				out_damages[k] = damage;
				out_block_types[k] = BlockType::NoBlock;
			}
		}

		auto runSituationBatch = [&](const uint8_t situation_index, std::span<const size_t> indices, const bool isPlayerTargets)
		{
			const size_t m = indices.size();
			if (m == 0)
				return;

			const SituationFormulas& formulas = config.test(Config::HasFormulaCache)
				? formula_cache->situations[situation_index]
				: g_default_situation_formulas[situation_index];

			// Compute base damage once for this situation
			uint32_t base_damage = damage;
			if (config.test(Config::HasFormulaCache) and attacker and attacker->is_player())
			{
				const int32_t stat = static_cast<int32_t>(attacker->getPlayer()->getLevel()) + static_cast<int32_t>(attacker->getPlayer()->getMagicLevel()) * 3;
				base_damage = static_cast<uint32_t>(std::abs(calculate_output(formulas.output, stat)));
			}
			else if (attacker and attacker->getCreatureSubType() == CreatureSubType::Monster)
			{
				int32_t min_value = 0, max_value = 0;
				if (const auto mon = attacker->getMonster(); mon and mon->getCombatValues(min_value, max_value))
				{
					const int32_t lower = std::min(std::abs(min_value), std::abs(max_value));
					const int32_t upper = std::max(std::abs(min_value), std::abs(max_value));
					base_damage = static_cast<uint32_t>(uniform_random(lower, upper));
				}
			}

			std::vector<int32_t> damages(m, static_cast<int32_t>(base_damage));
			std::vector<int32_t> resolved(m, 0);
			std::vector<uint8_t> eligible(m, 0);

			for (size_t i = 0; i < m; ++i)
				out_block_types[indices[i]] = BlockType::NoBlock;

			if (apply_def)
			{
				batch_stats_scratch.resize(m);
				bool anyDefEligible = false;

				for (size_t i = 0; i < m; ++i)
				{
					const auto& tc = targets[indices[i]];
					bool canDefend = false;
					int32_t defStat = 0;

					if (isPlayerTargets)
					{
						const auto pl = PlayerCast(tc);
						const uint32_t defCost = static_cast<uint32_t>(std::round(defense_base * pl->get_defense_charge_cost_multiplier()));
						canDefend = pl->can_use_defense() and (defCost == 0 or pl->get_defense_charges() >= defCost);
						if (canDefend)
							defStat = pl->getDefense();
					}
					else
					{
						const auto mo = MonsterCast(tc);
						const uint32_t defCost = static_cast<uint32_t>(std::round(defense_base * mo->get_defense_charge_cost_multiplier()));
						canDefend = mo->can_use_defense() and (defCost == 0 or mo->get_defense_charges() >= defCost);
						if (canDefend)
							defStat = mo->getDefense();
					}

					eligible[i] = canDefend ? 1u : 0u;
					batch_stats_scratch[i] = defStat;
					anyDefEligible = anyDefEligible or canDefend;
				}

				if (anyDefEligible)
				{
					batch_resistance_scratch.resize(m);
					if (formulas.defense.formula_type == ResistanceFormula::LinearRandom or formulas.defense.formula_type == ResistanceFormula::Parity)
					{
						batch_rng_scratch.resize(m);
						for (size_t i = 0; i < m; ++i)
							batch_rng_scratch[i] = static_cast<int32_t>(uniform_random(0, INT32_MAX));
						SIMD::batch_resistance(batch_stats_scratch.data(), m, formulas.defense,
							batch_rng_scratch.data(), batch_resistance_scratch.data());
					}
					else
					{
						SIMD::batch_resistance(batch_stats_scratch.data(), m, formulas.defense,
							nullptr, batch_resistance_scratch.data());
					}

					SIMD::batch_resolve(damages.data(), batch_resistance_scratch.data(), m,
						formulas.resolution, resolved.data());

					for (size_t i = 0; i < m; ++i)
					{
						if (eligible[i])
						{
							damages[i] = std::max(0, resolved[i]);
							if (damages[i] == 0)
								out_block_types[indices[i]] = BlockType::Defensive;
						}
					}
				}
			}

			if (apply_arm)
			{
				batch_stats_scratch.resize(m);
				bool anyArmEligible = false;

				for (size_t i = 0; i < m; ++i)
				{
					const size_t k = indices[i];
					if (out_block_types[k] == BlockType::Defensive)
					{
						eligible[i] = 0u;
						batch_stats_scratch[i] = 0;
						continue;
					}

					const auto& tc = targets[k];
					bool canArmor = false;
					int32_t armStat = 0;

					if (isPlayerTargets)
					{
						const auto pl = PlayerCast(tc);
						const uint32_t armCost = static_cast<uint32_t>(std::round(armor_base * pl->get_armor_charge_cost_multiplier()));
						canArmor = armCost == 0 or pl->get_armor_charges() >= armCost;
						if (canArmor)
							armStat = pl->getArmor();
					}
					else
					{
						const auto mo = MonsterCast(tc);
						const uint32_t armCost = static_cast<uint32_t>(std::round(armor_base * mo->get_armor_charge_cost_multiplier()));
						canArmor = armCost == 0 or mo->get_armor_charges() >= armCost;
						if (canArmor)
							armStat = mo->getArmor();
					}

					eligible[i] = canArmor ? 1u : 0u;
					batch_stats_scratch[i] = armStat;
					anyArmEligible = anyArmEligible or canArmor;
				}

				if (anyArmEligible)
				{
					batch_resistance_scratch.resize(m);
					if (formulas.armor.formula_type == ResistanceFormula::LinearRandom or formulas.armor.formula_type == ResistanceFormula::Parity)
					{
						batch_rng_scratch.resize(m);
						for (size_t i = 0; i < m; ++i)
							batch_rng_scratch[i] = static_cast<int32_t>(uniform_random(0, INT32_MAX));
						SIMD::batch_resistance(batch_stats_scratch.data(), m, formulas.armor,
							batch_rng_scratch.data(), batch_resistance_scratch.data());
					}
					else
					{
						SIMD::batch_resistance(batch_stats_scratch.data(), m, formulas.armor,
							nullptr, batch_resistance_scratch.data());
					}

					SIMD::batch_resolve(damages.data(), batch_resistance_scratch.data(), m,
						formulas.resolution, resolved.data());

					for (size_t i = 0; i < m; ++i)
					{
						if (eligible[i])
						{
							damages[i] = std::max(0, resolved[i]);
							if (damages[i] == 0)
								out_block_types[indices[i]] = BlockType::Armor;
						}
					}
				}
			}

			for (size_t i = 0; i < m; ++i)
				out_damages[indices[i]] = static_cast<uint32_t>(std::max(0, damages[i]));
		};

		runSituationBatch(playerSituation, playerIndices, true);
		runSituationBatch(monsterSituation, monsterIndices, false);
	}

	uint32_t Combat::collect_notice_data(const CreaturePtr& target) const noexcept
	{
		const uint32_t combat_key = (static_cast<uint32_t>(damage_type) << 8) | (damage_type == DamageType::Physical ? static_cast<uint8_t>(target->getRace()) : 0);

		// Todo: all of these should be configurable by end user
		switch (combat_key)
		{
			case (DamageType::Physical << 8) | RACE_VENOM:		return PackNotice(TEXTCOLOR_LIGHTGREEN, CONST_ME_HITBYPOISON, FLUID_SLIME);
			case (DamageType::Physical << 8) | RACE_BLOOD:		return PackNotice(TEXTCOLOR_RED, CONST_ME_DRAWBLOOD, FLUID_BLOOD);
			case (DamageType::Physical << 8) | RACE_UNDEAD:		return PackNotice(TEXTCOLOR_LIGHTGREY, CONST_ME_HITAREA);
			case (DamageType::Physical << 8) | RACE_FIRE:		return PackNotice(TEXTCOLOR_ORANGE, CONST_ME_DRAWBLOOD);
			case (DamageType::Physical << 8) | RACE_ENERGY:		return PackNotice(TEXTCOLOR_ELECTRICPURPLE, CONST_ME_ENERGYHIT);
			case (DamageType::Energy << 8):						return PackNotice(TEXTCOLOR_ELECTRICPURPLE, CONST_ME_ENERGYHIT);
			case (DamageType::Earth << 8):						return PackNotice(TEXTCOLOR_LIGHTGREEN, CONST_ME_GREEN_RINGS);
			case (DamageType::Water << 8):						return PackNotice(TEXTCOLOR_LIGHTBLUE, CONST_ME_LOSEENERGY);
			case (DamageType::Fire << 8):						return PackNotice(TEXTCOLOR_ORANGE, CONST_ME_HITBYFIRE);
			case (DamageType::Undefined << 8):					return PackNotice(TEXTCOLOR_PASTELRED, CONST_ME_PURPLESMOKE);
			case (DamageType::Ice << 8):						return PackNotice(TEXTCOLOR_SKYBLUE, CONST_ME_ICEATTACK);
			case (DamageType::Holy << 8):						return PackNotice(TEXTCOLOR_YELLOW, CONST_ME_HOLYDAMAGE);
			case (DamageType::Death << 8):						return PackNotice(TEXTCOLOR_DARKRED, CONST_ME_SMALLCLOUDS);
			case (DamageType::LifeDrain << 8):					return PackNotice(TEXTCOLOR_RED, CONST_ME_MAGIC_RED);
			default: [[unlikely]] return 0;
		}
	}

	uint32_t Combat::collect_heal_notice_data() const noexcept
	{
		if (config.test(Config::HealthTarget))  return PackHealNotice(TEXTCOLOR_LIGHTGREEN, CONST_ME_MAGIC_GREEN, Config::HealthTarget);
		if (config.test(Config::ManaTarget))    return PackHealNotice(TEXTCOLOR_BLUE,       CONST_ME_MAGIC_BLUE,  Config::ManaTarget);
		if (config.test(Config::StaminaTarget)) return PackHealNotice(TEXTCOLOR_ORANGE,     CONST_ME_MAGIC_GREEN, Config::StaminaTarget);
		if (config.test(Config::SoulTarget))    return PackHealNotice(TEXTCOLOR_PURPLE,       CONST_ME_MAGIC_GREEN, Config::SoulTarget);
		return 0;
	}

	constexpr Combat::OriginNotice Combat::collect_origin_notice(Origin o) noexcept
	{
		switch (o)
		{
			case Origin::Condition:    return { CONST_ME_NONE,         "a condition"             };
			case Origin::Spell:        return { CONST_ME_NONE,         "a spell"                 };
			case Origin::Melee:        return { CONST_ME_NONE,         "a melee attack"          };
			case Origin::Ranged:       return { CONST_ME_NONE,         "a ranged attack"         };
			case Origin::Fist:         return { CONST_ME_NONE,         "a fist strike"           };
			case Origin::Sword:        return { CONST_ME_NONE,         "a sword strike"          };
			case Origin::Axe:          return { CONST_ME_NONE,         "an axe blow"             };
			case Origin::Club:         return { CONST_ME_NONE,         "a club blow"             };
			case Origin::Wand:         return { CONST_ME_NONE,         "a wand attack"           };
			case Origin::Rod:          return { CONST_ME_NONE,         "a rod attack"            };
			case Origin::Bow:          return { CONST_ME_NONE,         "a bow shot"              };
			case Origin::Crossbow:     return { CONST_ME_NONE,         "a crossbow bolt"         };
			case Origin::Throwable:    return { CONST_ME_NONE,         "a thrown weapon"         };
			case Origin::Augment:      return { CONST_ME_NONE,         "an augmented attack"     };
			case Origin::Reflect:      return { CONST_ME_MAGIC_RED,    "a reflected attack"      };
			case Origin::Deflect:      return { CONST_ME_MAGIC_BLUE,   "a deflected attack"      };
			case Origin::Ricochet:     return { CONST_ME_MAGIC_BLUE,   "a ricocheting attack"    };
			case Origin::Piercing:     return { CONST_ME_PURPLESMOKE,  "a piercing blow"         };
			case Origin::LifeSteal:    return { CONST_ME_MAGIC_RED,    "a life drain"            };
			case Origin::ManaSteal:    return { CONST_ME_MAGIC_BLUE,   "a mana drain"            };
			case Origin::StaminaSteal: return { CONST_ME_MAGIC_GREEN,  "a stamina drain"         };
			case Origin::SoulSteal:    return { CONST_ME_MAGIC_GREEN,  "a soul drain"            };
			case Origin::Absorb:       return { CONST_ME_MAGIC_GREEN,  "absorption"              };
			case Origin::Restore:      return { CONST_ME_MAGIC_BLUE,   "mana restoration"        };
			case Origin::Replenish:    return { CONST_ME_MAGIC_GREEN,  "stamina replenishment"   };
			case Origin::Revive:       return { CONST_ME_MAGIC_GREEN,  "soul revival"            };
			default:                   return {};
		}
	}

	void Combat::heal_notification(const CreaturePtr& caster, const CreaturePtr& target, uint32_t amount, std::optional<std::span<const CreaturePtr>> spectators) const noexcept
	{
		if (amount == 0)
			return;

		const bool caster_player = caster and caster->is_player();

		SpectatorVec owned;

		if (not spectators)
		{
			owned = g_game.map.fetchSpectators(target->getPosition(), true, true);

			if (owned.empty() and not target->is_player() and not caster_player)
				return;

			spectators.emplace(owned.begin(), owned.end());
		}

		auto		is_observer				= [&](const auto& spectator) { return spectator != target and spectator != caster and spectator->is_player(); };
		auto		observer_view			= *spectators | std::views::filter(is_observer);
		auto		observer_iterator		= observer_view.begin();
		const bool	has_observers			= (observer_iterator != observer_view.end());
		const auto	notice					= UnPackHealNotice(collect_heal_notice_data());

		if (notice.stat_name.empty()) [[unlikely]]
			return;

		const bool	self_target				= (caster == target);
		const auto	target_position			= target->getPosition();
		const auto	origin_notice			= collect_origin_notice(static_cast<Origin>(origin));
		const bool	is_defense_conversion	= (origin == Origin::Absorb or origin == Origin::Restore or origin == Origin::Replenish or origin == Origin::Revive);
		const bool	is_drain_gain			= (origin == Origin::LifeSteal or origin == Origin::ManaSteal or origin == Origin::StaminaSteal or origin == Origin::SoulSteal);

		const bool anyRecipients = target->is_player() or (not self_target and caster_player) or has_observers;

		if (not anyRecipients)
			return;

		const bool send_notice_effect = (notice.effect != CONST_ME_NONE);
		const bool send_origin_effect = (origin_notice.effect != CONST_ME_NONE);

		NetworkMessage noticeEffectMsg;
		if (send_notice_effect)
			ProtocolGame::AddMagicEffect(noticeEffectMsg, target_position, notice.effect);

		NetworkMessage originEffectMsg;
		if (send_origin_effect)
			ProtocolGame::AddMagicEffect(originEffectMsg, target_position, origin_notice.effect);

		auto sendSharedEffects = [&](Player* player)
		{
			if (send_notice_effect and player->canSee(target_position))
				player->writeToOutputBuffer(noticeEffectMsg);

			if (send_origin_effect and player->canSee(target_position))
				player->writeToOutputBuffer(originEffectMsg);
		};

		if (target->is_player())
		{
			const std::string amount_str	= std::to_string(amount);
			const std::string stat_str		= std::string(notice.stat_name);
			const std::string origin_verb	= std::string(origin_notice.verb);

			const std::string target_text =
				is_defense_conversion
				? "Your " + origin_verb + " restored " + amount_str + " " + stat_str + "."
				: is_drain_gain
				? "You drained " + amount_str + " " + stat_str + " from your target."
				: self_target
				? "You heal yourself for " + amount_str + " " + stat_str + "."
				: "You are healed for " + amount_str + " " + stat_str + " by " + origin_verb + ".";

			TextMessage target_message = {};
			target_message.position = target_position;
			target_message.primary.color = notice.color;
			target_message.primary.value = amount;
			target_message.type = MESSAGE_HEALED;
			target_message.text = target_text;

			auto* player = static_cast<Player*>(target.get());
			player->sendTextMessage(target_message);
			sendSharedEffects(player);
			player->sendStats();
		}

		if (not self_target and caster_player)
		{
			const std::string amount_str	= std::to_string(amount);
			const std::string stat_str		= std::string(notice.stat_name);
			const std::string origin_verb	= std::string(origin_notice.verb);
			const auto& target_name			= target->getName();

			const std::string caster_text =
				is_defense_conversion
				? target_name + "'s " + origin_verb + " restored " + amount_str + " " + stat_str + " from your attack."
				: is_drain_gain
				? "You drained " + amount_str + " " + stat_str + " from " + target_name + "."
				: target_name + " is healed for " + amount_str + " " + stat_str + " by your " + origin_verb + ".";

			TextMessage caster_message			= {};
			caster_message.position				= target_position;
			caster_message.primary.color		= notice.color;
			caster_message.primary.value		= amount;
			caster_message.type					= MESSAGE_HEALED_OTHERS;
			caster_message.text					= caster_text;

			auto* player = static_cast<Player*>(caster.get());
			player->sendTextMessage(caster_message);
			sendSharedEffects(player);
		}

		if (has_observers)
		{
			const std::string amount_str		= std::to_string(amount);
			const std::string stat_str			= std::string(notice.stat_name);
			const std::string origin_verb		= std::string(origin_notice.verb);
			const auto& target_name				= target->getName();
			const auto& caster_name				= caster ? caster->getNameDescription() : target_name;

			const std::string observer_text =
				is_defense_conversion
				? target_name + "'s " + origin_verb + " restored " + amount_str + " " + stat_str + "."
				: is_drain_gain
				? caster_name + " drained " + amount_str + " " + stat_str + "."
				: target_name + " is healed for " + amount_str + " " + stat_str + " by " + origin_verb + ".";

			TextMessage observer_message = {};
			observer_message.position			= target_position;
			observer_message.primary.color		= notice.color;
			observer_message.primary.value		= amount;
			observer_message.type				= MESSAGE_HEALED_OTHERS;
			observer_message.text				= observer_text;

			NetworkMessage textMsg;
			ProtocolGame::AddTextMessage(textMsg, observer_message);

			for (auto it = observer_iterator; it != observer_view.end(); ++it)
			{
				auto* player = static_cast<Player*>((*it).get());
				player->writeToOutputBuffer(textMsg);
				sendSharedEffects(player);
			}
		}
	}

	void Combat::manadamage_notification(const CreaturePtr& attacker, const CreaturePtr& defender, uint32_t amount, std::optional<std::span<const CreaturePtr>> spectators) const noexcept
	{
		if (amount == 0)
			return;

		SpectatorVec owned;

		if (not spectators)
		{
			owned = g_game.map.fetchSpectators(defender->getPosition(), true, true);

			if (owned.empty() and not defender->is_player() and not attacker->is_player())
				return;

			spectators.emplace(owned.begin(), owned.end());
		}

		auto		is_observer				= [&](const auto& spectator) { return spectator != defender and spectator != attacker and spectator->is_player(); };
		auto		observer_view			= *spectators | std::views::filter(is_observer);
		auto		observer_iterator		= observer_view.begin();
		const bool	has_observers			= (observer_iterator != observer_view.end());
		const bool	self_target				= (attacker == defender);
		const auto	defender_position		= defender->getPosition();
		const auto	origin_notice			= collect_origin_notice(static_cast<Origin>(origin));
		const bool	is_drain				= (origin == Origin::ManaSteal);

		const bool anyRecipients = defender->is_player() or (not self_target and attacker->is_player()) or has_observers;

		if (not anyRecipients)
			return;

		const bool send_origin_effect_mana = (origin_notice.effect != CONST_ME_NONE);

		NetworkMessage loseEnergyMsg;
		ProtocolGame::AddMagicEffect(loseEnergyMsg, defender_position, CONST_ME_LOSEENERGY);

		NetworkMessage originEffectMsg;
		if (send_origin_effect_mana)
			ProtocolGame::AddMagicEffect(originEffectMsg, defender_position, origin_notice.effect);

		auto sendSharedEffects = [&](Player* player)
		{
			if (player->canSee(defender_position))
				player->writeToOutputBuffer(loseEnergyMsg);

			if (send_origin_effect_mana and player->canSee(defender_position))
				player->writeToOutputBuffer(originEffectMsg);
		};

		if (defender->is_player())
		{
			const std::string amount_str	= std::to_string(amount);
			const std::string origin_verb	= std::string(origin_notice.verb);
			const auto& attacker_name		= attacker->getNameDescription();

			const std::string defender_text =
				is_drain
				? attacker_name + " drained " + amount_str + " mana from you."
				: self_target
				? "You lose " + amount_str + " mana due to your own " + origin_verb + "."
				: "You lose " + amount_str + " mana due to " + origin_verb + " by " + attacker_name + ".";

			TextMessage defender_message	= {};
			defender_message.position		= defender_position;
			defender_message.primary.color	= TEXTCOLOR_BLUE;
			defender_message.primary.value	= amount;
			defender_message.type			= MESSAGE_DAMAGE_RECEIVED;
			defender_message.text			= defender_text;

			auto* player = static_cast<Player*>(defender.get());
			player->sendTextMessage(defender_message);
			sendSharedEffects(player);
		}

		if (not self_target and attacker->is_player())
		{
			const std::string amount_str	= std::to_string(amount);
			const std::string origin_verb	= std::string(origin_notice.verb);
			const auto& defender_name		= defender->getName();

			const std::string attacker_text =
				is_drain
				? "You drained " + amount_str + " mana from " + defender_name + "."
				: defender_name + " loses " + amount_str + " mana due to your " + origin_verb + ".";

			TextMessage attacker_message	= {};
			attacker_message.position		= defender_position;
			attacker_message.primary.color	= TEXTCOLOR_BLUE;
			attacker_message.primary.value	= amount;
			attacker_message.type			= MESSAGE_DAMAGE_DEALT;
			attacker_message.text			= attacker_text;

			auto* player = static_cast<Player*>(attacker.get());
			player->sendTextMessage(attacker_message);
			sendSharedEffects(player);
		}

		if (has_observers)
		{
			const std::string amount_str	= std::to_string(amount);
			const std::string origin_verb	= std::string(origin_notice.verb);
			const auto& defender_name		= defender->getName();
			const auto& attacker_name		= attacker->getNameDescription();

			const std::string observer_text =
				is_drain
				? attacker_name + " drained " + amount_str + " mana from " + defender_name + "."
				: self_target
				? defender_name + " loses " + amount_str + " mana due to " + origin_verb + "."
				: defender_name + " loses " + amount_str + " mana due to " + origin_verb + " by " + attacker_name + ".";

			TextMessage observer_message	= {};
			observer_message.position		= defender_position;
			observer_message.primary.color	= TEXTCOLOR_BLUE;
			observer_message.primary.value	= amount;
			observer_message.type			= MESSAGE_DAMAGE_OTHERS;
			observer_message.text			= observer_text;

			NetworkMessage textMsg;
			ProtocolGame::AddTextMessage(textMsg, observer_message);

			for (auto it = observer_iterator; it != observer_view.end(); ++it)
			{
				auto* player = static_cast<Player*>((*it).get());
				player->writeToOutputBuffer(textMsg);
				sendSharedEffects(player);
			}
		}
	}

	void Combat::damage_notification(const CreaturePtr& attacker, const CreaturePtr& defender, uint32_t amount, std::optional<std::span<const CreaturePtr>> spectators) const noexcept
	{
		if (amount == 0)
			return;

		// in some rare likelihood that a monster damages another monster and a player isn't around to see it
		// then we don't bother sending notifications
		SpectatorVec owned;
		if (not spectators)
		{
			owned = g_game.map.fetchSpectators(defender->getPosition(), true, true);
			if (owned.empty() and not defender->is_player() and not attacker->is_player())
				return;

			spectators.emplace(owned.begin(), owned.end());
		}

		auto		is_observer			= [&](const auto& spectator) { return spectator != defender and spectator != attacker and spectator->is_player(); };
		auto		observer_view		= *spectators | std::views::filter(is_observer);
		auto		observer_iterator	= observer_view.begin();
		const bool	has_observers		= (observer_iterator != observer_view.end());
		const auto	notice				= UnPackNotice(collect_notice_data(defender));
		const auto	origin_notice		= collect_origin_notice(static_cast<Origin>(origin));
		const auto	defender_position	= defender->getPosition();
		const bool	self_target			= (attacker == defender);
		const bool	is_reflect			= (origin == Origin::Reflect);
		const bool	is_deflect			= (origin == Origin::Deflect);
		const bool	is_ricochet			= (origin == Origin::Ricochet);
		const bool	is_piercing			= (origin == Origin::Piercing);
		const bool	is_drain			= (origin == Origin::LifeSteal or origin == Origin::ManaSteal or origin == Origin::StaminaSteal or origin == Origin::SoulSteal);

		const bool anyRecipients = defender->is_player() or (not self_target and attacker->is_player()) or has_observers;

		if (anyRecipients)
		{
			const bool send_damage_notice_effect = (notice.effect != CONST_ME_NONE);
			const bool send_damage_origin_effect = (origin_notice.effect != CONST_ME_NONE);

			NetworkMessage noticeEffectMsg;
			if (send_damage_notice_effect)
				ProtocolGame::AddMagicEffect(noticeEffectMsg, defender_position, notice.effect);

			NetworkMessage originEffectMsg;
			if (send_damage_origin_effect)
				ProtocolGame::AddMagicEffect(originEffectMsg, defender_position, origin_notice.effect);

			NetworkMessage healthMsg;
			ProtocolGame::AddCreatureHealth(healthMsg, defender);

			auto sendSharedEffectsAndHealth = [&](Player* player)
			{
				if (send_damage_notice_effect and player->canSee(defender_position))
					player->writeToOutputBuffer(noticeEffectMsg);

				if (send_damage_origin_effect and player->canSee(defender_position))
					player->writeToOutputBuffer(originEffectMsg);

				player->writeToOutputBuffer(healthMsg);
			};

			if (defender->is_player())
			{
				const std::string amount_str	= std::to_string(amount);
				const std::string origin_verb	= std::string(origin_notice.verb);
				const auto& attacker_name		= attacker->getNameDescription();

				const std::string defender_text =
					is_reflect ? (self_target
						? "You reflected " + amount_str + " damage from your own attack."
						: "You are struck by " + amount_str + " reflected damage from " + attacker_name + "'s resistance.")
					: is_deflect ? "You are hit by " + amount_str + " deflected damage from " + attacker_name + "'s resistance."
					: is_ricochet ? "You are hit by " + amount_str + " ricocheting damage."
					: is_piercing ? "You are struck by " + amount_str + " piercing damage from " + attacker_name + ", bypassing your defenses."
					: is_drain ? attacker_name + " drained " + amount_str + " health from you via " + origin_verb + "."
					: self_target ? "You lose " + amount_str + " health due to your own " + origin_verb + "."
					: "You lose " + amount_str + " health due to " + origin_verb + " by " + attacker_name + ".";

				TextMessage defender_message	= {};
				defender_message.position		= defender_position;
				defender_message.primary.color	= notice.color;
				defender_message.primary.value	= amount;
				defender_message.type			= MESSAGE_DAMAGE_RECEIVED;
				defender_message.text			= defender_text;

				auto* player = static_cast<Player*>(defender.get());
				player->sendTextMessage(defender_message);
				sendSharedEffectsAndHealth(player);
				player->sendStats();
			}

			if (not self_target and attacker->is_player())
			{
				const std::string amount_str	= std::to_string(amount);
				const std::string origin_verb	= std::string(origin_notice.verb);
				const auto& defender_name		= defender->getName();

				const std::string attacker_text =
					is_reflect ? "Your resistance reflected " + amount_str + " damage to " + defender_name + "."
					: is_deflect ? "Your resistance deflected " + amount_str + " damage to " + defender_name + "."
					: is_ricochet ? "Your attack ricocheted for " + amount_str + " damage."
					: is_piercing ? "Your attack pierced through " + defender_name + "'s defenses for " + amount_str + " damage."
					: is_drain ? "You drained " + amount_str + " health from " + defender_name + " via " + origin_verb + "."
					: defender_name + " loses " + amount_str + " health due to your " + origin_verb + ".";

				TextMessage attacker_message	= {};
				attacker_message.position		= defender_position;
				attacker_message.primary.color	= notice.color;
				attacker_message.primary.value	= amount;
				attacker_message.type			= MESSAGE_DAMAGE_DEALT;
				attacker_message.text			= attacker_text;

				auto* player = static_cast<Player*>(attacker.get());
				player->sendTextMessage(attacker_message);
				sendSharedEffectsAndHealth(player);
			}

			if (has_observers)
			{
				const std::string amount_str	= std::to_string(amount);
				const std::string origin_verb	= std::string(origin_notice.verb);
				const auto& defender_name		= defender->getName();
				const auto& attacker_name		= attacker->getNameDescription();

				const std::string observer_text =
					is_reflect ? attacker_name + "'s resistance reflected " + amount_str + " damage to " + defender_name + "."
					: is_deflect ? attacker_name + "'s resistance deflected " + amount_str + " damage to " + defender_name + "."
					: is_ricochet ? "A ricocheting attack struck " + defender_name + " for " + amount_str + " damage."
					: is_piercing ? attacker_name + "'s attack pierced through " + defender_name + "'s defenses for " + amount_str + " damage."
					: is_drain ? attacker_name + " drained " + amount_str + " health from " + defender_name + "."
					: self_target ? defender_name + " loses " + amount_str + " health due to " + origin_verb + "."
					: defender_name + " loses " + amount_str + " health due to " + origin_verb + " by " + attacker_name + ".";

				TextMessage observer_message	= {};
				observer_message.position		= defender_position;
				observer_message.primary.color	= notice.color;
				observer_message.primary.value	= amount;
				observer_message.type			= MESSAGE_DAMAGE_OTHERS;
				observer_message.text			= observer_text;

				NetworkMessage textMsg;
				ProtocolGame::AddTextMessage(textMsg, observer_message);

				for (auto it = observer_iterator; it != observer_view.end(); ++it)
				{
					auto* player = static_cast<Player*>((*it).get());
					player->writeToOutputBuffer(textMsg);
					sendSharedEffectsAndHealth(player);
				}
			}
		}

		if (notice.fluid != FLUID_NONE)
		{
			TilePtr tile		= g_game.map.getTile(defender_position);
			auto fluid			= Item::CreateItem(ITEM_SMALLSPLASH, notice.fluid);

			if (fluid) [[likely]]
			{
				g_game.internalAddItem({ .tile = tile }, fluid, INDEX_ANYWHERE, FLAG_NOLIMIT);
				g_game.startDecay(fluid);
			}
		}
	}

	uint32_t Combat::apply_damage(const CreaturePtr& attacker, const PlayerPtr& target, uint32_t currentDamage, std::optional<std::span<const CreaturePtr>> pre_cache) const noexcept
	{
		if (target->getHealth() <= 0)
			return 0;

		const auto target_mana = target->getMana();
		const auto target_health = static_cast<uint32_t>(target->getHealth());
		const auto manashield = target->hasCondition(CONDITION_MANASHIELD);
		const auto manadrain = (damage_type == Combat::DamageType::ManaDrain);

		auto damage_limit = (manashield or manadrain) ? (manadrain ? target_mana : target_mana + target_health) : target_health;
		uint32_t damage_dealt = 0;
		SpectatorVec owned_spectators;

		if (manadrain or manashield)
		{
			damage_dealt = std::min(currentDamage, target_mana);
			target->drainMana(attacker, damage_dealt);

			if (not pre_cache) {
				owned_spectators = g_game.map.fetchSpectators(target->getPosition(), true, true);
				pre_cache.emplace(owned_spectators.begin(), owned_spectators.end());
			}

			manadamage_notification(attacker, target, damage_dealt, pre_cache);

			if (manadrain or damage_dealt == currentDamage)
				return damage_dealt;
		}

		damage_limit -= damage_dealt;

		if (currentDamage > damage_dealt)
		{
			const auto health_changed = std::min(currentDamage - damage_dealt, damage_limit);

			if (health_changed == 0)
				return damage_dealt;

			if (health_changed == target_health)
			{
				for (const auto& creatureEvent : target->getCreatureEvents(CREATURE_EVENT_PREPAREDEATH))
					if (not creatureEvent->executeOnPrepareDeath(target, attacker))
						return 0;
			}

			damage_dealt += health_changed;
			target->drainHealth(attacker, health_changed);

			if (not pre_cache) {
				owned_spectators = g_game.map.fetchSpectators(target->getPosition(), true, true);
				pre_cache.emplace(owned_spectators.begin(), owned_spectators.end());
			}

			damage_notification(attacker, target, health_changed, pre_cache);
		}

		return damage_dealt;
	}

	uint32_t Combat::apply_damage(const CreaturePtr& attacker, const MonsterPtr& target, uint32_t currentDamage, std::optional<std::span<const CreaturePtr>> spectators) const noexcept
	{
		if (damage_type == Combat::DamageType::ManaDrain)
			return 0;

		if (target->getHealth() <= 0)
			return 0;

		const auto target_health = static_cast<uint32_t>(target->getHealth());
		const auto health_changed = std::min(currentDamage, target_health);

		if (health_changed == 0)
			return 0;

		if (health_changed == target_health)
		{
			for (const auto& creatureEvent : target->getCreatureEvents(CREATURE_EVENT_PREPAREDEATH))
				if (not creatureEvent->executeOnPrepareDeath(target, attacker))
					return 0;
		}

		target->drainHealth(attacker, health_changed);

		SpectatorVec owned;
		if (not spectators)
		{
			owned = g_game.map.fetchSpectators(target->getPosition(), true, true);
			spectators.emplace(owned.begin(), owned.end());
		}

		damage_notification(attacker, target, health_changed, spectators);

		return health_changed;
	}
}


void Item::onStepInField(const CreaturePtr& creature)
{
	//remove magic walls/wild growth
	if (id == ITEM_MAGICWALL or id == ITEM_WILDGROWTH or id == ITEM_MAGICWALL_SAFE or id == ITEM_WILDGROWTH_SAFE or isBlocking())
	{
		if (not creature->isInGhostMode())
		{
			g_game.internalRemoveItem(getItem(), 1);
		}

		return;
	}

	//remove magic walls/wild growth (only nopvp tiles/world)
	if (id == ITEM_MAGICWALL_NOPVP or id == ITEM_WILDGROWTH_NOPVP)
	{
		if (g_game.getWorldType() == WORLD_TYPE_NO_PVP or Zones::ZoneManager::HasWorldFlag(getTile(), Zones::ZoneFlag::NoPvp))
		{
			g_game.internalRemoveItem(getItem(), 1);
		}
		return;
	}

	const ItemType& it = items[getID()];
	if (it.conditionDamage)
	{
		auto conditionCopy = it.conditionDamage->clone();
		const uint32_t ownerId = getOwner();
		bool blockedForPlayer = false;

		if (ownerId)
		{
			bool harmfulField = true;

			if (g_game.getWorldType() == WORLD_TYPE_NO_PVP or Zones::ZoneManager::HasWorldFlag(getTile(), Zones::ZoneFlag::NoPvp))
			{
				if (const auto& owner = g_game.getCreatureByID(ownerId))
				{
					if (owner->getPlayer() or (owner->isSummon() and owner->getMaster()->getPlayer()))
					{
						harmfulField = false;
					}
				}
			}

			if (const auto& targetPlayer = creature->getPlayer())
			{
				if (not harmfulField)
				{
					blockedForPlayer = true;
				}
				else if (const auto& attackerPlayer = g_game.getPlayerByID(ownerId))
				{
					if (BlackTek::Combat::isProtected(attackerPlayer, targetPlayer))
					{
						harmfulField = false;
						blockedForPlayer = true;
					}
				}
			}

			if (not blockedForPlayer and (not harmfulField or (OTSYS_TIME() - magicFieldCreateTime <= 5000) or creature->hasBeenAttacked(ownerId)))
			{
				conditionCopy->setParam(CONDITION_PARAM_OWNER, ownerId);
			}
		}

		if (not blockedForPlayer and not creature->isImmune(conditionCopy->getType()))
		{
			creature->addCondition(std::move(conditionCopy));
		}
	}
}