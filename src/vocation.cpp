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

#include "vocation.h"

#include "player.h"
#include "pugicast.h"
#include "tools.h"

#include <cmath>
#include <limits>
#include <toml++/toml.hpp>

gtl::flat_hash_map<uint16_t, SkillRegistry> vocation_skills;

Vocation* Vocations::getVocation(uint16_t id)
{
	auto it = vocationsMap.find(id);
	if (it == vocationsMap.end()) {
		std::cout << "[Warning - Vocations::getVocation] Vocation " << id << " not found." << std::endl;
		return nullptr;
	}
	return &it->second;
}

bool Vocations::addVocationSkill(uint32_t vocationId, std::string_view name, const std::shared_ptr<CustomSkill>& skill)
{
	auto& skillMap = vocation_skills[vocationId];
	return skillMap.try_emplace(name, skill).second;
}

std::optional<std::shared_ptr<CustomSkill>> Vocations::getVocationSkill(std::string_view name, uint16_t vocation_id)
{
	if (auto it = vocation_skills.find(vocation_id); it != vocation_skills.end()) 
	{
		const auto& skills = it->second;
		if (auto skillIt = skills.find(name); skillIt != skills.end()) 
		{
			return skillIt->second;
		}
	}
	return std::nullopt;
}

// std::expected candidate <container, bool>
// it would save on the overhead of creating the empty container
// and assigning it later down the line of execution perhaps?
SkillRegistry Vocations::getRegisteredSkills(uint16_t vocation_id)
{
	if (auto it = vocation_skills.find(vocation_id); it != vocation_skills.end())
	{
		return it->second;
	}
	return SkillRegistry();
}

std::string trimString(const std::string& str) {
	const auto strBegin = str.find_first_not_of(" \t");
	if (strBegin == std::string::npos) return "";

	const auto strEnd = str.find_last_not_of(" \t");
	const auto strRange = strEnd - strBegin + 1;

	return str.substr(strBegin, strRange);
}

int32_t Vocations::getVocationId(std::string_view name) const
{
	std::string trimmedName = trimString(std::string(name));

	auto it = std::find_if(vocationsMap.begin(), vocationsMap.end(),
		[&trimmedName](const auto& pair) {
			bool result = caseInsensitiveEqual(trimmedName, pair.second.name);
			return result;
		});

	return it != vocationsMap.end() ? it->first : -1;
}

uint16_t Vocations::getPromotedVocation(uint16_t id) const
{
	auto it = std::find_if(vocationsMap.begin(), vocationsMap.end(), [id](auto it) {
		return it.second.fromVocation == id && it.first != id;
	});
	return it != vocationsMap.end() ? it->first : VOCATION_NONE;
}

static const uint32_t skillBase[SKILL_LAST + 1] = {50, 50, 50, 50, 30, 100, 20};

uint64_t Vocation::getReqSkillTries(uint8_t skill, uint16_t level) const
{
	if (skill > SKILL_LAST) {
		return 0;
	}
	const double requirement = skillBase[skill] * std::pow(skillMultipliers[skill], static_cast<int32_t>(level - (MINIMUM_SKILL_LEVEL + 1)));
	if (std::isnan(requirement) or requirement <= 0.0)
		return 0;
	if (not std::isfinite(requirement) or requirement >= static_cast<double>(std::numeric_limits<uint64_t>::max()))
		return std::numeric_limits<uint64_t>::max();
	return static_cast<uint64_t>(requirement);
}

uint64_t Vocation::getReqMana(uint32_t magLevel) const
{
	if (magLevel == 0) {
		return 0;
	}
	const double requirement = 1600 * std::pow(manaMultiplier, static_cast<double>(magLevel) - 1.0);
	if (std::isnan(requirement) or requirement <= 0.0)
		return 0;
	if (not std::isfinite(requirement) or requirement >= static_cast<double>(std::numeric_limits<uint64_t>::max()))
		return std::numeric_limits<uint64_t>::max();
	return static_cast<uint64_t>(requirement);
}

