# -*- coding: utf-8 -*-
"""SmartP 的场景绑定：只描述类名 / 字段名，不写死偏移。

WarpHook 负责按名字解析字段；本文件是唯一允许出现战斗语义的地方。
"""
from __future__ import annotations

# 战斗命令阶段：StageController._phase == 11 且 _isAllowedPlayerAction != 0
COMMAND_PHASE = 0xB

STAGE_CONTROLLER = 'StageController'
STAGE_PHASE_FIELD = '_phase'
STAGE_ALLOWED_FIELD = '_isAllowedPlayerAction'
STAGE_ROUND_FIELD = '_currentRound'

SIN_MANAGER = 'SinManager'
SIN_MANAGER_SORTING_LIST = '_sortingSinActionList'
SIN_MANAGER_BATTLE_MANAGER = '_battleObjectManager'

BATTLE_OBJECT_MANAGER = 'BattleObjectManager'
BATTLE_UNIT_LIST = '_unitList'

SIN_ACTION_MODEL = 'SinActionModel_Player'
SIN_ACTION_UNIT = '_unitModel'
SIN_ACTION_READY_LIST = 'currentSinList'
SIN_ACTION_READY_LIST_ALT = 'readySinList'
BATTLE_UNIT_ORIGIN_ID = '_originID'
UNIT_SIN_SKILL_ID = '_skillId'
UNIT_SIN_ACTION = '_currentAction'
BATTLE_ACTION_SKILL = '_skill'
SKILL_DATA = '_skillData'
SKILL_DATA_ID = 'id'
SKILL_DATA_TIER = 'skillTier'
SKILL_DATA_POWER = 'defaultSkillPower'
SKILL_DATA_DEF = '_defenseType'
SKILL_DATA_ATTR = '_attributeType'
SKILL_DATA_EGO = '_skillEgoType'
SKILL_DATA_COINS = 'coinNum'
SIN_ACTION_SKILL = '_sinAction'
SIN_ACTION_TARGET = '_target'

SKILL_MODEL = 'SkillModel'
COIN_MODEL = 'CoinModel'
