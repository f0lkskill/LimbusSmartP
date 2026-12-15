/* smartp_writeback.cpp —— writeback.py 的 C++ 移植。
 *
 * 写回顺序照玻璃窗 apply.cpp：先守备后攻击、换招前先 DeSelect，
 * 攻击/守备都显式指定目标。所有对象按「类名 + 字段名」在每条 Arena 命令里
 * 重新解析，跨命令只传字典下标。
 */
#include "smartp_writeback.h"

#include <algorithm>
#include <chrono>
#include <thread>

#include "smartp_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace smartp {

namespace {

constexpr const char *kActor = "SinActionModel_Player";
constexpr const char *kActorMethod = "SinActionModel_Player|"
                                     "SinActionModel_Player::";
constexpr int kUiSlotLimit = 12;

void DictPrefix(Arena &arena) {
    arena.add(WARP_PLUGIN_ARENA_STATIC, 0, 0, 0, 0, "SinManager::_instance");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 0, 1, 0, 0,
              "SinManager::_sinActionDictionary");
}

void Invoke(Arena &arena, uint32_t target, uint32_t out, const char *text,
            uint32_t ret = 0, uint32_t guard = 0) {
    arena.add(WARP_PLUGIN_ARENA_INVOKE, target, out, guard, ret, text);
}

std::string ActorCall(const char *method) {
    return std::string(kActorMethod) + method;
}

bool ApplyAttack(Arena &arena, const Slot &slot, int enemy_index,
                 const PlanAction &plan_action, std::string &why) {
    int index = plan_action.index;
    if (index < 0 || index >= (int)slot.available.size()) {
        why = "skill index out of range";
        return false;
    }
    const SkillEntry &entry = slot.available[index];
    if (entry.source != "current") {
        why = "attack skill source=" + entry.source + " 不可写";
        return false;
    }
    int unit_index = entry.source_index;

    arena.reset();
    DictPrefix(arena);
    arena.add(WARP_PLUGIN_ARENA_DICT_ITER, 1, kFactionPlayer, 2, 3, "");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3,
              (uint32_t)slot.action_index, 4, 0, "");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 8, 0, 0,
              "SinActionModel::currentSinList");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 8, (uint32_t)unit_index, 9, 0,
              "");
    if (enemy_index >= 0) {
        arena.add(WARP_PLUGIN_ARENA_DICT_ITER, 1, kFactionEnemy, 5, 6, "");
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 6, (uint32_t)enemy_index, 7,
                  0, "");
    }
    if (slot.equipped)
        Invoke(arena, 4, 10,
               ActorCall("UnEquipDefenseSin|i1|i0").c_str());
    Invoke(arena, 4, 10, ActorCall("DeSelectSin").c_str());
    if (enemy_index >= 0)
        Invoke(arena, 4, 10, ActorCall("SelectSin|h9|h7").c_str());
    else
        Invoke(arena, 4, 10, ActorCall("SelectSin|h9").c_str());

    if (!arena.run()) {
        why = "Arena 执行失败";
        return false;
    }
    if (arena.h(9) == 0 || arena.h(10) == 0) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "Arena 执行失败 unit=%llu select=%llu unitsin=%d "
                      "target=%d kind=%d",
                      (unsigned long long)arena.h(9),
                      (unsigned long long)arena.h(10), unit_index,
                      plan_action.target, plan_action.kind);
        why = buf;
        return false;
    }
    if (enemy_index >= 0 && arena.h(7) == 0) {
        why = "敌方目标对象解析失败";
        return false;
    }
    return arena.h(10) != 0;
}

/* 返回 false 表示无法判断（DeSelectSin 执行失败）。 */
bool Deselect(Arena &arena, const Slot &slot, bool &equipped, std::string &why) {
    arena.reset();
    DictPrefix(arena);
    arena.add(WARP_PLUGIN_ARENA_DICT_ITER, 1, kFactionPlayer, 2, 3, "");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3,
              (uint32_t)slot.action_index, 4, 0, "");
    Invoke(arena, 4, 5, ActorCall("DeSelectSin").c_str());
    Invoke(arena, 4, 6, ActorCall("IsAlreadyEquipedDefense").c_str(), 3);
    if (!arena.run() || arena.h(4) == 0) {
        why = "DeSelectSin 执行失败";
        return false;
    }
    equipped = (arena.h(6) & 0xFF) != 0;
    return true;
}

