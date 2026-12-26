local mtype = Game.createMonsterType("Mooh'Tah Warrior")
local monster = {}

monster.name = "Mooh'Tah Warrior"
monster.description = "a mooh'tah warrior"
monster.experience = 900
monster.race = "blood"
monster.maxHealth = 1200
monster.health = 1200
monster.speed = 220
monster.manaCost = 0
monster.corpse = 23462
monster.outfit = { lookType = 611 }
monster.changeTarget = {
    interval = 2000,
    chance = 4,
}
monster.targetDistance = 1
monster.staticAttackChance = 90
monster.flags = {
    summonable = false,
    attackable = true,
    hostile = true,
    illusionable = false,
    convinceable = false,
    pushable = false,
    canPushItems = true,
    canPushCreatures = true,
}
monster.attacks = {
    {
        name = "melee",
        interval = 2000,
        minDamage = 0,
        maxDamage = -220,
    },
    {
        name = "energy",
        interval = 2000,
        chance = 14,
        minDamage = -150,
        maxDamage = -200,
        length = 4,
        effect = CONST_ME_YELLOWENERGY,
    },
    {
        name = "physical",
        interval = 2000,
        chance = 11,
        range = 7,
        minDamage = 0,
        maxDamage = -135,
        shootEffect = CONST_ANI_LARGEROCK,
        effect = CONST_ME_EXPLOSIONAREA,
    },
    {
        name = "lifedrain",
        interval = 2000,
        chance = 15,
        minDamage = -50,
        maxDamage = -150,
        radius = 3,
        target = false,
        effect = CONST_ME_HITAREA,
    },
    {
        name = "silencer skill reducer",
        interval = 2000,
        chance = 10,
        range = 3,
    },
}
monster.defenses = {
    defense = 30,
    armor = 30,
    {
        name = "healing",
        interval = 2000,
        chance = 22,
        minDamage = 110,
        maxDamage = 160,
        effect = CONST_ME_MAGIC_BLUE,
    },
    {
        name = "speed",
        interval = 2000,
        chance = 8,
        speed = 220,
        duration = 1000,
        effect = CONST_ME_MAGIC_RED,
    },
}
monster.elements = {
    {type = COMBAT_PHYSICALDAMAGE, percent = 1},
    {type = COMBAT_FIREDAMAGE, percent = 1},
    {type = COMBAT_ENERGYDAMAGE, percent = 3},
    {type = COMBAT_ICEDAMAGE, percent = 10},
    {type = COMBAT_EARTHDAMAGE, percent = 1},
    {type = COMBAT_DEATHDAMAGE, percent = 1},
}
monster.immunities = {
    {type = "invisible", condition = true},
}
monster.voices = {
    interval = 2000,
    chance = 5,
    {text = "Feel the power of the Mooh'Tah!", yell = false},
    {text = "Ommm!", yell = false},
    {text = "I am at peace and you are dead!", yell = false},
    {text = "There is no rage, there is only control!", yell = false},
    {text = "You will not disrupt my inner balance!", yell = false},
}
monster.loot = {
    {
        id = 2148,
        chance = 100000,
        maxCount = 100,
    },
    {
        id = 2148,
        chance = 60000,
        maxCount = 20,
    },
    {
        id = 2152,
        chance = 39860,
        maxCount = 3,
    },
    {
        id = 23573,
        chance = 15030,
    },
    {
        id = 7589,
        chance = 7110,
    },
    {
        id = 7588,
        chance = 6390,
    },
    {
        id = 5878,
        chance = 5530,
    },
    {
        id = 2147,
        chance = 5470,
    },
    {
        id = 2149,
        chance = 5280,
    },
    {
        id = 2150,
        chance = 5200,
    },
    {
        id = 9970,
        chance = 4760,
    },
    {
        id = 12428,
        chance = 4710,
        maxCount = 2,
    },
    {
        id = 23548,
        chance = 1380,
    },
    {
        id = 2207,
        chance = 1110,
    },
    {
        id = 23537,
        chance = 1090,
    },
    {
        id = 2515,
        chance = 1020,
    },
    {
        id = 2477,
        chance = 710,
    },
    {
        id = 5911,
        chance = 650,
    },
    {
        id = 2476,
        chance = 490,
    },
    {
        id = 7401,
        chance = 150,
    },
}

mtype:register(monster)
