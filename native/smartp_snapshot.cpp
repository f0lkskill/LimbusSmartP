/* smartp_snapshot.cpp —— snapshot.py 的 C++ 移植。
 *
 * 只负责「构造 Arena 记录 + 解释句柄」，所有类/字段名与 Python 版保持完全
 * 一致，方便两边对照排查。
 */
#include "smartp_snapshot.h"
#include "smartp_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <utility>

namespace smartp {

namespace {

struct SmartPBuffKeyword {
    uint32_t id;
    const char *name;
};

#include "generated/buff_keywords.inc"

std::string BuffName(uint32_t id) {
    const SmartPBuffKeyword *begin = kSmartPBuffKeywords;
    const SmartPBuffKeyword *end = begin + kSmartPBuffKeywordCount;
    const SmartPBuffKeyword *it = std::lower_bound(
        begin, end, id,
        [](const SmartPBuffKeyword &entry, uint32_t value) {
            return entry.id < value;
        });
    if (it != end && it->id == id)
        return it->name;
    return std::string();
}

const char *SinName(int attr) {
    static const char *kNames[] = {"WRATH", "LUST", "SLOTH", "GLUTTONY",
                                   "GLOOM", "PRIDE", "ENVY"};
    if (attr >= 0 && attr < 7)
        return kNames[attr];
    return "";
}

}  // namespace

bool ReadBattleState(Arena &arena, BattleState &out) {
    arena.reset();
    arena.add(WARP_PLUGIN_ARENA_STATIC, 0, 0, 0, 0,
              "StageController::_instance");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 0, 1, 0, 0,
              "StageController::_phase");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 0, 2, 0, 0,
              "StageController::_isAllowedPlayerAction");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 0, 3, 0, 0,
              "StageController::_currentRound");
    arena.add(WARP_PLUGIN_ARENA_INVOKE, 0, 4, 0, 3,
              "StageController|StageController::IsAbnormalityBattle");
    arena.add(WARP_PLUGIN_ARENA_CALL_INT, 0, 5, 0, 0,
              "StageController|StageController::IsAbnormalityBattle");
    if (!arena.run() || arena.h(0) == 0)
        return false;

    out = BattleState();
    out.stage = arena.h(0);
    out.phase = (int)low32(arena.h(1));
    out.allowed = (int)low32(arena.h(2));
    out.round = (int)(decode_obscured(arena.h(3)) & 0x7FFFFFFFu);
    if (out.round <= 0)
        out.round = 1;
    out.abnormality_raw = (int)(arena.h(4) != 0);
    out.abnormality_callint = (int)low32(arena.h(5));
    out.abnormality = out.abnormality_raw != 0;
    out.active = out.phase == kCommandPhase && out.allowed != 0;
    if (out.active) {
        arena.reset();
        arena.add(WARP_PLUGIN_ARENA_STATIC, 0, 0, 0, 0,
                  "SinManager::_instance");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 0, 1, 0, 0,
                  "SinManager::_sortingSinActionList");
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_LEN, 1, 2, 0, 0, "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 0, 3, 0, 0,
                  "SinManager::_battleObjectManager");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 3, 4, 0, 0,
                  "BattleObjectManager::_unitList");
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_LEN, 4, 5, 0, 0, "");
        if (arena.run()) {
            out.sin_manager = arena.h(0);
            out.slot_count = (int)low32(arena.h(2));
            out.battle_manager = arena.h(3);
            out.unit_count = (int)low32(arena.h(5));
        }
    }
    return true;
}

namespace {

int FactionActionsLen(Arena &arena, int faction) {
    arena.reset();
    arena.add(WARP_PLUGIN_ARENA_STATIC, 0, 0, 0, 0, "SinManager::_instance");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 0, 1, 0, 0,
              "SinManager::_sinActionDictionary");
    arena.add(WARP_PLUGIN_ARENA_DICT_ITER, 1, (uint32_t)faction, 2, 3, "");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_LEN, 3, 4, 0, 0, "");
    if (!arena.run() || arena.h(3) == 0)
        return 0;
    return (int)low32(arena.h(4));
}

void AddDictPrefix(Arena &arena, int faction) {
    arena.reset();
    arena.add(WARP_PLUGIN_ARENA_STATIC, 0, 0, 0, 0, "SinManager::_instance");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 0, 1, 0, 0,
              "SinManager::_sinActionDictionary");
    arena.add(WARP_PLUGIN_ARENA_DICT_ITER, 1, (uint32_t)faction, 2, 3, "");
}

