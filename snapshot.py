# -*- coding: utf-8 -*-
"""SmartP 战斗状态读取（基于 WarpHook 本地句柄 Arena）。

所有对象访问按「类名 + 字段名」解析，不写死偏移；中间对象只存在于
单条 Arena 命令的本地句柄表，不占用 WarpHook 全局对象槽。
"""
from __future__ import annotations

import sys
import time
from pathlib import Path

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import bindings as B
from buff_keywords import BUFF_KEYWORDS

# WarpHook Arena 操作码（与 WARP_ARENA_* 一致）
A_STATIC = 1
A_FIELD_GET = 2
A_CONTAINER_LEN = 3
A_CONTAINER_GET = 4
A_DICT_GET = 5
A_CALL_REF = 6
A_OBJECT_VALID = 7
A_LOAD_OFFSET = 8
A_CALL_INT = 9
A_DICT_ITER = 10
A_INVOKE = 11
A_COPY = 12

# SIN_OPTION
SIN_NORMAL = 0
SIN_EGO = 1
SIN_DEFENSE = 2

# UNIT_FACTION
FACTION_PLAYER = 0
FACTION_ENEMY = 1

# ATTRIBUTE_TYPE（游戏内部统计顺序，与玻璃窗一致）
SIN_NAMES = ('WRATH', 'LUST', 'SLOTH', 'GLUTTONY', 'GLOOM', 'PRIDE', 'ENVY')

# DEFENSE_TYPE
DEF_NONE = 0
DEF_GUARD = 1
DEF_EVADE = 2
DEF_COUNTER = 3
DEF_ATTACK = 4
DEF_NON_ACTION = 5

DEFENSE_NAMES = {
    DEF_GUARD: 'Guard',
    DEF_EVADE: 'Evade',
    DEF_COUNTER: 'Counter',
    DEF_ATTACK: 'Attack',
}

# 技能静态数据缓存：id -> detail。技能数据本回合内不变。
_SKILL_CACHE: dict[int, dict] = {}


def decode_obscured(raw):
    """ObscuredInt：低 32 位 key、高 32 位 hidden，value = hidden ^ key。"""
    if raw is None:
        return None
    return ((raw >> 32) ^ (raw & 0xFFFFFFFF)) & 0xFFFFFFFF


def _low32(raw):
    return None if raw is None else raw & 0xFFFFFFFF


def _signed32(raw):
    value = _low32(raw)
    if value is None:
        return None
    return value - 0x100000000 if value >= 0x80000000 else value


def _info(raw):
    """UnitSinModel._skillId 的 8 字节读取：低 32=_skillId，高 32=_sinoption。"""
    if not raw:
        return (0, -1)
    return (raw & 0xFFFFFFFF, (raw >> 32) & 0xFFFFFFFF)


def _run(host, records, timeout=10.0):
    try:
        return host.run_arena(records, timeout=timeout) or []
    except Exception:
        return []


def instance(host, klass, out_slot):
    """兼容旧接口：读取 Singleton<T>._instance 到对象槽。"""
    result = host.static_get(f'{klass}::_instance', out_slot)
    if result != '已执行':
        return None
    return host.object_ptr(out_slot)


def read_int(host, slot, klass, field):
    value = host.safe_field_get(slot, klass, field)
    if value is None:
        return None
    return value & 0xFFFFFFFF


def derive_action_state(unit):
    """把单位原始状态折算成「能否行动」。

    参考玻璃窗 v2.2 `battle_reader.cpp`：仅看 IsDead/IsBreak/IsPanic 会漏掉
    E.G.O 侵蚀（IsErodedThisTurn / IsErodedOrPanicThisTurn / IsErosion /
    IsEgoErosion）、不可控（IsUncontrollable）以及游戏自己的
    BattleUnitModel.IsActionable 判定。任一命中都视为不可行动：
    引擎不替它出招，写回也不碰它的槽位。
    """
    dead = bool(unit.get('dead'))
    # IsAliveOnBattleField 是游戏侧权威存活状态；方法缺失时退回 IsDead 取反。
    # 两者冲突时以 IsDead 为准（死亡状态不允许被“存活”误判覆盖）。
    alive = bool(unit.get('alive_on_field')) or not dead
    if dead:
        alive = False
    staggered = bool(unit.get('staggered'))
    panic = bool(unit.get('panic'))
    eroded = any(bool(unit.get(key)) for key in
                 ('eroded_turn', 'eroded_or_panic', 'erosion',
                  'ego_erosion'))
    uncontrollable = bool(unit.get('uncontrollable'))
    actionable = bool(unit.get('actionable'))
    return {
        'dead': dead,
        'alive': alive,
        'eroded': eroded,
        'uncontrollable': uncontrollable,
        'can_act': (alive and not dead and not staggered and not panic
                    and not eroded and not uncontrollable and actionable),
        'keywords': ['EgoCorrosion'] if eroded else [],
    }