bool ApplyDefense(Arena &arena, const Slot &slot, int enemy_index,
                  bool equipped, std::string &why) {
    arena.reset();
    DictPrefix(arena);
    arena.add(WARP_PLUGIN_ARENA_DICT_ITER, 1, kFactionPlayer, 2, 3, "");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3,
              (uint32_t)slot.action_index, 4, 0, "");
    Invoke(arena, 4, 12, ActorCall("DeSelectSin").c_str());
    if (!equipped) {
        Invoke(arena, 4, 10, ActorCall("EquipDefenseSin").c_str());
        Invoke(arena, 4, 11, ActorCall("IsAlreadyEquipedDefense").c_str(), 3);
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 8, 0, 0,
                  "SinActionModel::currentSinList");
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 8, 0, 9, 0, "");
    } else {
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 8, 0, 0,
                  "SinActionModel::currentSinList");
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 8, 0, 9, 0, "");
    }
    if (enemy_index >= 0) {
        arena.add(WARP_PLUGIN_ARENA_DICT_ITER, 1, kFactionEnemy, 5, 6, "");
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 6, (uint32_t)enemy_index, 7,
                  0, "");
        Invoke(arena, 4, 10, ActorCall("SelectSin|h9|h7").c_str());
    } else {
        Invoke(arena, 4, 10, ActorCall("SelectSin|h9").c_str());
    }
    if (!arena.run()) {
        why = "Arena 执行失败";
        return false;
    }
    if (arena.h(9) == 0 || arena.h(10) == 0) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "Arena 执行失败 unit=%llu select=%llu equipped=%llu",
                      (unsigned long long)arena.h(9),
                      (unsigned long long)arena.h(10),
                      (unsigned long long)arena.h(11));
        why = buf;
        return false;
    }
    if (!equipped && (arena.h(11) & 0xFF) == 0) {
        why = "EquipDefenseSin 后仍未装备守备";
        return false;
    }
    if (enemy_index >= 0 && arena.h(7) == 0) {
        why = "敌方目标对象解析失败";
        return false;
    }
    return true;
}