std::vector<ActionInfo> ReadActionChunk(Arena &arena, int faction,
                                        const std::vector<int> &indexes) {
    AddDictPrefix(arena, faction);
    std::map<int, int> layout;
    /* 句柄 4-16 是临时对象；每个 action 占 15 个输出句柄，
     * 3 个一批是 17 + 45 = 62，仍在 64 个句柄限制内。 */
    int base = 17;
    for (int ai : indexes) {
        layout[ai] = base;
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3, (uint32_t)ai, 4, 0, "");
        arena.add(WARP_PLUGIN_ARENA_COPY, 4, (uint32_t)base, 0, 0, "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 5, 0, 0,
                  "SinActionModel::_unitModel");
        arena.add(WARP_PLUGIN_ARENA_COPY, 5, (uint32_t)(base + 1), 0, 0, "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 6, 0, 0,
                  "SinActionModel::currentSelectSin");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 6, (uint32_t)(base + 2), 0, 0,
                  "UnitSinModel::_skillId");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 7, 0, 0,
                  "SinActionModel::_keptDefenseSin");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 7, (uint32_t)(base + 3), 0, 0,
                  "UnitSinModel::_skillId");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 8, 0, 0,
                  "SinActionModel::_actionSlot");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 8, (uint32_t)(base + 4), 0, 0,
                  "ActionSlotModel::_idx");
        arena.add(WARP_PLUGIN_ARENA_CALL_INT, 4, (uint32_t)(base + 5), 0, 0,
                  "SinActionModel|SinActionModel::GetCurrentSpeed");
        arena.add(WARP_PLUGIN_ARENA_CALL_INT, 4, (uint32_t)(base + 6), 0, 0,
                  "SinActionModel_Player|"
                  "SinActionModel_Player::IsAlreadyEquipedDefense");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 9, 0, 0,
                  "SinActionModel::currentSinList");
        for (int j = 0; j < 8; j++) {
            arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 9, (uint32_t)j, 16, 0,
                      "");
            arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 16,
                      (uint32_t)(base + 7 + j), 0, 0,
                      "UnitSinModel::_skillId");
        }
        base += 15;
    }
    std::vector<ActionInfo> out;
    if (!arena.run() || arena.h(3) == 0)
        return out;
    for (int ai : indexes) {
        int b = layout[ai];
        ActionInfo info;
        info.faction = faction;
        info.index = ai;
        info.action = arena.h(b);
        info.unit = arena.h(b + 1);
        SinInfo select = sin_info(arena.h(b + 2));
        info.select_id = select.id;
        info.select_option = select.option;
        SinInfo kept = sin_info(arena.h(b + 3));
        info.kept_defense_id = kept.id;
        info.kept_defense_option = kept.option;
        info.kept_defense_ptr = 0;
        for (int j = 0; j < 8; j++) {
            SinInfo sin = sin_info(arena.h(b + 7 + j));
            ActionInfo::CurrentSin entry;
            entry.id = sin.id;
            entry.option = sin.option;
            entry.ptr = 0;
            entry.list_index = j;
            info.current_sins.push_back(entry);
        }
        int slot_index = (int)(low32(arena.h(b + 4)) & 0x7FFFFFFFu);
        if (slot_index > 63)
            slot_index = 0;
        info.slot_index = slot_index;
        int raw_speed = (int)arena.h(b + 5);
        info.speed = (raw_speed >= 1000) ? (raw_speed / 1000) : raw_speed;
        info.equipped = low32(arena.h(b + 6)) != 0;
        /* CheckEquipDefense 返回值不稳定且每槽都要一次 INVOKE，已不再调用；
         * 默认允许守备，真正写回时 ApplyPlan 还会再做一次校验。 */
        info.can_equip_defense = true;
        out.push_back(std::move(info));
    }
    return out;
}

}  // namespace

std::vector<ActionInfo> ReadActions(Arena &arena, int faction, int limit) {
    int count = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        count = FactionActionsLen(arena, faction);
        if (count)
            break;
    }
    int total = std::min(count, limit);
    std::vector<ActionInfo> out;
    for (int start = 0; start < total; start += 3) {
        std::vector<int> indexes;
        for (int i = start; i < std::min(start + 3, total); i++)
            indexes.push_back(i);
        std::vector<ActionInfo> chunk = ReadActionChunk(arena, faction, indexes);
        out.insert(out.end(), chunk.begin(), chunk.end());
    }
    return out;
}

