/* smartp_snapshot.h —— 战斗快照模型（对齐 addons/SmartP/snapshot.py）。 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "smartp_arena.h"

namespace smartp {

constexpr int kSinNormal = 0;
constexpr int kSinEgo = 1;
constexpr int kSinDefense = 2;

constexpr int kFactionPlayer = 0;
constexpr int kFactionEnemy = 1;

constexpr int kCommandPhase = 0xB;

constexpr int kDefNone = 0;
constexpr int kDefGuard = 1;
constexpr int kDefEvade = 2;
constexpr int kDefCounter = 3;
constexpr int kDefAttack = 4;
constexpr int kDefNonAction = 5;

struct Coin {
    int op = 0;
    int power = 0;
};

struct SkillDetail {
    int id = 0;
    int tier = 0;
    int power = 0;
    int def_type = 0;
    int attr = -1;
    int ego = -1;
    int coin_num = 0;
    std::vector<Coin> coins;
    std::string sin;
};

struct SkillEntry {
    SkillDetail detail;
    std::string source;      /* current / skill / defense */
    int source_index = -1;
    int slot_index = 0;
    bool is_defense_slot = false;
    bool usable = true;
    bool prescript_marked = false;
    int prescript_skill = 0;
};

struct UnitSkill {
    int id = 0;
    int def_type = 0;
    int index = 0;
    uint64_t data = 0;
};

struct Buff {
    uint32_t id = 0;
    std::string keyword;
    int stack = 0;
    int turn = 0;
};

/* 战斗内不变的单位数据：按单位指针缓存，每回合只校验 instance_id。
 * 技能池、关键词、等级等重复读取是快照耗时的大头。 */
struct UnitStatic {
    int instance_id = 0;
    int unit_id = 0;
    int origin_speed = 0;
    int faction = 0;
    int level = 0;
    std::vector<UnitSkill> skills;
    std::vector<std::string> keywords;
};

struct Unit {
    uint64_t ptr = 0;
    int instance_id = 0;
    int unit_id = 0;
    int hp = 0;
    int max_hp = 0;
    int mp = 0;
    int dead = 0;
    int alive_on_field = 0;
    int staggered = 0;
    int panic = 0;
    int speed = 0;
    int origin_speed = 0;
    int faction = 0;
    int level = 0;
    int eroded_turn = 0;
    int eroded_or_panic = 0;
    int erosion = 0;
    int ego_erosion = 0;
    int uncontrollable = 0;
    int actionable = 0;

    bool alive = false;
    bool eroded = false;
    bool controllable = true;
    bool can_act = false;

    int offense_level = 0;
    int defense_level = 0;
    std::vector<UnitSkill> skills;
    std::vector<Buff> buffs;
    std::vector<std::string> keywords;
};

struct ActionInfo {
    int faction = 0;
    int index = 0;
    uint64_t action = 0;
    uint64_t unit = 0;
    uint32_t select_id = 0;
    uint32_t select_option = 0;
    /* (sid, option, ptr, list_index) */
    struct CurrentSin {
        uint32_t id = 0;
        uint32_t option = 0;
        uint64_t ptr = 0;
        int list_index = 0;
    };
    std::vector<CurrentSin> current_sins;
    uint32_t kept_defense_id = 0;
    uint32_t kept_defense_option = 0;
    uint64_t kept_defense_ptr = 0;
    bool equipped = false;
    bool can_equip_defense = true;
    int slot_index = 0;
    int speed = 0;
};

struct BattleState {
    uint64_t stage = 0;
    int phase = -1;
    int allowed = 0;
    int round = 1;
    bool abnormality = false;
    int abnormality_raw = 0;
    int abnormality_callint = 0;
    bool active = false;
    uint64_t sin_manager = 0;
    int slot_count = -1;
    uint64_t battle_manager = 0;
    int unit_count = -1;
};

struct Slot {
    int slot_id = 0;
    bool is_ally = false;
    uint64_t action_ptr = 0;
    int action_index = 0;
    uint64_t owner_ptr = 0;
    int owner_instance_id = 0;
    int owner_unit_id = 0;
    bool owner_dead = false;
    bool owner_staggered = false;
    bool owner_panic = false;
    bool owner_eroded = false;
    bool owner_uncontrollable = false;
    bool owner_can_act = false;
    int slot_index = 0;
    int speed = 0;
    bool equipped = false;
    /* 快照时刻该槽已选技能（0 表示空槽），写回时用它避免再读一次 ActionInfo。 */
    uint32_t current_skill_id = 0;
    uint32_t current_skill_option = 0;
    std::vector<SkillEntry> available;
    int equipped_defense_index = -1;
    bool has_planned = false;
    SkillDetail planned;
    std::vector<int> targets;
};

struct Snapshot {
    BattleState state;
    int round = 1;
    std::vector<Unit> units;
    std::vector<Slot> slots;
};

struct SkillLoc {
    int faction = 0;
    int action_index = 0;
    int skill_index = 0;
};

using SkillLocator = std::map<int, SkillLoc>; /* skill id -> 位置 */
using SkillCache = std::map<int, SkillDetail>;
using UnitStaticCache = std::map<uint64_t, UnitStatic>;

/* 快照读取。失败返回 false（调用方可重试）。 */
bool ReadBattleState(Arena &arena, BattleState &out);
bool BuildSnapshot(Arena &arena, SkillCache &cache, UnitStaticCache &unit_cache,
                   Snapshot &out);
bool ReadAction(Arena &arena, int faction, int index, ActionInfo &out);
std::vector<ActionInfo> ReadActions(Arena &arena, int faction, int limit = 12);
std::vector<uint64_t> ReadTargetPtrs(Arena &arena, int faction, int index,
                                     int limit = 6);

/* 写回/回读共用的小工具。 */
const Slot *FindSlot(const Snapshot &snap, int slot_id, bool ally = true);
const Unit *FindUnitByPtr(const Snapshot &snap, uint64_t ptr);
int EnemyActionIndex(const Snapshot &snap, int target_slot_id);
bool OwnerCanAct(const Slot &slot);
int ActionIndexOf(const ActionInfo &action);

}  // namespace smartp
