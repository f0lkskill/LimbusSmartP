# -*- coding: utf-8 -*-
"""SmartP 写回：把一个 PLAN 落到游戏的指令选择上。

写回全部走 WarpHook 的本地句柄 Arena（``RUN_ARENA`` 在游戏主线程执行），
不写全局对象槽；对象一律按「类名 + 字段名」重新解析，跨命令只传字典下标，
不传裸指针。写回顺序照玻璃窗 apply.cpp：先守备后攻击、换招前先 DeSelect，
攻击/守备都显式指定目标。
"""
from __future__ import annotations

import time

from .snapshot import (
    A_CALL_INT,
    A_CONTAINER_GET,
    A_CONTAINER_LEN,
    A_DICT_ITER,
    A_FIELD_GET,
    A_INVOKE,
    A_OBJECT_VALID,
    A_STATIC,
    FACTION_ENEMY,
    FACTION_PLAYER,
    _run,
    read_action,
    read_target_ptrs,
)

ACTOR = 'SinActionModel_Player'
ACTOR_METHOD = f'{ACTOR}|{ACTOR}::'


def _log(kind, text):
    print(f'[SmartP:{kind}] {text}', flush=True)


_VERBOSE = False


def set_verbose(enabled):
    """开发调试开关：关闭时只保留必要的错误与 UI 日志。"""
    global _VERBOSE
    _VERBOSE = bool(enabled)


def _debug(kind, text):
    if _VERBOSE:
        _log(kind, text)


def _dict_records():
    """公共前缀：SinManager + 阵营字典（句柄 0/1）。"""
    return [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        (A_FIELD_GET, 0, 1, 0, 0, 'SinManager::_sinActionDictionary'),
    ]


def _invoke(target, out, text, ret=0):
    return (A_INVOKE, target, out, 0, int(ret), text)


def _resolve_player_action(action_index, base=0):
    """把阵营字典里 index 号 SinActionModel 解析到句柄 4（前缀 0..3）。"""
    if base == 0:
        recs = _dict_records()
    else:
        recs = []
    off = base
    recs += [
        (A_DICT_ITER, 1 + off, FACTION_PLAYER, 2 + off, 3 + off, ''),
        (A_CONTAINER_GET, 3 + off, action_index, 4 + off, 0, ''),
    ]
    return recs


def _apply_attack(host, slot, enemy_index, plan_action, timeout):
    """攻击技能：先取好 UnitSinModel / 目标，再 DeSelect、选择、指向目标。"""
    index = int(plan_action.get('index', -1))
    available = slot.get('available') or []
    if index < 0 or index >= len(available):
        return False, f'skill index {index} out of range'
    entry = available[index]
    source = entry.get('source')
    if source != 'current':
        return False, f'attack skill source={source!r} 不可写'

    unit_index = int(entry.get('source_index', -1))
    records = _dict_records()
    records += [
        (A_DICT_ITER, 1, FACTION_PLAYER, 2, 3, ''),
        (A_CONTAINER_GET, 3, slot['action_index'], 4, 0, ''),
        (A_FIELD_GET, 4, 8, 0, 0, 'SinActionModel::currentSinList'),
        (A_CONTAINER_GET, 8, unit_index, 9, 0, ''),
    ]
    if enemy_index is not None:
        records += [
            (A_DICT_ITER, 1, FACTION_ENEMY, 5, 6, ''),
            (A_CONTAINER_GET, 6, enemy_index, 7, 0, ''),
        ]
    if slot.get('equipped'):
        records.append(_invoke(
            4, 10, ACTOR_METHOD + 'UnEquipDefenseSin|i1|i0'))
    records.append(_invoke(4, 10, ACTOR_METHOD + 'DeSelectSin'))
    if enemy_index is not None:
        records.append(_invoke(
            4, 10, ACTOR_METHOD + 'SelectSin|h9|h7'))
    else:
        records.append(_invoke(
            4, 10, ACTOR_METHOD + 'SelectSin|h9'))

    values = _run(host, records, timeout=timeout)
    # DeSelect / Select 都走同一输出句柄，最后一次 invoke 成功才会留下非零值。
    if len(values) < 11 or values[9] == 0 or values[10] == 0:
        return False, (f'Arena 执行失败 len={len(values)} '
                       f'unit={values[9] if len(values) > 9 else "?"} '
                       f'select={values[10] if len(values) > 10 else "?"} '
                       f'unitsin={unit_index} target={plan_action.get("target")} '
                       f'kind={plan_action.get("kind")}')
    if enemy_index is not None and values[7] == 0:
        return False, '敌方目标对象解析失败'
    return values[10] != 0, ''


