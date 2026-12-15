# -*- coding: utf-8 -*-
"""SmartP 决策桥：把内部快照转成「玻璃窗」Snapshot v1，并调用本地 C++ 引擎。

C++ 引擎（native/SmartPEngine.exe）由 MIT 许可的玻璃窗决策核心编译而来，
只做纯计算：stdin 收 Snapshot v1 JSON，stdout 出 plan.v1 JSON。
游戏内存读写全部由 WarpHook 通用原语完成，本模块不接触游戏进程。
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

from . import rules, settings

ADDON_ROOT = Path(__file__).resolve().parent.parent
ENGINE_EXE = ADDON_ROOT / 'native' / 'SmartPEngine.exe'

# 内部 detail -> Snapshot v1 SkillView
_DEF_NAME = {1: 'Guard', 2: 'Evade', 3: 'Counter'}


def _coin(coin):
    op = coin.get('op')
    # OPERATOR_TYPE: ADD=0, SUB=1, MUL=2
    return {'op': int(op) if isinstance(op, int) else 0,
            'power': int(coin.get('power') or 0)}


def _skill(skill, index):
    def_type = skill.get('def_type')
    name = 'Attack' if def_type in (0, 4, 5, None) else _DEF_NAME.get(def_type, 'Attack')
    tags = []
    if skill.get('prescript_marked'):
        tags.append('PrescriptMarked')
    return {
        'id': int(skill.get('id') or 0),
        'slotIndex': int(index),
        'tier': int(skill.get('tier') or 1),
        'defType': name,
        'sinAffinity': skill.get('sin') or '',
        'basePower': int(skill.get('power') or 0),
        'coins': [_coin(c) for c in skill.get('coins') or []],
        'canDuel': True,
        'usable': bool(skill.get('usable', True)),
        'targetFixed': False,
        'isDefenseSlot': bool(skill.get('is_defense_slot', False)),
        'tags': tags,
    }


def _slot(slot):
    available = []
    for i, skill in enumerate(slot.get('available') or []):
        available.append(_skill(skill, i))
    out = {
        'slotId': int(slot.get('slot_id') or 0),
        'ownerInstanceId': str(int(slot.get('owner_instance_id') or 0)),
        'ownerPersonalityId': int(slot.get('owner_unit_id') or 0),
        'isAlly': bool(slot.get('is_ally')),
        'speed': int(slot.get('speed') or 0),
        'availableSkills': available,
        'equippedDefenseSkillIndex': int(slot.get('equipped_defense_index', -1)),
        'currentTargetSlotIds': [int(t) for t in slot.get('targets') or []],
    }
    planned = slot.get('planned')
    if not out['isAlly'] and planned:
        out['enemyPlannedSkill'] = _skill(planned, 0)
    return out


def _unit(unit, ally_ids):
    unit_id = int(unit.get('unit_id') or 0)
    alive = not unit.get('dead')
    staggered = bool(unit.get('staggered'))
    panic = bool(unit.get('panic'))
    # 0.8.2 之前这里只排除死亡/混乱/恐慌，漏掉了 E.G.O 侵蚀、
    # 不可控和游戏自己的 IsActionable 判定。快照层现在给出完整的
    # can_act，这里直接沿用，避免引擎把不可行动单位当成能出招。
    can_act = bool(unit.get('can_act', alive and not staggered and not panic))
    return {
        'unitId': unit_id,
        'instanceId': str(int(unit.get('instance_id') or 0)),
        'personalityId': unit_id,
        'isAlly': unit_id in ally_ids,
        'isAssistance': False,
        'hp': int(unit.get('hp') or 0),
        'maxHp': int(unit.get('max_hp') or 0),
        'sp': int(unit.get('mp') or 0),
        'alive': alive,
        'staggered': staggered,
        'panic': panic,
        'canAct': can_act,
        'speed': int(unit.get('speed') or 0),
        'offenseLevel': int(unit.get('offense_level') or 0),
        'defenseLevel': int(unit.get('defense_level') or 0),
        'keywords': list(unit.get('keywords') or []),
        'buffs': list(unit.get('buffs') or []),
    }


def build_payload(snap):
    """把内部快照转成可直接交给引擎的 Snapshot v1 dict。"""
    ally_ids = {int(u.get('unit_id') or 0)
                for u in snap.get('units', []) if u.get('faction') == 0}
    my_slots = [_slot(s) for s in snap.get('slots', []) if s.get('is_ally')]
    enemy_slots = [_slot(s) for s in snap.get('slots', []) if not s.get('is_ally')]
    threat = {}
    for s in snap.get('slots', []):
        if s.get('is_ally'):
            continue
        targets = [int(t) for t in s.get('targets') or []]
        if targets:
            threat[int(s.get('slot_id') or 0)] = targets
    return {
        'round': int(snap.get('round') or 1),
        'encounterType': ('AbnormalityFocused'
                          if (snap.get('state') or {}).get('abnormality')
                          else 'Normal'),
        'isSchemaBuildMode': False,
        'hasThreatData': True,
        'hasBuffData': True,
        'hasAwakenData': True,
        'hasDeathPreventData': True,
        'units': [_unit(u, ally_ids) for u in snap.get('units', [])],
        'mySlots': my_slots,
        'enemySlots': enemy_slots,
        'threatIndex': threat,
    }


def decide(snap, mode='win', timeout=5.0):
    """调用本地引擎，返回解析后的 plan dict；失败返回 None。"""
    if not ENGINE_EXE.exists():
        return None
    payload = build_payload(snap)
    text = json.dumps(payload, ensure_ascii=False, separators=(',', ':'))
    argv = [str(ENGINE_EXE), mode]
    if rules.RULES_FILE.exists():
        argv += ['--rules', str(rules.RULES_FILE)]
    env = os.environ.copy()
    weights = settings.load()
    env['SMARTP_INDEX_TARGET_WEIGHT'] = str(
        float(weights.get('index_target_weight') or 8.0))
    env['SMARTP_MARKED_SKILL_WEIGHT'] = str(
        float(weights.get('marked_skill_weight') or 12.0))
    try:
        proc = subprocess.run(
            argv,
            input=text.encode('utf-8'),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
            env=env,
            creationflags=0x08000000,  # CREATE_NO_WINDOW
        )
    except Exception as exc:  # noqa: BLE001
        sys.stderr.write(f'[SmartP] engine spawn failed: {exc}\n')
        return None
    if proc.returncode != 0 or not proc.stdout:
        sys.stderr.write(
            '[SmartP] engine failed rc=%s: %s\n'
            % (proc.returncode, proc.stderr.decode('utf-8', 'replace')[:400]))
        return None
    try:
        return json.loads(proc.stdout.decode('utf-8', 'replace'))
    except Exception as exc:  # noqa: BLE001
        sys.stderr.write(f'[SmartP] engine output invalid: {exc}\n')
        return None
