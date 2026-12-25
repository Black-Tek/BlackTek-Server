/**
 * BlackTek Server Engine
 * https://github.com/Black-Tek/BlackTek-Server
 *
 * ============================================================================
 * COPYRIGHT & ATTRIBUTION NOTICE
 * ============================================================================
 *
 * Copyright (C) 2024-2026 BlackTek (Author: Codinablack)
 *
 * This file is an original BlackTek contribution, created since this project's
 * inception, and contains no code inherited from The Forgotten Server.
 * It is licensed solely under the MIT License (see the licensing/License file
 * in the project root for the full text).
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "otpch.h"
#include "augment.h"
#include "console.h"

namespace BlackTek
{
	static gtl::flat_hash_map<uint64_t, std::string> loaded_augment_names;
	static gtl::flat_hash_map<uint64_t, std::string> loaded_agment_descriptions;

	Augment::~Augment()
	{
		loaded_augment_names.erase(m_guid);
		loaded_agment_descriptions.erase(m_guid);
	}

	Augment::Augment(const std::string_view name, const std::string_view description) : m_guid(generateGUID())
	{
		loaded_augment_names[m_guid] = std::string(name);
		loaded_agment_descriptions[m_guid] = std::string(description);
	}

	Augment::Augment(const Augment& original)
		: m_guid(generateGUID()),
		m_modifiers(original.m_modifiers),
		m_attack_count(original.m_attack_count),
		trigger_index(original.trigger_index),
		damage_count(original.damage_count),
		origin_count(original.origin_count),
		creature_count(original.creature_count),
		race_count(original.race_count),
		reformed_count(original.reformed_count),
		converted_count(original.converted_count),
		named_count(original.named_count),
		healing_count(original.healing_count)
	{
		std::string name = original.getName();
		std::string desc = original.getDescription();
		loaded_augment_names[m_guid]      = std::move(name);
		loaded_agment_descriptions[m_guid] = std::move(desc);
	}

	Augment& Augment::operator=(const Augment& other)
	{
		if (this == &other)
			return *this;

		// Copy the referenced strings out before mutating our own map entries below;
		// other.getName()/getDescription() return references into these same maps,
		// and writing to loaded_augment_names[m_guid] can rehash and invalidate them.
		std::string name = other.getName();
		std::string description = other.getDescription();

		// Update our map entries with the new name/desc, preserving our own identity (m_guid).
		loaded_augment_names[m_guid] = std::move(name);
		loaded_agment_descriptions[m_guid] = std::move(description);
		m_modifiers     = other.m_modifiers;
		m_attack_count  = other.m_attack_count;
		trigger_index   = other.trigger_index;
		damage_count    = other.damage_count;
		origin_count    = other.origin_count;
		creature_count  = other.creature_count;
		race_count      = other.race_count;
		reformed_count  = other.reformed_count;
		converted_count = other.converted_count;
		named_count     = other.named_count;
		healing_count   = other.healing_count;
		return *this;
	}

	const std::string& Augment::getName() const
	{
		static const std::string empty;
		auto it = loaded_augment_names.find(m_guid);
		return (it != loaded_augment_names.end()) ? it->second : empty;
	}

	const std::string& Augment::getDescription() const
	{
		static const std::string empty;
		auto it = loaded_agment_descriptions.find(m_guid);
		return (it != loaded_agment_descriptions.end()) ? it->second : empty;
	}

	void Augment::addModifier(DamageModifier&& mod)
	{
		const auto stance = mod.getStance();
		const bool isAttack = stance == std::to_underlying(DamageModifier::Stance::Attack);
		const bool isDefense = stance == std::to_underlying(DamageModifier::Stance::Defense);

		if (not isAttack and not isDefense)
		{
			Console::Warn("Augment::addModifier: discarding modifier with unrecognized stance ({})", static_cast<int>(stance));
			return;
		}

		const auto filters = mod.getFilterIndex();

		trigger_index |= filters;

		const auto damage		= filters & DamageModifier::Flag::Damage;
		const auto origin		= filters & DamageModifier::Flag::Origin;
		const auto creature		= filters & DamageModifier::Flag::Creature;
		const auto race			= filters & DamageModifier::Flag::Race;
		const auto convert		= filters & DamageModifier::Flag::Converted;
		const auto reform		= filters & DamageModifier::Flag::Reformed;
		const auto name			= filters & DamageModifier::Flag::Named;
		const auto heal_boost	= filters & DamageModifier::Flag::HealBoost;

		if (damage)
			damage_count++;

		if (origin)
			origin_count++;

		if (creature)
			creature_count++;

		if (race)
			race_count++;

		if (convert)
			converted_count++;

		if (reform)
			reformed_count++;

		if (name)
			named_count++;

		if (heal_boost)
			healing_count++;

		if (isAttack)
		{
			addAttackModifier(std::move(mod));
		}
		else
		{
			addDefenseModifier(std::move(mod));
		}
	}

	void Augment::addAttackModifier(DamageModifier&& modifier)
	{
		m_modifiers.insert(m_modifiers.begin() + m_attack_count, std::move(modifier));
		++m_attack_count;
	}

	void Augment::addDefenseModifier(DamageModifier&& modifier)
	{
		m_modifiers.push_back(std::move(modifier));
	}

	void Augment::removeModifier(uint64_t guid)
	{
		auto attackEnd = m_modifiers.begin() + m_attack_count;

		auto it = std::find_if(m_modifiers.begin(), attackEnd, [guid](const DamageModifier& m) { return m.getGUID() == guid;});

		if (it != attackEnd)
		{
			m_modifiers.erase(it);
			--m_attack_count;
			rebuild_triggers();
			return;
		}

		auto dit = std::find_if(attackEnd, m_modifiers.end(), [guid](const DamageModifier& m) {	return m.getGUID() == guid;	});

		if (dit != m_modifiers.end())
		{
			m_modifiers.erase(dit);
		}
		rebuild_triggers();
	}

	uint32_t Augment::attack_mod_count() const noexcept
	{
		return m_attack_count;
	}

	uint32_t Augment::defense_mod_count() const noexcept
	{
		return static_cast<uint32_t>(m_modifiers.size()) - m_attack_count;
	}

	uint32_t Augment::damage_triggers() const noexcept
	{
		return damage_count;
	}

	uint32_t Augment::origin_triggers() const noexcept
	{
		return origin_count;
	}

	uint32_t Augment::creature_triggers() const noexcept
	{
		return creature_count;
	}

	uint32_t Augment::race_triggers() const noexcept
	{
		return race_count;
	}

	uint32_t Augment::conversion_count() const noexcept
	{
		return converted_count;
	}

	uint32_t Augment::reform_count() const noexcept
	{
		return reformed_count;
	}

	uint32_t Augment::name_count() const noexcept
	{
		return named_count;
	}

	uint32_t Augment::healing_mod_count() const noexcept
	{
		return healing_count;
	}

	void Augment::serialize(PropWriteStream& propWriteStream) const
	{
		propWriteStream.writeString(getName());
		propWriteStream.writeString(getDescription());
		propWriteStream.write<uint32_t>(m_attack_count);
		propWriteStream.write<uint32_t>(defense_mod_count());

		for (const auto& mod : m_modifiers)
		{
			propWriteStream.writeBytes(mod.serialize());
		}
	}

	// Todo: in the future change this to std::expected with an error code for our debugger system
	std::optional<std::shared_ptr<Augment>> Augment::deserialize(PropStream& propReadStream)
	{
		auto [name, success] = propReadStream.readString();
		auto [desc, victory] = propReadStream.readString();

		if (not success or not victory)
			return std::nullopt;

		uint32_t attackCount = 0;

		if (not propReadStream.read<uint32_t>(attackCount))
			return std::nullopt;

		uint32_t defenseCount = 0;

		if (not propReadStream.read<uint32_t>(defenseCount))
			return std::nullopt;

		const uint64_t modifierCount = static_cast<uint64_t>(attackCount) + defenseCount;
		if (modifierCount > propReadStream.size() / sizeof(DamageModifier))
			return std::nullopt;

		auto augment = Augment::MakeAugment(name, desc);
		augment->m_modifiers.reserve(static_cast<size_t>(modifierCount));

		for (uint64_t i = 0; i < modifierCount; ++i)
		{
			// Todo: feels like this should be a thread_local buffer, 
			// investigate if clearing it in a loop as a thread_local buffer,
			// is actually worth doing over creating the buffer fresh each time..
			std::array<std::byte, sizeof(DamageModifier)> buf;

			if (not propReadStream.readBytes(std::span<std::byte>(buf)))
				return std::nullopt;

			auto mod = DamageModifier::deserialize(std::span<const std::byte, sizeof(DamageModifier)>(buf));
			augment->addModifier(std::move(mod));
		}

		return augment;
	}

	inline std::span<DamageModifier> Augment::getAttackModifiers() noexcept
	{
		return std::span<DamageModifier>(m_modifiers.data(), m_attack_count);
	}

	inline std::span<DamageModifier> Augment::getDefenseModifiers() noexcept
	{
		return std::span<DamageModifier>(m_modifiers.data() + m_attack_count, m_modifiers.size() - m_attack_count);
	}

	std::span<const DamageModifier> Augment::getAttackModifiers() const noexcept
	{
		return std::span<const DamageModifier>(m_modifiers.data(), m_attack_count);
	}

	std::span<const DamageModifier> Augment::getDefenseModifiers() const noexcept
	{
		return std::span<const DamageModifier>(m_modifiers.data() + m_attack_count, m_modifiers.size() - m_attack_count);
	}

	std::span<const DamageModifier> Augment::getModifiers() const noexcept
	{
		return std::span<const DamageModifier>(m_modifiers.data(), m_modifiers.size());
	}

	void Augment::rebuild_triggers() noexcept
	{
		trigger_index = 0;
		damage_count = 0;
		origin_count = 0;
		creature_count = 0;
		race_count = 0;
		reformed_count = 0;
		converted_count = 0;
		named_count = 0;
		healing_count = 0;

		for (const auto& modifier : m_modifiers)
		{
			const auto f = modifier.getFilterIndex();
			trigger_index |= f;

			if (f & DamageModifier::Flag::Damage)    damage_count++;
			if (f & DamageModifier::Flag::Origin)    origin_count++;
			if (f & DamageModifier::Flag::Creature)  creature_count++;
			if (f & DamageModifier::Flag::Race)      race_count++;
			if (f & DamageModifier::Flag::Reformed)  reformed_count++;
			if (f & DamageModifier::Flag::Converted) converted_count++;
			if (f & DamageModifier::Flag::Named)     named_count++;
			if (f & DamageModifier::Flag::HealBoost) healing_count++;
		}
	}

}