def _deselect(host, slot, timeout):
    records = _dict_records()
    records += [
        (A_DICT_ITER, 1, FACTION_PLAYER, 2, 3, ''),
        (A_CONTAINER_GET, 3, slot['action_index'], 4, 0, ''),
        _invoke(4, 5, ACTOR_METHOD + 'DeSelectSin'),
        _invoke(4, 6, ACTOR_METHOD + 'IsAlreadyEquipedDefense', ret=3),
    ]
    values = _run(host, records, timeout=timeout)
    if len(values) < 7 or not values[4]:
        return None
    return bool(values[6] & 0xFF)


def _apply_defense(host, slot, enemy_index, plan_action, equipped, timeout):
    records = _dict_records()
    records += [
        (A_DICT_ITER, 1, FACTION_PLAYER, 2, 3, ''),
        (A_CONTAINER_GET, 3, slot['action_index'], 4, 0, ''),
        _invoke(4, 12, ACTOR_METHOD + 'DeSelectSin'),
    ]
    if not equipped:
        records.append(_invoke(4, 10, ACTOR_METHOD + 'EquipDefenseSin'))
        records.append(_invoke(4, 11, ACTOR_METHOD + 'IsAlreadyEquipedDefense',
                               ret=3))
        records.append((A_FIELD_GET, 4, 8, 0, 0,
                        'SinActionModel::currentSinList'))
        records.append((A_CONTAINER_GET, 8, 0, 9, 0, ''))
    else:
        records.append((A_FIELD_GET, 4, 8, 0, 0,
                        'SinActionModel::currentSinList'))
        records.append((A_CONTAINER_GET, 8, 0, 9, 0, ''))
    if enemy_index is not None:
        records += [
            (A_DICT_ITER, 1, FACTION_ENEMY, 5, 6, ''),
            (A_CONTAINER_GET, 6, enemy_index, 7, 0, ''),
        ]
        records.append(_invoke(4, 10, ACTOR_METHOD + 'SelectSin|h9|h7'))
    else:
        records.append(_invoke(4, 10, ACTOR_METHOD + 'SelectSin|h9'))

    values = _run(host, records, timeout=timeout)
    if len(values) < 12 or values[9] == 0 or values[10] == 0:
        return False, (f'Arena 执行失败 len={len(values)} '
                       f'unit={values[9] if len(values) > 9 else "?"} '
                       f'select={values[10] if len(values) > 10 else "?"} '
                       f'equipped={values[11] if len(values) > 11 else "?"}')
    if not equipped and not (values[11] & 0xFF):
        return False, 'EquipDefenseSin 后仍未装备守备'
    if enemy_index is not None and values[7] == 0:
        return False, '敌方目标对象解析失败'
    return True, ''


_UI_SLOT_LIMIT = 12