bool SyncSlotUi(Arena &arena, bool reveal, bool normal,
                const std::vector<uint64_t> &changed_actions) {
    if (changed_actions.empty())
        return false;

    /* 先只读 12 个 UI 槽的 _sinAction 指针，找出这次真正改动过的槽；
     * 再用第二遍只为这些槽调用 SetData/UpdateState。旧实现无论改了几个槽
     * 都会刷新整个列表，是 P 接管后 UI 卡顿的主要来源之一。 */
    arena.reset();
    arena.add(WARP_PLUGIN_ARENA_STATIC, 0, 5, 0, 0,
              "BattleUI.BattleUIRoot::_instance");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 5, 6, 0, 0,
              "BattleUI.BattleUIRoot::_basicUIController");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 6, 7, 0, 0,
              "BattleUI.UIRoot.BattleBasicUIController::"
              "_newOperationController");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 7, 8, 0, 0,
              "BattleUI.Operation.NewOperationController::"
              "_sinActionSlotList");
    arena.add(WARP_PLUGIN_ARENA_CONTAINER_LEN, 8, 9, 0, 0, "");
    for (int idx = 0; idx < kUiSlotLimit; idx++) {
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 8, (uint32_t)idx,
                  (uint32_t)(20 + idx), 0, "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, (uint32_t)(20 + idx),
                  (uint32_t)(32 + idx), 0, 0,
                  "BattleUI.Operation.NewOperationSinActionSlot::_sinAction");
    }
    if (!arena.run() || arena.h(8) == 0)
        return false;

    auto changed = [&](uint64_t ptr) {
        return ptr && std::find(changed_actions.begin(), changed_actions.end(),
                                ptr) != changed_actions.end();
    };
    std::vector<int> targets;
    for (int idx = 0; idx < kUiSlotLimit; idx++) {
        if (changed(arena.h(32 + idx)))
            targets.push_back(idx);
    }
    if (targets.empty())
        return false;

    arena.reset();
    arena.add(WARP_PLUGIN_ARENA_STATIC, 0, 5, 0, 0,
              "BattleUI.BattleUIRoot::_instance");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 5, 6, 0, 0,
              "BattleUI.BattleUIRoot::_basicUIController");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 6, 7, 0, 0,
              "BattleUI.UIRoot.BattleBasicUIController::"
              "_newOperationController");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 7, 8, 0, 0,
              "BattleUI.Operation.NewOperationController::"
              "_sinActionSlotList");
    for (size_t k = 0; k < targets.size() && k < (size_t)kUiSlotLimit; k++) {
        int idx = targets[k];
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 8, (uint32_t)idx, 20, 0,
                  "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 20, 21, 0, 0,
                  "BattleUI.Operation.NewOperationSinActionSlot::_sinAction");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 20, 22, 0, 0,
                  "BattleUI.Operation.NewOperationSinActionSlot::"
                  "_portraitSlot");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 22, 23, 0, 0,
                  "BattleUI.Operation.NewOperationPortraitSlot::_view");
        arena.add(WARP_PLUGIN_ARENA_OBJECT_VALID, 23, (uint32_t)(40 + k), 0,
                  0, "");
        Invoke(arena, 20, (uint32_t)(44 + k),
               "NewOperationSinActionSlot|"
               "BattleUI.Operation.NewOperationSinActionSlot::SetData"
               "|h21|h23|i0", 0, 21);
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 20, 25, 0, 0,
                  "BattleUI.Operation.NewOperationSinActionSlot::"
                  "_firstSinSlot");
        if (normal)
            Invoke(arena, 20, 56,
                   "NewOperationSinActionSlot|"
                   "BattleUI.Operation.NewOperationSinActionSlot::"
                   "UpdateStateForNormal|i0", 0, 21);
        if (reveal)
            Invoke(arena, 25, 57,
                   "NewOperationSinSlot|"
                   "BattleUI.Operation.NewOperationSinSlot::"
                   "RevelEquipedDefEffect", 0, 25);
    }
    if (!arena.run() || arena.h(8) == 0)
        return false;
    int called = 0;
    int view_ok = 0;
    for (size_t k = 0; k < targets.size() && k < (size_t)kUiSlotLimit; k++) {
        if (arena.h(44 + k))
            called++;
        if (arena.h(40 + k))
            view_ok++;
    }
    Logf("ui: 指令槽刷新：SetData %d/%d 个改动槽（列表共 %d）", called,
         (int)targets.size(), (int)low32(arena.h(9)));
    return called > 0;
}

bool RefreshUiWhole(Arena &arena) {
    arena.reset();
    arena.add(WARP_PLUGIN_ARENA_STATIC, 0, 5, 0, 0,
              "BattleUI.BattleUIRoot::_instance");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 5, 6, 0, 0,
              "BattleUI.BattleUIRoot::_basicUIController");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 6, 7, 0, 0,
              "BattleUI.UIRoot.BattleBasicUIController::"
              "_newOperationController");
    arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 7, 8, 0, 0,
              "BattleUI.Operation.NewOperationController::"
              "_activeSinActionModelList");
    Invoke(arena, 7, 9,
           "NewOperationController|"
           "BattleUI.Operation.NewOperationController::SetData|h8|i0");
    return arena.run() && arena.h(8) != 0 && arena.h(9) != 0;
}

bool RefreshNativeTargets(Arena &arena) {
    arena.reset();
    arena.add(WARP_PLUGIN_ARENA_STATIC, 0, 0, 0, 0, "SinManager::_instance");
    Invoke(arena, 0, 1, "SinManager|SinManager::GetInstancesInOrder", 2);
    Invoke(arena, 0, 2, "SinManager|SinManager::UpdateAllPlayerTargets|h1");
    return arena.run() && arena.h(1) != 0;
}