bool ReadAction(Arena &arena, int faction, int index, ActionInfo &out) {
    AddDictPrefix(arena, faction);
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3, (uint32_t)index, 4, 0, "");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 5, 0, 0,
              "SinActionModel::_unitModel");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 6, 0, 0,
              "SinActionModel::currentSelectSin");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 6, 7, 0, 0,
              "UnitSinModel::_skillId");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 8, 0, 0,
              "SinActionModel::currentSinList");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_LEN, 8, 9, 0, 0, "");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 10, 0, 0,
              "SinActionModel::_keptDefenseSin");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 10, 11, 0, 0,
              "UnitSinModel::_skillId");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 12, 0, 0,
              "SinActionModel::_actionSlot");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 12, 13, 0, 0,
              "ActionSlotModel::_idx");
    arena.add(WARP_PLUGIN_ARENA_CALL_INT, 4, 14, 0, 0,
              "SinActionModel|SinActionModel::GetCurrentSpeed");
    arena.add(WARP_PLUGIN_ARENA_CALL_INT, 4, 31, 0, 0,
              "SinActionModel_Player|"
              "SinActionModel_Player::IsAlreadyEquipedDefense");
    for (int j = 0; j < 8; j++) {
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 8, (uint32_t)j,
                  (uint32_t)(15 + j), 0, "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, (uint32_t)(15 + j),
                  (uint32_t)(23 + j), 0, 0, "UnitSinModel::_skillId");
    }
    if (!arena.run() || arena.h(4) == 0 || arena.h(5) == 0)
        return false;

    out = ActionInfo();
    out.faction = faction;
    out.index = index;
    out.action = arena.h(4);
    out.unit = arena.h(5);
    SinInfo select = sin_info(arena.h(7));
    out.select_id = select.id;
    out.select_option = select.option;
    SinInfo kept = sin_info(arena.h(11));
    out.kept_defense_id = kept.id;
    out.kept_defense_option = kept.option;
    out.kept_defense_ptr = arena.h(10);
    int slot_index = (int)(low32(arena.h(13)) & 0x7FFFFFFFu);
    if (slot_index > 63)
        return false;
    out.slot_index = slot_index;
    int raw_speed = (int)arena.h(14);
    out.speed = (raw_speed >= 1000) ? (raw_speed / 1000) : raw_speed;
    out.equipped = low32(arena.h(31)) != 0;
    out.can_equip_defense = true;
    for (int j = 0; j < 8; j++) {
        SinInfo sin = sin_info(arena.h(23 + j));
        ActionInfo::CurrentSin entry;
        entry.id = sin.id;
        entry.option = sin.option;
        entry.ptr = (uint32_t)(arena.h(15 + j) & 0xFFFFFFFFu);
        entry.list_index = j;
        out.current_sins.push_back(entry);
    }
    return true;
}

std::vector<uint64_t> ReadTargetPtrs(Arena &arena, int faction, int index,
                                     int limit) {
    AddDictPrefix(arena, faction);
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3, (uint32_t)index, 4, 0, "");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 5, 0, 0,
              "SinActionModel::_currentBattleAction");
    arena.add(WARP_PLUGIN_ARENA_CALL_REF, 5, 6, 0, 0,
              "BattleActionModel|BattleActionModel::GetTargetSinActionList");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_LEN, 6, 7, 0, 0, "");
    for (int j = 0; j < limit; j++)
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 6, (uint32_t)j,
                  (uint32_t)(8 + j), 0, "");
    std::vector<uint64_t> out;
    if (!arena.run() || arena.h(6) == 0)
        return out;
    int count = (int)low32(arena.h(7));
    for (int j = 0; j < std::min(count, limit); j++) {
        uint64_t ptr = arena.h(8 + j);
        if (ptr)
            out.push_back(ptr);
    }
    return out;
}