def _sync_slot_ui(host, reveal=False, normal=False, timeout=15.0):
    """让指令槽 UI 重新读取当前选择（玻璃窗 SyncOperationSlotUI 的等价物）。

    ``NewOperationController._sinActionSlotList`` 的排序在命令之间会变化，
    无法跨命令用下标定位；所以在同一条 Arena 命令里重新读取全部 UI 槽，
    对每个槽用它自己持有的 action 重新 ``SetData``。Arena 的守卫句柄保证
    action/view 为空的槽不会被调用（空槽直接 SetData 会崩游戏）。

    ``reveal`` 为真时再对所有槽调 ``RevelEquipedDefEffect``，让刚装备的
    守备技能立刻显示防御图标。
    """
    records = [
        (A_STATIC, 0, 5, 0, 0, 'BattleUI.BattleUIRoot::_instance'),
        (A_FIELD_GET, 5, 6, 0, 0,
         'BattleUI.BattleUIRoot::_basicUIController'),
        (A_FIELD_GET, 6, 7, 0, 0,
         'BattleUI.UIRoot.BattleBasicUIController::_newOperationController'),
        (A_FIELD_GET, 7, 8, 0, 0,
         'BattleUI.Operation.NewOperationController::_sinActionSlotList'),
        (A_CONTAINER_LEN, 8, 9, 0, 0, ''),
    ]
    for idx in range(_UI_SLOT_LIMIT):
        records += [
            (A_CONTAINER_GET, 8, idx, 20, 0, ''),
            (A_FIELD_GET, 20, 21, 0, 0,
             'BattleUI.Operation.NewOperationSinActionSlot::_sinAction'),
            (A_FIELD_GET, 20, 22, 0, 0,
             'BattleUI.Operation.NewOperationSinActionSlot::_portraitSlot'),
            (A_FIELD_GET, 22, 23, 0, 0,
             'BattleUI.Operation.NewOperationPortraitSlot::_view'),
            # view 是否有效（空槽或未初始化的肖像槽会跳过 SetData）
            (A_OBJECT_VALID, 23, 48 + idx, 0, 0, ''),
            (A_INVOKE, 20, 36 + idx, 21, 0,
             'NewOperationSinActionSlot|'
             'BattleUI.Operation.NewOperationSinActionSlot::SetData'
             '|h21|h23|i0'),
            (A_FIELD_GET, 20, 25, 0, 0,
             'BattleUI.Operation.NewOperationSinActionSlot::_firstSinSlot'),
        ]
        if normal:
            records.append(
                (A_INVOKE, 20, 27, 21, 0,
                 'NewOperationSinActionSlot|'
                 'BattleUI.Operation.NewOperationSinActionSlot::UpdateStateForNormal|i0'))
        if reveal:
            records.append(
                (A_INVOKE, 25, 26, 25, 0,
                 'NewOperationSinSlot|'
                 'BattleUI.Operation.NewOperationSinSlot::RevelEquipedDefEffect'))
    values = _run(host, records, timeout=timeout)
    if not values or len(values) < 9:
        return False
    slot_len = int(values[9] or 0)
    called = sum(1 for i in range(_UI_SLOT_LIMIT)
                 if int(values[36 + i] or 0))
    view_ok = sum(1 for i in range(_UI_SLOT_LIMIT)
                  if int(values[48 + i] or 0))
    _log('ui', f'指令槽刷新：SetData {called}/{view_ok} 个有效槽'
               f'（列表共 {slot_len}，空槽 {max(0, slot_len - view_ok)}）')
    return bool(values[8]) and called > 0


def _refresh_ui_whole(host, timeout=6.0):
    """普通战兜底：让 NewOperationController 用当前行动列表整体刷新一次 UI。"""
    records = [
        (A_STATIC, 0, 5, 0, 0, 'BattleUI.BattleUIRoot::_instance'),
        (A_FIELD_GET, 5, 6, 0, 0,
         'BattleUI.BattleUIRoot::_basicUIController'),
        (A_FIELD_GET, 6, 7, 0, 0,
         'BattleUI.UIRoot.BattleBasicUIController::_newOperationController'),
        (A_FIELD_GET, 7, 8, 0, 0,
         'BattleUI.Operation.NewOperationController::_activeSinActionModelList'),
        _invoke(7, 9,
                'NewOperationController|'
                'BattleUI.Operation.NewOperationController::SetData|h8|i0'),
    ]
    values = _run(host, records, timeout=timeout)
    return bool(values and values[8] and values[9])


def _enemy_action_index(snap, target_slot_id):
    for slot in snap.get('slots', []):
        if slot.get('is_ally'):
            continue
        if int(slot.get('slot_id')) == int(target_slot_id):
            return int(slot.get('action_index'))
    return None


def _slot_by_id(snap, slot_id, ally=True):
    for slot in snap.get('slots', []):
        if bool(slot.get('is_ally')) == ally and int(
                slot.get('slot_id')) == int(slot_id):
            return slot
    return None


def owner_can_act(slot):
    """槽位所属单位能否行动；兼容没有 owner_can_act 的旧快照。"""
    if 'owner_can_act' in slot:
        return bool(slot['owner_can_act'])
    return not (slot.get('owner_dead') or slot.get('owner_staggered')
                or slot.get('owner_panic'))


