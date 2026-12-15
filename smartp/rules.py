# -*- coding: utf-8 -*-
"""SmartP 规则清单与开关持久化。

清单与 C++ 引擎 builtin_rules 一一对应（id 必须完全一致），
只用来在设置面板展示、保存开关。引擎启动时通过 ``--rules`` 读同一份 JSON。
"""
from __future__ import annotations

import json
from pathlib import Path

ADDON_ROOT = Path(__file__).resolve().parent.parent
RULES_FILE = ADDON_ROOT / 'rules.json'

# group 顺序决定面板分组顺序
GROUPS = (
    ('Core', '核心', '决定一个槽位最基本的取舍顺序。'),
    ('Team', '队伍', '按队伍/机制整体生效，需要状态数据。'),
    ('Identity', '人格', '特定人格的专属出招逻辑。'),
    ('General', '通用', '可选的通用兜底策略。'),
)

# id, 名称, 说明, 分组, 默认启用, 依赖
RULES = (
    # ---- 核心 ----
    ('core.clash_first', '拼点优先',
     '优先用胜率较高的攻击技能接拼点。', 'Core', True, ''),
    ('core.steal', '单方面攻击',
     '拼点胜算低且能承受来袭伤害时，改用单方面攻击。', 'Core', True,
     '敌方意图'),
    ('core.guard_gate', '高危守备',
     '拼点胜算低且来袭伤害较高时，改用守备。', 'Core', True, ''),

    # ---- 队伍 ----
    ('team.middle_all_counter', '中指｜嫉妒共鸣转大',
     '多槽或混编能凑 6+ 嫉妒完全共鸣且触发中指反击转大时，自动协同凑共鸣。',
     'Team', True, ''),
    ('team.charge_s3_gate', '三技能充能限制',
     '驯鹿以实玛利、W 公司堂吉诃德充能不足时禁用三技能。', 'Team', True,
     '状态数据'),
    ('team.sinking_deluge_gate', '李箱｜沉沦泛滥',
     '目标沉沦强度低于 10 时保留沉沦泛滥。', 'Team', True, '状态数据'),
    ('team.tremor_no_empty_burst', '震颤引爆',
     '目标无震颤时禁用带震颤引爆的三技能。', 'Team', False, '状态数据'),
    ('team.rupture_count', '破裂｜保层',
     '按命中顺序预测破裂层数，预计归零时换技或守备。', 'Team', False,
     '目标破裂层数'),
    ('team.sinking_count', '沉沦｜保层',
     '按命中顺序预测沉沦层数，预计归零时换技或守备。', 'Team', False,
     '目标沉沦层数'),

    # ---- 人格 ----
    ('id.faust_10212_s3_2', '卯魁首浮士德｜援护守备',
     '天究星刀达 10 层、本槽无三技且能援护友方时使用守备。', 'Identity', True,
     '状态数据'),
    ('id.don_10315', '黑派堂吉诃德｜加护反击',
     '漆黑之神加护达 100 层且本槽无三技时，以反击触发强化三技。', 'Identity',
     True, '状态数据'),
    ('id.heathcliff_10710_dullahan', '狂猎希斯克利夫｜乘骑反击',
     '未乘骑时反击上马；乘骑时理智达 15 且无三技则用强化反击。', 'Identity',
     True, '状态数据'),
    ('id.heishou_stance', '黑兽｜支系姿态',
     '缺少支系姿态且本槽无三技时使用守备。', 'Identity', True, '状态数据'),
    ('id.meursault_10512', '拇指默尔索｜首回合装填',
     '首回合本槽无三技时，以反击装填猛虎标弹。', 'Identity', False, ''),
    ('id.rodion_10902', '黑云罗佳｜呼吸反击',
     '呼吸强度达 5、本槽无三技且受到攻击时，以反击触发三技。', 'Identity',
     True, '状态数据'),
    ('id.honglu_10613', '鸿园鸿璐｜援护防御',
     '保留黑兽援护防御，禁用鸿璐的守备。', 'Identity', False, ''),
    ('id.lcd_10815', 'LCD 以实玛利｜守备反击',
     '迅捷达 3 且受到攻击时使用守备，拼点落败后触发骨断。', 'Identity',
     True, '状态数据'),
    ('id.spider_blade', '蜘蛛巢之刃｜天杀与残影',
     '场上有存活蜘蛛巢友方时按残像步触发天杀；余槽优先空间斩-残与残影。',
     'Identity', True, '蜘蛛巢友方或残影'),
    ('id.wedge_combo', '楔子事务所｜连携与转技',
     '堂吉诃德与辛克莱优先同色共鸣连携，敌方 4 层楔印时闪避转强化技。',
     'Identity', True, '状态与罪孽属性'),
    ('id.haute_couture', '黑红派｜援护与启动',
     '黑派鸿璐援护续层；红派辛克莱守备拉满脉冲与变身；李箱诱发违规。',
     'Identity', True, '状态与敌方意图'),
    ('id.ding_cards', '定事务所｜对色组札',
     '最左槽优先使用同色普攻，缺色时按设置选用同色 E.G.O 或反击。',
     'Identity', True, '组札与可用技能'),
    ('id.thumb_overheat', '拇指默尔索｜过热反击',
     '过热且基础攻击拼点劣势时，对同一目标使用可拼点反击。', 'Identity',
     True, '状态和敌方意图'),
    ('id.thumb_hunt', '蜘蛛巢拇指｜狩猎拼点',
     '罗佳与狩猎目标拼点；希斯克利夫对决斗高潮达 5 层的目标使用三技。',
     'Identity', True, '标记与可接拼点'),
    ('id.index_prescript', '食指｜指令与解放',
     '根据指令选择技能和目标，李箱与堂吉诃德可设解放优先级。', 'Identity',
     True, '指令与技能印记'),
    ('id.defense_setup', '守备启动｜装填与姿态',
     '装填或切换姿态时，每人每回合最多使用一个槽。', 'Identity', True,
     '弹药或姿态'),

    # ---- 通用 ----
    ('gen.def_bailout', '低胜率守备',
     '拼点胜率偏低时改用守备（偏保守，默认关闭）。', 'General', False, ''),
    ('gen.defense_s3', '守备转三技',
     '本槽无可用普通三技且满足转技条件时，使用对应守备。', 'General', True,
     '状态数据'),
    ('gen.solo_evade', '单通｜闪避与生存',
     '单通闪避槽连闪与红币双指；蜘蛛巢之刃单通残像步连闪；拇指父辈优先拼点。',
     'General', True, '敌方意图'),
)