namespace {

struct UnitCall {
    const char *name;
    const char *method;
};

/* 每回合都可能变化的字段。instance_id 同时用于校验静态缓存是否仍属同一单位。 */
const UnitCall kUnitDynamicCalls[] = {
    {"instance_id", "get_InstanceID"},
    {"hp", "get_Hp"},
    {"max_hp", "get_MaxHp"},
    {"mp", "get_Mp"},
    {"dead", "IsDead"},
    {"staggered", "IsBreak"},
    {"panic", "IsPanic"},
    {"speed", "GetIntegerOfOverwritedSpeed"},
    {"eroded_turn", "IsErodedThisTurn"},
    {"eroded_or_panic", "IsErodedOrPanicThisTurn"},
    {"erosion", "IsErosion"},
    {"ego_erosion", "IsEgoErosion"},
    {"uncontrollable", "IsUncontrollable"},
    {"actionable", "IsActionable"},
    {"alive_on_field", "IsAliveOnBattleField"},
};

constexpr int kUnitDynamicCount =
    (int)(sizeof(kUnitDynamicCalls) / sizeof(kUnitDynamicCalls[0]));

/* 一场战斗内不会变化的字段：只读一次，之后按单位指针命中缓存。 */
const UnitCall kUnitStaticCalls[] = {
    {"unit_id", "GetUnitID"},
    {"origin_speed", "GetIntegerOfOriginSpeed"},
    {"faction", "get_Faction"},
    {"level", "GetLevel"},
};

constexpr int kUnitStaticCount =
    (int)(sizeof(kUnitStaticCalls) / sizeof(kUnitStaticCalls[0]));

const struct {
    int value;
    const char *name;
} kUnitKeywords[] = {
    {10026, "MIDDLE_FINGER"},     {10068, "SPIDER_HOUSE"},
    {119, "SPIDER_HOUSE_FATHER"}, {120, "SPIDER_HOUSE_DISCIPLE"},
    {10085, "SPIDER_HOUSE_CANCELED"}, {10091, "LE_NOIR"},
};

constexpr int kUnitKeywordCount =
    (int)(sizeof(kUnitKeywords) / sizeof(kUnitKeywords[0]));

void DeriveActionState(Unit &unit) {
    bool dead = unit.dead != 0;
    /* IsAliveOnBattleField 是权威存活状态；IsDead 仅作回退。冲突时以 IsDead 为准。 */
    bool alive = (unit.alive_on_field != 0) || !dead;
    if (dead)
        alive = false;
    bool eroded = (unit.eroded_turn != 0) || (unit.eroded_or_panic != 0) ||
                  (unit.erosion != 0) || (unit.ego_erosion != 0);
    bool uncontrollable = unit.uncontrollable != 0;
    bool actionable = unit.actionable != 0;
    unit.alive = alive;
    unit.eroded = eroded;
    unit.controllable = !uncontrollable;
    unit.can_act = alive && !dead && unit.staggered == 0 && unit.panic == 0 &&
                   !eroded && !uncontrollable && actionable;
}

bool ReadUnitDynamic(Arena &arena, int faction, int action_index, Unit &unit) {
    AddDictPrefix(arena, faction);
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3, (uint32_t)action_index, 4, 0,
              "");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 5, 0, 0,
              "SinActionModel::_unitModel");
    for (int i = 0; i < kUnitDynamicCount; i++) {
        char text[248];
        std::snprintf(text, sizeof(text), "BattleUnitModel|BattleUnitModel::%s",
                      kUnitDynamicCalls[i].method);
        arena.add(WARP_PLUGIN_ARENA_CALL_INT, 5, (uint32_t)(6 + i), 0, 0, text);
    }
    if (!arena.run() || arena.h(5) == 0)
        return false;

    unit = Unit();
    unit.ptr = arena.h(5);
    unit.faction = faction;
    for (int i = 0; i < kUnitDynamicCount; i++) {
        const char *name = kUnitDynamicCalls[i].name;
        uint64_t raw = arena.h(6 + i);
        if (std::strcmp(name, "speed") == 0) {
            unit.speed = signed32(raw);
        } else if (std::strcmp(name, "origin_speed") == 0) {
            unit.origin_speed = signed32(raw);
        } else {
            int32_t value = (int32_t)low32(raw);
            if (std::strcmp(name, "instance_id") == 0)
                unit.instance_id = value;
            else if (std::strcmp(name, "hp") == 0)
                unit.hp = value;
            else if (std::strcmp(name, "max_hp") == 0)
                unit.max_hp = value;
            else if (std::strcmp(name, "mp") == 0)
                unit.mp = value;
            else if (std::strcmp(name, "dead") == 0)
                unit.dead = value;
            else if (std::strcmp(name, "staggered") == 0)
                unit.staggered = value;
            else if (std::strcmp(name, "panic") == 0)
                unit.panic = value;
            else if (std::strcmp(name, "eroded_turn") == 0)
                unit.eroded_turn = value;
            else if (std::strcmp(name, "eroded_or_panic") == 0)
                unit.eroded_or_panic = value;
            else if (std::strcmp(name, "erosion") == 0)
                unit.erosion = value;
            else if (std::strcmp(name, "ego_erosion") == 0)
                unit.ego_erosion = value;
            else if (std::strcmp(name, "uncontrollable") == 0)
                unit.uncontrollable = value;
            else if (std::strcmp(name, "actionable") == 0)
                unit.actionable = value;
            else if (std::strcmp(name, "alive_on_field") == 0)
                unit.alive_on_field = value;
        }
    }
    return true;
}

bool ReadUnitStatic(Arena &arena, int faction, int action_index,
                    UnitStatic &out) {
    AddDictPrefix(arena, faction);
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3, (uint32_t)action_index, 4, 0,
              "");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 5, 0, 0,
              "SinActionModel::_unitModel");
    for (int i = 0; i < kUnitStaticCount; i++) {
        char text[248];
        std::snprintf(text, sizeof(text), "BattleUnitModel|BattleUnitModel::%s",
                      kUnitStaticCalls[i].method);
        arena.add(WARP_PLUGIN_ARENA_CALL_INT, 5, (uint32_t)(6 + i), 0, 0, text);
    }
    const int skill_base = 6 + kUnitStaticCount;
    arena.add(WARP_PLUGIN_ARENA_CALL_REF, 5, (uint32_t)skill_base, 0, 0,
              "BattleUnitModel|BattleUnitModel::GetSkillList");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_LEN, (uint32_t)skill_base,
              (uint32_t)(skill_base + 1), 0, 0, "");
    for (int j = 0; j < 8; j++) {
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, (uint32_t)skill_base,
                  (uint32_t)j, (uint32_t)(skill_base + 2 + j), 0, "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET,
                  (uint32_t)(skill_base + 2 + j),
                  (uint32_t)(skill_base + 10 + j), 0, 0,
                  "SkillModel::_skillData");
        /* 必须同时读 id 和 _defenseType：只把 _skillData 指针当技能 id 会
         * 让 locator/技能池全部错位，决策只能看到上一回合残留的守备技能。 */
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET,
                  (uint32_t)(skill_base + 10 + j),
                  (uint32_t)(skill_base + 18 + j), 0, 0,
                  "SkillDataModel::id");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET,
                  (uint32_t)(skill_base + 10 + j),
                  (uint32_t)(skill_base + 26 + j), 0, 0,
                  "SkillDataModel::_defenseType");
    }
    const int kwBase = skill_base + 34;
    for (int k = 0; k < kUnitKeywordCount; k++) {
        char text[248];
        std::snprintf(text, sizeof(text),
                      "BattleUnitModel|BattleUnitModel::HasUnitKeyword|i%d",
                      kUnitKeywords[k].value);
        arena.add(WARP_PLUGIN_ARENA_INVOKE, 5, (uint32_t)(kwBase + k), 0, 3,
                  text);
    }
    if (!arena.run() || arena.h(5) == 0)
        return false;

    out = UnitStatic();
    out.unit_id = (int)low32(arena.h(6));
    out.origin_speed = signed32(arena.h(7));
    out.faction = (int)low32(arena.h(8));
    out.level = (int)low32(arena.h(9));

    int count = (int)low32(arena.h(skill_base + 1));
    for (int j = 0; j < std::min(count, 8); j++) {
        uint32_t sid = decode_obscured(arena.h(skill_base + 18 + j));
        if (!sid || sid > 50000000)
            continue;
        UnitSkill skill;
        skill.id = (int)sid;
        skill.def_type =
            (int)decode_obscured(arena.h(skill_base + 26 + j));
        skill.index = j;
        skill.data = arena.h(skill_base + 10 + j);
        out.skills.push_back(skill);
    }

    for (int k = 0; k < kUnitKeywordCount; k++) {
        if (arena.h(kwBase + k))
            out.keywords.push_back(kUnitKeywords[k].name);
    }
    return true;
}