def _recheck_applied(host, snap, plan):
    """轻量回调检查：一条 Arena 命令批量回读所有已写槽的当前选择。

    守备技能的 UnitSinModel id 可能与快照里的技能 id 不同（等级/替换），
    所以守备只要求「已选中」（select_id != 0），攻击才比对 id。
    """
    targets = []
    for action in (plan or {}).get('actions') or []:
        if action.get('kind') == 0:
            continue
        slot = _slot_by_id(snap, int(action.get('slot', -1)))
        if slot is None:
            continue
        index = int(action.get('index', -1))
        available = slot.get('available') or []
        if index < 0 or index >= len(available):
            continue
        entry = available[index]
        want = int(entry.get('id') or 0)
        is_defense = bool(action.get('defense')) or entry.get('source') == 'defense'
        targets.append((slot, action, is_defense, want))
    if not targets:
        return []
    records = _dict_records() + [
        (A_DICT_ITER, 1, FACTION_PLAYER, 2, 3, ''),
    ]
    layout = {}
    out_index = 20
    for slot, action, is_defense, want in targets:
        if out_index >= 60:
            break
        layout[out_index] = (slot, action, is_defense, want)
        records += [
            (A_CONTAINER_GET, 3, slot['action_index'], 4, 0, ''),
            (A_FIELD_GET, 4, 5, 0, 0, 'SinActionModel::currentSelectSin'),
            (A_FIELD_GET, 5, out_index, 0, 0, 'UnitSinModel::_skillId'),
        ]
        out_index += 1
    values = _run(host, records, timeout=8.0)
    if not values:
        return []
    bad = []
    for idx, (slot, action, is_defense, want) in layout.items():
        if idx >= len(values):
            continue
        got = int(values[idx] or 0) & 0xFFFFFFFF
        if is_defense:
            if got == 0:
                bad.append((slot, action, want, got))
        elif got != want:
            bad.append((slot, action, want, got))
    return bad


def _retry_action(host, snap, slot, action, timeout):
    """回调检查不通过时，把这一槽重新写一次。"""
    available = slot.get('available') or []
    index = int(action.get('index', -1))
    if index < 0 or index >= len(available):
        return False
    entry = available[index]
    if not owner_can_act(slot) or not entry.get('usable', True):
        return False
    target_slot = int(action.get('target', -1) or -1)
    focused = bool((snap.get('state') or {}).get('abnormality'))
    enemy_index = (_enemy_action_index(snap, target_slot)
                   if focused and target_slot >= 0 else None)
    use_defense = bool(action.get('defense')) or entry.get('source') == 'defense'
    try:
        equipped = bool(slot.get('equipped'))
        if use_defense:
            ok, _why = _apply_defense(host, slot, enemy_index, action,
                                      equipped, timeout)
        else:
            ok, _why = _apply_attack(host, slot, enemy_index, action, timeout)
        return bool(ok)
    except Exception:  # noqa: BLE001
        return False


def _refresh_native_targets(host, timeout=5.0):
    """普通战：先让游戏刷新原版配对，再覆盖目标。

    玻璃窗的注释：普通战如果不先 UpdateAllPlayerTargets，后面的显式目标
    会被原版配对重新换回默认敌人。
    """
    records = [
        (A_STATIC, 0, 0, 0, 0, 'SinManager::_instance'),
        _invoke(0, 1, 'SinManager|SinManager::GetInstancesInOrder', ret=2),
        _invoke(0, 2, 'SinManager|SinManager::UpdateAllPlayerTargets|h1'),
    ]
    values = _run(host, records, timeout=timeout)
    return bool(values and values[1])


