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
#include <toml++/toml.hpp>
#include <iostream>
#include <filesystem>
#include <fstream>

#include "augments.h"
#include "combat.h"
#include "console.h"


namespace BlackTek
{
    static gtl::node_hash_map<std::string, std::shared_ptr<Augment>> global_augments{};

    std::shared_ptr<Augment> Augments::MakeAugment(std::string_view augmentName)
    {
        auto it = global_augments.find(std::string(augmentName));

        if (it != global_augments.end())
        {
            auto augmentClone = Augment::MakeAugment(*it->second);
            return augmentClone;
        }
        std::cout << "Failed to find augment named : " << augmentName;
        return nullptr;
    }

    void Augments::loadAll() 
    {
		std::error_code ec;
		if (not std::filesystem::exists(path, ec) or ec)
		{
			Console::Warn("Augments::loadAll: directory '{}' does not exist", path);
			return;
		}

		for (const auto& entry : std::filesystem::recursive_directory_iterator(path, ec))
		{
			if (ec)
			{
				Console::Error("Augments::loadAll: filesystem error while scanning '{}': {}", path, ec.message());
				break;
			}

			if (entry.is_regular_file() and entry.path().extension() == ".toml")
			{
                try
                {
                    auto file = toml::parse_file(entry.path().string());

					for (const auto& [index, node] : file)
					{
						const auto* augmentTable = node.as_table();
						if (not augmentTable)
						{
							continue;
						}

						const toml::table& augment_info = *augmentTable;
						auto modifier_data = augment_info["modifiers"];
                        std::string name = augment_info["name"].value_or("unknown");
                        std::string description = augment_info["description"].value_or("unknown");

                        if (name == "unknown") 
                        {
							Console::Warn("Augments::loadAll: skipping augment entry '{}' without a name in {}", index.str(), entry.path().string());
							continue;
						}
                        std::shared_ptr<Augment> augment = Augment::MakeAugment(name, description);

                        if (auto mod_list = modifier_data.as_array())
                        {
                            mod_list->for_each([augment, name](auto&& prop) {
                                if (prop.is_table())
                                {
                                    auto& table = *prop.as_table();
                                    std::string_view modType = table["mod"].value_or("none");
                                    uint16_t amount = table["value"].value_or(0);
                                    std::string_view factor = table["factor"].value_or("none");
                                    uint8_t chance = table["chance"].value_or(100);
                                    std::string_view damageType = table["damage"].value_or("none");
                                    std::string_view originType = table["origin"].value_or("none");
                                    std::string_view creatureType = table["target"].value_or("none");
                                    std::string_view race = table["race"].value_or("none");
                                    std::string_view creatureName = table["monster"].value_or("none");

                                    const uint8_t stance = ParseStance(modType);

                                    if (stance == std::to_underlying(DamageModifier::Stance::Attack))
                                    {
                                        auto damage_modifier = DamageModifier(
                                            stance,
                                            ParseAttackModifier(modType),
                                            amount,
                                            ParseFactor(factor),
                                            chance,
                                            ParseDamage(damageType),
                                            ParseOrigin(originType),
                                            ParseCreatureType(creatureType),
                                            ParseRaceType(race));

                                        if (modType == "conversion")
                                        {
                                            auto convertedType = ParseDamage(table["toDamage"].value_or("none"));
                                            damage_modifier.setTransformDamageType(convertedType);
                                        }

                                        if (creatureName != "none")
                                            damage_modifier.setCreatureName(creatureName);

                                        augment->addModifier(std::move(damage_modifier));
                                    }
                                    else if (stance == std::to_underlying(DamageModifier::Stance::Defense))
                                    {
                                        auto damage_modifier = DamageModifier(
                                            stance,
                                            ParseDefenseModifier(modType),
                                            amount,
                                            ParseFactor(factor),
                                            chance,
                                            ParseDamage(damageType),
                                            ParseOrigin(originType),
                                            ParseCreatureType(creatureType),
                                            ParseRaceType(race));

                                        if (modType == "reform")
                                        {
                                            auto reformType = ParseDamage(table["toDamage"].value_or("none"));
                                            damage_modifier.setTransformDamageType(reformType);
                                        }

                                        if (creatureName != "none")
                                            damage_modifier.setCreatureName(creatureName);

                                        augment->addModifier(std::move(damage_modifier));
                                    }
                                    else
                                    {
                                        std::cout << "[Augments] Skipping modifier with unknown type: " << modType << "\n";
                                    }
                                }
                                });
                        }
                        AddAugment(augment);
                    }
                }
                catch (const toml::parse_error& err)
                {
                    Console::Error("Augments::loadAll: failed to parse file {}: {}", entry.path().string(), err.description());
                }
            }
		}
	}

    void Augments::clearAll()
    {
        global_augments.clear();
    }

    void Augments::reload()
    {
        clearAll();
        loadAll();
        // if (config::deleteOldAugments) { CleanPlayerAugments(); }
    }

    size_t Augments::count()
    {
        return global_augments.size();
    }