bool Vocations::loadFromToml() {
	bool loaded = false;

	for (const auto& file : std::filesystem::recursive_directory_iterator(folder)) 
	{
		if (file.is_regular_file() and file.path().extension() == ".toml") 
		{
			try 
			{
				auto vocation_file = toml::parse_file(file.path().string());

				for (const auto& [index, entry] : vocation_file) 
				{
					if (not entry.is_table()) 
					{
						std::cerr << "Invalid entry in file: " << file.path() << "\n";
						continue;
					}

					toml::table vocation_data = *entry.as_table();
					const auto vocId = vocation_data["id"].value_or(0);
					// to-do: I hate adding directly to the map here as a practice, it's technically slowing down the IO
					// would be best practice to take non-blocking approach for IO's
					auto res = vocationsMap.emplace(std::piecewise_construct, std::forward_as_tuple(vocId), std::forward_as_tuple(vocId));
					Vocation& vocation = res.first->second;
					vocation.name = vocation_data["name"].value_or("");
					vocation.clientId = vocation_data["cid"].value_or(0);
					vocation.allowPvp = vocation_data["pvp"].value_or(false);
					vocation.description = vocation_data["description"].value_or("");
					vocation.baseSpeed = vocation_data["speed"].value_or(220);
					vocation.soulMax = vocation_data["maxsoul"].value_or(100);
					vocation.attackSpeed = vocation_data["attackspeed"].value_or(2000);
					vocation.fromVocation = vocation_data["promotedfrom"].value_or(0);
					vocation.noPongKickTime = (vocation_data["inactivekicktime"].value_or(60) * 1000);

					if (auto stats = vocation_data["statsperlevel"].as_array()) 
					{
						stats->for_each([&vocation](auto&& prop) 
							{
								if (prop.is_table()) 
								{
									auto& stat = *prop.as_table();
									// client handles uint32 like a float
									// so we must times capacity by 100
									vocation.gainCap = stat["cap"].value_or(10) * 100;
									vocation.gainHP = stat["hp"].value_or(5);
									vocation.gainMana = stat["mana"].value_or(5);
								}
							}
						);
					}

					if (auto regen = vocation_data["regeneration"].as_array()) 
					{
						regen->for_each([&vocation](auto&& prop) 
							{
								if (prop.is_table()) 
								{
									auto& r = *prop.as_table();
									if (auto hp = r["hp"].as_table()) 
									{
										vocation.gainHealthAmount = hp->at("amount").value_or(1);
										vocation.gainHealthTicks = hp->at("interval").value_or(6);
									}
									if (auto mana = r["mana"].as_table()) 
									{
										vocation.gainManaAmount = mana->at("amount").value_or(1);
										vocation.gainManaTicks = mana->at("interval").value_or(6);
									}
									if (auto soul = r["soul"].as_table())
									{
										vocation.gainSoulAmount = soul->at("amount").value_or(1);
										vocation.gainSoulTicks = soul->at("interval").value_or(120);
									}
									if (auto defense = r["defense"].as_table())
									{
										vocation.defenseChargeInterval = defense->at("charge_interval").value_or(0);
									}
									if (auto dc = r["defense_charges"].as_table())
									{
										vocation.defenseChargesCap            = dc->at("defense_cap").value_or(0);
										vocation.armorChargesCap              = dc->at("armor_cap").value_or(0);
										vocation.defModifierChargesCap        = dc->at("def_modifier_cap").value_or(0);
										vocation.atkModifierChargesCap        = dc->at("atk_modifier_cap").value_or(0);
										vocation.defenseChargeCostMultiplier  = dc->at("defense_cost_multiplier").value_or(1.0f);
										vocation.armorChargeCostMultiplier    = dc->at("armor_cost_multiplier").value_or(1.0f);
										vocation.defModifierChargeCostMultiplier = dc->at("def_modifier_cost_multiplier").value_or(1.0f);
										vocation.atkModifierChargeCostMultiplier = dc->at("atk_modifier_cost_multiplier").value_or(1.0f);
									}
								}
							}
						);
					}

					if (auto skills = vocation_data["skillrates"].as_array()) 
					{
						skills->for_each([&vocation](auto&& prop) 
							{
								if (prop.is_table()) 
								{
									auto& s = *prop.as_table();
									vocation.manaMultiplier = s["magic"].value_or(4.0f);
									vocation.skillMultipliers[SKILL_FIST] = s["fist"].value_or(1.5f);
									vocation.skillMultipliers[SKILL_CLUB] = s["club"].value_or(2.0f);
									vocation.skillMultipliers[SKILL_SWORD] = s["sword"].value_or(2.0f);
									vocation.skillMultipliers[SKILL_AXE] = s["axe"].value_or(2.0f);
									vocation.skillMultipliers[SKILL_DISTANCE] = s["distance"].value_or(2.0f);
									vocation.skillMultipliers[SKILL_SHIELD] = s["shield"].value_or(1.5f);
									vocation.skillMultipliers[SKILL_FISHING] = s["fishing"].value_or(1.1f);
								}
							}
						);
					}



					if (auto dw = vocation_data["dual_wield"].as_table())
					{
						vocation.dualWield.enabled             = dw->at_path("enabled").value_or(false);
						vocation.dualWield.primaryMultiplier   = static_cast<float>(dw->at_path("primary_multiplier").value_or(1.0));
						vocation.dualWield.secondaryMultiplier = static_cast<float>(dw->at_path("secondary_multiplier").value_or(1.0));
						vocation.dualWield.delay               = dw->at_path("delay").value_or(300u);

						if (const auto* types_arr = dw->at_path("allowed_types").as_array())
						{
							uint16_t mask = 0;
							bool throwable_only = false;
							for (const auto& val : *types_arr)
							{
								if (const auto* sv = val.as_string())
								{
									std::string_view s = sv->get();
									if      (s == "all")               { mask = 0; break; }
									else if (s == "melee")             mask |= (1u << WEAPON_SWORD) | (1u << WEAPON_CLUB) | (1u << WEAPON_AXE);
									else if (s == "magic")             mask |= (1u << WEAPON_WAND);
									else if (s == "ranged")            mask |= (1u << WEAPON_DISTANCE);
									else if (s == "non_magical_ranged") { mask |= (1u << WEAPON_DISTANCE); throwable_only = true; }
									else if (s == "shields")           mask |= (1u << WEAPON_SHIELD);
								}
							}
							vocation.dualWield.allowed_weapon_mask = mask;
							vocation.dualWield.throwable_only      = throwable_only;
						}

						vocation.dualWield.parry_counter_multiplier = static_cast<float>(dw->at_path("parry_counter_multiplier").value_or(0.0));
						vocation.dualWield.parry_counter_delay      = dw->at_path("parry_counter_delay").value_or(200u);
					}

					if (auto extra_skills = vocation_data["extraskills"].as_array()) 
					{
						extra_skills->for_each([vocId, &vocation](auto&& prop) 
							{
								if (prop.is_table()) 
								{
									auto& s = *prop.as_table();
									std::string_view skill_name = s["name"].value_or("none");

									if (skill_name != "none")
									{
										uint16_t max = s["maxlevel"].value_or(0.0f);
										float multiplier = s["multiplier"].value_or(1.1f);
										float threshold = s["threshold"].value_or(10.0f);
										float difficulty = s["difficulty"].value_or(50.0f);
										FormulaType formula = Components::Skills::ParseFormula(s["formula"].value_or("default"));
										auto custom_skill = Components::Skills::CustomSkill::make_skill(1, formula, max, multiplier, difficulty, threshold);
										Vocations::addVocationSkill(vocId, skill_name, std::move(custom_skill));
									}
								}
							}
						);
					}
				}
				loaded = true;
			}
			catch (const std::exception& e) 
			{
				std::cerr << "Failed to load TOML file: " << file.path() << " - " << e.what() << std::endl;
			}
		}
	}

	return loaded;
}