def apply_plan(host, snap, plan, timeout=10.0):
    """把引擎 PLAN 写到游戏，返回统计 dict。

    PLAN 里的 ``slot`` 是快照 slotId，``index`` 是对应槽 availableSkills 的
    下标。写回前会重新确认技能 id，避免快照/滑窗错位时误选。
    """
    result = {'tried': 0, 'applied': 0, 'skipped': 0, 'failed': 0,
              'native': 0, 'errors': []}
    actions = list((plan or {}).get('actions') or [])
    if not (snap.get('state') or {}).get('abnormality'):
        if not _refresh_native_targets(host):
            _log('apply', '普通战：刷新原版配对失败')
    # 先写守备，再写攻击（与玻璃窗一致：同一目标上攻击箭头接走拼点）。
    order = [a for a in actions if a.get('defense')]
    order += [a for a in actions if not a.get('defense')]

    for action in order:
        slot_id = int(action.get('slot', -1))
        slot = _slot_by_id(snap, slot_id, ally=True)
        if slot is None:
            result['failed'] += 1
            result['errors'].append(f'slot {slot_id}: 快照里找不到')
            continue
        available = slot.get('available') or []
        if action.get('kind') == 0:
            result['native'] += 1
            # 完全接管模式：原版 P 已被阻止，空槽必须由我们自己补。
            # 不可行动的单位（死亡/混乱/恐慌/侵蚀/不可控/IsActionable=false）
            # 不填技能，游戏本来也不允许操作。
            if not owner_can_act(slot):
                continue
            cur = read_action(host, FACTION_PLAYER,
                              int(slot.get('action_index', -1))) or {}
            if int(cur.get('select_id') or 0):
                continue
            entry_index = None
            use_defense = False
            di = slot.get('equipped_defense_index')
            if di is not None and 0 <= int(di) < len(available):
                candidate = available[int(di)]
                if candidate.get('usable', True):
                    entry_index, use_defense = int(di), True
            if entry_index is None:
                for i, cand in enumerate(available):
                    if cand.get('is_defense_slot'):
                        continue
                    if cand.get('source') not in ('current', 'skill'):
                        continue
                    if not cand.get('usable', True):
                        continue
                    if int(cand.get('def_type', 0) or 0) in (0, 4, 5):
                        entry_index, use_defense = i, False
                        break
            if entry_index is None:
                result['errors'].append(f'slot {slot_id}: 无可用技能可补')
                continue
            entry = available[entry_index]
            result['tried'] += 1
            try:
                equipped = _deselect(host, slot, timeout)
                if equipped is None:
                    ok, why = False, 'DeSelectSin 执行失败'
                elif use_defense:
                    ok, why = _apply_defense(
                        host, slot, None, {}, equipped, timeout)
                    if ok and not equipped:
                        result['reveal'] = True
                else:
                    ok, why = _apply_attack(
                        host, slot, None, {'index': entry_index}, timeout)
            except Exception as exc:  # noqa: BLE001
                ok, why = False, repr(exc)
            if ok:
                result['applied'] += 1
                _debug('apply', f'slot {slot_id} -> {entry.get("id")} '
                               f'（原版空槽兜底）')
            else:
                result['failed'] += 1
                result['errors'].append(f'slot {slot_id}: 空槽兜底失败 {why}')
            continue
        # 引擎的 action.index 与我们的 available 顺序一致；再核对技能 id。
        index = int(action.get('index', -1))
        skill_id = int(action.get('skill', 0) or 0)
        if index < 0 or index >= len(available):
            result['failed'] += 1
            result['errors'].append(f'slot {slot_id}: index {index} 越界')
            continue
        entry = available[index]
        if skill_id and int(entry.get('id', 0)) != skill_id:
            result['failed'] += 1
            result['errors'].append(
                f'slot {slot_id}: 技能不一致 plan={skill_id} '
                f'snapshot={entry.get("id")}')
            continue
        # 不可行动的单位一律不写；侵蚀时守备技能 usable=False 也不写。
        if not owner_can_act(slot):
            result['skipped'] += 1
            continue
        if (bool(action.get('defense')) or entry.get('source') == 'defense') \
                and not entry.get('usable', True):
            result['failed'] += 1
            result['errors'].append(
                f'slot {slot_id}: 守备技能不可用（侵蚀/守备锁定）')
            continue

        target_slot = int(action.get('target', -1) or -1)
        focused = bool((snap.get('state') or {}).get('abnormality'))
        # 普通战：对象由原版配对决定，决策只决定技能（不写目标）。
        # 集中战：仍按决策指定目标。
        if focused:
            enemy_index = _enemy_action_index(snap, target_slot) \
                if target_slot >= 0 else None
            if target_slot >= 0 and enemy_index is None:
                result['failed'] += 1
                result['errors'].append(
                    f'slot {slot_id}: 目标槽 {target_slot} 不存在')
                continue
        else:
            enemy_index = None

        result['tried'] += 1
        use_defense = bool(action.get('defense')) or entry.get('source') == 'defense'
        # 当前选择已经就是目标值时不必重写，避免无谓的 SelectSin 失败和错误日志。
        cur = read_action(host, FACTION_PLAYER,
                          int(slot.get('action_index', -1))) or {}
        if use_defense:
            if bool(cur.get('equipped')) and int(cur.get('select_id') or 0):
                result['skipped'] += 1
                result['tried'] -= 1
                continue
        elif int(cur.get('select_id') or 0) == int(entry.get('id') or 0):
            result['skipped'] += 1
            result['tried'] -= 1
            continue
        need_reveal = False
        try:
            if use_defense:
                equipped = bool(slot.get('equipped'))
                ok, why = _apply_defense(
                    host, slot, enemy_index, action, equipped, timeout)
                if ok and not equipped:
                    need_reveal = True
            else:
                ok, why = _apply_attack(
                    host, slot, enemy_index, action, timeout)
        except Exception as exc:  # noqa: BLE001
            ok, why = False, repr(exc)
        if ok:
            result['applied'] += 1
            result['reveal'] = bool(result.get('reveal') or need_reveal)
            _debug('apply', f'slot {slot_id} -> {entry.get("id")} '
                            f'target={target_slot} defense={use_defense}')
        else:
            result['failed'] += 1
            result['errors'].append(f'slot {slot_id}: {why}')
            _log('apply', f'slot {slot_id} 写回失败：{why}')

    # 写回完成后先刷新一次 UI，再做回调检查（全部跳过时也要刷新，否则 UI 停在旧画面）。
    if result['applied'] or result['skipped']:
        def _flush_ui():
            normal = not (snap.get('state') or {}).get('abnormality')
            try:
                ok = _sync_slot_ui(host, reveal=bool(result.get('reveal')),
                                   normal=normal)
            except Exception as exc:  # noqa: BLE001
                ok = False
                _log('ui', f'刷新指令槽 UI 异常：{exc!r}')
            result['ui_synced'] = ok
            _log('ui', f'刷新指令槽 UI {"成功" if ok else "失败"}')
            if normal:
                try:
                    whole = _refresh_ui_whole(host)
                except Exception as exc:  # noqa: BLE001
                    whole = False
                    _log('ui', f'普通战整体刷新异常：{exc!r}')
                _log('ui', f'普通战整体刷新 {"成功" if whole else "失败"}')

        _flush_ui()
        if not (snap.get('state') or {}).get('abnormality'):
            # 普通战 UI 会在下一帧按内部数据重建，稍等再刷一次，避免被立刻覆盖。
            time.sleep(0.12)
            _flush_ui()
        bad = _recheck_applied(host, snap, plan)
        if bad:
            _log('check', '回调检查未生效：' + ', '.join(
                f'slot {s.get("slot_id")} {got}->{want}'
                for s, _a, want, got in bad))
            _log('check', f'回调检查：{len(bad)} 槽未生效，重试一次')
            for slot, action, _want, _got in bad:
                _retry_action(host, snap, slot, action, timeout)
            bad = _recheck_applied(host, snap, plan)
            _flush_ui()
        result['recheck_failed'] = len(bad)
        if bad:
            result['errors'].append(
                '回调检查仍有槽未生效：' +
                ','.join(str(s.get('slot_id')) for s, _a, _w, _g in bad))
    return result