    const uint8_t Augments::ParseStance(std::string_view modName) noexcept
    {
        if (ParseAttackModifier(modName) != std::to_underlying(DamageModifier::AttackType::None))
            return std::to_underlying(DamageModifier::Stance::Attack);

        if (ParseDefenseModifier(modName) != std::to_underlying(DamageModifier::DefenseType::None))
            return std::to_underlying(DamageModifier::Stance::Defense);

        std::cout << "[::Augment Error::] no such mod by type name : " << std::string{ modName } << "\n";
        return std::numeric_limits<uint8_t>::max();
    }

    const uint8_t Augments::ParseFactor(std::string_view factor) noexcept
    {
        std::string f_type = std::string{ factor };

        if (f_type == "flat") 
            return std::to_underlying(DamageModifier::Factor::Flat);

        return std::to_underlying(DamageModifier::Factor::Percent);
    }

    const uint16_t Augments::ParseDamage(std::string_view damageName) noexcept
    {   // Note : If you add values to the list you must increase the size manually
        // current size is : 21
        constexpr std::array<std::pair<std::string_view, Combat::DamageType>, 21> static_map { 
        {
            {"none",            Combat::DamageType::Unknown},
            {"all",             Combat::DamageType::Unknown},
            {"physical",        Combat::DamageType::Physical},
            {"melee",           Combat::DamageType::Physical},
            {"energy",          Combat::DamageType::Energy},
            {"electric",        Combat::DamageType::Energy},
            {"earth",           Combat::DamageType::Earth},
            {"poison",          Combat::DamageType::Earth},
            {"fire",            Combat::DamageType::Fire},
            {"lifedrain",       Combat::DamageType::LifeDrain},
            {"lifesteal",       Combat::DamageType::LifeDrain},
            {"lifeleech",       Combat::DamageType::LifeDrain},
            {"manadrain",       Combat::DamageType::ManaDrain},
            {"manasteal",       Combat::DamageType::ManaDrain},
            {"manaleech",       Combat::DamageType::ManaDrain},
            {"drown",           Combat::DamageType::Water},
            {"water",           Combat::DamageType::Water},
            {"ice",             Combat::DamageType::Ice},
            {"holy",            Combat::DamageType::Holy},
            {"death",           Combat::DamageType::Death},
            {"curse",           Combat::DamageType::Death},
        } };

        for (const auto& [key, value] : static_map) 
        {
            if (key == damageName) 
                return value;
        }

        return COMBAT_NONE;
    }

    const uint8_t Augments::ParseOrigin(std::string_view originName) noexcept
    {   // Note : If you add values to the list you must increase the size manually
        // current size is : 28
        constexpr std::array<std::pair<std::string_view, Combat::Origin>, 28> static_map {{
            {"none",         Combat::Origin::None},
            {"all",          Combat::Origin::None},
            {"condition",    Combat::Origin::Condition},
            {"spell",        Combat::Origin::Spell},
            {"melee",        Combat::Origin::Melee},
            {"ranged",       Combat::Origin::Ranged},
            {"fist",         Combat::Origin::Fist},
            {"sword",        Combat::Origin::Sword},
            {"axe",          Combat::Origin::Axe},
            {"club",         Combat::Origin::Club},
            {"wand",         Combat::Origin::Wand},
            {"rod",          Combat::Origin::Rod},
            {"bow",          Combat::Origin::Bow},
            {"crossbow",     Combat::Origin::Crossbow},
            {"throwable",    Combat::Origin::Throwable},
            {"augment",      Combat::Origin::Augment},
            {"absorb",       Combat::Origin::Absorb},
            {"restore",      Combat::Origin::Restore},
            {"replenish",    Combat::Origin::Replenish},
            {"revive",       Combat::Origin::Revive},
            {"reflect",      Combat::Origin::Reflect},
            {"deflect",      Combat::Origin::Deflect},
            {"ricochet",     Combat::Origin::Ricochet},
            {"piercing",     Combat::Origin::Piercing},
            {"lifesteal",    Combat::Origin::LifeSteal},
            {"manasteal",    Combat::Origin::ManaSteal},
            {"staminasteal", Combat::Origin::StaminaSteal},
            {"soulsteal",    Combat::Origin::SoulSteal},
        }};

        for (const auto& [key, value] : static_map)
        {
            if (key == originName)
                return std::to_underlying(value);
        }

        return std::to_underlying(Combat::Origin::None);
    }

    const uint8_t Augments::ParseAttackModifier(std::string_view modName) noexcept
    {
        // Note : If you add values to the list you must increase the size manually
        // current size is : 12
        constexpr std::array<std::pair<std::string_view, DamageModifier::AttackType>, 12> static_map {{
            {"none",          DamageModifier::AttackType::None},
            {"lifesteal",     DamageModifier::AttackType::Lifesteal},
            {"manasteal",     DamageModifier::AttackType::Manasteal},
            {"staminasteal",  DamageModifier::AttackType::Staminasteal},
            {"soulsteal",     DamageModifier::AttackType::Soulsteal},
            {"critical",      DamageModifier::AttackType::Critical},
            {"piercing",      DamageModifier::AttackType::Piercing},
            {"conversion",    DamageModifier::AttackType::Conversion},
            {"regeneration",  DamageModifier::AttackType::Regeneration},
            {"attunement",    DamageModifier::AttackType::Attunement},
            {"vigor",         DamageModifier::AttackType::Vigor},
            {"transcendence", DamageModifier::AttackType::Transcendence},
        }};

        for (const auto& [key, value] : static_map) 
        {
            if (key == modName)
                return std::to_underlying(value);
        }

        return std::to_underlying(DamageModifier::AttackType::None);
    }