bool RecheckApplied(Arena &arena, const Snapshot &snap,
                    const std::vector<const PlanAction *> &changed,
                    std::vector<const Slot *> &bad_slots,
                    std::vector<const PlanAction *> &bad_actions,
                    std::vector<int> &bad_got) {
    struct Target {
        const Slot *slot;
        const PlanAction *action;
        bool defense;
        int want;
        int out;
    };
    std::vector<Target> targets;
    for (const PlanAction *action_ptr : changed) {
        if (!action_ptr || action_ptr->kind == 0)
            continue;
        const PlanAction &action = *action_ptr;
        const Slot *slot = FindSlot(snap, action.slot, true);
        if (!slot)
            continue;
        if (action.index < 0 || action.index >= (int)slot->available.size())
            continue;
        const SkillEntry &entry = slot->available[action.index];
        bool defense = action.defense || entry.source == "defense";
        targets.push_back({slot, &action, defense, entry.detail.id, 0});
    }
    if (targets.empty())
        return true;

    arena.reset();
    DictPrefix(arena);
    arena.add(WARP_PLUGIN_ARENA_DICT_ITER, 1, kFactionPlayer, 2, 3, "");
    int out_index = 20;
    for (Target &target : targets) {
        if (out_index >= 60)
            break;
        target.out = out_index;
        arena.add(WARP_PLUGIN_ARENA_CONTAINER_GET, 3,
                  (uint32_t)target.slot->action_index, 4, 0, "");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 4, 5, 0, 0,
                  "SinActionModel::currentSelectSin");
        arena.add(WARP_PLUGIN_ARENA_FIELD_GET, 5, (uint32_t)out_index, 0, 0,
                  "UnitSinModel::_skillId");
        out_index++;
    }
    if (!arena.run())
        return true;
    for (const Target &target : targets) {
        if (!target.out)
            continue;
        int got = (int)low32(arena.h(target.out));
        bool bad = target.defense ? (got == 0) : (got != target.want);
        if (bad) {
            bad_slots.push_back(target.slot);
            bad_actions.push_back(target.action);
            bad_got.push_back(got);
        }
    }
    return bad_slots.empty();
}

bool RetryAction(Arena &arena, const Snapshot &snap, const Slot &slot,
                 const PlanAction &action) {
    if (action.index < 0 || action.index >= (int)slot.available.size())
        return false;
    const SkillEntry &entry = slot.available[action.index];
    if (!OwnerCanAct(slot) || !entry.usable)
        return false;
    int target_slot = action.target;
    bool focused = snap.state.abnormality;
    int enemy_index = (focused && target_slot >= 0)
                          ? EnemyActionIndex(snap, target_slot)
                          : -1;
    bool use_defense = action.defense || entry.source == "defense";
    std::string why;
    if (use_defense)
        return ApplyDefense(arena, slot, enemy_index, slot.equipped, why);
    return ApplyAttack(arena, slot, enemy_index, action, why);
}

}  // namespace

