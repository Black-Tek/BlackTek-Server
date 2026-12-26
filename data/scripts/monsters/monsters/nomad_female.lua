local mtype = Game.createMonsterType("Nomad Female")
local monster = {}

monster.name = "Nomad"
monster.description = "a nomad"
monster.experience = 60
monster.race = "blood"
monster.maxHealth = 160
monster.health = 160
monster.speed = 190
monster.manaCost = 420
monster.corpse = 20462
monster.outfit = {
    lookType = 150,
    lookHead = 96,
    lookBody = 39,
    lookLegs = 40,
    lookFeet = 2,
    lookAddons = 3,
}
monster.runHealth = 15
monster.changeTarget = {
    interval = 2000,
    chance = 2,
}
monster.targetDistance = 1
monster.staticAttackChance = 90
monster.flags = {
    summonable = false,
    attackable = true,
    hostile = true,
    illusionable = false,
    convinceable = true,
    pushable = false,
    canPushItems = true,
    canPushCreatures = false,
}
monster.attacks = {
    {
        name = "melee",
        interval = 2000,
        minDamage = 0,
        maxDamage = -80,
    },
}
monster.defenses = {
    defense = 6,
    armor = 5,
    {
        name = "healing",
        interval = 2000,
        chance = 15,
        effect = CONST_ME_SOUND_WHITE,
    },
}
monster.elements = {
    {type = COMBAT_FIREDAMAGE, percent = 20},
    {type = COMBAT_HOLYDAMAGE, percent = 20},
    {type = COMBAT_PHYSICALDAMAGE, percent = -10},
    {type = COMBAT_ICEDAMAGE, percent = -10},
    {type = COMBAT_DEATHDAMAGE, percent = -10},
}
monster.voices = {
    interval = 2000,
    chance = 5,
    {text = "We are the true daughters of the desert!", yell = false},
    {text = "I will leave your remains to the vultures!", yell = false},
    {text = "We are swift as the wind of the desert!", yell = false},
    {text = "Your riches will be mine!", yell = false},
}
monster.loot = {
    {
        id = 2148,
        chance = 56210,
        maxCount = 40,
    },
    {
        id = 8838,
        chance = 4870,
        maxCount = 3,
    },
    {
        id = 12412,
        chance = 2140,
    },
    {
        id = 2386,
        chance = 2730,
    },
    {
        id = 2398,
        chance = 2120,
    },
    {
        id = 12448,
        chance = 6420,
    },
    {
        id = 2465,
        chance = 2350,
    },
    {
        id = 2509,
        chance = 920,
    },
    {
        id = 2459,
        chance = 650,
    },
    {
        id = 8267,
        chance = 210,
    },
}

mtype:register(monster)
