// Copyright 2024 Black Tek Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_LUA_MONSTER_API_H
#define FS_LUA_MONSTER_API_H

#include "luascript.h"
#include "monsters.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

extern Monsters g_monsters;

namespace BlackTek::LuaMonster
{
	struct AbilityRef : MonsterType::Ability
	{
		static constexpr const char* ClassName = "MonsterAbility";

		uint32_t						interval = 2000;
		MonsterType::ConditionData		condition_data;
	};

	struct FieldRef : MonsterType::FieldCast
	{
		static constexpr const char* ClassName = "MonsterField";

		uint32_t interval = 2000;
	};

	struct BasicAttackRef : MonsterType::AutoAttack
	{
		static constexpr const char* ClassName = "MonsterBasicAttack";

		uint32_t						interval = 2000;
		MonsterType::ConditionData		condition_data;
	};

	struct SpellRef : MonsterType::SpellCast
	{
		static constexpr const char* ClassName = "MonsterSpellCast";

		uint32_t		interval = 2000;
		std::string		spell_name;
		std::string		script_name;
	};

	struct ConditionRef
	{
		static constexpr const char* ClassName = "MonsterCondition";

		MonsterType::ConditionData data;
	};

	template <typename Holder>
	[[nodiscard]] std::shared_ptr<Holder> Self(lua_State* L, const int32_t index = 1)
	{
		auto* userdata = static_cast<std::shared_ptr<Holder>*>(luaL_testudata(L, index, Holder::ClassName));
		return userdata ? *userdata : nullptr;
	}

	template <typename Holder>
	int Push(lua_State* L, std::shared_ptr<Holder> holder)
	{
		LuaScriptInterface::pushSharedPtr(L, holder);
		LuaScriptInterface::setMetatable(L, -1, Holder::ClassName);
		return 1;
	}

	template <typename T>
	[[nodiscard]] T ArgOr(lua_State* L, const int32_t index, const T fallback)
	{
		return lua_isnumber(L, index) ? LuaScriptInterface::getNumber<T>(L, index) : fallback;
	}

	template <typename T>
	[[nodiscard]] T FieldOr(lua_State* L, const int32_t table, const char* key, const T fallback)
	{
		lua_getfield(L, table, key);
		const T value = ArgOr<T>(L, -1, fallback);
		lua_pop(L, 1);
		return value;
	}

	struct OutfitSource
	{
		Outfit_t	outfit = {};
		std::string	monster_name;
	};

	[[nodiscard]] inline OutfitSource ReadOutfit(lua_State* L, const int32_t index)
	{
		if (lua_istable(L, index))
			return { .outfit = LuaScriptInterface::getOutfit(L, index) };

		if (lua_type(L, index) == LUA_TNUMBER)
			return { .outfit = Outfit_t{ .lookTypeEx = LuaScriptInterface::getNumber<uint16_t>(L, index) } };

		if (lua_type(L, index) == LUA_TSTRING)
			return { .monster_name = LuaScriptInterface::getString(L, index) };

		return {};
	}

	[[nodiscard]] inline MonsterType::ConditionData ConditionFromTable(lua_State* L, const int32_t table, const std::string_view forcedKind = {})
	{
		std::string kind(forcedKind);

		if (kind.empty())
		{
			lua_getfield(L, table, "kind");

			if (lua_type(L, -1) == LUA_TSTRING)
				kind = lua_tostring(L, -1);

			lua_pop(L, 1);
		}

		if (kind.empty())
		{
			lua_getfield(L, table, "type");

			if (not lua_isnil(L, -1))
				kind = "damage";

			lua_pop(L, 1);
		}

		if (kind == "damage")
		{
			return MonsterType::DamageCondition
			{
				.type			= FieldOr<ConditionType_t>(L, table, "type", CONDITION_NONE),
				.minimum		= FieldOr<int32_t>(L, table, "minimum", 0),
				.maximum		= FieldOr<int32_t>(L, table, "maximum", 0),
				.start			= FieldOr<int32_t>(L, table, "start", 0),
				.tick_interval	= FieldOr<uint32_t>(L, table, "interval", 2000)
			};
		}

		if (kind == "speed")
		{
			return MonsterType::SpeedCondition
			{
				.minimum	= FieldOr<int32_t>(L, table, "minimum", 0),
				.maximum	= FieldOr<int32_t>(L, table, "maximum", 0),
				.duration	= FieldOr<int32_t>(L, table, "duration", 0)
			};
		}

		if (kind == "outfit")
		{
			lua_getfield(L, table, "outfit");
			const OutfitSource source = ReadOutfit(L, lua_gettop(L));
			lua_pop(L, 1);

			return MonsterType::OutfitCondition
			{
				.outfit			= source.outfit,
				.duration		= FieldOr<int32_t>(L, table, "duration", 0),
				.monster_name	= source.monster_name
			};
		}

		if (kind == "drunk")
		{
			return MonsterType::DrunkCondition
			{
				.duration	= FieldOr<int32_t>(L, table, "duration", 0),
				.level		= FieldOr<uint8_t>(L, table, "level", 25)
			};
		}

		if (kind == "invisible")
			return MonsterType::InvisibleCondition{ .duration = FieldOr<int32_t>(L, table, "duration", 0) };

		return {};
	}