def verify(host, snap, plan, timeout=8.0):
    """写回后回读：确认 select_id；集中战才校验目标。返回 (ok, details)。"""
    details = []
    ok = True
    focused = bool((snap.get('state') or {}).get('abnormality'))
    for action in (plan or {}).get('actions') or []:
        if action.get('kind') == 0:
            continue
        slot = _slot_by_id(snap, int(action.get('slot', -1)))
        if slot is None:
            continue
        index = int(action.get('index', -1))
        available = slot.get('available') or []
        if index < 0 or index >= len(available):
            continue
        entry = available[index]
        want = int(entry.get('id') or 0)
        is_defense = bool(action.get('defense')) or entry.get('source') == 'defense'
        cur = None
        for _ in range(3):
            cur = read_action(host, FACTION_PLAYER,
                              int(slot['action_index']))
            if cur:
                break
            time.sleep(0.15)
        got = int((cur or {}).get('select_id') or 0)
        target_want = int(action.get('target', -1) or -1)
        targets = []
        if target_want >= 0 and cur:
            ptr_to_slot = {s.get('action_ptr'): int(s.get('slot_id'))
                           for s in snap.get('slots', []) if not s.get('is_ally')}
            ptrs = read_target_ptrs(
                host, FACTION_PLAYER, int(slot['action_index']))
            for ptr in ptrs:
                sid = ptr_to_slot.get(ptr)
                if sid and sid not in targets:
                    targets.append(sid)
        line = (f'slot {slot.get("slot_id")}: want={want} got={got} '
                f'target_want={target_want} target_got={targets}')
        details.append(line)
        if is_defense:
            # 守备只看「已选中」：实际 UnitSinModel 的 id 可能与快照技能 id
            # 不一致（等级/替换），这不是写回失败。
            if got == 0:
                ok = False
        elif got != want:
            ok = False
        # 目标由原版配对决定（普通战不写目标），只有集中战校验 target。
        if focused and target_want >= 0 and target_want not in targets:
            ok = False
    return ok, details