bool ReadUnit(Arena &arena, int faction, int action_index,
              UnitStaticCache &cache, Unit &unit) {
    Unit dynamic;
    if (!ReadUnitDynamic(arena, faction, action_index, dynamic))
        return false;

    auto cached = cache.find(dynamic.ptr);
    if (cached == cache.end() ||
        cached->second.instance_id != dynamic.instance_id) {
        UnitStatic fresh;
        if (!ReadUnitStatic(arena, faction, action_index, fresh))
            return false;
        fresh.instance_id = dynamic.instance_id;
        if (cache.size() >= 256)
            cache.clear();
        cached = cache.emplace(dynamic.ptr, std::move(fresh)).first;
    }

    unit = dynamic;
    unit.unit_id = cached->second.unit_id;
    unit.origin_speed = cached->second.origin_speed;
    unit.faction = cached->second.faction;
    unit.level = cached->second.level;
    unit.skills = cached->second.skills;
    unit.keywords = cached->second.keywords;

    if (unit.speed < 0)
        unit.speed = unit.origin_speed > 0 ? unit.origin_speed : 0;
    if (unit.unit_id <= 0 || unit.unit_id > 50000000 ||
        unit.instance_id <= 0 || unit.instance_id > 50000000) {
        cache.erase(dynamic.ptr);
        return false;
    }
    unit.offense_level = unit.level;
    unit.defense_level = unit.level;
    DeriveActionState(unit);
    return true;
}

bool ReadSkillDetail(Arena &arena, int faction, int action_index,
                     int skill_index, SkillDetail &out) {
    AddDictPrefix(arena, faction);
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3, (uint32_t)action_index, 4, 0,
              "");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 5, 0, 0,
              "SinActionModel::_unitModel");
    arena.add(WARP_PLUGIN_ARENA_CALL_REF, 5, 6, 0, 0,
              "BattleUnitModel|BattleUnitModel::GetSkillList");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 6, (uint32_t)skill_index, 7, 0,
              "");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 7, 8, 0, 0,
              "SkillModel::_skillData");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 8, 9, 0, 0,
              "SkillDataModel::id");
    static const char *kFields[] = {"skillTier", "defaultSkillPower",
                                    "_defenseType", "_attributeType",
                                    "_skillEgoType", "coinNum"};
    for (int i = 0; i < 6; i++) {
        char text[248];
        std::snprintf(text, sizeof(text), "SkillDataModel::%s", kFields[i]);
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 8, (uint32_t)(10 + i), 0, 0,
                  text);
    }
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 8, 16, 0, 0,
              "SkillDataModel::coinDataList");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_LEN, 16, 17, 0, 0, "");
    for (int j = 0; j < 8; j++) {
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 16, (uint32_t)j,
                  (uint32_t)(18 + j), 0, "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, (uint32_t)(18 + j),
                  (uint32_t)(26 + j), 0, 0,
                  "SkillCoinData::_operatorType");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, (uint32_t)(18 + j),
                  (uint32_t)(34 + j), 0, 0, "SkillCoinData::scale");
    }
    if (!arena.run())
        return false;
    uint32_t sid = decode_obscured(arena.h(9));
    if (!sid || sid > 50000000)
        return false;
    out = SkillDetail();
    out.id = (int)sid;
    out.tier = (int)decode_obscured(arena.h(10));
    out.power = (int)decode_obscured(arena.h(11));
    out.def_type = (int)decode_obscured(arena.h(12));
    out.attr = (int)decode_obscured(arena.h(13));
    out.ego = (int)decode_obscured(arena.h(14));
    out.coin_num = (int)decode_obscured(arena.h(15));
    out.sin = SinName(out.attr);
    int count = (int)low32(arena.h(17));
    for (int j = 0; j < std::min(count, 8); j++) {
        if (!arena.h(18 + j))
            continue;
        Coin coin;
        coin.op = (int)low32(arena.h(26 + j));
        coin.power = (int)low32(arena.h(34 + j));
        out.coins.push_back(coin);
    }
    return true;
}