	[[nodiscard]] inline MonsterType::ConditionData ReadCondition(lua_State* L, const int32_t index)
	{
		if (const auto holder = Self<ConditionRef>(L, index))
			return holder->data;

		if (lua_istable(L, index))
			return ConditionFromTable(L, index);

		return {};
	}

	inline int PushCondition(lua_State* L, MonsterType::ConditionData data)
	{
		if (std::holds_alternative<std::monostate>(data))
		{
			lua_pushnil(L);
			return 1;
		}

		return Push(L, std::make_shared<ConditionRef>(ConditionRef{ .data = std::move(data) }));
	}

	inline int NewDamageCondition(lua_State* L)
	{
		if (lua_istable(L, 1))
			return PushCondition(L, ConditionFromTable(L, 1, "damage"));

		return PushCondition(L, MonsterType::DamageCondition
		{
			.type			= ArgOr<ConditionType_t>(L, 1, CONDITION_NONE),
			.minimum		= ArgOr<int32_t>(L, 2, 0),
			.maximum		= ArgOr<int32_t>(L, 3, 0),
			.start			= ArgOr<int32_t>(L, 4, 0),
			.tick_interval	= ArgOr<uint32_t>(L, 5, 2000)
		});
	}

	inline int NewSpeedCondition(lua_State* L)
	{
		if (lua_istable(L, 1))
			return PushCondition(L, ConditionFromTable(L, 1, "speed"));

		return PushCondition(L, MonsterType::SpeedCondition
		{
			.minimum	= ArgOr<int32_t>(L, 1, 0),
			.maximum	= ArgOr<int32_t>(L, 2, 0),
			.duration	= ArgOr<int32_t>(L, 3, 0)
		});
	}

	inline int NewOutfitCondition(lua_State* L)
	{
		if (lua_istable(L, 1))
		{
			lua_getfield(L, 1, "outfit");
			const bool isConditionTable = not lua_isnil(L, -1);
			lua_pop(L, 1);

			if (isConditionTable)
				return PushCondition(L, ConditionFromTable(L, 1, "outfit"));
		}

		const OutfitSource source = ReadOutfit(L, 1);

		return PushCondition(L, MonsterType::OutfitCondition{ .outfit = source.outfit, .duration = ArgOr<int32_t>(L, 2, 0), .monster_name = source.monster_name });
	}

	inline int NewDrunkCondition(lua_State* L)
	{
		if (lua_istable(L, 1))
			return PushCondition(L, ConditionFromTable(L, 1, "drunk"));

		return PushCondition(L, MonsterType::DrunkCondition
		{
			.duration	= ArgOr<int32_t>(L, 1, 0),
			.level		= ArgOr<uint8_t>(L, 2, 25)
		});
	}

	inline int NewInvisibleCondition(lua_State* L)
	{
		if (lua_istable(L, 1))
			return PushCondition(L, ConditionFromTable(L, 1, "invisible"));

		return PushCondition(L, MonsterType::InvisibleCondition{ .duration = ArgOr<int32_t>(L, 1, 0) });
	}

	inline int ConditionKind(lua_State* L)
	{
		static constexpr std::array<std::string_view, 6> Names = { "none", "damage", "speed", "outfit", "drunk", "invisible" };

		const auto holder = Self<ConditionRef>(L);

		if (not holder)
		{
			lua_pushnil(L);
			return 1;
		}

		LuaScriptInterface::pushString(L, Names[holder->data.index()]);
		return 1;
	}