RULE_IDS = {rule[0] for rule in RULES}
DEFAULTS = {rule[0]: bool(rule[4]) for rule in RULES}


def load() -> dict:
    """读取已保存的开关；缺省用 RULES 的默认值。"""
    values = dict(DEFAULTS)
    try:
        raw = json.loads(RULES_FILE.read_text(encoding='utf-8'))
    except Exception:
        return values
    if not isinstance(raw, dict):
        return values
    for rule_id, enabled in raw.items():
        if rule_id in RULE_IDS and isinstance(enabled, bool):
            values[rule_id] = enabled
    return values


def save(values: dict) -> None:
    """只保存已知规则，避免脏键写进文件。"""
    clean = {k: bool(v) for k, v in (values or {}).items() if k in RULE_IDS}
    RULES_FILE.write_text(
        json.dumps(clean, ensure_ascii=False, indent=2), encoding='utf-8')


def states(values: dict | None = None) -> list[dict]:
    """面板展示用：按分组展开每条规则。"""
    current = load() if values is None else values
    out = []
    for rule_id, name, desc, group, default, dependency in RULES:
        out.append({
            'id': rule_id,
            'name': name,
            'desc': desc,
            'group': group,
            'default': bool(default),
            'dependency': dependency,
            'enabled': bool(current.get(rule_id, default)),
        })
    return out


def groups() -> list[dict]:
    return [{'id': gid, 'name': name, 'desc': desc}
            for gid, name, desc in GROUPS]
