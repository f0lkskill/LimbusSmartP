# -*- coding: utf-8 -*-
"""SmartP 可调参数（与规则开关分开存放）。"""
from __future__ import annotations

import json
from pathlib import Path

ADDON_ROOT = Path(__file__).resolve().parent.parent
SETTINGS_FILE = ADDON_ROOT / 'settings.json'

DEFAULTS = {
    'index_target_weight': 6.0,   # 食指指令目标权重；空闲拼点固定 +6
    'marked_skill_weight': 8.0,  # 带指令标记的技能权重；默认高于指令目标
    'auto_battle': False,         # 自动战斗：回合开始自动按 P 并回车
}


def load() -> dict:
    values = dict(DEFAULTS)
    try:
        raw = json.loads(SETTINGS_FILE.read_text(encoding='utf-8'))
    except Exception:
        return values
    if not isinstance(raw, dict):
        return values
    for key in ('index_target_weight', 'marked_skill_weight'):
        value = raw.get(key)
        if isinstance(value, (int, float)) and 0.0 < float(value) < 100.0:
            values[key] = float(value)
    if isinstance(raw.get('auto_battle'), bool):
        values['auto_battle'] = raw['auto_battle']
    return values


def save(values: dict) -> None:
    current = load()
    changed = False
    for key in ('index_target_weight', 'marked_skill_weight'):
        value = (values or {}).get(key)
        if isinstance(value, (int, float)) and 0.0 < float(value) < 100.0:
            current[key] = float(value)
            changed = True
    if isinstance((values or {}).get('auto_battle'), bool):
        current['auto_battle'] = values['auto_battle']
        changed = True
    if changed:
        SETTINGS_FILE.write_text(
            json.dumps(current, ensure_ascii=False, indent=2), encoding='utf-8')