	template <typename Holder>
	struct Binding
	{
		const char*	key;
		void		(*assign)(lua_State*, Holder&, int32_t);
	};

	template <typename Holder, auto Member>
	void AssignMember(lua_State* L, Holder& holder, const int32_t index)
	{
		using Value = std::remove_cvref_t<decltype(holder.*Member)>;

		if constexpr (std::is_same_v<Value, bool>)
			holder.*Member = LuaScriptInterface::getBoolean(L, index);

		else if constexpr (std::is_same_v<Value, std::string>)
			holder.*Member = LuaScriptInterface::getString(L, index);

		else
			holder.*Member = LuaScriptInterface::getNumber<Value>(L, index);
	}

	template <typename Holder, auto Member>
	void PushMember(lua_State* L, const Holder& holder)
	{
		using Value = std::remove_cvref_t<decltype(holder.*Member)>;

		if constexpr (std::is_same_v<Value, bool>)
			LuaScriptInterface::pushBoolean(L, holder.*Member);

		else if constexpr (std::is_same_v<Value, std::string>)
			LuaScriptInterface::pushString(L, holder.*Member);

		else
			lua_pushinteger(L, static_cast<lua_Integer>(holder.*Member));
	}

	template <typename Holder, auto Member>
	void AssignDamageType(lua_State* L, Holder& holder, const int32_t index)
	{
		if (lua_type(L, index) == LUA_TSTRING)
			holder.*Member = MonsterLoad::ParseCombatType(LuaScriptInterface::getString(L, index));

		else
			holder.*Member = LuaScriptInterface::getNumber<CombatType_t>(L, index);
	}

	template <typename Holder>
	void AssignFieldItem(lua_State* L, Holder& holder, const int32_t index)
	{
		if (lua_type(L, index) == LUA_TSTRING)
			holder.item_id = MonsterLoad::ResolveFieldItem(LuaScriptInterface::getString(L, index));

		else
			holder.item_id = LuaScriptInterface::getNumber<uint16_t>(L, index);
	}

	template <typename Holder>
	void PushFieldItem(lua_State* L, const Holder& holder)
	{
		lua_pushinteger(L, holder.item_id);
	}

	template <typename Holder>
	void AssignCondition(lua_State* L, Holder& holder, const int32_t index)
	{
		holder.condition_data = ReadCondition(L, index);
	}

	template <typename Holder>
	void PushConditionOf(lua_State* L, const Holder& holder)
	{
		PushCondition(L, holder.condition_data);
	}

	template <typename Holder, auto PushValue, auto AssignValue>
	int Accessor(lua_State* L)
	{
		const auto holder = Self<Holder>(L);

		if (not holder)
		{
			lua_pushnil(L);
			return 1;
		}

		if (lua_gettop(L) == 1)
		{
			PushValue(L, *holder);
			return 1;
		}

		AssignValue(L, *holder, 2);
		lua_settop(L, 1);
		return 1;
	}

	template <typename Holder, auto Member>
	int MemberAccessor(lua_State* L)
	{
		return Accessor<Holder, &PushMember<Holder, Member>, &AssignMember<Holder, Member>>(L);
	}

	template <typename Holder, auto Member>
	int DamageTypeAccessor(lua_State* L)
	{
		return Accessor<Holder, &PushMember<Holder, Member>, &AssignDamageType<Holder, Member>>(L);
	}

	template <typename Holder>
	int FieldItemAccessor(lua_State* L)
	{
		return Accessor<Holder, &PushFieldItem<Holder>, &AssignFieldItem<Holder>>(L);
	}

	template <typename Holder>
	int ConditionAccessor(lua_State* L)
	{
		return Accessor<Holder, &PushConditionOf<Holder>, &AssignCondition<Holder>>(L);
	}