std::vector<Buff> ReadUnitBuffs(Arena &arena, int faction, int action_index) {
    AddDictPrefix(arena, faction);
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3, (uint32_t)action_index, 4, 0,
              "");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 5, 0, 0,
              "SinActionModel::_unitModel");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 5, 6, 0, 0,
              "BattleUnitModel::_buffDetail");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 6, 7, 0, 0,
              "BuffDetail::_grantedBuffList");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_LEN, 7, 8, 0, 0, "");
    constexpr int kLimit = 12;
    for (int i = 0; i < kLimit; i++) {
        int base = 20 + i * 3;
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 7, (uint32_t)i, 9, 0, "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 9, 10, 0, 0,
                  "BuffModel::_buffData");
        arena.add(WARP_PLUGIN_ARENA_LOAD_OFFSET, 10, 0x20, (uint32_t)base, 0,
                  "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 9, 11, 0, 0,
                  "BuffModel::_buffInfo");
        arena.add(WARP_PLUGIN_ARENA_LOAD_OFFSET, 11, 0x6C,
                  (uint32_t)(base + 1), 0, "");
        arena.add(WARP_PLUGIN_ARENA_LOAD_OFFSET, 11, 0x70,
                  (uint32_t)(base + 2), 0, "");
    }
    if (!arena.run())
        return {};
    int count = std::min((int)low32(arena.h(8)), kLimit);
    std::vector<Buff> out;
    for (int i = 0; i < count; i++) {
        int base = 20 + i * 3;
        Buff buff;
        buff.id = (uint32_t)(arena.h(base) & 0xFFFFFFFFu);
        buff.keyword = BuffName(buff.id);
        if (buff.keyword.empty())
            continue;
        buff.stack = (int)arena.h(base + 1);
        buff.turn = (int)arena.h(base + 2);
        out.push_back(std::move(buff));
    }
    return out;
}

struct PrescriptMark {
    bool marked = false;
    int skill_ptr = 0;
};

std::map<uint64_t, PrescriptMark> ReadPrescriptMarks(
    Arena &arena, const std::vector<ActionInfo> &player_actions) {
    AddDictPrefix(arena, kFactionPlayer);
    std::vector<std::pair<uint64_t, int>> slots; /* (key, out_handle) */
    int out_index = 20;
    for (const ActionInfo &action : player_actions) {
        int used = 0;
        for (const auto &sin : action.current_sins) {
            if (!sin.id || (sin.option != kSinNormal && sin.option != kSinEgo))
                continue;
            if (used >= 2 || out_index + 3 > 60)
                break;
            used++;
            arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3,
                      (uint32_t)action.index, 4, 0, "");
            arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 5, 0, 0,
                      "SinActionModel::currentSinList");
            arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 5,
                      (uint32_t)sin.list_index, 6, 0, "");
            arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 6, 7, 0, 0,
                      "UnitSinModel::_currentAction");
            arena.add(WARP_PLUGIN_ARENA_INVOKE, 6, 8, 0, 2,
                      "UnitSinModel|UnitSinModel::GetSkill");
            arena.add(WARP_PLUGIN_ARENA_INVOKE, 63, (uint32_t)out_index, 0, 3,
                      "|IndexUtility::IsMarkedAction|h7");
            arena.add(WARP_PLUGIN_ARENA_INVOKE, 8, (uint32_t)(out_index + 1), 0,
                      3, "SkillModel|SkillModel::HasKeyword|i1306");
            arena.add(WARP_PLUGIN_ARENA_INVOKE, 6, (uint32_t)(out_index + 2), 0,
                      2, "UnitSinModel|UnitSinModel::GetSkill");
            uint64_t key = (uint64_t)(uint32_t)action.index << 32 |
                           (uint32_t)sin.list_index;
            slots.emplace_back(key, out_index);
            out_index += 3;
        }
        if (out_index + 3 > 60)
            break;
    }
    std::map<uint64_t, PrescriptMark> marks;
    if (slots.empty() || !arena.run())
        return marks;
    for (const auto &slot : slots) {
        PrescriptMark mark;
        mark.marked = arena.h(slot.second) != 0 ||
                      arena.h(slot.second + 1) != 0;
        mark.skill_ptr = (int)low32(arena.h(slot.second + 2));
        marks[slot.first] = mark;
    }
    return marks;
}

}  // namespace