    const uint8_t Augments::ParseDefenseModifier(std::string_view modName) noexcept
    {   // Note : If you add values to the list you must increase the size manually
        // current size is : 11
        constexpr std::array<std::pair<std::string_view, DamageModifier::DefenseType>, 11> static_map { 
        {
            {"none",            DamageModifier::DefenseType::None},
            {"absorb",          DamageModifier::DefenseType::Absorb},
            {"restore",         DamageModifier::DefenseType::Restore},
            {"replenish",       DamageModifier::DefenseType::Replenish},
            {"revive",          DamageModifier::DefenseType::Revive},
            {"reflect",         DamageModifier::DefenseType::Reflect},
            {"deflect",         DamageModifier::DefenseType::Deflect},
            {"ricochet",        DamageModifier::DefenseType::Ricochet},
            {"resist",          DamageModifier::DefenseType::Resist},
            {"reform",          DamageModifier::DefenseType::Reform},
            {"weakness",        DamageModifier::DefenseType::Weakness},
        } };

        for (const auto& [key, value] : static_map) 
        {
            if (key == modName)
                return std::to_underlying(value);
        }

        return std::to_underlying(DamageModifier::DefenseType::None);
    }


    const uint8_t Augments::ParseRaceType(std::string_view raceType) noexcept 
    {
        // Note : If you add values to the list you must increase the size manually
        // current size is : 6
        constexpr std::array<std::pair<std::string_view, RaceType_t>, 6> static_map { 
        {
            {"none",            RACE_NONE},
            {"venom",           RACE_VENOM},
            {"blood",           RACE_BLOOD},
            {"undead",          RACE_UNDEAD},
            {"fire",            RACE_FIRE},
            {"energy",          RACE_ENERGY},
        } };

        for (const auto& [key, value] : static_map)
        {
            if (key == raceType)
                return value;
        }

        return RACE_NONE;
    }

    const uint8_t Augments::ParseCreatureType(std::string_view creatureType) noexcept 
    {
        // Note : If you add values to the list you must increase the size manually
        // current size is : 14
        constexpr std::array<std::pair<std::string_view, CreatureType_t>, 14> static_map { 
        {
            {"player",                      CREATURETYPE_PLAYER},
            {"monster",                     CREATURETYPE_MONSTER},
            {"npc",                         CREATURETYPE_NPC},
            {"allsummon",                   CREATURETYPE_SUMMON_ALL},
            {"summons",                     CREATURETYPE_SUMMON_ALL},
            {"ownedsummon",                 CREATURETYPE_SUMMON_OWN},
            {"mysummon",                    CREATURETYPE_SUMMON_OWN},
            {"hostilesummon",               CREATURETYPE_SUMMON_HOSTILE},
            {"enemysummon",                 CREATURETYPE_SUMMON_HOSTILE},
            {"guildsummon",                 CREATURETYPE_SUMMON_GUILD},
            {"partysummon",                 CREATURETYPE_SUMMON_PARTY},
            {"boss",                        CREATURETYPE_BOSS},
            {"none",                        CREATURETYPE_ATTACKABLE},
            {"all",                         CREATURETYPE_ATTACKABLE},
        } };

        for (const auto& [key, value] : static_map) 
        {
            if (key == creatureType)
                return value;
        }

        return CREATURETYPE_ATTACKABLE;
    }

    void Augments::AddAugment(std::shared_ptr<BlackTek::Augment> augment)
    {
        auto [it, inserted] = global_augments.try_emplace(augment->getName().data(), augment);

        if (not inserted)
        {
            std::cout << "[Warning][Augments] " << augment->getName() << " already exists! \n";
        }
    }

    void Augments::RemoveAugment(const std::shared_ptr<BlackTek::Augment>& augment)
    {
        auto it = global_augments.find(augment->getName().data());
        if (it != global_augments.end())
            global_augments.erase(it);
    }

    void Augments::RemoveAugment(std::string_view augName)
    {
        auto it = global_augments.find(std::string(augName));
        if (it != global_augments.end())
            global_augments.erase(it);
    }

    void Augments::RemoveAugment(const std::string& augName)
    {
        auto it = global_augments.find(augName);
        if (it != global_augments.end())
            global_augments.erase(it);
    }

    std::shared_ptr<BlackTek::Augment> Augments::GetAugment(std::string_view augName)
    {
        auto it = global_augments.find(std::string(augName));
        if (it != global_augments.end())
        {
            auto augment = Augment::MakeAugment(*it->second);
            return augment;
        }
        return nullptr;
    }
}