	inline constexpr std::array<Binding<AbilityRef>, 14> AbilityBindings{ { { "damageType", &AssignDamageType<AbilityRef, &AbilityRef::damage_type> },
		{ "minimum", &AssignMember<AbilityRef, &AbilityRef::minimum> },
		{ "maximum", &AssignMember<AbilityRef, &AbilityRef::maximum> },
		{ "interval", &AssignMember<AbilityRef, &AbilityRef::interval> },
		{ "chance", &AssignMember<AbilityRef, &AbilityRef::chance> },
		{ "range", &AssignMember<AbilityRef, &AbilityRef::range> },
		{ "radius", &AssignMember<AbilityRef, &AbilityRef::radius> },
		{ "length", &AssignMember<AbilityRef, &AbilityRef::length> },
		{ "spread", &AssignMember<AbilityRef, &AbilityRef::spread> },
		{ "effect", &AssignMember<AbilityRef, &AbilityRef::impact_effect> },
		{ "shootEffect", &AssignMember<AbilityRef, &AbilityRef::shoot_effect> },
		{ "needsTarget", &AssignMember<AbilityRef, &AbilityRef::needs_target> },
		{ "melee", &AssignMember<AbilityRef, &AbilityRef::is_melee> },
		{ "condition", &AssignCondition<AbilityRef> } } };

	inline constexpr std::array<Binding<FieldRef>, 10> FieldBindings
	{{
		{ "item",		&AssignFieldItem<FieldRef>								},
		{ "interval",	&AssignMember<FieldRef, &FieldRef::interval>			},
		{ "chance",		&AssignMember<FieldRef, &FieldRef::chance>				},
		{ "range",		&AssignMember<FieldRef, &FieldRef::range>				},
		{ "radius",		&AssignMember<FieldRef, &FieldRef::radius>				},
		{ "length",		&AssignMember<FieldRef, &FieldRef::length>				},
		{ "spread",		&AssignMember<FieldRef, &FieldRef::spread>				},
		{ "effect",		&AssignMember<FieldRef, &FieldRef::impact_effect>		},
		{ "shootEffect",&AssignMember<FieldRef, &FieldRef::shoot_effect>		},
		{ "needsTarget",&AssignMember<FieldRef, &FieldRef::needs_target>		}
	}};

	inline constexpr std::array<Binding<BasicAttackRef>, 9> BasicAttackBindings
	{{
		{ "minimum",	&AssignMember<BasicAttackRef, &BasicAttackRef::minimum>			},
		{ "maximum",	&AssignMember<BasicAttackRef, &BasicAttackRef::maximum>			},
		{ "interval",	&AssignMember<BasicAttackRef, &BasicAttackRef::interval>		},
		{ "chance",		&AssignMember<BasicAttackRef, &BasicAttackRef::chance>			},
		{ "range",		&AssignMember<BasicAttackRef, &BasicAttackRef::range>			},
		{ "damageType",	&AssignDamageType<BasicAttackRef, &BasicAttackRef::damage_type>	},
		{ "effect",		&AssignMember<BasicAttackRef, &BasicAttackRef::impact_effect>	},
		{ "shootEffect",&AssignMember<BasicAttackRef, &BasicAttackRef::shoot_effect>	},
		{ "condition",	&AssignCondition<BasicAttackRef>								}
	}};

	inline constexpr std::array<Binding<SpellRef>, 9> SpellBindings
	{{
		{ "spell",			&AssignMember<SpellRef, &SpellRef::spell_name>			},
		{ "interval",		&AssignMember<SpellRef, &SpellRef::interval>			},
		{ "chance",			&AssignMember<SpellRef, &SpellRef::chance>				},
		{ "script",			&AssignMember<SpellRef, &SpellRef::script_name>			},
		{ "range",			&AssignMember<SpellRef, &SpellRef::range>				},
		{ "minimum",		&AssignMember<SpellRef, &SpellRef::minimum>				},
		{ "maximum",		&AssignMember<SpellRef, &SpellRef::maximum>				},
		{ "needsTarget",	&AssignMember<SpellRef, &SpellRef::needs_target>		},
		{ "needsDirection",	&AssignMember<SpellRef, &SpellRef::needs_direction>		}
	}};

	template <typename Holder, std::size_t Count>
	void ApplyTable(lua_State* L, Holder& holder, const int32_t table, const std::array<Binding<Holder>, Count>& bindings)
	{
		for (const auto& binding : bindings)
		{
			lua_getfield(L, table, binding.key);

			if (not lua_isnil(L, -1))
				binding.assign(L, holder, lua_gettop(L));

			lua_pop(L, 1);
		}
	}