bool BuildSnapshot(Arena &arena, SkillCache &cache,
                   UnitStaticCache &unit_cache, Snapshot &out) {
    DWORD t_state = GetTickCount();
    const long runs0 = arena.runs();
    const long records0 = arena.records();
    BattleState state;
    if (!ReadBattleState(arena, state) || !state.active)
        return false;

    DWORD t_actions = GetTickCount();
    std::vector<ActionInfo> actions[2];
    actions[kFactionPlayer] = ReadActions(arena, kFactionPlayer);
    actions[kFactionEnemy] = ReadActions(arena, kFactionEnemy);

    DWORD t_units = GetTickCount();

    Snapshot snap;
    snap.state = state;
    snap.round = state.round;
    std::map<uint64_t, size_t> unit_index;
    SkillLocator locator;
    for (int faction = 0; faction < 2; faction++) {
        for (const ActionInfo &action : actions[faction]) {
            if (!action.unit || unit_index.count(action.unit))
                continue;
            Unit unit;
            if (!ReadUnit(arena, faction, action.index, unit_cache, unit))
                continue;
            unit_index[action.unit] = snap.units.size();
            for (const UnitSkill &skill : unit.skills)
                if (!locator.count(skill.id))
                    locator[skill.id] = {faction, action.index, skill.index};
            snap.units.push_back(std::move(unit));
        }
    }

    /* 指令印记只对食指人格（Yi/Don/Faust）生效；队里没有这三人时
     * 整段 IndexUtility 调用都可以省掉。 */
    bool has_index_unit = false;
    for (const Unit &unit : snap.units) {
        if (unit.faction != kFactionPlayer)
            continue;
        if (unit.unit_id == 10115 || unit.unit_id == 10314 ||
            unit.unit_id == 10214) {
            has_index_unit = true;
            break;
        }
    }
    DWORD t_marks = GetTickCount();
    std::map<uint64_t, PrescriptMark> marks;
    if (has_index_unit)
        marks = ReadPrescriptMarks(arena, actions[kFactionPlayer]);
    DWORD t_slots = GetTickCount();

    /* 技能详情读取需要 skill_index；locator 的第二项就是它。 */
    auto detail_for = [&](int skill_id) -> const SkillDetail * {
        auto cached = cache.find(skill_id);
        if (cached != cache.end())
            return &cached->second;
        auto loc = locator.find(skill_id);
        if (loc == locator.end())
            return nullptr;
        SkillDetail detail;
        if (!ReadSkillDetail(arena, loc->second.faction,
                             loc->second.action_index,
                             loc->second.skill_index, detail))
            return nullptr;
        auto inserted = cache.emplace(skill_id, std::move(detail));
        return &inserted.first->second;
    };

    int slot_id = 1;
    for (int faction = 0; faction < 2; faction++) {
        for (const ActionInfo &action : actions[faction]) {
            auto uit = unit_index.find(action.unit);
            const Unit *unit = (uit != unit_index.end())
                                   ? &snap.units[uit->second]
                                   : nullptr;
            bool is_ally = faction == kFactionPlayer;
            Slot slot;
            slot.slot_id = slot_id++;
            slot.is_ally = is_ally;
            slot.action_ptr = action.action;
            slot.action_index = action.index;
            slot.owner_ptr = action.unit;
            slot.owner_instance_id = unit ? unit->instance_id : 0;
            slot.owner_unit_id = unit ? unit->unit_id : 0;
            slot.owner_dead = unit && unit->dead;
            slot.owner_staggered = unit && unit->staggered;
            slot.owner_panic = unit && unit->panic;
            slot.owner_eroded = unit && unit->eroded;
            slot.owner_uncontrollable = unit && !unit->controllable;
            slot.owner_can_act = unit && unit->can_act;
            slot.slot_index = action.slot_index;
            slot.speed = action.speed;
            slot.equipped = action.equipped;
            slot.current_skill_id = action.select_id;
            slot.current_skill_option = action.select_option;

            std::vector<std::tuple<int, std::string, int>> sources;
            if (is_ally) {
                for (const auto &sin : action.current_sins) {
                    if (sin.id &&
                        (sin.option == kSinNormal || sin.option == kSinEgo))
                        sources.emplace_back((int)sin.id, "current",
                                             sin.list_index);
                }
                /* 只补 currentSinList 为空的情况：写回必须通过
                 * SinActionModel.SelectSin(UnitSinModel)，而 UnitSinModel 只存在于
                 * 该槽的 currentSinList 里。把单位完整技能池硬塞进来会让引擎选出
                 * 无法写回的技能（apply 报 source=skill 不可写），整轮回滚。 */
                if (sources.empty() && unit) {
                    for (const UnitSkill &skill : unit->skills)
                        sources.emplace_back(skill.id, "skill", skill.index);
                }
            } else if (unit) {
                for (const UnitSkill &skill : unit->skills)
                    sources.emplace_back(skill.id, "skill", skill.index);
            }

            std::set<int> seen;
            for (const auto &source : sources) {
                int sid = std::get<0>(source);
                const SkillDetail *detail = detail_for(sid);
                if (!detail || seen.count(sid))
                    continue;
                seen.insert(sid);
                SkillEntry entry;
                entry.detail = *detail;
                entry.source = std::get<1>(source);
                entry.source_index = std::get<2>(source);
                entry.slot_index = (int)slot.available.size();
                if (entry.source == "current") {
                    uint64_t key = (uint64_t)(uint32_t)action.index << 32 |
                                   (uint32_t)entry.source_index;
                    auto mark = marks.find(key);
                    if (mark != marks.end()) {
                        entry.prescript_marked = mark->second.marked;
                        entry.prescript_skill = mark->second.skill_ptr;
                    }
                }
                slot.available.push_back(std::move(entry));
            }

            int defense_index = -1;
            const SkillDetail *defense_detail = nullptr;
            if (action.kept_defense_id) {
                defense_detail = detail_for((int)action.kept_defense_id);
            }
            if (!defense_detail && unit) {
                for (const UnitSkill &skill : unit->skills) {
                    if (skill.def_type == kDefGuard ||
                        skill.def_type == kDefEvade ||
                        skill.def_type == kDefCounter) {
                        defense_detail = detail_for(skill.id);
                        break;
                    }
                }
            }
            if (defense_detail) {
                if (!seen.count(defense_detail->id)) {
                    SkillEntry entry;
                    entry.detail = *defense_detail;
                    entry.is_defense_slot = true;
                    entry.source = "defense";
                    entry.source_index = -1;
                    entry.slot_index = (int)slot.available.size();
                    entry.usable = !(unit && unit->eroded) &&
                                   (is_ally ? action.can_equip_defense : true);
                    slot.available.push_back(std::move(entry));
                    seen.insert(defense_detail->id);
                }
                for (size_t i = 0; i < slot.available.size(); i++) {
                    if (slot.available[i].detail.id == defense_detail->id) {
                        defense_index = (int)i;
                        break;
                    }
                }
            }
            slot.equipped_defense_index = defense_index;

            if (!is_ally && action.select_id) {
                const SkillDetail *planned = detail_for((int)action.select_id);
                if (planned) {
                    slot.has_planned = true;
                    slot.planned = *planned;
                }
            }
            snap.slots.push_back(std::move(slot));
        }
    }

    std::map<uint64_t, int> ptr_to_slot;
    for (const Slot &slot : snap.slots) {
        if (slot.is_ally && slot.action_ptr)
            ptr_to_slot[slot.action_ptr] = slot.slot_id;
    }
    std::vector<Slot *> enemy_slots;
    for (Slot &slot : snap.slots)
        if (!slot.is_ally)
            enemy_slots.push_back(&slot);
    size_t enemy_count = std::min(actions[kFactionEnemy].size(),
                                  enemy_slots.size());
    for (size_t i = 0; i < enemy_count; i++) {
        const ActionInfo &action = actions[kFactionEnemy][i];
        Slot &slot = *enemy_slots[i];
        for (uint64_t ptr : ReadTargetPtrs(arena, kFactionEnemy, action.index)) {
            auto it = ptr_to_slot.find(ptr);
            if (it != ptr_to_slot.end() &&
                std::find(slot.targets.begin(), slot.targets.end(), it->second) ==
                    slot.targets.end())
                slot.targets.push_back(it->second);
        }
    }

    int expected = state.slot_count;
    if (expected > 0 && (int)snap.slots.size() != expected)
        return false;
    for (const Slot &slot : snap.slots) {
        if (!slot.action_ptr || !slot.owner_ptr || !slot.owner_unit_id)
            return false;
    }

    /* 按行动单位批量补齐 buff：同一单位多槽共用一次读取。 */
    std::map<uint64_t, std::vector<Buff>> buff_cache;
    for (int faction = 0; faction < 2; faction++) {
        for (const ActionInfo &action : actions[faction]) {
            auto uit = unit_index.find(action.unit);
            if (uit == unit_index.end())
                continue;
            Unit &unit = snap.units[uit->second];
            auto cached = buff_cache.find(action.unit);
            if (cached != buff_cache.end()) {
                unit.buffs = cached->second;
                continue;
            }
            std::vector<Buff> buffs =
                ReadUnitBuffs(arena, faction, action.index);
            buff_cache[action.unit] = buffs;
            unit.buffs = std::move(buffs);
        }
    }

    DWORD t_done = GetTickCount();
    smartp::Logf("snapshot phase: state=%dms actions=%dms units=%dms "
                 "marks=%dms rest=%dms runs=%ld records=%ld index=%d",
                 (int)(t_actions - t_state), (int)(t_units - t_actions),
                 (int)(t_marks - t_units), (int)(t_slots - t_marks),
                 (int)(t_done - t_slots), arena.runs() - runs0,
                 arena.records() - records0, has_index_unit ? 1 : 0);
    out = std::move(snap);
    return true;
}

const Slot *FindSlot(const Snapshot &snap, int slot_id, bool ally) {
    for (const Slot &slot : snap.slots) {
        if (slot.is_ally == ally && slot.slot_id == slot_id)
            return &slot;
    }
    return nullptr;
}

const Unit *FindUnitByPtr(const Snapshot &snap, uint64_t ptr) {
    for (const Unit &unit : snap.units)
        if (unit.ptr == ptr)
            return &unit;
    return nullptr;
}

int EnemyActionIndex(const Snapshot &snap, int target_slot_id) {
    for (const Slot &slot : snap.slots) {
        if (!slot.is_ally && slot.slot_id == target_slot_id)
            return slot.action_index;
    }
    return -1;
}

bool OwnerCanAct(const Slot &slot) { return slot.owner_can_act; }

int ActionIndexOf(const ActionInfo &action) { return action.index; }

}  // namespace smartp