void ApplyPlan(Arena &arena, const Snapshot &snap, const Plan &plan,
               WriteStats &out, bool verbose) {
    DWORD plan_t0 = GetTickCount();
    out = WriteStats();
    if (!snap.state.abnormality) {
        if (!RefreshNativeTargets(arena))
            Log("apply: 普通战：刷新原版配对失败");
    }

    std::vector<const PlanAction *> ordered;
    for (const PlanAction &action : plan.actions)
        if (action.defense)
            ordered.push_back(&action);
    for (const PlanAction &action : plan.actions)
        if (!action.defense)
            ordered.push_back(&action);

    std::vector<const PlanAction *> changed_plan;
    std::vector<uint64_t> changed_action_ptrs;
    auto mark_changed = [&](const PlanAction *action, const Slot *slot) {
        changed_plan.push_back(action);
        if (slot && std::find(changed_action_ptrs.begin(),
                              changed_action_ptrs.end(),
                              slot->action_ptr) == changed_action_ptrs.end())
            changed_action_ptrs.push_back(slot->action_ptr);
    };

    for (const PlanAction *action_ptr : ordered) {
        const PlanAction &action = *action_ptr;
        const Slot *slot = FindSlot(snap, action.slot, true);
        if (!slot) {
            out.failed++;
            out.errors.push_back("slot " + std::to_string(action.slot) +
                                 ": 快照里找不到");
            continue;
        }
        const std::vector<SkillEntry> &available = slot->available;

        if (action.kind == 0) {
            out.native_count++;
            /* 完全接管模式：原版 P 已被阻止，空槽必须由我们自己补。 */
            if (!OwnerCanAct(*slot))
                continue;
            if (slot->current_skill_id != 0)
                continue;
            int entry_index = -1;
            bool use_defense = false;
            int di = slot->equipped_defense_index;
            if (di >= 0 && di < (int)available.size() &&
                available[di].usable) {
                entry_index = di;
                use_defense = true;
            }
            if (entry_index < 0) {
                for (size_t i = 0; i < available.size(); i++) {
                    const SkillEntry &candidate = available[i];
                    if (candidate.is_defense_slot)
                        continue;
                    if (candidate.source != "current" &&
                        candidate.source != "skill")
                        continue;
                    if (!candidate.usable)
                        continue;
                    int def_type = candidate.detail.def_type;
                    if (def_type == kDefNone || def_type == kDefAttack ||
                        def_type == kDefNonAction) {
                        entry_index = (int)i;
                        use_defense = false;
                        break;
                    }
                }
            }
            if (entry_index < 0) {
                out.errors.push_back(
                    "slot " + std::to_string(action.slot) +
                    ": 无可用技能可补");
                continue;
            }
            out.tried++;
            bool ok = false;
            std::string why;
            bool equipped = false;
            if (!Deselect(arena, *slot, equipped, why)) {
                ok = false;
            } else if (use_defense) {
                ok = ApplyDefense(arena, *slot, -1, equipped, why);
                if (ok && !equipped)
                    out.reveal = true;
            } else {
                PlanAction empty;
                empty.index = entry_index;
                ok = ApplyAttack(arena, *slot, -1, empty, why);
            }
            if (ok) {
                out.applied++;
                mark_changed(action_ptr, slot);
                if (verbose)
                    Logf("apply: slot %d -> %d（原版空槽兜底）", action.slot,
                         available[entry_index].detail.id);
            } else {
                out.failed++;
                out.errors.push_back("slot " + std::to_string(action.slot) +
                                     ": 空槽兜底失败 " + why);
            }
            continue;
        }

        int index = action.index;
        if (index < 0 || index >= (int)available.size()) {
            out.failed++;
            out.errors.push_back("slot " + std::to_string(action.slot) +
                                 ": index " + std::to_string(index) + " 越界");
            continue;
        }
        const SkillEntry &entry = available[index];
        if (action.skill && entry.detail.id != action.skill) {
            out.failed++;
            out.errors.push_back(
                "slot " + std::to_string(action.slot) + ": 技能不一致 plan=" +
                std::to_string(action.skill) + " snapshot=" +
                std::to_string(entry.detail.id));
            continue;
        }
        if (!OwnerCanAct(*slot)) {
            out.skipped++;
            continue;
        }
        if ((action.defense || entry.source == "defense") && !entry.usable) {
            out.failed++;
            out.errors.push_back("slot " + std::to_string(action.slot) +
                                 ": 守备技能不可用（侵蚀/守备锁定）");
            continue;
        }

        bool focused = snap.state.abnormality;
        int enemy_index = -1;
        if (focused && action.target >= 0) {
            enemy_index = EnemyActionIndex(snap, action.target);
            if (enemy_index < 0) {
                out.failed++;
                out.errors.push_back(
                    "slot " + std::to_string(action.slot) + ": 目标槽 " +
                    std::to_string(action.target) + " 不存在");
                continue;
            }
        }

        bool use_defense = action.defense || entry.source == "defense";
        /* 快照已经带了当前选招，不再为每个槽额外跑一次 ReadAction。 */
        if (use_defense) {
            if (slot->equipped && slot->current_skill_id != 0) {
                out.skipped++;
                continue;
            }
        } else if ((int)slot->current_skill_id == entry.detail.id) {
            out.skipped++;
            continue;
        }
        out.tried++;
        bool ok = false;
        std::string why;
        bool need_reveal = false;
        if (use_defense) {
            bool equipped = slot->equipped;
            ok = ApplyDefense(arena, *slot, enemy_index, equipped, why);
            if (ok && !equipped)
                need_reveal = true;
        } else {
            ok = ApplyAttack(arena, *slot, enemy_index, action, why);
        }
        if (ok) {
            out.applied++;
            mark_changed(action_ptr, slot);
            out.reveal = out.reveal || need_reveal;
            if (verbose)
                Logf("apply: slot %d -> %d target=%d defense=%d",
                     action.slot, entry.detail.id, action.target,
                     use_defense ? 1 : 0);
        } else {
            out.failed++;
            out.errors.push_back("slot " + std::to_string(action.slot) + ": " +
                                 why);
            Logf("apply: slot %d 写回失败：%s", action.slot, why.c_str());
        }
    }

    DWORD plan_t1 = GetTickCount();
    /* 只有真正改写了槽位才需要刷新 UI / 回读校验；全跳过时不再白跑一遍
     * 整个指令槽列表。 */
    if (out.applied > 0) {
        bool normal = !snap.state.abnormality;
        auto flush = [&]() {
            bool ok = SyncSlotUi(arena, out.reveal, normal, changed_action_ptrs);
            out.ui_synced = ok;
            Logf("ui: 刷新指令槽 UI %s", ok ? "成功" : "失败");
            if (normal) {
                bool whole = RefreshUiWhole(arena);
                Logf("ui: 普通战整体刷新 %s", whole ? "成功" : "失败");
            }
        };
        flush();

        std::vector<const Slot *> bad_slots;
        std::vector<const PlanAction *> bad_actions;
        std::vector<int> bad_got;
        DWORD plan_t2 = GetTickCount();
        if (!RecheckApplied(arena, snap, changed_plan, bad_slots, bad_actions,
                            bad_got)) {
            std::string detail;
            for (size_t i = 0; i < bad_slots.size(); i++) {
                if (!detail.empty())
                    detail += ", ";
                detail += "slot " + std::to_string(bad_slots[i]->slot_id) +
                          " " + std::to_string(bad_got[i]) + "->" +
                          std::to_string(
                              bad_actions[i]->index >= 0 &&
                                      bad_actions[i]->index <
                                          (int)bad_slots[i]->available.size()
                                  ? bad_slots[i]
                                        ->available[bad_actions[i]->index]
                                        .detail.id
                                  : 0);
            }
            Logf("check: 回调检查未生效：%s", detail.c_str());
            Logf("check: 回调检查：%d 槽未生效，重试一次",
                 (int)bad_slots.size());
            for (size_t i = 0; i < bad_slots.size(); i++)
                RetryAction(arena, snap, *bad_slots[i], *bad_actions[i]);
            bad_slots.clear();
            bad_actions.clear();
            bad_got.clear();
            RecheckApplied(arena, snap, changed_plan, bad_slots, bad_actions,
                           bad_got);
            flush();
        }
        out.recheck_failed = (int)bad_slots.size();
        if (!bad_slots.empty()) {
            std::string ids;
            for (const Slot *slot : bad_slots) {
                if (!ids.empty())
                    ids += ",";
                ids += std::to_string(slot->slot_id);
            }
            out.errors.push_back("回调检查仍有槽未生效：" + ids);
        }
        Logf("apply phase: 写入=%dms UI=%dms 校验=%dms",
             (int)(plan_t1 - plan_t0), (int)(plan_t2 - plan_t1),
             (int)(GetTickCount() - plan_t2));
    } else {
        Logf("apply phase: 无写入 %dms", (int)(GetTickCount() - plan_t0));
    }
}

}  // namespace smartp