	template <typename Holder, std::size_t Count>
	void ApplyPositional(lua_State* L, Holder& holder, const int32_t firstArgument, const std::array<Binding<Holder>, Count>& bindings, const std::size_t positional)
	{
		const int32_t top = lua_gettop(L);

		for (std::size_t i = 0; i < positional and i < Count; ++i)
		{
			const int32_t index = firstArgument + static_cast<int32_t>(i);

			if (index > top)
				break;

			if (not lua_isnoneornil(L, index))
				bindings[i].assign(L, holder, index);
		}
	}

	template <typename Holder, const auto& Bindings, std::size_t Positional>
	int Construct(lua_State* L)
	{
		auto holder = std::make_shared<Holder>();

		if (LuaScriptInterface::isTable(L, 2))
			ApplyTable(L, *holder, 2, Bindings);

		else
			ApplyPositional(L, *holder, 2, Bindings, Positional);

		return Push(L, std::move(holder));
	}

	inline int BasicAttackIsRanged(lua_State* L)
	{
		const auto attack = Self<BasicAttackRef>(L);

		if (not attack)
		{
			lua_pushnil(L);
			return 1;
		}

		LuaScriptInterface::pushBoolean(L, attack->range > 1 or attack->shoot_effect != CONST_ANI_NONE);
		return 1;
	}

	template <bool Defensive>
	int AddAbility(lua_State* L)
	{
		MonsterType* type = LuaScriptInterface::getUserdata<MonsterType>(L, 1);
		const auto ability = Self<AbilityRef>(L, 2);

		if (not type or not ability)
		{
			lua_pushnil(L);
			return 1;
		}

		const MonsterType::Scheduled<MonsterType::Ability> entry{ .data = *ability, .interval = ability->interval };

		LuaScriptInterface::pushBoolean(L, g_monsters.addAbility(*type, entry, ability->condition_data, Defensive));
		return 1;
	}

	template <bool Defensive>
	int AddField(lua_State* L)
	{
		MonsterType* type = LuaScriptInterface::getUserdata<MonsterType>(L, 1);
		const auto field = Self<FieldRef>(L, 2);

		if (not type or not field)
		{
			lua_pushnil(L);
			return 1;
		}

		const MonsterType::Scheduled<MonsterType::FieldCast> entry{ .data = *field, .interval = field->interval };

		LuaScriptInterface::pushBoolean(L, g_monsters.addField(*type, entry, Defensive));
		return 1;
	}

	template <bool Defensive>
	int AddSpell(lua_State* L)
	{
		MonsterType* type = LuaScriptInterface::getUserdata<MonsterType>(L, 1);
		const auto spell = Self<SpellRef>(L, 2);

		if (not type or not spell)
		{
			lua_pushnil(L);
			return 1;
		}

		MonsterType::Scheduled<MonsterType::SpellCast> entry{ .data = *spell, .interval = spell->interval };

		LuaScriptInterface::pushBoolean(L, g_monsters.addSpell(*type, std::move(entry), spell->spell_name, spell->script_name, Defensive));
		return 1;
	}

	template <Monsters::AutoAttackKind Kind>
	int AddBasicAttack(lua_State* L)
	{
		MonsterType* type = LuaScriptInterface::getUserdata<MonsterType>(L, 1);
		const auto attack = Self<BasicAttackRef>(L, 2);

		if (not type or not attack)
		{
			lua_pushnil(L);
			return 1;
		}

		const MonsterType::Scheduled<MonsterType::AutoAttack> entry{ .data = *attack, .interval = attack->interval };

		LuaScriptInterface::pushBoolean(L, g_monsters.addAutoAttack(*type, entry, attack->condition_data, Kind));
		return 1;
	}

	template <bool Defensive>
	int AddAny(lua_State* L)
	{
		if (luaL_testudata(L, 2, AbilityRef::ClassName))
			return AddAbility<Defensive>(L);

		if (luaL_testudata(L, 2, FieldRef::ClassName))
			return AddField<Defensive>(L);

		if (luaL_testudata(L, 2, SpellRef::ClassName))
			return AddSpell<Defensive>(L);

		if constexpr (not Defensive)
		{
			if (luaL_testudata(L, 2, BasicAttackRef::ClassName))
				return AddBasicAttack<Monsters::AutoAttackKind::Detect>(L);
		}

		lua_pushnil(L);
		return 1;
	}
}

#endif