# ---------------------------------------------------------------------------
# 行动槽
# ---------------------------------------------------------------------------

def _faction_actions_len(host, faction):
    values = _run(host, [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sinActionDictionary'),
        (A_DICT_ITER, 1, faction, 2, 3, ''),
        (A_CONTAINER_LEN, 3, 4, 0, 0, ''),
    ])
    if len(values) < 5 or not values[3]:
        return 0
    return int(values[4])


def read_action(host, faction, index):
    """读取单个 SinActionModel 的行动信息。"""
    records = [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sinActionDictionary'),
        (A_DICT_ITER, 1, faction, 2, 3, ''),
        (A_CONTAINER_GET, 3, index, 4, 0, ''),
        (A_FIELD_GET, 4, 5, 0, 0, 'SinActionModel::_unitModel'),
        (A_FIELD_GET, 4, 6, 0, 0, 'SinActionModel::currentSelectSin'),
        (A_FIELD_GET, 6, 7, 0, 0, 'UnitSinModel::_skillId'),
        (A_FIELD_GET, 4, 8, 0, 0, 'SinActionModel::currentSinList'),
        (A_CONTAINER_LEN, 8, 9, 0, 0, ''),
        (A_FIELD_GET, 4, 10, 0, 0, 'SinActionModel::_keptDefenseSin'),
        (A_FIELD_GET, 10, 11, 0, 0, 'UnitSinModel::_skillId'),
        (A_FIELD_GET, 4, 12, 0, 0, 'SinActionModel::_actionSlot'),
        (A_FIELD_GET, 12, 13, 0, 0, 'ActionSlotModel::_idx'),
        (A_CALL_INT, 4, 14, 0, 0,
         'SinActionModel|SinActionModel::GetCurrentSpeed'),
        (A_CALL_INT, 4, 31, 0, 0,
         'SinActionModel_Player|SinActionModel_Player::IsAlreadyEquipedDefense'),
        # 侵蚀 E.G.O 或守备被锁时游戏会返回 false，此时守备技能不可选。
        (A_INVOKE, 4, 32, 0, 3,
         'SinActionModel_Player|SinActionModel_Player::CheckEquipDefense'),
    ]
    for j in range(8):
        records.append((A_CONTAINER_GET, 8, j, 15 + j, 0, ''))
        records.append((A_FIELD_GET, 15 + j, 23 + j, 0, 0,
                        'UnitSinModel::_skillId'))
    values = _run(host, records)
    if len(values) < 32 or not values[4] or not values[5]:
        return None
    slot_index = _low32(values[13]) or 0
    if slot_index > 63:
        return None
    raw_speed = int(values[14] or 0)
    speed = (raw_speed // 1000) if raw_speed >= 1000 else raw_speed
    current = []
    for j in range(8):
        sid, opt = _info(values[23 + j])
        # 保留空项和真实列表下标：调用方按 currentSinList 的真实 index 写回，
        # 不能把过滤后的顺序当下标（否则有空位时技能/印记会整体错位）。
        current.append((sid, opt, values[15 + j] or 0, j))
    select = _info(values[7])
    kept = _info(values[11])
    return {
        'faction': faction,
        'index': index,
        'action': values[4],
        'unit': values[5],
        'select_id': select[0],
        'select_option': select[1],
        'current_sins': current,
        'kept_defense_id': kept[0],
        'kept_defense_option': kept[1],
        'kept_defense_ptr': values[10] or 0,
        'equipped': bool(_low32(values[31])),
        'can_equip_defense': bool(_low32(values[32])) if len(values) > 32 else True,
        'slot_index': slot_index,
        'speed': speed,
    }


def read_prescript_marks(host, player_actions, timeout=10.0):
    """读取食指运行时指令印记（IndexUtility.IsMarkedAction）。

    ``UnitSinModel._currentAction`` 指向本次行动；游戏内部用它判断该技能
    是否被指令标记。返回 ``{(action_index, current_sin_index): bool}``。
    """
    records = [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sinActionDictionary'),
        (A_DICT_ITER, 1, FACTION_PLAYER, 2, 3, ''),
    ]
    out_map = {}
    out_index = 20
    for action in player_actions:
        ai = int(action.get('index', -1))
        used = 0
        for (sid, opt, _ptr, list_index) in action.get('current_sins') or []:
            if not sid or opt not in (SIN_NORMAL, SIN_EGO):
                continue
            if used >= 2 or out_index + 3 > 60:
                break
            used += 1
            records += [
                (A_CONTAINER_GET, 3, ai, 4, 0, ''),
                (A_FIELD_GET, 4, 5, 0, 0, 'SinActionModel::currentSinList'),
                (A_CONTAINER_GET, 5, list_index, 6, 0, ''),
                (A_FIELD_GET, 6, 7, 0, 0, 'UnitSinModel::_currentAction'),
                (A_INVOKE, 6, 8, 0, 2,
                 'UnitSinModel|UnitSinModel::GetSkill'),
                # 运行时印记
                (A_INVOKE, 63, out_index, 0, 3,
                 '|IndexUtility::IsMarkedAction|h7'),
                # 技能关键字（1306 = SKILL_KEYWORD IndexPrescriptTargetMarkToEnemy）
                (A_INVOKE, 8, out_index + 1, 0, 3,
                 'SkillModel|SkillModel::HasKeyword|i1306'),
                # 诊断：GetSkill 实际返回的技能指针
                (A_INVOKE, 6, out_index + 2, 0, 2,
                 'UnitSinModel|UnitSinModel::GetSkill'),
            ]
            out_map[out_index] = (ai, list_index)
            out_index += 3
        if out_index + 3 > 60:
            break
    if not out_map:
        return {}
    values = _run(host, records, timeout=timeout)
    if not values:
        return {}
    marks = {}
    for idx, key in out_map.items():
        if idx + 2 >= len(values):
            continue
        marks[key] = (bool(values[idx] or values[idx + 1]),
                      int(values[idx + 2] or 0))
    return marks


_BUFF_LIMIT = 12


def read_unit_buffs(host, faction, action_index, timeout=5.0):
    """一条 Arena 命令读完一个行动单位的 buff（enum id + 层数/回合）。

    比逐个 buff 走 WarpHook 文本读取快一个数量级；名称由离线枚举表映射。
    """
    records = [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sinActionDictionary'),
        (A_DICT_ITER, 1, faction, 2, 3, ''),
        (A_CONTAINER_GET, 3, action_index, 4, 0, ''),
        (A_FIELD_GET, 4, 5, 0, 0, 'SinActionModel::_unitModel'),
        (A_FIELD_GET, 5, 6, 0, 0, 'BattleUnitModel::_buffDetail'),
        (A_FIELD_GET, 6, 7, 0, 0, 'BuffDetail::_grantedBuffList'),
        (A_CONTAINER_LEN, 7, 8, 0, 0, ''),
    ]
    for i in range(_BUFF_LIMIT):
        base = 20 + i * 3
        records += [
            (A_CONTAINER_GET, 7, i, 9, 0, ''),
            (A_FIELD_GET, 9, 10, 0, 0, 'BuffModel::_buffData'),
            (A_LOAD_OFFSET, 10, 0x20, base, 0, ''),
            (A_FIELD_GET, 9, 11, 0, 0, 'BuffModel::_buffInfo'),
            (A_LOAD_OFFSET, 11, 0x6C, base + 1, 0, ''),
            (A_LOAD_OFFSET, 11, 0x70, base + 2, 0, ''),
        ]
    values = _run(host, records, timeout=timeout)
    if not values:
        return []
    count = min(int(values[8] or 0), _BUFF_LIMIT)
    out = []
    for i in range(count):
        base = 20 + i * 3
        buff_id = int(values[base] or 0) & 0xFFFFFFFF
        name = BUFF_KEYWORDS.get(buff_id)
        if not name:
            continue
        stack = int(values[base + 1] or 0)
        out.append({
            'keyword': name,
            'stack': stack,
            'turn': int(values[base + 2] or 0),
            'potency': stack,
            'active': True,
        })
    return out


def _fill_buffs(host, snap, actions, units_by_ptr):
    """按行动单位批量补齐 buff；同一单位多槽共用一次读取。"""
    cache = {}
    for faction, items in (actions or {}).items():
        for action in items:
            ptr = action.get('unit')
            unit = units_by_ptr.get(ptr)
            if unit is None:
                continue
            if ptr in cache:
                unit['buffs'] = cache[ptr]
                continue
            buffs = read_unit_buffs(host, faction, int(action.get('index', -1)))
            cache[ptr] = buffs
            unit['buffs'] = buffs


def _read_action_chunk(host, faction, indexes):
    """一条 Arena 命令读多个行动槽（批量，减少命令往返）。"""
    records = [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sinActionDictionary'),
        (A_DICT_ITER, 1, faction, 2, 3, ''),
    ]
    layout = {}
    base = 20
    for ai in indexes:
        layout[ai] = base
        records += [
            (A_CONTAINER_GET, 3, ai, 4, 0, ''),
            (A_COPY, 4, base, 0, 0, ''),
            (A_FIELD_GET, 4, 5, 0, 0, 'SinActionModel::_unitModel'),
            (A_COPY, 5, base + 1, 0, 0, ''),
            (A_FIELD_GET, 4, 6, 0, 0, 'SinActionModel::currentSelectSin'),
            (A_FIELD_GET, 6, base + 2, 0, 0, 'UnitSinModel::_skillId'),
            (A_FIELD_GET, 4, 7, 0, 0, 'SinActionModel::_keptDefenseSin'),
            (A_FIELD_GET, 7, base + 3, 0, 0, 'UnitSinModel::_skillId'),
            (A_FIELD_GET, 4, 8, 0, 0, 'SinActionModel::_actionSlot'),
            (A_FIELD_GET, 8, base + 4, 0, 0, 'ActionSlotModel::_idx'),
            (A_CALL_INT, 4, base + 5, 0, 0,
             'SinActionModel|SinActionModel::GetCurrentSpeed'),
            (A_CALL_INT, 4, base + 6, 0, 0,
             'SinActionModel_Player|SinActionModel_Player::IsAlreadyEquipedDefense'),
            (A_FIELD_GET, 4, 9, 0, 0, 'SinActionModel::currentSinList'),
        ]
        for j in range(8):
            records += [
                (A_CONTAINER_GET, 9, j, 16, 0, ''),
                (A_FIELD_GET, 16, base + 7 + j, 0, 0,
                 'UnitSinModel::_skillId'),
            ]
        records.append((A_INVOKE, 4, base + 15, 0, 3,
                        'SinActionModel_Player|'
                        'SinActionModel_Player::CheckEquipDefense'))
        base += 17
    values = _run(host, records, timeout=10.0)
    if not values:
        return []
    out = []
    for ai in indexes:
        b = layout[ai]
        current = []
        for j in range(8):
            sid, opt = _info(values[b + 7 + j])
            current.append((sid, opt, 0, j))
        select = _info(values[b + 2])
        kept = _info(values[b + 3])
        slot_index = _low32(values[b + 4]) or 0
        if slot_index > 63:
            slot_index = 0
        raw_speed = int(values[b + 5] or 0)
        speed = (raw_speed // 1000) if raw_speed >= 1000 else raw_speed
        out.append({
            'faction': faction,
            'index': ai,
            'action': values[b] or 0,
            'unit': values[b + 1] or 0,
            'select_id': select[0],
            'select_option': select[1],
            'current_sins': current,
            'kept_defense_id': kept[0],
            'kept_defense_option': kept[1],
            'kept_defense_ptr': 0,
            'equipped': bool(_low32(values[b + 6])),
            'can_equip_defense': bool(_low32(values[b + 15])),
            'slot_index': slot_index,
            'speed': speed,
        })
    return out


def read_actions(host, faction, limit=12):
    count = 0
    for _ in range(3):
        count = _faction_actions_len(host, faction)
        if count:
            break
    total = min(count, limit)
    out = []
    for start in range(0, total, 2):
        indexes = list(range(start, min(start + 2, total)))
        out.extend(_read_action_chunk(host, faction, indexes))
    return out


def read_target_ptrs(host, faction, index, limit=6):
    """读取某个行动当前的目标行动（SinActionModel 指针列表）。"""
    records = [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sinActionDictionary'),
        (A_DICT_ITER, 1, faction, 2, 3, ''),
        (A_CONTAINER_GET, 3, index, 4, 0, ''),
        (A_FIELD_GET, 4, 5, 0, 0, 'SinActionModel::_currentBattleAction'),
        (A_CALL_REF, 5, 6, 0, 0,
         'BattleActionModel|BattleActionModel::GetTargetSinActionList'),
        (A_CONTAINER_LEN, 6, 7, 0, 0, ''),
    ]
    for j in range(limit):
        records.append((A_CONTAINER_GET, 6, j, 8 + j, 0, ''))
    values = _run(host, records)
    if len(values) < 8 + limit or not values[6]:
        return []
    count = int(values[7] or 0)
    return [values[8 + j] for j in range(min(count, limit)) if values[8 + j]]


# ---------------------------------------------------------------------------
# 单位
# ---------------------------------------------------------------------------

_UNIT_CALLS = (
    ('instance_id', 'get_InstanceID'),
    ('unit_id', 'GetUnitID'),
    ('hp', 'get_Hp'),
    ('max_hp', 'get_MaxHp'),
    ('mp', 'get_Mp'),
    ('dead', 'IsDead'),
    ('staggered', 'IsBreak'),
    ('panic', 'IsPanic'),
    ('speed', 'GetIntegerOfOverwritedSpeed'),
    ('origin_speed', 'GetIntegerOfOriginSpeed'),
    ('faction', 'get_Faction'),
    ('level', 'GetLevel'),
    # 不可行动判定（参考玻璃窗 v2.2 battle_reader）：
    # 存活状态优先用 IsAliveOnBattleField，IsDead 仅作回退；
    # 侵蚀（IsErosion / IsEgoErosion / IsEroded*）和不可控
    # （IsUncontrollable）都会让单位无法行动，最后由游戏的
    # IsActionable 兜底裁决。
    ('alive_on_field', 'IsAliveOnBattleField'),
    ('eroded_turn', 'IsErodedThisTurn'),
    ('eroded_or_panic', 'IsErodedOrPanicThisTurn'),
    ('erosion', 'IsErosion'),
    ('ego_erosion', 'IsEgoErosion'),
    ('uncontrollable', 'IsUncontrollable'),
    ('actionable', 'IsActionable'),
)


def read_unit(host, faction, action_index):
    """读取行动槽所属单位的属性与技能列表（id + 防御类型）。"""
    records = [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sinActionDictionary'),
        (A_DICT_ITER, 1, faction, 2, 3, ''),
        (A_CONTAINER_GET, 3, action_index, 4, 0, ''),
        (A_FIELD_GET, 4, 5, 0, 0, 'SinActionModel::_unitModel'),
    ]
    for offset, (_name, method) in enumerate(_UNIT_CALLS):
        records.append((A_CALL_INT, 5, 6 + offset, 0, 0,
                        f'BattleUnitModel|BattleUnitModel::{method}'))
    skill_base = 6 + len(_UNIT_CALLS)
    records.append((A_CALL_REF, 5, skill_base, 0, 0,
                    'BattleUnitModel|BattleUnitModel::GetSkillList'))
    records.append((A_CONTAINER_LEN, skill_base, skill_base + 1, 0, 0, ''))
    for j in range(8):
        records.append((A_CONTAINER_GET, skill_base, j, skill_base + 2 + j, 0, ''))
        records.append((A_FIELD_GET, skill_base + 2 + j, skill_base + 10 + j, 0, 0,
                        'SkillModel::_skillData'))
        records.append((A_FIELD_GET, skill_base + 10 + j, skill_base + 18 + j, 0, 0,
                        'SkillDataModel::id'))
        records.append((A_FIELD_GET, skill_base + 10 + j, skill_base + 26 + j, 0, 0,
                        'SkillDataModel::_defenseType'))
    values = _run(host, records)
    if len(values) <= skill_base + 25 or not values[5]:
        return None
    unit = {'ptr': values[5], 'faction': faction, 'skills': []}
    for offset, (name, _method) in enumerate(_UNIT_CALLS):
        raw = values[6 + offset]
        if name in ('speed', 'origin_speed'):
            unit[name] = _signed32(raw)
        else:
            unit[name] = _low32(raw)
    if unit['speed'] is None or unit['speed'] < 0:
        unit['speed'] = unit['origin_speed'] or 0
    if not unit['unit_id'] or unit['unit_id'] > 50_000_000:
        return None
    if not unit['instance_id'] or unit['instance_id'] > 50_000_000:
        return None
    unit['offense_level'] = unit['level']
    unit['defense_level'] = unit['level']

    # ---- 不可行动：按玻璃窗 v2.2 的完整判据 ----
    # 1) 存活：IsAliveOnBattleField 优先，方法缺失时回退 IsDead 取反；
    # 2) 混乱/僵直、恐慌；
    # 3) E.G.O 侵蚀：IsErodedThisTurn / IsErodedOrPanicThisTurn /
    #    IsErosion / IsEgoErosion 任一为真；
    # 4) 不可控 IsUncontrollable；
    # 5) 游戏自己的 IsActionable 兜底。
    # 只要命中任意一项就不能替它选招，也不能写回任何技能。
    unit.update(derive_action_state(unit))
    count = int(values[skill_base + 1] or 0)
    for j in range(min(count, 8)):
        sid = decode_obscured(values[skill_base + 18 + j])
        if not sid:
            continue
        unit['skills'].append({
            'id': sid,
            'def_type': decode_obscured(values[skill_base + 26 + j]),
            'index': j,
            'data': values[skill_base + 10 + j],
        })
    return unit


# ---------------------------------------------------------------------------
# 技能
# ---------------------------------------------------------------------------

_SKILL_FIELDS = (
    ('tier', 'skillTier'),
    ('power', 'defaultSkillPower'),
    ('def_type', '_defenseType'),
    ('attr', '_attributeType'),
    ('ego', '_skillEgoType'),
    ('coin_num', 'coinNum'),
)


def read_skill_detail(host, faction, action_index, skill_index):
    """读取单个 SkillModel 的静态数据与硬币序列。"""
    records = [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sinActionDictionary'),
        (A_DICT_ITER, 1, faction, 2, 3, ''),
        (A_CONTAINER_GET, 3, action_index, 4, 0, ''),
        (A_FIELD_GET, 4, 5, 0, 0, 'SinActionModel::_unitModel'),
        (A_CALL_REF, 5, 6, 0, 0,
         'BattleUnitModel|BattleUnitModel::GetSkillList'),
        (A_CONTAINER_GET, 6, skill_index, 7, 0, ''),
        (A_FIELD_GET, 7, 8, 0, 0, 'SkillModel::_skillData'),
        (A_FIELD_GET, 8, 9, 0, 0, 'SkillDataModel::id'),
    ]
    for offset, (_key, field) in enumerate(_SKILL_FIELDS):
        records.append((A_FIELD_GET, 8, 10 + offset, 0, 0,
                        f'SkillDataModel::{field}'))
    records.append((A_FIELD_GET, 8, 16, 0, 0,
                    'SkillDataModel::coinDataList'))
    records.append((A_CONTAINER_LEN, 16, 17, 0, 0, ''))
    for j in range(8):
        records.append((A_CONTAINER_GET, 16, j, 18 + j, 0, ''))
        records.append((A_FIELD_GET, 18 + j, 26 + j, 0, 0,
                        'SkillCoinData::_operatorType'))
        records.append((A_FIELD_GET, 18 + j, 34 + j, 0, 0,
                        'SkillCoinData::scale'))
    values = _run(host, records)
    if len(values) < 42:
        return None
    sid = decode_obscured(values[9])
    if not sid or sid > 50_000_000:
        return None
    detail = {
        'id': sid,
        'tier': decode_obscured(values[10]),
        'power': decode_obscured(values[11]),
        'def_type': decode_obscured(values[12]),
        'attr': decode_obscured(values[13]),
        'ego': decode_obscured(values[14]),
        'coin_num': decode_obscured(values[15]),
        'coins': [],
    }
    for j in range(min(int(values[17] or 0), 8)):
        if not values[18 + j]:
            continue
        op = _low32(values[26 + j])
        scale = _low32(values[34 + j])
        detail['coins'].append({'op': op, 'power': scale})
    attr = detail.get('attr')
    detail['sin'] = SIN_NAMES[attr] if isinstance(attr, int) and 0 <= attr < len(SIN_NAMES) else ''
    detail['def_name'] = DEFENSE_NAMES.get(detail.get('def_type'), 'Attack')
    return detail


def _skill_detail_cached(host, locator, skill_id):
    if skill_id in _SKILL_CACHE:
        return _SKILL_CACHE[skill_id]
    loc = locator.get(skill_id)
    if not loc:
        return None
    detail = read_skill_detail(host, *loc)
    if detail:
        _SKILL_CACHE[skill_id] = detail
    return detail


# ---------------------------------------------------------------------------
# 快照
# ---------------------------------------------------------------------------

def battle_state(host):
    """返回当前战斗命令阶段的最小状态快照。"""
    values = _run(host, [
        (A_STATIC, 0, 0, 0, 0, 'StageController::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'StageController::_phase'),
        (A_FIELD_GET, 0, 2, 0, 0, 'StageController::_isAllowedPlayerAction'),
        (A_FIELD_GET, 0, 3, 0, 0, 'StageController::_currentRound'),
        # 玻璃窗的场景策略：IsAbnormalityBattle() 区分异想体/普通战。
        (A_INVOKE, 0, 4, 0, 3,
         'StageController|StageController::IsAbnormalityBattle'),
        (A_CALL_INT, 0, 5, 0, 0,
         'StageController|StageController::IsAbnormalityBattle'),
    ])
    if len(values) < 4 or not values[0]:
        return None
    phase = _low32(values[1])
    allowed = _low32(values[2])
    state = {
        'stage': values[0],
        'phase': phase,
        'allowed': allowed,
        'round': decode_obscured(values[3]) or 1,
        'abnormality': bool(values[4] if len(values) > 4 else 0),
        'abnormality_callint': int(values[5] if len(values) > 5 else 0),
        'abnormality_raw': int(values[4] if len(values) > 4 else 0),
        'active': phase == B.COMMAND_PHASE and bool(allowed),
        'sin_manager': 0,
        'slot_count': None,
        'battle_manager': 0,
        'unit_count': None,
    }
    if state['active']:
        info = _run(host, [
            (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
            (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sortingSinActionList'),
            (A_CONTAINER_LEN, 1, 2, 0, 0, ''),
            (A_FIELD_GET, 0, 3, 0, 0, 'SinManager::_battleObjectManager'),
            (A_FIELD_GET, 3, 4, 0, 0, 'BattleObjectManager::_unitList'),
            (A_CONTAINER_LEN, 4, 5, 0, 0, ''),
        ])
        if len(info) >= 6:
            state['sin_manager'] = info[0]
            state['slot_count'] = _low32(info[2])
            state['battle_manager'] = info[3]
            state['unit_count'] = _low32(info[5])
    return state


def build_snapshot(host):
    """组装 SmartP 内部快照。

    结构：
      state    : battle_state()
      units    : 去重后的单位
      slots    : 我方 / 敌方行动槽
      skills   : 缓存后的技能数据
    """
    timings = {}
    t0 = time.perf_counter()
    state = battle_state(host)
    timings['state'] = int((time.perf_counter() - t0) * 1000)
    if not state or not state.get('active'):
        return None

    t1 = time.perf_counter()
    actions = {
        FACTION_PLAYER: read_actions(host, FACTION_PLAYER),
        FACTION_ENEMY: read_actions(host, FACTION_ENEMY),
    }
    timings['actions'] = int((time.perf_counter() - t1) * 1000)

    t2 = time.perf_counter()
    marks = read_prescript_marks(host, actions.get(FACTION_PLAYER, []))
    timings['marks'] = int((time.perf_counter() - t2) * 1000)

    t3 = time.perf_counter()
    units: dict[int, dict] = {}
    locator: dict[int, tuple] = {}
    for faction, items in actions.items():
        for action in items:
            ptr = action.get('unit')
            if not ptr or ptr in units:
                continue
            unit = read_unit(host, faction, action['index'])
            if not unit:
                continue
            units[ptr] = unit
            for skill in unit['skills']:
                locator.setdefault(
                    skill['id'], (faction, action['index'], skill['index']))
    timings['units'] = int((time.perf_counter() - t3) * 1000)

    t4 = time.perf_counter()
    slots = []
    slot_id = 1
    for faction in (FACTION_PLAYER, FACTION_ENEMY):
        for action in actions.get(faction, []):
            unit = units.get(action.get('unit')) or {}
            is_ally = faction == FACTION_PLAYER
            available = []
            seen = set()

            # 每个可选技能记录它的来源，写回时用来源索引在当前回合重新取
            # UnitSinModel，避免跨 WarpHook 命令传递裸指针。
            sources = []          # (sid, source, source_index)
            if is_ally:
                for (sid, opt, _ptr, list_index) in action['current_sins']:
                    if sid and opt in (SIN_NORMAL, SIN_EGO):
                        sources.append((sid, 'current', list_index))
                if not sources:
                    sources = [(s['id'], 'skill', s['index'])
                               for s in unit.get('skills', [])]
            else:
                sources = [(s['id'], 'skill', s['index'])
                           for s in unit.get('skills', [])]

            for sid, source, source_index in sources:
                detail = _skill_detail_cached(host, locator, sid)
                if not detail or sid in seen:
                    continue
                seen.add(sid)
                entry = dict(detail)
                entry['source'] = source
                entry['source_index'] = source_index
                entry['slot_index'] = len(available)
                if source == 'current':
                    marked, skill_ptr = marks.get(
                        (action.get('index'), source_index), (False, 0))
                    entry['prescript_marked'] = bool(marked)
                    entry['prescript_skill'] = int(skill_ptr)
                available.append(entry)

            # 守备技能：优先 _keptDefenseSin，其次单位技能表里的非攻击技能
            defense_index = -1
            defense_detail = None
            kept = action.get('kept_defense_id') or 0
            if kept:
                defense_detail = _skill_detail_cached(host, locator, kept)
            if defense_detail is None:
                for skill in unit.get('skills', []):
                    if skill.get('def_type') in (DEF_GUARD, DEF_EVADE, DEF_COUNTER):
                        defense_detail = _skill_detail_cached(
                            host, locator, skill['id'])
                        break
            if defense_detail:
                if defense_detail['id'] not in seen:
                    entry = dict(defense_detail)
                    entry['is_defense_slot'] = True
                    entry['source'] = 'defense'
                    entry['source_index'] = -1
                    entry['slot_index'] = len(available)
                    # 侵蚀 / 守备被游戏锁定 / 单位不可行动时，守备技能不可选。
                    # 与玻璃窗 v2.2 一致：仍然展示在候选里，但 usable=False，
                    # 引擎会绕开它，写回也不会强行选中。
                    entry['usable'] = bool(
                        not unit.get('eroded')
                        and (action.get('can_equip_defense', True)
                             if is_ally else True))
                    available.append(entry)
                    seen.add(entry['id'])
                defense_index = next(
                    i for i, sk in enumerate(available)
                    if sk['id'] == defense_detail['id'])

            planned = None
            if not is_ally and action.get('select_id'):
                planned = _skill_detail_cached(
                    host, locator, action['select_id'])

            slots.append({
                'slot_id': slot_id,
                'is_ally': is_ally,
                'action_ptr': action.get('action') or 0,
                'action_index': action.get('index'),
                'owner_ptr': action.get('unit') or 0,
                'owner_instance_id': unit.get('instance_id') or 0,
                'owner_unit_id': unit.get('unit_id') or 0,
                # 混乱/僵直/死亡的单位不参与自动选招填充（完全接管时尤其重要）。
                'owner_dead': bool(unit.get('dead')),
                'owner_staggered': bool(unit.get('staggered')),
                'owner_panic': bool(unit.get('panic')),
                'owner_eroded': bool(unit.get('eroded')),
                'owner_uncontrollable': bool(unit.get('uncontrollable')),
                'owner_can_act': bool(unit.get('can_act')),
                'slot_index': action.get('slot_index') or 0,
                'speed': action.get('speed') or 0,
                'equipped': bool(action.get('equipped')),
                'available': available,
                'equipped_defense_index': defense_index,
                'planned': planned,
            })
            slot_id += 1

    # 敌方意图目标：把目标 SinActionModel 指针映射回我方槽位。
    timings['slots'] = int((time.perf_counter() - t4) * 1000)

    t5 = time.perf_counter()
    ptr_to_slot = {s['action_ptr']: s['slot_id']
                   for s in slots if s['is_ally'] and s['action_ptr']}
    enemy_actions = actions.get(FACTION_ENEMY, [])
    enemy_slots = [s for s in slots if not s['is_ally']]
    for action, slot in zip(enemy_actions, enemy_slots):
        targets = []
        for ptr in read_target_ptrs(host, FACTION_ENEMY, action['index']):
            sid = ptr_to_slot.get(ptr)
            if sid and sid not in targets:
                targets.append(sid)
        slot['targets'] = targets
    timings['targets'] = int((time.perf_counter() - t5) * 1000)

    # 防线：并行命令偶发会读到半截/串场句柄，宁可重试也不把脏快照交给引擎。
    expected = state.get('slot_count')
    if expected and len(slots) != int(expected):
        return None
    for slot in slots:
        if not slot.get('action_ptr') or not slot.get('owner_ptr'):
            return None
        if not slot.get('owner_unit_id'):
            return None

    snap = {
        'state': state,
        'round': state.get('round') or 1,
        'units': list(units.values()),
        'slots': slots,
        'skills': dict(_SKILL_CACHE),
    }
    t6 = time.perf_counter()
    _fill_buffs(host, snap, actions, units)
    timings['buffs'] = int((time.perf_counter() - t6) * 1000)
    snap['timings'] = timings
    return snap


# ---------------------------------------------------------------------------
# 兼容旧探针接口
# ---------------------------------------------------------------------------

def slot_details(host, sorting_slot=None, limit=12):
    """兼容旧接口：返回我方行动槽的 (unitId, skillIds, firstDetail)。"""
    actions = read_actions(host, FACTION_PLAYER, limit)
    result = []
    for action in actions:
        unit = read_unit(host, FACTION_PLAYER, action['index']) or {}
        ids = [sid for sid, _opt, _ptr, _j in action.get('current_sins') or [] if sid]
        detail = None
        locator = {s['id']: (FACTION_PLAYER, action['index'], s['index'])
                   for s in unit.get('skills', [])}
        for sid in ids:
            detail = _skill_detail_cached(host, locator, sid)
            if detail:
                break
        result.append((unit.get('unit_id'), ids, detail))
    return result
