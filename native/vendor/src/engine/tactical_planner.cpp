#include "tactical_planner.h"
#include "smartp/clash_dp.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numeric>
#include <set>

namespace smartp {
namespace {

// 食指「指令目标」权重：默认 8.0（高于空闲拼点 +6）。可用环境变量覆盖。
double IndexTargetWeight() {
    const char* raw = std::getenv("SMARTP_INDEX_TARGET_WEIGHT");
    if (raw && raw[0]) {
        const double value = std::atof(raw);
        if (value > 0.0 && value < 100.0)
            return value;
    }
    return 6.0;
}

// 带指令标记技能的权重：默认 12.0（高于指令目标）。
double MarkedSkillWeight() {
    const char* raw = std::getenv("SMARTP_MARKED_SKILL_WEIGHT");
    if (raw && raw[0]) {
        const double value = std::atof(raw);
        if (value > 0.0 && value < 100.0)
            return value;
    }
    return 8.0;
}

bool enabled(const ToggleState& state, const char* id) {
    return state.IsEnabled(id);
}

bool has(const UnitView& u, const std::string& id) {
    return u.FindBuff(id) || u.HasKeyword(id);
}

bool contains(const std::vector<int>& ids, int id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// Index 人格身上带着当前回合的指令阶段（IndexPrescriptYi_0..3 等）。
bool hasPrescriptStage(const UnitView& u) {
    static const char* kPrefixes[] = {"IndexPrescriptYi_", "IndexPrescriptDon_", "IndexPrescriptFaust_"};
    for (const char* prefix : kPrefixes)
        for (int i = 0; i < 4; ++i)
            if (has(u, std::string(prefix) + std::to_string(i))) return true;
    return false;
}

bool sameOwner(const SlotView& a, const SlotView& b) {
    return a.ownerInstanceId && b.ownerInstanceId ? a.ownerInstanceId == b.ownerInstanceId
        : a.ownerPersonalityId != 0 && a.ownerPersonalityId == b.ownerPersonalityId;
}

bool hasS3(const SlotView& s) {
    for (const auto& k : s.availableSkills)
        if (k.usable && k.IsAttack() && !k.IsEgo() && k.tier == 3) return true;
    return false;
}

bool hasDefense(const SlotView& s, int id) {
    for (const auto& k : s.availableSkills)
        if (k.usable && k.IsDefense() && k.id == id) return true;
    return false;
}

bool isSlotLockedByCorrosion(const SlotView& s) {
    for (const auto& k : s.availableSkills)
        if (k.HasTag("EgoCorrosion")) return true;
    return false;
}

bool isDefenseBlockedByCorrosion(const SlotView& s, const UnitView& u) {
    return isSlotLockedByCorrosion(s) || !u.IsActionable() ||
           u.HasKeyword("EgoCorrosion") || u.HasActiveBuff("EgoErosion") || u.HasActiveBuff("Erosion");
}

struct Option {
    int index, target;
    bool clash;
    double win, damage;
};

struct Choices {
    const Snapshot& snap;
    const SlotView& slot;
    const UnitView& unit;
    const CompiledRulePass& pass;
    const TurnPlan& plan;
    std::vector<Option> options;

    Choices(const Snapshot& s, const SlotView& sl, const UnitView& u,
            const CompiledRulePass& p, const TurnPlan& pl)
        : snap(s), slot(sl), unit(u), pass(p), plan(pl) {
        if (isSlotLockedByCorrosion(sl)) return;
        const bool defBlocked = isDefenseBlockedByCorrosion(sl, u);
        const auto ban = pass.ComputeBanSet(s, sl, &u);
        const bool prescriptUnit = hasPrescriptStage(u);
        for (int i = 0; i < int(sl.availableSkills.size()); ++i) {
            const auto& k = sl.availableSkills[i];
            if (!k.usable || (k.IsDefense() && (defBlocked || ban.IsDefenseBanned(k.defType)))) continue;
            if (k.IsDefense() && !ban.IsSkillBanned(k, sl, nullptr))
                options.push_back({i, -1, false, 0, 0});
            for (const auto& e : s.enemySlots) {
                const auto* foe = s.FindUnitForSlot(e);
                if ((foe && !foe->alive) || ban.IsSkillBanned(k, sl, foe)) continue;
                // 指令标对象即使没有指向本槽位也可以主动打过去，否则指令永远只能在“对方正好打你”时成立。
                const bool prescriptFoe = prescriptUnit && foe && has(*foe, "IndexPrescriptTargetToEnemy");
                const auto* enemySkill = e.GetEnemyPlannedSkill();
                auto it = p.effectiveThreatIndex.find(e.slotId);
                bool incoming = it != p.effectiveThreatIndex.end() && contains(it->second, sl.slotId);
                bool targeted = contains(sl.currentTargetSlotIds, e.slotId);
                if (k.targetFixed && !targeted) continue;
                if (!prescriptFoe && s.encounterType != EncounterType::AbnormalityFocused && !targeted && !incoming &&
                    !(s.enemySlots.size() == 1 && sl.currentTargetSlotIds.empty())) continue;
                bool incomingSameUnit = incoming;
                if (!incomingSameUnit && it != p.effectiveThreatIndex.end()) {
                    for (int tid : it->second) {
                        if (const auto* ts = s.FindMySlot(tid); ts && sameOwner(*ts, sl)) {
                            incomingSameUnit = true;
                            break;
                        }
                    }
                }
                const bool wedgeEvadeConvert =
                    (k.id == 1031604 && foe && foe->GetBuffStack("WedgeMarkGreen") >= 4) ||
                    (k.id == 1101704 && foe && foe->GetBuffStack("WedgeMarkYellow") >= 4);
                const bool duelCounterAttack =
                    (k.defType == DefenseType::Counter && k.canDuel &&
                     s.encounterType == EncounterType::AbnormalityFocused);
                const bool soloEvadeTarget =
                    (k.defType == DefenseType::Evade &&
                     s.encounterType == EncounterType::AbnormalityFocused &&
                     incomingSameUnit);
                bool redirect = s.encounterType == EncounterType::AbnormalityFocused && sl.speed > e.speed &&
                                enemySkill && !enemySkill->targetFixed;
                bool clash = (k.canDuel || wedgeEvadeConvert) && enemySkill && enemySkill->canDuel &&
                             (enemySkill->IsAttack() || enemySkill->defType == DefenseType::Counter) &&
                             it != p.effectiveThreatIndex.end() && !it->second.empty() && (incoming || redirect);
                if (k.IsDefense() && !incoming && !clash && !wedgeEvadeConvert && !duelCounterAttack && !soloEvadeTarget) continue;
                const double win = clash ? EstimateClashWinRate(k, *enemySkill, &u, foe) : 0;
                const double damage = EstimateSkillDamageProxy(k, u.sp,
                    u.offenseLevel + k.skillLevelCorrection - (foe ? foe->defenseLevel : 0));
                options.push_back({i, e.slotId, clash, win, damage});
            }
        }
    }

    const SkillView& skill(const Option& o) const { return slot.availableSkills[o.index]; }

    const UnitView* foe(const Option& o) const {
        const auto* e = snap.FindEnemySlot(o.target);
        return e ? snap.FindUnitForSlot(*e) : nullptr;
    }

    bool coveredElsewhere(int target) const {
        for (const auto& a : plan.actions) {
            if (a.mySlotId == slot.slotId || a.targetEnemySlotId != target) continue;
            const auto* other = snap.FindMySlot(a.mySlotId);
            const auto* e = snap.FindEnemySlot(target);
            if (!other || !e || a.chosenSkillIndex < 0 || size_t(a.chosenSkillIndex) >= other->availableSkills.size()) continue;
            const auto& k = other->availableSkills[a.chosenSkillIndex];
            const auto* es = e->GetEnemyPlannedSkill();
            auto it = pass.effectiveThreatIndex.find(target);
            if (k.canDuel && es && es->canDuel && it != pass.effectiveThreatIndex.end() &&
                (contains(it->second, a.mySlotId) || (!es->targetFixed && other->speed > e->speed &&
                  snap.encounterType == EncounterType::AbnormalityFocused)) &&
                (a.kind == ActionKind::Clash || a.kind == ActionKind::RuleForce)) return true;
        }
        return false;
    }

    bool isIncoming(int target) const {
        auto it = pass.effectiveThreatIndex.find(target);
        return it != pass.effectiveThreatIndex.end() && contains(it->second, slot.slotId);
    }

    // 速度更快的 Native 队友（尚未被策略覆写）大概率会由原版自动接走瞄准自己的敌槽，
    // 慢速食指槽若抢指该敌槽会被原版更快队友顶掉拼点、变成单方面攻击。
    bool likelyClashedByFasterNativeAlly(int target) const {
        if (snap.encounterType != EncounterType::AbnormalityFocused) return false;
        auto it = pass.effectiveThreatIndex.find(target);
        if (it == pass.effectiveThreatIndex.end()) return false;
        for (int allySlotId : it->second) {
            if (allySlotId == slot.slotId) continue;
            const auto* other = snap.FindMySlot(allySlotId);
            if (!other || other->speed <= slot.speed) continue;
            const auto* a = plan.FindActionForSlot(allySlotId);
            if (!a || a->kind == ActionKind::Native) return true;
        }
        return false;
    }

    // 若已有速度不低于本槽（且更早提交）的己方槽接走了该敌槽拼点，本槽再指过去就是单方面攻击（必中）。
    bool oneSidedBehindClash(int target) const {
        for (const auto& a : plan.actions) {
            if (a.mySlotId == slot.slotId || a.targetEnemySlotId != target) continue;
            const auto* other = snap.FindMySlot(a.mySlotId);
            const auto* e = snap.FindEnemySlot(target);
            if (!other || !e || a.chosenSkillIndex < 0 || size_t(a.chosenSkillIndex) >= other->availableSkills.size()) continue;
            const auto& k = other->availableSkills[a.chosenSkillIndex];
            const auto* es = e->GetEnemyPlannedSkill();
            auto it = pass.effectiveThreatIndex.find(target);
            if (k.canDuel && es && es->canDuel && it != pass.effectiveThreatIndex.end() &&
                (contains(it->second, a.mySlotId) || (!es->targetFixed && other->speed > e->speed &&
                  snap.encounterType == EncounterType::AbnormalityFocused)) &&
                (a.kind == ActionKind::Clash || a.kind == ActionKind::RuleForce) &&
                (other->speed > slot.speed || (other->speed == slot.speed && other->slotId < slot.slotId))) {
                return true;
            }
        }
        return false;
    }

    const Option* current(const PlannedSlotAction& a) const {
        for (const auto& o : options)
            if (o.index == a.chosenSkillIndex && o.target == a.targetEnemySlotId) return &o;
        return nullptr;
    }

    template<class Score> const Option* best(Score score) const {
        const Option* pick = nullptr;
        double high = -1e30;
        for (const auto& o : options) {
            const double value = score(o);
            if (std::isfinite(value) && value > high) { pick = &o; high = value; }
        }
        return pick;
    }

    double value(const Option& o) const {
        return (o.clash && !coveredElsewhere(o.target) ? 10.0 * o.win : 0) +
               o.damage * (o.clash ? o.win : 1.0);
    }
};

const double skip = -HUGE_VAL;

void select(const Choices& c, const Option& o, const char* id, PlannedSlotAction& a, TurnPlan& plan) {
    const bool hasRule = id && id[0] != '\0';
    if (hasRule && a.ruleId.empty()) ++plan.ruleHitCount;
    const auto& k = c.skill(o);
    a.chosenSkillIndex = o.index;
    a.chosenSkillId = k.id;
    a.targetEnemySlotId = o.target;
    a.useDefenseSkill = k.IsDefense();
    a.tier = hasRule ? DecisionTier::RuleForce : DecisionTier::ClashWin;
    a.kind = o.clash ? ActionKind::Clash : k.IsDefense() ? ActionKind::Guard : ActionKind::Unopposed;
    a.winRate = o.win;
    a.l0WinRate = 0;
    a.expectedDealt = (k.IsAttack() || k.defType == DefenseType::Counter) ? o.damage * (o.clash ? o.win : 1) : 0;
    a.expectedTaken = 0;
    a.netScore = a.expectedDealt;
    a.ruleId = hasRule ? id : "";
    a.reason = hasRule ? (std::string("TACTIC:") + id) : std::string("CLASH_FIRST_YIELD");
}

const Option* defense(const Choices& c, int id) {
    return c.best([&](const Option& o) {
        return c.skill(o).id == id && c.skill(o).IsDefense()
             ? (o.clash && !c.coveredElsewhere(o.target) ? 2.0 + o.win
               : (o.target >= 0 ? 1.0 + std::min(0.5, c.value(o) * 0.001) : 0.0)) : skip;
    });
}

bool marked(const SkillView& k) {
    return k.HasTag("PrescriptMarked") || k.HasTag("IndexPrescriptTargetMarkToEnemy");
}

bool awakening(const SkillView& k) {
    return k.IsEgo() && k.HasTag("EgoAwakening") && !k.HasTag("EgoCorrosion");
}

const Option* ding(const Choices& c, const ToggleState& state) {
    for (const auto& s : c.snap.mySlots) {
        if (sameOwner(s, c.slot)) { if (s.slotId != c.slot.slotId) return nullptr; break; }
    }
    const auto& u = c.unit;
    const int card = has(u, "HanafudaOne") ? 1 : has(u, "HanafudaTwo") ? 2 : has(u, "HanafudaThree") ? 3 : 0;
    if (!card) return nullptr;
    const char* affinity[] = {"", "wrath", "sloth", "gloom"};
    auto color = [&](const SkillView& k) {
        return k.sinAffinity.empty() ? k.id == 1081300 + card : detail::ToLowerAscii(k.sinAffinity) == affinity[card];
    };
    if (auto o = c.best([&](const Option& o) {
        const auto& k = c.skill(o);
        return k.IsAttack() && !k.IsEgo() && color(k) ? c.value(o) : skip;
    })) return o;
    const auto* combo = u.FindBuff("HanafudaCombo");
    const int points = u.GetBuffPotency("HanafudaCombo") + 2 + int(has(u, "HanafudaMatchedLastTurn"));
    const bool finisher = combo && (points >= 5 || combo->turn == 0);
    if ((state.dingEgoFinisher && finisher) || state.dingEgoRefill) {
        if (auto o = c.best([&](const Option& o) {
            const auto& k = c.skill(o);
            return k.IsAttack() && awakening(k) && color(k) ? c.value(o) : skip;
        })) return o;
    }
    return defense(c, 1081304);
}

int unlock(const UnitView& u) {
    for (int i = 3; i >= 1; --i) if (has(u, "UnlockBuffAlly_" + std::to_string(i))) return i;
    return u.GetBuffStack("UnlockBuff_Base");
}

bool isFavoredClash(const SkillView& k, double win) {
    return k.HasTag("ClashFavored") || k.HasTag("ClashDominating") || win >= 0.55;
}

const Option* bestFreshClash(const Choices& c, bool markedOnly) {
    return c.best([&](const Option& o) {
        const auto& k = c.skill(o);
        if (!k.IsAttack() || k.IsEgo()) return skip;
        if (markedOnly && !marked(k)) return skip;
        if (!o.clash || c.coveredElsewhere(o.target) || c.likelyClashedByFasterNativeAlly(o.target)) return skip;
        auto* foe = c.foe(o);
        const bool target = foe && has(*foe, "IndexPrescriptTargetToEnemy");
        // 若带印记技能本身就能打成优势，优先保留带印记技能。
        const bool favMarked = marked(k) && isFavoredClash(k, o.win);
        return (favMarked ? 500.0 : 0.0) + 1000.0 * o.win + (target ? 20.0 : 0.0) +
               (c.isIncoming(o.target) ? 5.0 : 0.0) + c.value(o) * 0.01;
    });
}

const Option* bestFreshEvade(const Choices& c, int preferredTarget) {
    return c.best([&](const Option& o) {
        const auto& k = c.skill(o);
        if (k.defType != DefenseType::Evade || o.target < 0) return skip;
        if (c.coveredElsewhere(o.target) || c.likelyClashedByFasterNativeAlly(o.target)) return skip;
        if (!o.clash && !c.isIncoming(o.target)) return skip;
        return (o.target == preferredTarget ? 100.0 : 0.0) +
               (c.isIncoming(o.target) ? 20.0 : 0.0) +
               (o.clash ? 10.0 : 0.0) + o.win;
    });
}

// 先优先把技能拼完，再做指令；若指令与拼点冲突则指令让步，但只要带印记技能本身是优势就仍以指令优先；
// 若本槽所有攻击技能接拼点都是劣势（< 0.40）且有可用闪避，则换闪避保命。
struct IndexDecision {
    const Option* option = nullptr;
    const char* ruleId = "id.index_prescript";
    bool yieldedToClash = false;
};

IndexDecision indexCommand(const Choices& c) {
    int pid = c.unit.personalityId;
    const double targetWeight = IndexTargetWeight();
    const double markedWeight = MarkedSkillWeight();
    const std::string prefix = pid == 10115 ? "IndexPrescriptYi_" : pid == 10314 ? "IndexPrescriptDon_" : "IndexPrescriptFaust_";
    int stage = -1;
    for (int i = 3; i >= 0; --i) if (has(c.unit, prefix + std::to_string(i))) { stage = i; break; }
    if (stage < 0) return {};
    const Option* pick = c.best([&](const Option& o) {
        const auto& k = c.skill(o);
        if (!k.IsAttack()) return skip;
        auto* foe = c.foe(o);
        bool target = foe && has(*foe, "IndexPrescriptTargetToEnemy");
        const bool covered = c.coveredElsewhere(o.target) || c.likelyClashedByFasterNativeAlly(o.target);
        const bool freshClash = o.clash && !covered;
        const bool oneSided = !o.clash || c.oneSidedBehindClash(o.target);
        const double chance = oneSided ? 1.0 : o.win;
        double priority = 0;
        if (stage == 3) {
            if (k.IsEgo()) return skip;
            if (foe && foe->hp > 0 && chance * o.damage >= foe->hp) priority += 2;
            // 三阶段原本只考虑击杀；这里让「被指令标记的技能」优先于普通技能。
            if (marked(k)) priority += markedWeight;
            priority += 0.5 * targetWeight * int(target);
        } else if (stage == 2 && pid == 10115) {
            if (k.IsEgo()) return skip;
            if (c.unit.GetBuffStack("StackYisangSpecialSkill") < 9) {
                const int special = std::min(int(k.coins.size()), std::max(0, unlock(c.unit) + k.tier - 2));
                if (!marked(k) && !special) return skip;
                // 带印记技能若为优势或必中单方面，优先指令；否则兼顾赫尔墨斯叠层。
                const double markBonus = (marked(k) && (!o.clash || isFavoredClash(k, o.win))) ? 2.5 : 1.5;
                priority += markBonus * int(marked(k)) + special * chance + targetWeight * int(target);
            } else {
                if (k.id == 1011505) priority += 4;
                priority += int(marked(k)) + int(target);
            }
        } else {
            bool ok = marked(k) && !k.IsEgo();
            if (stage == 2) ok = awakening(k) || (ok && k.tier == 3 && (pid != 10314 || k.id == 1031407));
            if (!ok) return skip;
            priority += targetWeight * int(target) + chance;
            if (stage == 2 && !k.IsEgo() && chance >= 0.65) priority += 1;
        }
        // 空闲拼点 +6；指令目标权重默认 8（高于空闲拼点），可在设置里调整。
        if (freshClash) priority += 6.0;
        else if (covered) priority -= 0.5;
        if (freshClash && c.isIncoming(o.target)) priority += 0.05;
        return 1000 * priority + c.value(o);
    });

    // 冲突检测：
    // 1) 若指令方案本身已是「优势」新鲜拼点 -> 指令优先，不让步；
    // 2) 若指令方案没去接空闲拼点或拼点劣势，而场上存在优势空闲拼点：
    //    先看带印记技能自己能否打成优势空闲拼点（兼顾拼点+指令），不行再完全让步给最强拼点技能。
    const Option* clash = bestFreshClash(c, false);
    if (clash) {
        const bool pickIsFresh = pick && pick->clash &&
            !c.coveredElsewhere(pick->target) && !c.likelyClashedByFasterNativeAlly(pick->target);
        const bool pickFavored = pickIsFresh && isFavoredClash(c.skill(*pick), pick->win);
        if (!pickFavored) {
            // 两个攻击技能都劣势（最强攻击拼点也 < 0.40）→ 若有闪避则换闪避
            if (clash->win < 0.40 && (!pickIsFresh || pick->win < 0.40)) {
                const int prefTarget = pickIsFresh ? pick->target : clash->target;
                if (const Option* ev = bestFreshEvade(c, prefTarget)) {
                    return {ev, "", true};
                }
            }
            const bool targetConflict = !pickIsFresh && clash->win >= 0.45;
            const bool skillConflict = pickIsFresh && pick->win < 0.55 &&
                isFavoredClash(c.skill(*clash), clash->win) && clash->win >= pick->win + 0.20;
            if (targetConflict || skillConflict) {
                const Option* markedClash = bestFreshClash(c, true);
                if (markedClash && isFavoredClash(c.skill(*markedClash), markedClash->win)) {
                    return {markedClash, "id.index_prescript", false};
                }
                return {clash, "", true};
            }
        }
    }
    return {pick, "id.index_prescript", false};
}

double huntScore(const Choices& c, const Option& o) {
        const auto& k = c.skill(o);
        auto* foe = c.foe(o);
        if (!foe || !o.clash || !k.IsAttack() || k.IsEgo()) return skip;
        if (c.unit.personalityId == 10716) {
            if (foe->GetBuffStack("DuelEdgeAlly") != 5 || (k.id != 1071603 && k.id != 1071606)) return skip;
            return c.value(o);
        }
        if (!has(*foe, "TeachersPreyRodion") || k.id / 100 != 10916) return skip;
        SkillView adjusted = k;
        double multiplier = 1.15;
        if (k.id == 1091607) {
            for (auto& coin : adjusted.coins) ++coin.power;
            if (c.unit.GetBuffStack("AccelBullet") > 0) for (auto& coin : adjusted.coins) ++coin.power;
            if (foe->maxHp > 0 && foe->hp * 2 <= foe->maxHp) multiplier *= 1.5;
        }
        auto* es = c.snap.FindEnemySlot(o.target)->GetEnemyPlannedSkill();
        return multiplier * EstimateClashDamage(adjusted, *es, c.unit, *foe);
}

void assignHunts(const Snapshot& snap, const CompiledRulePass& pass, TurnPlan& plan) {
    struct Candidate { size_t slot; Option option; double score; };
    std::vector<Candidate> candidates;
    for (size_t i = 0; i < snap.mySlots.size(); ++i) {
        const auto& s = snap.mySlots[i];
        auto* u = snap.FindUnitForSlot(s);
        if (!u || !u->IsActionable() || (u->personalityId != 10916 && u->personalityId != 10716)) continue;
        Choices c(snap,s,*u,pass,plan);
        if (const auto* o = c.best([&](const Option& x){return huntScore(c,x);}))
            candidates.push_back({i,*o,huntScore(c,*o)});
    }
    std::stable_sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b){return a.score > b.score;});
    std::set<int> claimed;
    for (const auto& item : candidates) {
        const auto& target = item.option;
        if (claimed.count(target.target)) continue;
        auto& slot = snap.mySlots[item.slot];
        Choices c(snap,slot,*snap.FindUnitForSlot(slot),pass,plan);
        // Free the requested clash before claiming it. Preserve another rule's committed action.
        std::vector<std::pair<size_t,Option>> moves;
        bool free = true;
        if (c.coveredElsewhere(target.target)) {
            for (size_t j = 0; j < plan.actions.size(); ++j) {
                const auto& a = plan.actions[j];
                if (j == item.slot || a.targetEnemySlotId != target.target ||
                    (a.kind != ActionKind::Clash && a.kind != ActionKind::RuleForce)) continue;
                auto* u = snap.FindUnitForSlot(snap.mySlots[j]);
                if (!u || !a.ruleId.empty()) { free = false; break; }
                Choices other(snap,snap.mySlots[j],*u,pass,plan);
                const Option* alt = other.best([&](const Option& o) {
                    if (o.target < 0 || o.target == target.target || claimed.count(o.target) ||
                        other.coveredElsewhere(o.target) || other.skill(o).IsEgo() || !other.skill(o).IsAttack()) return skip;
                    return other.value(o);
                });
                if (!alt) {
                    // A later, faster hunter can take this redirect after the former attacker has selected.
                    auto* e = snap.FindEnemySlot(target.target);
                    if (j < item.slot && e && e->GetEnemyPlannedSkill() && !e->GetEnemyPlannedSkill()->targetFixed &&
                        slot.speed > e->speed && snap.encounterType == EncounterType::AbnormalityFocused) {
                        if (auto* previous = other.current(a)) {
                            auto oneSided = *previous;
                            oneSided.clash = false; oneSided.win = 0.0;
                            moves.emplace_back(j,oneSided);
                            continue;
                        }
                    }
                    free = false; break;
                }
                moves.emplace_back(j,*alt);
            }
        }
        if (!free) continue;
        for (const auto& move : moves) {
            const auto& s = snap.mySlots[move.first];
            Choices other(snap,s,*snap.FindUnitForSlot(s),pass,plan);
            select(other,move.second,"id.thumb_hunt",plan.actions[move.first],plan);
        }
        select(c,target,"id.thumb_hunt",plan.actions[item.slot],plan);
        claimed.insert(target.target);
    }
}

int setupSkill(const Choices& c) {
    const auto& u = c.unit;
    switch (u.personalityId) {
    case 10110: case 10514: {
        int butterflies = 0, longBullets = 0, shortBullets = 0;
        for (const auto& a : c.plan.actions) {
            const auto* s = c.snap.FindMySlot(a.mySlotId);
            if (!s || !sameOwner(*s,c.slot)) continue;
            switch (a.chosenSkillId) {
            case 1011001: butterflies += 2; break;
            case 1011002: butterflies += 6; break;
            case 1011003: butterflies += 8; break;
            case 1051401: longBullets += 2; break;
            case 1051402: shortBullets += 3; break;
            case 1051403:
                if (u.GetBuffStack("MeursaultSporeBulletLong") > 2) longBullets += 3;
                ++shortBullets;
                break;
            }
        }
        if (u.personalityId == 10110) {
            const int stock = u.GetBuffPotency("BulletLament") + u.GetBuffTurn("BulletLament");
            return stock < std::max(1,butterflies) ? 1011004 : 0;
        }
        const int lng = u.GetBuffStack("MeursaultSporeBulletLong"), sh = u.GetBuffStack("MeursaultSporeBulletShort");
        return lng + sh == 0 || lng < longBullets || sh < shortBullets ? 1051404 : 0;
    }
    case 10611: return hasDefense(c.slot, 1061107) && !has(u, "FullReloadConsumed") ? 1061107 : 0;
    case 10916: {
        int stock = u.GetBuffStack("AccelBullet");
        const bool lowCost = u.GetBuffStack("FutureEyeOnRodion") < 4;
        return stock < 5 && (stock <= 1 || (lowCost && c.plan.actions.size() > 1)) ? 1091604 : 0;
    }
    case 10213:
        for (const auto& s : c.snap.mySlots) if (sameOwner(s, c.slot)) {
            auto* a = c.plan.FindActionForSlot(s.slotId);
            if (a && a->chosenSkillId == 1021305) return 0;
        }
        return u.GetBuffStack("ArrowShiFau") > 0 && !has(u, "SnipingArrowMode") ? 1021304 : 0;
    default: return 0;
    }
}

int dawnFaustCello(const UnitView& u) {
    return std::max({
        u.GetBuffStack("StigmaWorkshopCelloCaseOne"),
        u.GetBuffStack("StigmaWorkshopCelloCaseTwo"),
        u.GetBuffStack("StigmaWorkshopCelloCaseThree"),
        u.GetBuffStack("StigmaWorkshopCelloCase1"),
        u.GetBuffStack("StigmaWorkshopCelloCase2"),
        u.GetBuffStack("StigmaWorkshopCelloCase3")
    });
}

int dawnGregorHand(const UnitView& u) {
    return std::max({
        u.GetBuffStack("StigmaWorkshopHandStep1"),
        u.GetBuffStack("StigmaWorkshopHandStep2"),
        u.GetBuffStack("StigmaWorkshopHandStep3")
    });
}

void assignDawnConversions(const Snapshot& snap, const CompiledRulePass& pass, TurnPlan& plan) {
    std::set<const UnitView*> visited;
    for (size_t i = 0; i < snap.mySlots.size(); ++i) {
        const auto* u = snap.FindUnitForSlot(snap.mySlots[i]);
        if (!u || !u->IsActionable() || visited.count(u)) continue;
        const int pid = u->personalityId;
        if (pid != 10216 && pid != 11216) continue;
        visited.insert(u);

        const int stacks = (pid == 10216) ? dawnFaustCello(*u) : dawnGregorHand(*u);
        if (stacks < 30) continue;

        const int s3Id = pid * 100 + 3;
        const int defId = pid * 100 + 4;
        std::vector<size_t> unitSlots;
        for (size_t j = 0; j < snap.mySlots.size(); ++j) {
            if (snap.FindUnitForSlot(snap.mySlots[j]) == u) unitSlots.push_back(j);
        }

        // 若任一行动槽已有可用普通三技（1021603 -> 迸射-正午 / 1121603 -> 黎明将至），
        // 优先确保该槽打出三技，并避免同回合在其它槽重复切守备（两者互斥且每回合限一次）。
        size_t bestS3Slot = size_t(-1);
        Option bestS3Opt{};
        double bestS3Score = -1e30;
        for (size_t idx : unitSlots) {
            const auto& sl = snap.mySlots[idx];
            Choices c(snap, sl, *u, pass, plan);
            if (const auto* opt = c.best([&](const Option& o) {
                const auto& k = c.skill(o);
                if (!k.IsAttack() || k.id != s3Id) return skip;
                const auto* foe = c.foe(o);
                const int statusSum = foe ? (foe->GetBuffPotency("Combustion") + foe->GetBuffPotency("Vibration")) : 0;
                const bool fresh = o.clash && !c.coveredElsewhere(o.target);
                return (fresh ? 100.0 + 40.0 * o.win : 0.0) + statusSum * 0.5 + c.value(o);
            })) {
                const double sc = (opt->clash && !c.coveredElsewhere(opt->target) ? 100.0 + 40.0 * opt->win : 0.0) + c.value(*opt);
                if (sc > bestS3Score) {
                    bestS3Score = sc;
                    bestS3Slot = idx;
                    bestS3Opt = *opt;
                }
            }
        }
        if (bestS3Slot != size_t(-1)) {
            if (plan.actions[bestS3Slot].chosenSkillId != s3Id) {
                Choices c(snap, snap.mySlots[bestS3Slot], *u, pass, plan);
                select(c, bestS3Opt, "gen.defense_s3", plan.actions[bestS3Slot], plan);
            }
            continue;
        }

        // 浮士德带「过热的棺」时，守备 1021604 不会转化为「正午的解体」。
        if (pid == 10216 && has(*u, "CaseOverheating")) continue;

        // 无可用三技时，选择损失最小的槽位切守备转大（1021604 -> 正午的解体 / 1121604 -> 黎明将至）。
        size_t bestDefSlot = size_t(-1);
        Option bestDefOpt{};
        double bestDefRank = -1e30;
        for (size_t idx : unitSlots) {
            const auto& sl = snap.mySlots[idx];
            if (hasS3(sl)) continue;
            Choices c(snap, sl, *u, pass, plan);
            const auto* opt = c.best([&](const Option& o) {
                const auto& k = c.skill(o);
                if (!k.IsDefense() || k.id != defId) return skip;
                const auto* foe = c.foe(o);
                const int statusSum = foe ? (foe->GetBuffPotency("Combustion") + foe->GetBuffPotency("Vibration")) : 0;
                if (o.clash && !c.coveredElsewhere(o.target)) return 200.0 + 40.0 * o.win + statusSum * 0.5;
                if (o.target >= 0) return 100.0 + statusSum * 0.5 + std::min(20.0, c.value(o) * 0.1);
                return 0.0;
            });
            if (!opt) continue;
            const double rank = (opt->target >= 0 ? 1000.0 : 0.0) - plan.actions[idx].expectedDealt;
            if (rank > bestDefRank) {
                bestDefRank = rank;
                bestDefSlot = idx;
                bestDefOpt = *opt;
            }
        }
        if (bestDefSlot != size_t(-1)) {
            Choices c(snap, snap.mySlots[bestDefSlot], *u, pass, plan);
            select(c, bestDefOpt, "gen.defense_s3", plan.actions[bestDefSlot], plan);
        }
    }
}

std::string wedgeAffinity(const SkillView& k) {
    if (!k.sinAffinity.empty()) return detail::ToLowerAscii(k.sinAffinity);
    switch (k.id) {
    case 1031601: case 1101702: case 1111602: return "sloth";
    case 1031602: case 1101701: return "gluttony";
    case 1031603: case 1031604: case 1031605:
    case 1101703: case 1101704: case 1101705:
    case 1111603: case 1111604: case 1111605: case 1111606: case 1111608: return "pride";
    case 1111601: return "lust";
    default: return "";
    }
}

int wedgeMarkForSkill(const Choices& c, const Option& o) {
    const int sid = c.skill(o).id;
    const auto* foe = c.foe(o);
    if (!foe) return 0;
    if (sid == 1031604) return foe->GetBuffStack("WedgeMarkGreen");
    if (sid == 1101704) return foe->GetBuffStack("WedgeMarkYellow");
    return 0;
}

void wedgeEffectiveMetrics(const Choices& c, const Option& o, bool comboActive, int markStacks,
                           double& outWin, double& outDmg) {
    const auto& k = c.skill(o);
    const auto* foe = c.foe(o);
    const auto* es = (o.target >= 0 && c.snap.FindEnemySlot(o.target))
        ? c.snap.FindEnemySlot(o.target)->GetEnemyPlannedSkill() : nullptr;
    outWin = o.win;
    outDmg = o.damage;

    if (markStacks >= 4 && (k.id == 1031604 || k.id == 1101704)) {
        SkillView adj = k;
        adj.defType = DefenseType::Attack;
        adj.canDuel = true;
        adj.basePower = std::max(adj.basePower, 5) + std::min(4, markStacks / 2) + (comboActive ? 3 : 0);
        if (adj.coins.size() < 3) {
            adj.coins.assign(3, CoinView{CoinOp::Add, 4});
        }
        if (k.id == 1101704) adj.coins.push_back(adj.coins.back()); // 末币重用
        outWin = (o.clash && es) ? EstimateClashWinRate(adj, *es, &c.unit, foe) : 1.0;
        const double dmgMult = (1.0 + 0.06 * std::min(8, markStacks)) *
                               (comboActive ? (k.id == 1031604 ? 1.50 : 1.30) : 1.0);
        outDmg = EstimateSkillDamageProxy(adj, c.unit.sp,
            c.unit.offenseLevel + adj.skillLevelCorrection - (foe ? foe->defenseLevel : 0)) * dmgMult;
        return;
    }

    if (!comboActive) return;

    if (k.id == 1031603 || k.id == 1101703) {
        SkillView adj = k;
        adj.basePower += 3;
        if (o.clash && es) outWin = EstimateClashWinRate(adj, *es, &c.unit, foe);
        outDmg = EstimateSkillDamageProxy(adj, c.unit.sp,
            c.unit.offenseLevel + adj.skillLevelCorrection - (foe ? foe->defenseLevel : 0)) *
            (k.id == 1031603 ? 1.40 : 1.30);
    } else if (k.id == 1031601 || k.id == 1101701) {
        SkillView adj = k;
        adj.basePower += 2;
        if (!adj.coins.empty()) adj.coins.push_back(adj.coins.back());
        if (o.clash && es) outWin = EstimateClashWinRate(adj, *es, &c.unit, foe);
        outDmg = EstimateSkillDamageProxy(adj, c.unit.sp,
            c.unit.offenseLevel + adj.skillLevelCorrection - (foe ? foe->defenseLevel : 0));
    }
}

void assignWedgeCombos(const Snapshot& snap, const ToggleState& state,
                       const CompiledRulePass& pass, TurnPlan& plan) {
    const bool wedgeOn = enabled(state, "id.wedge_combo");
    const bool defS3On = enabled(state, "gen.defense_s3");
    if (!wedgeOn && !defS3On) return;

    std::vector<size_t> donSlots, sinSlots, outisSlots;
    bool hasDawnGregor = false;
    for (const auto& u : snap.units) {
        if (u.isAlly && u.alive && u.personalityId == 11216) hasDawnGregor = true;
    }
    for (size_t i = 0; i < snap.mySlots.size(); ++i) {
        const auto* u = snap.FindUnitForSlot(snap.mySlots[i]);
        if (!u || !u->IsActionable()) continue;
        if (u->personalityId == 10316) donSlots.push_back(i);
        else if (u->personalityId == 11017) sinSlots.push_back(i);
        else if (u->personalityId == 11116) outisSlots.push_back(i);
    }

    bool donConverted = false, sinConverted = false;
    std::set<size_t> usedDon, usedSin;

    // 1. 堂吉诃德 (10316) & 辛克莱 (11017) 双人同色共鸣连携（傲慢 S3/闪避转大、怠惰 堂S1+辛S2、暴食 堂S2+辛S1）
    if (wedgeOn && !donSlots.empty() && !sinSlots.empty()) {
        bool donUsedS1 = false, donUsedPride = false;
        bool sinUsedS1 = false, sinUsedPride = false;
        std::vector<std::string> affinities = {"pride", "sloth", "gluttony"};
        for (size_t idx : donSlots) {
            for (const auto& k : snap.mySlots[idx].availableSkills) {
                if (!k.usable || k.IsEgo()) continue;
                std::string a = wedgeAffinity(k);
                if (!a.empty() && std::find(affinities.begin(), affinities.end(), a) == affinities.end()) {
                    affinities.push_back(std::move(a));
                }
            }
        }

        while (true) {
            size_t bestD = size_t(-1), bestS = size_t(-1);
            Option bestDOpt{}, bestSOpt{};
            double bestPairScore = -1e30;
            bool bestDConv = false, bestSConv = false;
            bool bestDIsS1 = false, bestDIsPride = false, bestSIsS1 = false, bestSIsPride = false;

            for (size_t dIdx : donSlots) {
                if (usedDon.count(dIdx)) continue;
                const auto& dSlot = snap.mySlots[dIdx];
                const auto* dUnit = snap.FindUnitForSlot(dSlot);
                if (!dUnit) continue;
                Choices dc(snap, dSlot, *dUnit, pass, plan);
                const auto* dBase = dc.current(plan.actions[dIdx]);
                const double dBaseWin = (dBase && dBase->clash) ? dBase->win : 0.0;

                for (size_t sIdx : sinSlots) {
                    if (usedSin.count(sIdx)) continue;
                    const auto& sSlot = snap.mySlots[sIdx];
                    const auto* sUnit = snap.FindUnitForSlot(sSlot);
                    if (!sUnit) continue;
                    Choices sc(snap, sSlot, *sUnit, pass, plan);
                    const auto* sBase = sc.current(plan.actions[sIdx]);
                    const double sBaseWin = (sBase && sBase->clash) ? sBase->win : 0.0;

                    auto coveredByThirdParty = [&](int targetSlotId) -> bool {
                        for (size_t k = 0; k < plan.actions.size(); ++k) {
                            if (k == dIdx || k == sIdx) continue;
                            const auto& a = plan.actions[k];
                            if (a.targetEnemySlotId != targetSlotId) continue;
                            const auto* other = snap.FindMySlot(a.mySlotId);
                            const auto* e = snap.FindEnemySlot(targetSlotId);
                            if (!other || !e || a.chosenSkillIndex < 0 || size_t(a.chosenSkillIndex) >= other->availableSkills.size()) continue;
                            const auto& sk = other->availableSkills[a.chosenSkillIndex];
                            const auto* es = e->GetEnemyPlannedSkill();
                            auto it = pass.effectiveThreatIndex.find(targetSlotId);
                            if (sk.canDuel && es && es->canDuel && it != pass.effectiveThreatIndex.end() &&
                                (contains(it->second, a.mySlotId) || (!es->targetFixed && other->speed > e->speed &&
                                  snap.encounterType == EncounterType::AbnormalityFocused)) &&
                                (a.kind == ActionKind::Clash || a.kind == ActionKind::RuleForce)) return true;
                        }
                        return false;
                    };

                    for (const std::string& aff : affinities) {
                        struct Cand { Option opt; double score; bool conv; bool isS1; bool isPride; bool isEvadeEnabler; };
                        auto collectCands = [&](const Choices& c, int pid, bool alreadyConv, bool usedS1, bool usedPride, double baseWin) {
                            std::vector<Cand> out;
                            const bool slotHasS3 = hasS3(c.slot);
                            const int s1Id = pid * 100 + 1;
                            const int s2Id = pid * 100 + 2;
                            const int s3Id = pid * 100 + 3;
                            const int defId = pid * 100 + 4;
                            const char* ownMark = (pid == 10316) ? "WedgeMarkGreen" : "WedgeMarkYellow";

                            for (const auto& o : c.options) {
                                const auto& k = c.skill(o);
                                if (k.IsEgo() || wedgeAffinity(k) != aff) continue;
                                const int marks = wedgeMarkForSkill(c, o);
                                const bool conv = (k.id == defId && marks >= 4);
                                const bool evadeEnabler = (k.id == defId && marks < 4);
                                // 4+ 楔印闪避转强三技 (1031605/1101705) 每回合限一次；即使同槽带普通三技也可转（多槽时扣小分优先转无三技槽）。
                                if (conv && alreadyConv) continue;
                                double evadeWin = 0.0;
                                if (evadeEnabler) {
                                    // 普通闪避仅在「傲慢共鸣」且存在未被队友拼走的真实敌方攻击、且闪避胜率合理时作为共鸣搭档，绝不空放闪避。
                                    if (aff != "pride" || o.target < 0 || !c.isIncoming(o.target) || coveredByThirdParty(o.target)) continue;
                                    const auto* esSlot = snap.FindEnemySlot(o.target);
                                    const auto* es = esSlot ? esSlot->GetEnemyPlannedSkill() : nullptr;
                                    if (!es || (!es->IsAttack() && es->defType != DefenseType::Counter)) continue;
                                    evadeWin = EstimateClashWinRate(k, *es, &c.unit, c.foe(o));
                                    if (evadeWin < 0.45) continue;
                                }
                                if (k.IsDefense() && !conv && !evadeEnabler) continue;

                                const bool triggersS1 = (k.id == s1Id && !usedS1);
                                const bool triggersPride = ((k.id == s3Id || conv) && !usedPride);
                                const bool comboActive = triggersS1 || triggersPride;

                                double effWin = o.win, effDmg = o.damage;
                                wedgeEffectiveMetrics(c, o, comboActive, marks, effWin, effDmg);

                                const bool fresh = o.clash && !coveredByThirdParty(o.target);
                                // 拼点安全底线：原本能稳定赢拼点时，不为了凑连携换一个必输的低胜率拼点。
                                if (!evadeEnabler && fresh && effWin < 0.45 && baseWin >= 0.65) continue;

                                double val = 0.0;
                                if (conv) val += 120.0 + 4.0 * std::min(8, marks) + (triggersPride ? 40.0 : 0.0) - (slotHasS3 ? 25.0 : 0.0);
                                else if (k.id == s3Id) val += 70.0 + (triggersPride ? 40.0 : 0.0);
                                else if (k.id == s1Id) {
                                    const auto* foe = c.foe(o);
                                    const int curOwnMark = foe ? foe->GetBuffStack(ownMark) : 0;
                                    val += 20.0 + (triggersS1 ? 38.0 + (curOwnMark < 4 ? 10.0 : 0.0) : 0.0);
                                } else if (k.id == s2Id) {
                                    val += 24.0;
                                } else if (evadeEnabler) {
                                    val += 6.0 + 16.0 * evadeWin;
                                }
                                if (fresh) val += 30.0 * effWin;
                                if (!evadeEnabler) val += effDmg * (o.clash ? effWin : 1.0) * 0.45;
                                out.push_back({o, val, conv, triggersS1, triggersPride, evadeEnabler});
                            }
                            return out;
                        };

                        auto dCands = collectCands(dc, 10316, donConverted, donUsedS1, donUsedPride, dBaseWin);
                        auto sCands = collectCands(sc, 11017, sinConverted, sinUsedS1, sinUsedPride, sBaseWin);
                        if (dCands.empty() || sCands.empty()) continue;

                        for (const auto& dC : dCands) {
                            for (const auto& sC : sCands) {
                                // 至少一方必须真正触发尚未用过的 [ComboSkill]；且不能双方都是普通闪避。
                                const bool anyCombo = dC.isS1 || dC.isPride || sC.isS1 || sC.isPride;
                                if (!anyCombo) continue;
                                if (dC.isEvadeEnabler && !sC.isPride) continue;
                                if (sC.isEvadeEnabler && !dC.isPride) continue;
                                // 普通闪避搭档的目标若被搭档本人拼走，则该闪避永远不会触发，禁止空放。
                                if (dC.isEvadeEnabler && sC.opt.clash && sC.opt.target == dC.opt.target) continue;
                                if (sC.isEvadeEnabler && dC.opt.clash && dC.opt.target == sC.opt.target) continue;

                                double pairScore = dC.score + sC.score;
                                // 避免双方同时去抢同一个拼点目标，尽量分担拼点。
                                if (dC.opt.clash && sC.opt.clash && dC.opt.target >= 0 && dC.opt.target == sC.opt.target) {
                                    pairScore -= 35.0;
                                }
                                if (pairScore > bestPairScore) {
                                    bestPairScore = pairScore;
                                    bestD = dIdx; bestS = sIdx;
                                    bestDOpt = dC.opt; bestSOpt = sC.opt;
                                    bestDConv = dC.conv; bestSConv = sC.conv;
                                    bestDIsS1 = dC.isS1; bestDIsPride = dC.isPride;
                                    bestSIsS1 = sC.isS1; bestSIsPride = sC.isPride;
                                }
                            }
                        }
                    }
                }
            }

            if (bestD == size_t(-1) || bestS == size_t(-1)) break;
            {
                Choices dc(snap, snap.mySlots[bestD], *snap.FindUnitForSlot(snap.mySlots[bestD]), pass, plan);
                select(dc, bestDOpt, "id.wedge_combo", plan.actions[bestD], plan);
            }
            {
                Choices sc(snap, snap.mySlots[bestS], *snap.FindUnitForSlot(snap.mySlots[bestS]), pass, plan);
                select(sc, bestSOpt, "id.wedge_combo", plan.actions[bestS], plan);
            }
            usedDon.insert(bestD);
            usedSin.insert(bestS);
            if (bestDConv) donConverted = true;
            if (bestSConv) sinConverted = true;
            if (bestDIsS1) donUsedS1 = true;
            if (bestDIsPride) donUsedPride = true;
            if (bestSIsS1) sinUsedS1 = true;
            if (bestSIsPride) sinUsedPride = true;
        }
    }

    // 2. 堂吉诃德 / 辛克莱未配对槽位（或单人在场 / 仅开守备转三技）时，敌方达 4 层楔印仍用闪避转强化技。
    auto convertWedgeEvadeSolo = [&](const std::vector<size_t>& slots, int pid, bool& alreadyConv,
                                     const std::set<size_t>& used) {
        if (alreadyConv) return;
        const int defId = pid * 100 + 4;
        const char* ruleId = wedgeOn ? "id.wedge_combo" : "gen.defense_s3";
        size_t bestSlot = size_t(-1);
        Option bestOpt{};
        double bestScore = -1e30;
        for (size_t idx : slots) {
            if (used.count(idx)) continue;
            const auto& sl = snap.mySlots[idx];
            const bool slotHasS3 = hasS3(sl);
            const auto* u = snap.FindUnitForSlot(sl);
            if (!u) continue;
            Choices c(snap, sl, *u, pass, plan);
            if (const auto* opt = c.best([&](const Option& o) {
                if (c.skill(o).id != defId) return skip;
                const int marks = wedgeMarkForSkill(c, o);
                if (marks < 4) return skip;
                double effWin = o.win, effDmg = o.damage;
                wedgeEffectiveMetrics(c, o, false, marks, effWin, effDmg);
                const bool fresh = o.clash && !c.coveredElsewhere(o.target);
                return (fresh ? 100.0 + 30.0 * effWin : 0.0) + 10.0 * std::min(8, marks) + effDmg * 0.2;
            })) {
                const int marks = wedgeMarkForSkill(c, *opt);
                const double sc = (opt->clash && !c.coveredElsewhere(opt->target) ? 100.0 : 0.0)
                                + 10.0 * std::min(8, marks) - (slotHasS3 ? 50.0 : 0.0)
                                - plan.actions[idx].expectedDealt * 0.1;
                if (sc > bestScore) {
                    bestScore = sc;
                    bestSlot = idx;
                    bestOpt = *opt;
                }
            }
        }
        if (bestSlot != size_t(-1)) {
            const auto& sl = snap.mySlots[bestSlot];
            Choices c(snap, sl, *snap.FindUnitForSlot(sl), pass, plan);
            select(c, bestOpt, ruleId, plan.actions[bestSlot], plan);
            alreadyConv = true;
        }
    };
    convertWedgeEvadeSolo(donSlots, 10316, donConverted, usedDon);
    convertWedgeEvadeSolo(sinSlots, 11017, sinConverted, usedSin);

    // 3. 楔子事务所代表 奥提斯 (11116)：优先黎明-楔子大招 (1111608 / 1111606)、
    //    三技 1111603（3 层楔子 +6 拼点威力，黎明虫在场额外 +1 黎明-楔子）、二技弃一技循环 (1111602+1111601)、满 25 势头保持进攻触发阵势。
    if (!wedgeOn) return;
    bool outisHasAttackSlot = false;
    for (size_t idx : outisSlots) {
        if (!plan.actions[idx].useDefenseSkill) { outisHasAttackSlot = true; break; }
    }
    for (size_t idx : outisSlots) {
        const auto& sl = snap.mySlots[idx];
        const auto* u = snap.FindUnitForSlot(sl);
        if (!u) continue;
        Choices c(snap, sl, *u, pass, plan);
        const int breathPot = u->GetBuffPotency("Breath");
        const int wedgeStacks = u->GetBuffStack("WedgeOffice");

        auto adjustedWin = [&](const Option& o, int extraBasePower, int extraCoinPower) -> double {
            if (!o.clash || (extraBasePower == 0 && extraCoinPower == 0)) return o.win;
            const auto* esSlot = snap.FindEnemySlot(o.target);
            const auto* es = esSlot ? esSlot->GetEnemyPlannedSkill() : nullptr;
            if (!es) return o.win;
            SkillView adj = c.skill(o);
            adj.basePower += extraBasePower;
            if (extraCoinPower != 0) {
                for (auto& coin : adj.coins) coin.power += extraCoinPower;
            }
            return EstimateClashWinRate(adj, *es, u, c.foe(o));
        };

        auto bestSkillOpt = [&](int skillId, int extraBasePower, int extraCoinPower, bool vibFinalDiv8) -> const Option* {
            return c.best([&](const Option& o) {
                const auto& k = c.skill(o);
                if (!k.IsAttack() || k.id != skillId) return skip;
                const auto* foe = c.foe(o);
                const int vibBonus = (vibFinalDiv8 && foe) ? std::min(2, foe->GetBuffPotency("Vibration") / 8) : 0;
                const double win = adjustedWin(o, extraBasePower + vibBonus, extraCoinPower);
                const bool fresh = o.clash && !c.coveredElsewhere(o.target);
                return (fresh ? 100.0 + 40.0 * win : 0.0) + o.damage * (o.clash ? win : 1.0);
            });
        };

        const int ultCoinBonus = std::min(2, breathPot / 8);
        if (const auto* o = bestSkillOpt(1111608, 0, ultCoinBonus, true)) {
            select(c, *o, "id.wedge_combo", plan.actions[idx], plan);
            outisHasAttackSlot = true;
            continue;
        }
        if (const auto* o = bestSkillOpt(1111606, 0, ultCoinBonus, true)) {
            select(c, *o, "id.wedge_combo", plan.actions[idx], plan);
            outisHasAttackSlot = true;
            continue;
        }
        {
            const int wedgeClashBonus = (wedgeStacks >= 3) ? 6 : 0;
            if (hasDawnGregor || wedgeClashBonus > 0) {
                if (const auto* o = bestSkillOpt(1111603, wedgeClashBonus, 0, false)) {
                    const double win = adjustedWin(*o, wedgeClashBonus, 0);
                    const double minWin = hasDawnGregor ? 0.50 : 0.55;
                    if (!o->clash || win >= minWin) {
                        select(c, *o, "id.wedge_combo", plan.actions[idx], plan);
                        outisHasAttackSlot = true;
                        continue;
                    }
                }
            }
        }
        // 同槽同时存在二技(1111602)与一技(1111601)时，优先二技弃掉一技并为楔子全队挂贯穿增伤。
        bool has1 = false, has2 = false;
        for (const auto& k : sl.availableSkills) {
            if (!k.usable || !k.IsAttack()) continue;
            if (k.id == 1111601) has1 = true;
            if (k.id == 1111602) has2 = true;
        }
        if (has1 && has2 && !hasS3(sl) && plan.actions[idx].chosenSkillId == 1111601) {
            const int s2PowerBonus = std::min(3, wedgeStacks);
            if (const auto* o = bestSkillOpt(1111602, s2PowerBonus, 0, false)) {
                const double win = adjustedWin(*o, s2PowerBonus, 0);
                if (!o->clash || win >= 0.50) {
                    select(c, *o, "id.wedge_combo", plan.actions[idx], plan);
                    outisHasAttackSlot = true;
                    continue;
                }
            }
        }
        // 势头达 25 层时，攻击结束自动触发「展开楔形阵势」(1111605)（每回合一次）；仅当尚无进攻槽时避免切闪避错过连携。
        if (u->GetBuffStack("ComboWedge") >= 25 && !outisHasAttackSlot && plan.actions[idx].useDefenseSkill) {
            if (const auto* o = c.best([&](const Option& opt) {
                const auto& k = c.skill(opt);
                if (!k.IsAttack() || k.IsEgo()) return skip;
                if (opt.clash && opt.win < 0.45) return skip;
                const bool fresh = opt.clash && !c.coveredElsewhere(opt.target);
                return (fresh ? 100.0 + 30.0 * opt.win : 0.0) + c.value(opt);
            })) {
                select(c, *o, "id.wedge_combo", plan.actions[idx], plan);
                outisHasAttackSlot = true;
            }
        }
    }
}

std::vector<size_t> dashboardOrder(const Snapshot& snap) {
    std::vector<size_t> order(snap.mySlots.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return snap.mySlots[a].speed > snap.mySlots[b].speed;
    });
    return order;
}

int envyAResonSum(const std::vector<bool>& isEnvy) {
    int cur = 0, sum = 0;
    for (bool v : isEnvy) {
        if (v) {
            ++cur;
        } else {
            if (cur >= 3) sum += cur;
            cur = 0;
        }
    }
    if (cur >= 3) sum += cur;
    return sum;
}

bool unitHasIncomingAttackThreat(const Snapshot& snap, const CompiledRulePass& pass, const UnitView& unit) {
    for (const auto& entry : pass.effectiveThreatIndex) {
        const auto* es = snap.FindEnemySlot(entry.first);
        if (!es) continue;
        const auto* eu = snap.FindUnitForSlot(*es);
        if (eu && !eu->alive) continue;
        const auto* esk = es->GetEnemyPlannedSkill();
        if (esk && (esk->defType == DefenseType::Guard || esk->defType == DefenseType::Evade)) continue;
        for (int tid : entry.second) {
            const auto* ms = snap.FindMySlot(tid);
            if (ms && snap.FindUnitForSlot(*ms) == &unit) return true;
        }
    }
    return false;
}

bool actionIsEnvy(const Snapshot& snap, size_t slotIdx, const PlannedSlotAction& a) {
    const auto& sl = snap.mySlots[slotIdx];
    if (a.chosenSkillIndex >= 0 && size_t(a.chosenSkillIndex) < sl.availableSkills.size()) {
        return detail::ToLowerAscii(sl.availableSkills[a.chosenSkillIndex].sinAffinity) == "envy";
    }
    if (a.chosenSkillId != 0) {
        for (const auto& sk : sl.availableSkills) {
            if (sk.id == a.chosenSkillId) return detail::ToLowerAscii(sk.sinAffinity) == "envy";
        }
    }
    return false;
}

int plannedEnvyAbsoluteResonance(const Snapshot& snap, const TurnPlan& plan, size_t forceEnvySlot = size_t(-1)) {
    const auto order = dashboardOrder(snap);
    std::vector<bool> flags;
    flags.reserve(order.size());
    for (size_t idx : order) {
        if (idx >= plan.actions.size()) {
            flags.push_back(false);
            continue;
        }
        flags.push_back((idx == forceEnvySlot) || actionIsEnvy(snap, idx, plan.actions[idx]));
    }
    return envyAResonSum(flags);
}

int convertSkill(const Choices& c) {
    if (hasS3(c.slot)) return 0;
    const auto& u = c.unit;
    switch (u.personalityId) {
    case 10306: case 10715: case 10814: case 11012: case 11115: {
        // 敌方必须实际有攻击/反击瞄准该角色（对敌方 Guard 守备切反击毫无意义）。
        if (!unitHasIncomingAttackThreat(c.snap, c.pass, c.unit)) return 0;
        // 真实 6+ 槽局按「仪表盘速度序实际已选方案的嫉妒完全共鸣之和 >= 6」判定，避免中间断链误切反击；
        // 小于 6 槽的合成快照则兼容外部显式传入的 envyAbsoluteResonanceTotal。
        if (c.snap.mySlots.size() >= 6) {
            size_t selfIdx = size_t(-1);
            for (size_t i = 0; i < c.snap.mySlots.size(); ++i) {
                if (c.snap.mySlots[i].slotId == c.slot.slotId) { selfIdx = i; break; }
            }
            if (plannedEnvyAbsoluteResonance(c.snap, c.plan, selfIdx) < 6) return 0;
        } else if (c.snap.envyAbsoluteResonanceTotal < 6) {
            return 0;
        }
        return u.personalityId * 100 + 4;
    }
    }
    return 0;
}

bool isMiddle(int pid) {
    return pid == 10306 || pid == 10715 || pid == 10814 || pid == 11012 || pid == 11115;
}

bool needsIdentityPass(int pid) {
    switch (pid) {
    case 10110: case 10115: case 10212: case 10213: case 10214: case 10216:
    case 10314: case 10316: case 10512: case 10514: case 10611: case 10710: case 10716:
    case 10813: case 10916: case 11017: case 11116: case 11216: return true;
    default: return isMiddle(pid);
    }
}

bool supportReady(const Choices& c) {
    for (const auto& k : c.slot.availableSkills)
        if (k.id == 1021204 && k.usable && k.HasTag("SupportDefenseReady")) return true;
    if (!c.snap.hasThreatData) return false;
    for (const auto& entry : c.pass.effectiveThreatIndex) {
        auto* e = c.snap.FindEnemySlot(entry.first);
        if (!e || !e->GetEnemyPlannedSkill() || !e->GetEnemyPlannedSkill()->IsAttack() ||
            c.coveredElsewhere(e->slotId)) continue;
        for (int target : entry.second) {
            const auto* ally = c.snap.FindMySlot(target);
            if (ally && !sameOwner(*ally,c.slot)) return true;
        }
    }
    return false;
}

struct CountGrant { int skill; bool sinking; int hit, amount; };
constexpr CountGrant grants[] = {
#include "../../generated/count_grants.inc"
};

int remaining(const SkillView& k, bool sinking, int count) {
    if (count <= 0 || k.defType == DefenseType::Evade || k.defType == DefenseType::Guard) return count;
    const auto& seq = sinking ? k.sinkingSequence : k.ruptureSequence;
    if (!seq.empty()) {
        for (int amount : seq) { count += amount; if (count <= 0) return 0; }
        return count;
    }
    if (sinking && k.HasTag("SinkingDeluge")) return 0;
    const auto* first = std::lower_bound(std::begin(grants), std::end(grants), k.id,
        [](const CountGrant& g, int id){return g.skill < id;});
    const int hits = std::max(1, int(k.coins.size()));
    for (int n = 0; n <= hits; ++n) {
        if (n && --count <= 0) return 0;
        for (auto* g = first; g != std::end(grants) && g->skill == k.id; ++g)
            if (g->sinking == sinking && g->hit == n) count += g->amount;
    }
    return count;
}

using Ledger = std::map<const UnitView*, std::pair<int,int>>;
struct Impact {
    std::vector<const UnitView*> targets;
    bool rupture = false, sinking = false;
};

Impact impact(const Choices& c, const Option& o, const Ledger& ledger) {
    Impact out;
    const auto& k = c.skill(o);
    if (k.IsAttack() || (k.defType == DefenseType::Counter && o.clash)) {
        if (auto* foe = c.foe(o)) out.targets.push_back(foe);
    }
    if (k.defType == DefenseType::Counter && !o.clash && c.unit.remainingCounters > 0) {
        for (const auto& t : c.pass.effectiveThreatIndex) {
            if (!contains(t.second, c.slot.slotId) || c.coveredElsewhere(t.first)) continue;
            auto* s = c.snap.FindEnemySlot(t.first);
            if (!s || !s->GetEnemyPlannedSkill() || !s->GetEnemyPlannedSkill()->IsAttack()) continue;
            auto* foe = c.snap.FindUnitForSlot(*s);
            if (foe && std::find(out.targets.begin(),out.targets.end(),foe) == out.targets.end()) out.targets.push_back(foe);
        }
    }
    for (auto* t : out.targets) {
        auto it = ledger.find(t);
        if (it == ledger.end()) continue;
        const auto [r,s] = it->second;
        out.rupture |= r > 0 && remaining(k, false, r) == 0;
        out.sinking |= s > 0 && remaining(k, true, s) == 0;
    }
    return out;
}

int skillMaxRoll(const SkillView& k) {
    int roll = k.basePower;
    for (const auto& c : k.coins) {
        if (c.op == CoinOp::Add) roll += std::max(0, c.power);
    }
    return roll;
}

int middleFatherSkillRank(const SkillView& k) {
    switch (k.id) {
    case 1111501: case 1111505: return 1; // 1技：踏碎 / 剖开你的肚子（二形态）
    case 1111502: case 1111506: return 2; // 2技：别这样就被玩坏了！ / 穿腹[莱瓦汀]（二形态）
    case 1111503: case 1111507: return 3; // 3技：仇怨重踏 / 即刻处刑[莱瓦汀]（二形态）
    default: return k.tier > 0 ? k.tier : 3;
    }
}

bool isSpiderHousePersonality(int pid) {
    switch (pid) {
    case 10115: // 蜘蛛巢 食指 父辈 李箱
    case 10215: // 蜘蛛巢 环指 子辈 浮士德
    case 10314: // 食指 代行者 堂吉诃德（蜘蛛巢食指子辈）
    case 10614: // 蜘蛛巢 环指 父辈 鸿璐
    case 10716: // 蜘蛛巢 拇指 子辈 希斯克利夫
    case 10814: // 蜘蛛巢 中指 子辈 以实玛利
    case 10916: // 蜘蛛巢 拇指 父辈 罗佳
    case 11015: // 蜘蛛巢 小指 子辈 辛克莱
    case 11115: // 蜘蛛巢 中指 父辈 奥提斯
        return true;
    default:
        return false;
    }
}

bool isSpiderHouseAlly(const UnitView& u, const UnitView* ryoshu) {
    if (!u.isAlly || !u.alive || u.isAssistance) return false;
    if (&u == ryoshu || u.personalityId == 10415) return false;
    if (u.HasKeyword("SPIDER_HOUSE_CANCELED")) return false;
    if (u.HasKeyword("SPIDER_HOUSE") || u.HasKeyword("SPIDER_HOUSE_FATHER") ||
        u.HasKeyword("SPIDER_HOUSE_DISCIPLE")) {
        return true;
    }
    return isSpiderHousePersonality(u.personalityId);
}

int spiderBladeSkillRank(const SkillView& k) {
    switch (k.id) {
    case 1041501: return 1; // 1技：三连
    case 1041502: return 2; // 2技：三连-残
    case 1041503: return 3; // 3技：空间斩
    case 1041507: return 4; // 强化3技：空间斩-残（最高保留与施放优先级）
    default: return k.tier > 0 ? k.tier : 1;
    }
}

SkillView spiderBladeAdjustedSkill(const SkillView& k, const UnitView& u, const UnitView* foe) {
    SkillView adj = k;
    if (!k.IsAttack() || k.IsEgo()) return adj;
    const int breathPot = u.GetBuffPotency("Breath");
    const int echoPast = std::max(0, std::min(9, u.GetBuffStack("SojiRyoshuEchoPast")));
    const int entangle = std::max(0, std::min(4, u.GetBuffStack("SojiRyoshuEntangle")));
    const int burnBleed = foe ? (foe->GetBuffPotency("Combustion") + foe->GetBuffPotency("Laceration")) : 0;

    if (k.id == 1041501 || k.id == 1041502) {
        if (breathPot >= 6) {
            for (auto& coin : adj.coins) ++coin.power;
        }
        adj.basePower += std::min(2, burnBleed / 6);
    } else if (k.id == 1041503) {
        adj.basePower += std::min(5, breathPot / 4) + std::min(5, burnBleed / 6);
    } else if (k.id == 1041507) {
        adj.basePower = std::max(1, adj.basePower - entangle);
        if (entangle > 0 && adj.coins.size() >= 2) {
            const CoinView firstCoin = adj.coins.front();
            adj.coins.insert(adj.coins.end() - 1, size_t(entangle), firstCoin);
        }
        if (echoPast > 0 && !adj.coins.empty()) {
            adj.coins.back().power += echoPast;
        }
    }
    if (foe && has(*foe, "SojiRyoshuEchoFuture")) {
        adj.basePower += 1; // 被动「时空残像分裂」：对残影目标最终威力 +1 且全币转红币
    }
    return adj;
}

void spiderBladeOptionMetrics(const Choices& c, const Option& o, double& outWin, double& outDmg) {
    outWin = o.win;
    outDmg = o.damage;
    const auto& k = c.skill(o);
    if (c.unit.personalityId != 10415 || !k.IsAttack() || k.IsEgo()) return;
    const auto* foe = c.foe(o);
    const SkillView adj = spiderBladeAdjustedSkill(k, c.unit, foe);
    if (o.clash && o.target >= 0) {
        if (const auto* esSlot = c.snap.FindEnemySlot(o.target)) {
            if (const auto* es = esSlot->GetEnemyPlannedSkill()) {
                outWin = EstimateClashWinRate(adj, *es, &c.unit, foe);
            }
        }
    }
    const int echoPast = std::max(0, std::min(9, c.unit.GetBuffStack("SojiRyoshuEchoPast")));
    double dmgMult = 1.0;
    if (k.id == 1041503) dmgMult *= (1.0 + 0.05 * echoPast);
    else if (k.id == 1041507) dmgMult *= (1.25 + 0.04 * echoPast);
    if (foe && has(*foe, "SojiRyoshuEchoFuture")) dmgMult *= 1.15;
    outDmg = EstimateSkillDamageProxy(adj, c.unit.sp,
        c.unit.offenseLevel + adj.skillLevelCorrection - (foe ? foe->defenseLevel : 0)) * dmgMult;
}

void assignSpiderBlade(const Snapshot& snap, const ToggleState& state,
                       const CompiledRulePass& pass, TurnPlan& plan) {
    if (!enabled(state, "id.spider_blade")) return;

    std::set<const UnitView*> visited;
    for (size_t i = 0; i < snap.mySlots.size(); ++i) {
        const auto* u = snap.FindUnitForSlot(snap.mySlots[i]);
        if (!u || !u->IsActionable() || u->personalityId != 10415 || visited.count(u)) continue;
        visited.insert(u);

        std::vector<size_t> unitSlots;
        for (size_t j = 0; j < snap.mySlots.size(); ++j) {
            if (snap.FindUnitForSlot(snap.mySlots[j]) == u && !isSlotLockedByCorrosion(snap.mySlots[j])) {
                unitSlots.push_back(j);
            }
        }
        if (unitSlots.empty()) continue;

        // 1. 统计场上存活非助战蜘蛛巢友方数量：
        //    守备「残像步」(1041504) 战斗开始指定最后编入的 1 名蜘蛛巢友方（断缘 SojiRyoshuEntangle >= 1 时
        //    每次额外指定 1 名 = 2 名），每回合最多触发 2 次，对目标发动「天杀」(1041505) 造成 120% 体力上限固定伤害。
        int spiderAllies = 0;
        for (const auto& ally : snap.units) {
            if (isSpiderHouseAlly(ally, u)) ++spiderAllies;
        }

        std::set<size_t> tianShaSlots;
        if (spiderAllies > 0 && !isDefenseBlockedByCorrosion(snap.mySlots[unitSlots.front()], *u)) {
            const int entangle = u->GetBuffStack("SojiRyoshuEntangle");
            const int killsPerEvade = (entangle >= 1) ? 2 : 1;
            const int neededEvade = std::min(2, (spiderAllies + killsPerEvade - 1) / killsPerEvade);

            struct EvadeCand {
                size_t slotIdx;
                Option opt;
                double sacrificeCost;
            };
            std::vector<EvadeCand> cands;
            std::set<int> usedEvadeTargets;

            // 先按牺牲成本排序（优先献祭 1 技槽 -> 2 技槽 -> 3 技槽 -> 空间斩-残槽）
            std::vector<std::pair<double, size_t>> slotRankOrder;
            for (size_t idx : unitSlots) {
                const auto& sl = snap.mySlots[idx];
                int maxRank = 0, minRank = 99;
                for (const auto& k : sl.availableSkills) {
                    if (!k.usable || !k.IsAttack() || k.IsEgo()) continue;
                    const int r = spiderBladeSkillRank(k);
                    maxRank = std::max(maxRank, r);
                    minRank = std::min(minRank, r);
                }
                if (minRank == 99) minRank = 0;
                const double cost = maxRank * 10000.0 + minRank * 1000.0 +
                                    std::min(900.0, plan.actions[idx].expectedDealt);
                slotRankOrder.emplace_back(cost, idx);
            }
            std::stable_sort(slotRankOrder.begin(), slotRankOrder.end(),
                [](const std::pair<double, size_t>& a, const std::pair<double, size_t>& b) {
                    return a.first < b.first;
                });

            for (const auto& entry : slotRankOrder) {
                if (int(tianShaSlots.size()) >= neededEvade) break;
                const size_t idx = entry.second;
                const auto& sl = snap.mySlots[idx];
                Choices c(snap, sl, *u, pass, plan);
                const Option* evOpt = c.best([&](const Option& o) {
                    const auto& k = c.skill(o);
                    if (!k.IsDefense() || k.id != 1041504) return skip;
                    if (o.target >= 0) {
                        if (c.coveredElsewhere(o.target)) return skip; // 绝不抢走队友拼点
                        const auto* esSlot = snap.FindEnemySlot(o.target);
                        const auto* es = esSlot ? esSlot->GetEnemyPlannedSkill() : nullptr;
                        if (es && !es->IsAttack() && es->defType != DefenseType::Counter) return skip;
                        const bool dup = usedEvadeTargets.count(o.target) > 0;
                        return (dup ? 120.0 : 200.0) + (esSlot ? esSlot->speed * 2.0 : 0.0) +
                               (c.isIncoming(o.target) ? 20.0 : 0.0);
                    }
                    return 100.0; // 无指向闪避（普通战或无自身来袭时稳定触发 [StartBattle] 天杀）
                });
                if (!evOpt) continue;
                select(c, *evOpt, "id.spider_blade", plan.actions[idx], plan);
                tianShaSlots.insert(idx);
                if (evOpt->target >= 0) usedEvadeTargets.insert(evOpt->target);
            }
        }

        // 2. 其余非天杀槽位优化：
        //    - 准确按纠缠/断缘/呼吸/烧流估算「空间斩-残」(1041507) 与「空间斩」(1041503) 威力；
        //    - 优先确保至少 1 个攻击槽打向带「残影」(SojiRyoshuEchoFuture) 的敌方（触发「必然杀」1041506、
        //      全币转红币、最终威力 +1 及 +1 纠缠；三技/空间斩-残触发时必然杀群打全部残影敌方）。
        bool anyEchoFutureEnemy = false;
        for (const auto& eu : snap.units) {
            if (!eu.isAlly && eu.alive && has(eu, "SojiRyoshuEchoFuture")) {
                anyEchoFutureEnemy = true;
                break;
            }
        }

        std::vector<size_t> atkSlots;
        for (size_t idx : unitSlots) {
            if (!tianShaSlots.count(idx)) atkSlots.push_back(idx);
        }
        if (atkSlots.empty()) continue;

        bool hitEchoFuture = false;
        // 优先处理带「空间斩-残」(1041507) 或「空间斩」(1041503) 的槽位
        std::stable_sort(atkSlots.begin(), atkSlots.end(), [&](size_t a, size_t b) {
            int ra = 0, rb = 0;
            for (const auto& k : snap.mySlots[a].availableSkills) if (k.usable && k.IsAttack() && !k.IsEgo()) ra = std::max(ra, spiderBladeSkillRank(k));
            for (const auto& k : snap.mySlots[b].availableSkills) if (k.usable && k.IsAttack() && !k.IsEgo()) rb = std::max(rb, spiderBladeSkillRank(k));
            return ra > rb;
        });

        for (size_t idx : atkSlots) {
            const auto& sl = snap.mySlots[idx];
            Choices c(snap, sl, *u, pass, plan);
            bool has1041507 = false;
            for (const auto& k : sl.availableSkills) {
                if (k.usable && k.id == 1041507) { has1041507 = true; break; }
            }
            const bool needEcho = anyEchoFutureEnemy && !hitEchoFuture;
            if (!has1041507 && !needEcho) continue;

            // 若当前已选方案已满足（已打 1041507 且已打残影或无需残影），直接记录跳过
            const auto* cur = c.current(plan.actions[idx]);
            const auto* curFoe = cur ? c.foe(*cur) : nullptr;
            const bool curIsEcho = curFoe && has(*curFoe, "SojiRyoshuEchoFuture");
            if (cur && (!has1041507 || c.skill(*cur).id == 1041507) && (!needEcho || curIsEcho)) {
                if (curIsEcho) hitEchoFuture = true;
                continue;
            }

            if (const auto* bestOpt = c.best([&](const Option& o) {
                const auto& k = c.skill(o);
                if (!k.IsAttack() || k.IsEgo()) return skip;
                const auto* foe = c.foe(o);
                const bool isEcho = foe && has(*foe, "SojiRyoshuEchoFuture");
                if (has1041507 && k.id != 1041507 && !isEcho) return skip;
                if (!has1041507 && !isEcho) return skip;
                double win = 0.0, dmg = 0.0;
                spiderBladeOptionMetrics(c, o, win, dmg);
                if (o.clash && win < 0.45) return skip;
                const bool fresh = o.clash && !c.coveredElsewhere(o.target);
                const int rank = spiderBladeSkillRank(k);
                double sc = (fresh ? 120.0 + 60.0 * win : 0.0) + dmg * (o.clash ? win : 1.0);
                if (k.id == 1041507) sc += 260.0;
                if (isEcho) sc += (rank >= 3 ? 220.0 : 120.0);
                return sc;
            })) {
                select(c, *bestOpt, "id.spider_blade", plan.actions[idx], plan);
                const auto* pickedFoe = c.foe(*bestOpt);
                if (pickedFoe && has(*pickedFoe, "SojiRyoshuEchoFuture")) hitEchoFuture = true;
            }
        }
    }
}

void assignSoloSpecials(const Snapshot& snap, const ToggleState& state,
                        const CompiledRulePass& pass, TurnPlan& plan) {
    if (!enabled(state, "gen.solo_evade")) return;

    // A. 蜘蛛巢 拇指 父辈 罗佳 (10916)：预知眼开启期间自带被动闪避「预知」(1091608)，
    //    受到单方面攻击/红币/拼点失败会自动触发闪避，因此优先用攻击技能去拼点（保留装弹与狩猎规则）。
    if (snap.hasThreatData) {
        for (size_t i = 0; i < snap.mySlots.size(); ++i) {
            const auto& sl = snap.mySlots[i];
            const auto* u = snap.FindUnitForSlot(sl);
            if (!u || !u->IsActionable() || u->personalityId != 10916) continue;
            // 仅在尚未失去预知眼（非 FutureEyeOffRodion）时自带闪避生效
            if (has(*u, "FutureEyeOffRodion") && !has(*u, "FutureEyeOnRodion")) continue;
            auto& a = plan.actions[i];
            if (a.ruleId == "id.thumb_hunt" || a.ruleId == "id.defense_setup") continue;
            // 若当前已是一个未重复覆盖的攻击拼点则保持
            Choices c(snap, sl, *u, pass, plan);
            if (const auto* cur = c.current(a); cur && cur->clash && c.skill(*cur).IsAttack() && !c.coveredElsewhere(cur->target)) {
                continue;
            }
            // 优先接尚未被拼掉的敌方攻击（红币优先，其次胜率与伤害）
            if (const auto* o = c.best([&](const Option& opt) {
                const auto& k = c.skill(opt);
                if (!k.IsAttack() || k.IsEgo() || !opt.clash) return skip;
                const auto* esSlot = snap.FindEnemySlot(opt.target);
                const auto* es = esSlot ? esSlot->GetEnemyPlannedSkill() : nullptr;
                const bool red = es && es->HasTag("SuperCoin");
                const bool fresh = !c.coveredElsewhere(opt.target);
                if (!fresh) return skip;
                return (red ? 300.0 : 0.0) + 100.0 * opt.win + k.tier * 5.0 + opt.damage * 0.2;
            })) {
                select(c, *o, "gen.solo_evade", a, plan);
            }
        }
    }

    // B. 蜘蛛巢 中指 父辈 奥提斯 (11115)：血量低于阈值（≤ 70% 且已损失体力）且场上有敌方攻击时，
    //    反击「犯规」(1111504) 战斗开始可提供已失去体力 30% 的护盾（每回合最多 1 次）。
    //    兼容二形态（MiddleFatherSwordFourOutis 替换全部基础技能为 1111505/1111506/1111507）：
    //    按 1 技能 → 2 技能 → 3 技能（实在没有 1/2 技能槽再换 3 技能）优先级选 1 个槽切反击。
    bool anyEnemyAttacking = false;
    for (const auto& es : snap.enemySlots) {
        const auto* eu = snap.FindUnitForSlot(es);
        if (eu && !eu->alive) continue;
        const auto* esk = es.GetEnemyPlannedSkill();
        if (!esk || esk->IsAttack() || esk->defType == DefenseType::Counter) {
            anyEnemyAttacking = true;
            break;
        }
    }
    std::set<const UnitView*> visitedMiddleFather;
    for (size_t i = 0; anyEnemyAttacking && i < snap.mySlots.size(); ++i) {
        const auto* u = snap.FindUnitForSlot(snap.mySlots[i]);
        if (!u || !u->IsActionable() || u->personalityId != 11115 || visitedMiddleFather.count(u)) continue;
        visitedMiddleFather.insert(u);
        if (u->maxHp <= 0 || u->hp >= u->maxHp || u->hp * 100 > u->maxHp * 70) continue;

        std::vector<size_t> unitSlots;
        bool alreadyCounter = false;
        for (size_t j = 0; j < snap.mySlots.size(); ++j) {
            if (snap.FindUnitForSlot(snap.mySlots[j]) != u) continue;
            unitSlots.push_back(j);
            if (plan.actions[j].chosenSkillId == 1111504) alreadyCounter = true;
        }
        if (alreadyCounter || unitSlots.empty()) continue;

        size_t bestSlot = size_t(-1);
        Option bestDefOpt{};
        double bestCost = 1e30;

        for (size_t idx : unitSlots) {
            const auto& sl = snap.mySlots[idx];
            Choices c(snap, sl, *u, pass, plan);
            const Option* defOpt = defense(c, 1111504);
            if (!defOpt) continue;

            int maxRank = 0, minRank = 99;
            int plannedRank = 0;
            for (const auto& k : sl.availableSkills) {
                if (!k.usable || !k.IsAttack() || k.IsEgo()) continue;
                const int r = middleFatherSkillRank(k);
                maxRank = std::max(maxRank, r);
                minRank = std::min(minRank, r);
                if (k.id == plan.actions[idx].chosenSkillId) plannedRank = r;
            }
            if (minRank == 99) minRank = 0;
            if (plannedRank == 0) plannedRank = maxRank;

            // 严格优先替换 1 技能槽，其次 2 技能槽，所有槽都有 3 技能时再替换 3 技能槽。
            const double cost = maxRank * 10000.0 + plannedRank * 1000.0 + minRank * 100.0 +
                                std::min(90.0, plan.actions[idx].expectedDealt * 0.5) -
                                (defOpt->target >= 0 ? 5.0 : 0.0);
            if (cost < bestCost) {
                bestCost = cost;
                bestSlot = idx;
                bestDefOpt = *defOpt;
            }
        }

        if (bestSlot != size_t(-1)) {
            Choices c(snap, snap.mySlots[bestSlot], *u, pass, plan);
            select(c, bestDefOpt, "gen.solo_evade", plan.actions[bestSlot], plan);
        }
    }
}

void assignSoloEvade(const Snapshot& snap, const ToggleState& state,
                     const CompiledRulePass& pass, TurnPlan& plan) {
    if (!enabled(state, "gen.solo_evade") || !snap.hasThreatData) return;

    // 1. 自动单通检测 + 手动少人开启（2~3 人场景各自接自身来袭技能且不互相抢拼冲突）：
    //    - 检测到正在单通（场上仅 1 名存活非助战友方，或全部己方可操作槽位仅归同一名罪人）时自动激活；
    //    - 若用户在设置「策略」页手动打开 `单通 / 少人连闪` (`soloForceEnable`)，则对 2~3 人等少人编队也按角色独立应用。
    int aliveAllies = 0;
    for (const auto& u : snap.units) {
        if (u.isAlly && u.alive && !u.isAssistance) ++aliveAllies;
    }
    std::vector<const UnitView*> slotUnits;
    for (const auto& sl : snap.mySlots) {
        const auto* u = snap.FindUnitForSlot(sl);
        if (!u || !u->IsActionable()) continue;
        if (std::find(slotUnits.begin(), slotUnits.end(), u) == slotUnits.end()) {
            slotUnits.push_back(u);
        }
    }
    if (slotUnits.empty()) return;

    const bool isAutoSolo = (aliveAllies == 1) || (slotUnits.size() == 1);
    if (!isAutoSolo && !state.soloForceEnable) return;

    auto isLockedSlotAction = [](const PlannedSlotAction& a) {
        const std::string& r = a.ruleId;
        return r == "id.wedge_combo" || r == "id.thumb_hunt" ||
               r == "id.haute_couture" || r == "team.middle_all_counter" || r == "gen.defense_s3" ||
               r == "id.index_prescript" ||
               (r == "id.spider_blade" && a.useDefenseSkill);
    };

    struct ThreatInfo {
        int enemySlotId = -1;
        int speed = 0;
        bool isRedCoin = false;
        bool isMultiAllyAoe = false;
        bool alreadyClashedByOther = false;
        double evadeWin = 0.5;
        double difficulty = 0.0;
        const SlotView* slot = nullptr;
        const UnitView* foe = nullptr;
        const SkillView* skill = nullptr;
    };

    struct EvadeUnitCtx {
        const UnitView* unit = nullptr;
        std::vector<size_t> slots;
        std::vector<size_t> lockedEvadeSlots;
        std::map<size_t, int> evadeSkillIdx;
        const SkillView* sampleEvade = nullptr;
        int rawDeficit = 0;
        bool rawHasRed = false;
        int maxThreatSpeed = 0;
    };

    // 预计算每个敌方槽位指向哪些不同的己方存活角色（用于区分单体红币与会波及多人的广域红币）。
    std::map<int, std::set<const UnitView*>> enemyTargetUnits;
    for (const auto& kv : pass.effectiveThreatIndex) {
        auto& dst = enemyTargetUnits[kv.first];
        for (int tid : kv.second) {
            const auto* ms = snap.FindMySlot(tid);
            if (!ms) continue;
            const auto* mu = snap.FindUnitForSlot(*ms);
            if (mu && mu->alive) dst.insert(mu);
        }
    }
    auto isEnemyMultiAllyAoe = [&](int enemySlotId) -> bool {
        auto it = enemyTargetUnits.find(enemySlotId);
        return it != enemyTargetUnits.end() && it->second.size() >= 2;
    };

    // 2. 筛出全部具备可用闪避技能的己方单位（排除自带被动闪避的拇指父辈罗佳 10916）。
    std::vector<EvadeUnitCtx> evadeUnits;
    std::set<const UnitView*> evadeUnitSet;
    std::set<const UnitView*> pendingEvadeUnits;
    for (const UnitView* u : slotUnits) {
        if (u->personalityId == 10916) continue;
        EvadeUnitCtx ctx;
        ctx.unit = u;
        for (size_t i = 0; i < snap.mySlots.size(); ++i) {
            if (snap.FindUnitForSlot(snap.mySlots[i]) != u) continue;
            if ((!isAutoSolo || (plan.actions[i].ruleId == "id.spider_blade" && plan.actions[i].useDefenseSkill)) &&
                isLockedSlotAction(plan.actions[i])) {
                const auto& a = plan.actions[i];
                if (a.useDefenseSkill && a.chosenSkillIndex >= 0 &&
                    size_t(a.chosenSkillIndex) < snap.mySlots[i].availableSkills.size() &&
                    snap.mySlots[i].availableSkills[a.chosenSkillIndex].defType == DefenseType::Evade) {
                    ctx.lockedEvadeSlots.push_back(i);
                    if (!ctx.sampleEvade) ctx.sampleEvade = &snap.mySlots[i].availableSkills[a.chosenSkillIndex];
                }
                continue;
            }
            ctx.slots.push_back(i);
            const auto& sl = snap.mySlots[i];
            const auto ban = pass.ComputeBanSet(snap, sl, u);
            if (ban.IsDefenseBanned(DefenseType::Evade)) continue;
            for (int ki = 0; ki < int(sl.availableSkills.size()); ++ki) {
                const auto& k = sl.availableSkills[ki];
                if (k.usable && k.defType == DefenseType::Evade && !ban.IsSkillBanned(k, sl, nullptr)) {
                    ctx.evadeSkillIdx[i] = ki;
                    if (!ctx.sampleEvade) ctx.sampleEvade = &k;
                    break;
                }
            }
        }
        if (ctx.slots.empty() || (ctx.evadeSkillIdx.empty() && ctx.lockedEvadeSlots.empty()) || !ctx.sampleEvade) continue;

        int rawThreats = 0;
        for (const auto& e : snap.enemySlots) {
            const auto* foe = snap.FindUnitForSlot(e);
            if (foe && !foe->alive) continue;
            const auto* es = e.GetEnemyPlannedSkill();
            if (!es || (!es->IsAttack() && es->defType != DefenseType::Counter)) continue;
            auto it = pass.effectiveThreatIndex.find(e.slotId);
            if (it == pass.effectiveThreatIndex.end()) continue;
            bool targetsMe = false;
            for (int tid : it->second) {
                const auto* ms = snap.FindMySlot(tid);
                if (ms && snap.FindUnitForSlot(*ms) == u) { targetsMe = true; break; }
            }
            if (!targetsMe) continue;
            ++rawThreats;
            if (es->HasTag("SuperCoin")) ctx.rawHasRed = true;
            ctx.maxThreatSpeed = std::max(ctx.maxThreatSpeed, e.speed);
        }
        ctx.rawDeficit = rawThreats - int(ctx.slots.size());
        evadeUnitSet.insert(u);
        pendingEvadeUnits.insert(u);
        evadeUnits.push_back(std::move(ctx));
    }
    if (evadeUnits.empty()) return;

    // 优先处理承受红币压力或槽位缺口最大的角色，依次锁定各自拼点与闪避，避免互相抢目标。
    std::stable_sort(evadeUnits.begin(), evadeUnits.end(), [](const EvadeUnitCtx& a, const EvadeUnitCtx& b) {
        if (a.rawHasRed != b.rawHasRed) return a.rawHasRed > b.rawHasRed;
        if (a.rawDeficit != b.rawDeficit) return a.rawDeficit > b.rawDeficit;
        return a.maxThreatSpeed > b.maxThreatSpeed;
    });

    // 跨角色已确认占用表：同时记录「已确认拼点敌槽」与「已确认闪避敌槽」，防止双人/三人抢拼或抢断队友闪避链。
    std::map<int, const UnitView*> committedClashTargets;
    std::map<int, const UnitView*> committedEvadeTargets;

    auto registerSlotCommitment = [&](size_t slotIdx) {
        const auto& a = plan.actions[slotIdx];
        if (a.targetEnemySlotId < 0 || a.chosenSkillIndex < 0) return;
        const auto& sl = snap.mySlots[slotIdx];
        if (size_t(a.chosenSkillIndex) >= sl.availableSkills.size()) return;
        const auto* u = snap.FindUnitForSlot(sl);
        if (!u) return;
        const auto& sk = sl.availableSkills[a.chosenSkillIndex];
        if (a.useDefenseSkill && sk.defType == DefenseType::Evade) {
            committedEvadeTargets[a.targetEnemySlotId] = u;
            return;
        }
        if (a.kind != ActionKind::Clash && a.kind != ActionKind::RuleForce) return;
        const auto* e = snap.FindEnemySlot(a.targetEnemySlotId);
        const auto* es = e ? e->GetEnemyPlannedSkill() : nullptr;
        auto it = pass.effectiveThreatIndex.find(a.targetEnemySlotId);
        if (sk.canDuel && es && es->canDuel && it != pass.effectiveThreatIndex.end() &&
            (contains(it->second, sl.slotId) ||
             (!es->targetFixed && sl.speed > e->speed &&
              snap.encounterType == EncounterType::AbnormalityFocused))) {
            committedClashTargets[a.targetEnemySlotId] = u;
        }
    };

    // 预先登记非待处理角色（如无闪避队友）以及已被高优先级战术规则锁定的槽位。
    for (size_t i = 0; i < snap.mySlots.size(); ++i) {
        const auto* u = snap.FindUnitForSlot(snap.mySlots[i]);
        if (!u) continue;
        const bool isPendingUnlocked = pendingEvadeUnits.count(u) > 0 && plan.actions[i].ruleId.empty();
        if (!isPendingUnlocked) registerSlotCommitment(i);
    }

    // 判断敌方某槽是否已被「其他已确定角色（非待处理闪避队友，或已锁定规则的队友）」接走拼点。
    auto isClashedByCommittedOther = [&](int enemySlotId, const UnitView* selfUnit) -> bool {
        auto cit = committedClashTargets.find(enemySlotId);
        if (cit != committedClashTargets.end() && cit->second != selfUnit) return true;
        const auto* e = snap.FindEnemySlot(enemySlotId);
        if (!e) return false;
        const auto* es = e->GetEnemyPlannedSkill();
        auto it = pass.effectiveThreatIndex.find(enemySlotId);
        if (!es || !es->canDuel || it == pass.effectiveThreatIndex.end()) return false;
        for (size_t k = 0; k < plan.actions.size(); ++k) {
            const auto& a = plan.actions[k];
            if (a.targetEnemySlotId != enemySlotId) continue;
            if (a.kind != ActionKind::Clash && a.kind != ActionKind::RuleForce) continue;
            const auto* otherSlot = snap.FindMySlot(a.mySlotId);
            if (!otherSlot) continue;
            const auto* otherUnit = snap.FindUnitForSlot(*otherSlot);
            if (!otherUnit || otherUnit == selfUnit) continue;
            if (pendingEvadeUnits.count(otherUnit) && a.ruleId.empty()) continue;
            if (a.chosenSkillIndex < 0 || size_t(a.chosenSkillIndex) >= otherSlot->availableSkills.size()) continue;
            const auto& sk = otherSlot->availableSkills[a.chosenSkillIndex];
            if (sk.canDuel &&
                (contains(it->second, a.mySlotId) ||
                 (!es->targetFixed && otherSlot->speed > e->speed &&
                  snap.encounterType == EncounterType::AbnormalityFocused))) {
                return true;
            }
        }
        return false;
    };

    auto isEvadedByCommittedOther = [&](int enemySlotId, const UnitView* selfUnit) -> bool {
        auto eit = committedEvadeTargets.find(enemySlotId);
        return eit != committedEvadeTargets.end() && eit->second != selfUnit;
    };

    // 少人模式（2~3 人）未触发连闪的角色做冲突修复：
    // 若其初版动作与已确认队友发生「重复拼点」「抢断队友闪避敌槽」或「自身来袭因队友转闪而露空」，
    // 则仅重排其未锁定槽位，优先接稳自身来袭且绝不抢队友拼点/闪避目标。
    auto reconcileNonEvadeUnit = [&](const UnitView* unit,
                                     const std::vector<size_t>& unitSlots,
                                     const std::vector<ThreatInfo>& unitThreats,
                                     const std::set<int>& unitOwnThreatIds,
                                     const std::map<size_t, int>* unitEvadeSkillIdx,
                                     bool allowFallbackEvade) {
        if (isAutoSolo || unitSlots.empty()) return;

        bool hasConflict = false;
        std::set<int> selfClashedOwn;
        for (size_t idx : unitSlots) {
            const auto& a = plan.actions[idx];
            if (a.targetEnemySlotId < 0 || a.chosenSkillIndex < 0) continue;
            const auto& sl = snap.mySlots[idx];
            if (size_t(a.chosenSkillIndex) >= sl.availableSkills.size()) continue;
            const auto& sk = sl.availableSkills[a.chosenSkillIndex];
            const bool isAttackClash = !a.useDefenseSkill && sk.canDuel &&
                                       (a.kind == ActionKind::Clash || a.kind == ActionKind::RuleForce);
            if (isAttackClash) {
                if (isClashedByCommittedOther(a.targetEnemySlotId, unit)) hasConflict = true;
                if (isEvadedByCommittedOther(a.targetEnemySlotId, unit) && !unitOwnThreatIds.count(a.targetEnemySlotId)) {
                    hasConflict = true;
                }
                if (unitOwnThreatIds.count(a.targetEnemySlotId)) selfClashedOwn.insert(a.targetEnemySlotId);
            } else if (a.useDefenseSkill && sk.defType == DefenseType::Evade) {
                if (isClashedByCommittedOther(a.targetEnemySlotId, unit) &&
                    sl.speed > (snap.FindEnemySlot(a.targetEnemySlotId) ? snap.FindEnemySlot(a.targetEnemySlotId)->speed : 0)) {
                    hasConflict = true;
                }
                if (unitOwnThreatIds.count(a.targetEnemySlotId)) selfClashedOwn.insert(a.targetEnemySlotId);
            }
        }
        for (const auto& t : unitThreats) {
            if (!t.alreadyClashedByOther && !selfClashedOwn.count(t.enemySlotId)) {
                hasConflict = true;
                break;
            }
        }
        if (!hasConflict) return;

        std::vector<size_t> editableSlots;
        std::set<int> lockedSelfClashes;
        for (size_t idx : unitSlots) {
            const auto& a = plan.actions[idx];
            // 保留显式意图守备（如食指李箱首回合闪避、启动守备）与战术锁槽
            if (!a.ruleId.empty() && a.ruleId != "gen.solo_evade") {
                if (a.targetEnemySlotId >= 0) lockedSelfClashes.insert(a.targetEnemySlotId);
                continue;
            }
            editableSlots.push_back(idx);
        }
        if (editableSlots.empty()) return;

        std::vector<size_t> order(unitThreats.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            if (unitThreats[a].isRedCoin != unitThreats[b].isRedCoin) return unitThreats[a].isRedCoin > unitThreats[b].isRedCoin;
            if (std::abs(unitThreats[a].difficulty - unitThreats[b].difficulty) > 1e-6) return unitThreats[a].difficulty > unitThreats[b].difficulty;
            return unitThreats[a].speed > unitThreats[b].speed;
        });

        std::set<size_t> usedSlots;
        std::set<int> takenTargets = lockedSelfClashes;

        // 1) 先把本角色自身尚未被队友接走的来袭逐一接稳
        for (size_t ti : order) {
            if (usedSlots.size() >= editableSlots.size()) break;
            const auto& t = unitThreats[ti];
            if (t.alreadyClashedByOther || takenTargets.count(t.enemySlotId)) continue;

            size_t bestSlot = size_t(-1);
            Option bestOpt{};
            double bestScore = -1e30;
            double bestAtkWin = -1.0;

            for (size_t idx : editableSlots) {
                if (usedSlots.count(idx)) continue;
                Choices c(snap, snap.mySlots[idx], *unit, pass, plan);
                if (const auto* o = c.best([&](const Option& opt) {
                    const auto& k = c.skill(opt);
                    if (!k.IsAttack() || k.IsEgo() || !opt.clash || opt.target != t.enemySlotId) return skip;
                    return 100.0 * opt.win + k.tier * 4.0 + opt.damage * 0.2;
                })) {
                    const double sc = 100.0 * o->win + c.skill(*o).tier * 4.0 + o->damage * 0.2;
                    if (sc > bestScore) {
                        bestScore = sc;
                        bestSlot = idx;
                        bestOpt = *o;
                        bestAtkWin = o->win;
                    }
                }
            }

            // 若自身拼点明显大劣（< 0.45）且闪避胜率高出至少 10%，允许该槽切闪避接自身来袭
            if (allowFallbackEvade && unitEvadeSkillIdx && (bestSlot == size_t(-1) || (bestAtkWin < 0.45 && t.evadeWin > bestAtkWin + 0.10))) {
                for (size_t idx : editableSlots) {
                    if (usedSlots.count(idx) || !unitEvadeSkillIdx->count(idx)) continue;
                    const int evIdx = unitEvadeSkillIdx->at(idx);
                    Choices ec(snap, snap.mySlots[idx], *unit, pass, plan);
                    for (const auto& o : ec.options) {
                        if (o.index == evIdx && o.target == t.enemySlotId) {
                            bestSlot = idx;
                            bestOpt = o;
                            bestScore = 1e9;
                            break;
                        }
                    }
                    if (bestScore >= 1e9) break;
                }
            }

            if (bestSlot != size_t(-1)) {
                Choices c(snap, snap.mySlots[bestSlot], *unit, pass, plan);
                select(c, bestOpt, "gen.solo_evade", plan.actions[bestSlot], plan);
                usedSlots.insert(bestSlot);
                takenTargets.insert(t.enemySlotId);
            }
        }

        // 2) 其余空余槽位：只做单方面输出，或接既未被队友拼也未被队友闪避的非冲突目标
        for (size_t idx : editableSlots) {
            if (usedSlots.count(idx)) continue;
            Choices c(snap, snap.mySlots[idx], *unit, pass, plan);
            if (const auto* o = c.best([&](const Option& opt) {
                const auto& k = c.skill(opt);
                if (!k.IsAttack() || k.IsEgo()) return skip;
                if (opt.clash) {
                    if (takenTargets.count(opt.target) || isClashedByCommittedOther(opt.target, unit)) return skip;
                    if (isEvadedByCommittedOther(opt.target, unit)) return skip;
                    // 若该敌槽只打某个待处理的闪避队友，不跨人抢走其闪避/拼点目标
                    auto uit = enemyTargetUnits.find(opt.target);
                    if (uit != enemyTargetUnits.end() && !uit->second.count(unit)) {
                        for (const UnitView* tu : uit->second) {
                            if (pendingEvadeUnits.count(tu)) return skip;
                        }
                    }
                }
                return opt.damage * (opt.clash ? opt.win : 1.0);
            })) {
                select(c, *o, "gen.solo_evade", plan.actions[idx], plan);
                usedSlots.insert(idx);
                if (o->clash) takenTargets.insert(o->target);
            }
        }
    };

    bool anyUnitHandledBySolo = false;

    // 3. 逐角色独立执行单通生存逻辑（各自接自身来袭技能，绝不抢占其他队友已锁定的拼点/闪避目标）。
    for (const auto& ctx : evadeUnits) {
        const UnitView* soloUnit = ctx.unit;
        const auto& mySlotIndices = ctx.slots;
        const auto& slotEvadeSkillIdx = ctx.evadeSkillIdx;
        const SkillView* sampleEvade = ctx.sampleEvade;

        // 收集所有瞄准本角色、且仍会打到本角色的来袭敌方攻击槽：
        // - 非红币或单体红币已被其他已确定队友接走拼点 -> 不会打到本角色，直接跳过；
        // - 广域红币（同时指向本角色与队友）即使队友去拼，拼后不可摧毁红币仍会波及本角色 -> 保留为 alreadyClashedByOther 供闪避兜底，但不重复抢拼！
        const int evadeMax = skillMaxRoll(*sampleEvade);
        std::vector<ThreatInfo> threats;
        std::set<int> ownThreatIds;
        bool hasRedCoin = false;
        for (const auto& e : snap.enemySlots) {
            const auto* foe = snap.FindUnitForSlot(e);
            if (foe && !foe->alive) continue;
            const auto* es = e.GetEnemyPlannedSkill();
            if (!es || (!es->IsAttack() && es->defType != DefenseType::Counter)) continue;
            auto it = pass.effectiveThreatIndex.find(e.slotId);
            if (it == pass.effectiveThreatIndex.end()) continue;
            bool targetsSolo = false;
            for (int tid : it->second) {
                const auto* ms = snap.FindMySlot(tid);
                if (ms && snap.FindUnitForSlot(*ms) == soloUnit) { targetsSolo = true; break; }
            }
            if (!targetsSolo) continue;

            const bool red = es->HasTag("SuperCoin");
            const bool multiAoe = isEnemyMultiAllyAoe(e.slotId);
            const bool clashedByOther = isClashedByCommittedOther(e.slotId, soloUnit);
            if (clashedByOther && !(red && multiAoe)) continue;

            if (red) hasRedCoin = true;
            const double evWin = EstimateClashWinRate(*sampleEvade, *es, soloUnit, foe);
            const int enemyMax = skillMaxRoll(*es);
            const double diff = (1.0 - evWin) * 100.0 + std::max(0, enemyMax - evadeMax) * 6.0 + (red ? 200.0 : 0.0);
            threats.push_back({e.slotId, e.speed, red, multiAoe, clashedByOther, evWin, diff, &e, foe, es});
            ownThreatIds.insert(e.slotId);
        }

        const size_t M = mySlotIndices.size();
        const size_t N = threats.size();
        const bool isSpiderBlade = (soloUnit->personalityId == 10415);

        // 蜘蛛巢之刃 (10415) 专属单通判定：即使 M >= N 且无红币，只要存在本角色所有攻击技拼点均大劣（< 0.45）
        // 而残像步(1041504)闪避明显更优（高出 ≥ 10%）的来袭攻击，也主动切 1 槽残像步避险并叠呼吸！
        bool spiderUnwinnableThreat = false;
        if (isSpiderBlade && !threats.empty() && M >= N && !hasRedCoin) {
            for (const auto& t : threats) {
                if (t.alreadyClashedByOther) continue;
                double bestAdjWin = -1.0;
                for (size_t idx : mySlotIndices) {
                    Choices tc(snap, snap.mySlots[idx], *soloUnit, pass, plan);
                    for (const auto& opt : tc.options) {
                        const auto& k = tc.skill(opt);
                        if (!k.IsAttack() || k.IsEgo() || !opt.clash || opt.target != t.enemySlotId) continue;
                        double w = 0.0, d = 0.0;
                        spiderBladeOptionMetrics(tc, opt, w, d);
                        bestAdjWin = std::max(bestAdjWin, w);
                    }
                }
                if (bestAdjWin < 0.45 && t.evadeWin > bestAdjWin + 0.10) {
                    spiderUnwinnableThreat = true;
                    break;
                }
            }
        }

        // 槽数不足（M < N）、来袭存在红币（即使 M == N 或 M > N，拼点后红币仍会出手，需留 1 槽连闪）
        // 或蜘蛛巢之刃存在不可拼赢的高危来袭时接管本角色。
        if (threats.empty() || !(M < N || hasRedCoin || spiderUnwinnableThreat)) {
            reconcileNonEvadeUnit(soloUnit, mySlotIndices, threats, ownThreatIds, &slotEvadeSkillIdx,
                                  !(snap.round == 1 && !state.soloRound1Evade));
            for (size_t idx : mySlotIndices) registerSlotCommitment(idx);
            pendingEvadeUnits.erase(soloUnit);
            continue;
        }

        // 4. 第一回合选项：首回合拼点 vs 首回合闪避（保护如食指李箱首回合指令闪避、蜘蛛巢之刃天杀等显式战术守备）。
        if (snap.round == 1 && !state.soloRound1Evade) {
            bool anyAttackOrIntentionalDef = false;
            for (size_t idx : mySlotIndices) {
                const auto& a = plan.actions[idx];
                if (!a.useDefenseSkill) { anyAttackOrIntentionalDef = true; break; }
                if (a.ruleId == "id.index_prescript" || a.ruleId == "id.defense_setup" ||
                    a.ruleId == "id.haute_couture" || a.ruleId == "id.wedge_combo" ||
                    a.ruleId == "id.spider_blade") {
                    anyAttackOrIntentionalDef = true;
                    break;
                }
            }
            if (!anyAttackOrIntentionalDef) {
                std::set<int> r1Taken;
                for (size_t idx : mySlotIndices) {
                    Choices c(snap, snap.mySlots[idx], *soloUnit, pass, plan);
                    if (const auto* o = c.best([&](const Option& opt) {
                        const auto& k = c.skill(opt);
                        if (!k.IsAttack() || k.IsEgo() || !opt.clash) return skip;
                        if (r1Taken.count(opt.target) || isClashedByCommittedOther(opt.target, soloUnit)) return skip;
                        if (!isAutoSolo && isEvadedByCommittedOther(opt.target, soloUnit) && !ownThreatIds.count(opt.target)) return skip;
                        double w = opt.win, d = opt.damage;
                        if (isSpiderBlade) spiderBladeOptionMetrics(c, opt, w, d);
                        const auto* foe = c.foe(opt);
                        const double echoBonus = (isSpiderBlade && foe && has(*foe, "SojiRyoshuEchoFuture")) ? 45.0 : 0.0;
                        const double ownBonus = ownThreatIds.count(opt.target) ? 500.0 : 0.0;
                        return ownBonus + echoBonus + 100.0 * w + d * w;
                    })) {
                        select(c, *o, "gen.solo_evade", plan.actions[idx], plan);
                        r1Taken.insert(o->target);
                    }
                }
            } else if (!isAutoSolo) {
                reconcileNonEvadeUnit(soloUnit, mySlotIndices, threats, ownThreatIds, &slotEvadeSkillIdx, false);
            }
            for (size_t idx : mySlotIndices) registerSlotCommitment(idx);
            pendingEvadeUnits.erase(soloUnit);
            continue;
        }

        // 5. 选一个技能等级最低的槽位作为本角色闪避槽（保留高阶技能/三技能去拼点；蜘蛛巢之刃额外严格保护空间斩-残 1041507），
        //    若本角色已存在被高优先级规则（如天杀 1041504）锁定的闪避槽，则直接复用该闪避槽，绝不把其余进攻槽浪费为第二个重复闪避！
        const bool reuseLockedEvade = !ctx.lockedEvadeSlots.empty();
        size_t evadeSlotIdx = reuseLockedEvade ? ctx.lockedEvadeSlots.front() : size_t(-1);

        if (!reuseLockedEvade) {
            auto canSlotClashEnemy = [&](size_t slotIdx, const ThreatInfo& t) -> bool {
                if (t.alreadyClashedByOther) return false;
                const auto& sl = snap.mySlots[slotIdx];
                auto it = pass.effectiveThreatIndex.find(t.enemySlotId);
                const bool incoming = it != pass.effectiveThreatIndex.end() && contains(it->second, sl.slotId);
                const bool redirect = snap.encounterType == EncounterType::AbnormalityFocused &&
                                      sl.speed > t.speed && t.skill && !t.skill->targetFixed;
                if (!incoming && !redirect) return false;
                for (const auto& k : sl.availableSkills) {
                    if (k.usable && k.IsAttack() && !k.IsEgo() && k.canDuel) return true;
                }
                return false;
            };

            const ThreatInfo* topRed = nullptr;
            for (const auto& t : threats) {
                if (t.isRedCoin && !t.alreadyClashedByOther &&
                    (!topRed || t.speed > topRed->speed || (t.speed == topRed->speed && t.difficulty > topRed->difficulty))) {
                    topRed = &t;
                }
            }

            double bestSacrificeCost = 1e30;
            for (size_t idx : mySlotIndices) {
                if (!slotEvadeSkillIdx.count(idx)) continue;
                const auto& sl = snap.mySlots[idx];
                int maxTier = 0, minTier = 99;
                double bestDmg = 0.0;
                for (const auto& k : sl.availableSkills) {
                    if (!k.usable || !k.IsAttack() || k.IsEgo()) continue;
                    const int rank = isSpiderBlade ? spiderBladeSkillRank(k) : k.tier;
                    maxTier = std::max(maxTier, rank);
                    minTier = std::min(minTier, rank);
                    const SkillView adj = isSpiderBlade ? spiderBladeAdjustedSkill(k, *soloUnit, nullptr) : k;
                    bestDmg = std::max(bestDmg, EstimateSkillDamageProxy(adj, soloUnit->sp, soloUnit->offenseLevel + adj.skillLevelCorrection));
                }
                if (minTier == 99) minTier = 0;

                double cost = maxTier * 1000.0 + minTier * 100.0 + bestDmg * 0.1 + sl.speed * 0.5;
                if (topRed && M >= 2 && canSlotClashEnemy(idx, *topRed)) {
                    int otherClashers = 0;
                    for (size_t otherIdx : mySlotIndices) {
                        if (otherIdx != idx && canSlotClashEnemy(otherIdx, *topRed)) ++otherClashers;
                    }
                    if (otherClashers == 0) cost += 50000.0;
                }
                if (cost < bestSacrificeCost) {
                    bestSacrificeCost = cost;
                    evadeSlotIdx = idx;
                }
            }
            if (evadeSlotIdx == size_t(-1)) {
                for (size_t idx : mySlotIndices) registerSlotCommitment(idx);
                pendingEvadeUnits.erase(soloUnit);
                continue;
            }
        }

        // 6. 其余攻击槽按「红币优先 → 难以闪避程度降序 → 速度降序」拉技能去拼本角色来袭（跳过已被队友拼掉的广域红币）。
        //    蜘蛛巢之刃单通时自动计入纠缠/断缘/呼吸/残影真实威力，优先以空间斩-残(1041507)/空间斩(1041503)打残影敌槽触发群攻必然杀。
        std::vector<size_t> attackSlots;
        for (size_t idx : mySlotIndices) {
            if (idx != evadeSlotIdx) attackSlots.push_back(idx);
        }

        std::vector<size_t> clashOrder(threats.size());
        std::iota(clashOrder.begin(), clashOrder.end(), 0);
        std::stable_sort(clashOrder.begin(), clashOrder.end(), [&](size_t a, size_t b) {
            if (threats[a].isRedCoin != threats[b].isRedCoin) return threats[a].isRedCoin > threats[b].isRedCoin;
            if (isSpiderBlade) {
                const bool aEcho = threats[a].foe && has(*threats[a].foe, "SojiRyoshuEchoFuture");
                const bool bEcho = threats[b].foe && has(*threats[b].foe, "SojiRyoshuEchoFuture");
                if (aEcho != bEcho && std::abs(threats[a].difficulty - threats[b].difficulty) <= 15.0) {
                    return aEcho > bEcho;
                }
            }
            if (std::abs(threats[a].difficulty - threats[b].difficulty) > 1e-6) return threats[a].difficulty > threats[b].difficulty;
            return threats[a].speed > threats[b].speed;
        });

        std::set<size_t> assignedAttackSlots;
        std::set<int> clashedByAttack;
        const int evadeSlotSpeed = snap.mySlots[evadeSlotIdx].speed;
        bool spiderHitEchoFuture = false;

        for (size_t ti : clashOrder) {
            if (assignedAttackSlots.size() >= attackSlots.size()) break;
            const auto& t = threats[ti];
            if (t.alreadyClashedByOther || isClashedByCommittedOther(t.enemySlotId, soloUnit)) continue;

            size_t bestSlot = size_t(-1);
            Option bestOpt{};
            double bestScore = -1e30;

            for (size_t aIdx : attackSlots) {
                if (assignedAttackSlots.count(aIdx)) continue;
                const auto& sl = snap.mySlots[aIdx];
                Choices c(snap, sl, *soloUnit, pass, plan);
                auto evalOpt = [&](const Option& opt) -> double {
                    const auto& k = c.skill(opt);
                    if (!k.IsAttack() || k.IsEgo() || !opt.clash || opt.target != t.enemySlotId) return skip;
                    double w = opt.win, d = opt.damage;
                    if (isSpiderBlade) spiderBladeOptionMetrics(c, opt, w, d);
                    if (!t.isRedCoin && w < 0.45 && w <= t.evadeWin + 0.10) return skip;
                    const double speedBonus = (t.isRedCoin && sl.speed >= evadeSlotSpeed) ? 15.0 : 0.0;
                    const int rank = isSpiderBlade ? spiderBladeSkillRank(k) : k.tier;
                    double spiderBonus = 0.0;
                    if (isSpiderBlade) {
                        if (k.id == 1041507) spiderBonus += 25.0;
                        if (!spiderHitEchoFuture && t.foe && has(*t.foe, "SojiRyoshuEchoFuture")) {
                            spiderBonus += (rank >= 3 ? 65.0 : 35.0);
                        }
                    }
                    return 100.0 * w + speedBonus + spiderBonus + rank * 4.0 + d * 0.2;
                };
                if (const auto* o = c.best(evalOpt)) {
                    const double sc = evalOpt(*o);
                    if (sc > bestScore) {
                        bestScore = sc;
                        bestSlot = aIdx;
                        bestOpt = *o;
                    }
                }
            }

            if (bestSlot != size_t(-1)) {
                Choices c(snap, snap.mySlots[bestSlot], *soloUnit, pass, plan);
                select(c, bestOpt, "gen.solo_evade", plan.actions[bestSlot], plan);
                assignedAttackSlots.insert(bestSlot);
                clashedByAttack.insert(t.enemySlotId);
                if (isSpiderBlade && t.foe && has(*t.foe, "SojiRyoshuEchoFuture")) spiderHitEchoFuture = true;
            }
        }

        // 仍有剩余未分配的攻击槽时，优先接自身未覆盖且稳赢的来袭，否则单方面输出（绝不重复拼点或抢队友来袭/闪避）。
        for (size_t aIdx : attackSlots) {
            if (assignedAttackSlots.count(aIdx)) continue;
            Choices c(snap, snap.mySlots[aIdx], *soloUnit, pass, plan);
            if (const auto* o = c.best([&](const Option& opt) {
                const auto& k = c.skill(opt);
                if (!k.IsAttack() || k.IsEgo()) return skip;
                if (opt.clash && (clashedByAttack.count(opt.target) || isClashedByCommittedOther(opt.target, soloUnit))) return skip;
                if (opt.clash && isEvadedByCommittedOther(opt.target, soloUnit) && !ownThreatIds.count(opt.target)) return skip;
                double w = opt.win, d = opt.damage;
                if (isSpiderBlade) spiderBladeOptionMetrics(c, opt, w, d);
                const auto* foe = c.foe(opt);
                double spiderBonus = 0.0;
                if (isSpiderBlade) {
                    if (k.id == 1041507) spiderBonus += 60.0;
                    if (!spiderHitEchoFuture && foe && has(*foe, "SojiRyoshuEchoFuture")) {
                        spiderBonus += (spiderBladeSkillRank(k) >= 3 ? 120.0 : 60.0);
                    }
                }
                if (opt.clash && !clashedByAttack.count(opt.target) && ownThreatIds.count(opt.target) && w >= 0.50) {
                    return 200.0 + 50.0 * w + d + spiderBonus;
                }
                if (opt.clash && !ownThreatIds.count(opt.target)) return skip; // 少人模式不跨人乱抢队友来袭
                return d * (opt.clash ? w : 1.0) + spiderBonus;
            })) {
                select(c, *o, "gen.solo_evade", plan.actions[aIdx], plan);
                assignedAttackSlots.insert(aIdx);
                if (o->clash) clashedByAttack.insert(o->target);
                const auto* pickedFoe = c.foe(*o);
                if (isSpiderBlade && pickedFoe && has(*pickedFoe, "SojiRyoshuEchoFuture")) spiderHitEchoFuture = true;
            }
        }

        // 7. 闪避槽目标指向：
        //    在本角色「未被攻击技能拼掉的来袭攻击 ∪ 红币来袭攻击（拼点后红币仍会出手触发闪避）」中，
        //    选择速度最高的敌方槽位；同速优先避开队友已占用的闪避目标，且绝不用更高速的闪避强抢队友正在拼点的广域红币槽！
        std::vector<const ThreatInfo*> willHitMe;
        for (const auto& t : threats) {
            if (!clashedByAttack.count(t.enemySlotId) || t.isRedCoin) {
                willHitMe.push_back(&t);
            }
        }
        if (!willHitMe.empty() && !reuseLockedEvade) {
            const int evadeSkillIdx = slotEvadeSkillIdx.at(evadeSlotIdx);
            const int evadeSkillId = snap.mySlots[evadeSlotIdx].availableSkills[evadeSkillIdx].id;
            Choices ec(snap, snap.mySlots[evadeSlotIdx], *soloUnit, pass, plan);

            auto wouldStealOtherClash = [&](const ThreatInfo* t) -> bool {
                return t->alreadyClashedByOther && evadeSlotSpeed > t->speed &&
                       snap.encounterType == EncounterType::AbnormalityFocused &&
                       t->skill && !t->skill->targetFixed;
            };

            std::vector<const ThreatInfo*> safeTargets;
            for (const ThreatInfo* t : willHitMe) {
                if (!wouldStealOtherClash(t)) safeTargets.push_back(t);
            }

            std::stable_sort(safeTargets.begin(), safeTargets.end(), [&](const ThreatInfo* a, const ThreatInfo* b) {
                if (a->speed != b->speed) return a->speed > b->speed;
                const bool aEvOther = isEvadedByCommittedOther(a->enemySlotId, soloUnit);
                const bool bEvOther = isEvadedByCommittedOther(b->enemySlotId, soloUnit);
                if (aEvOther != bEvOther) return !aEvOther;
                if (a->isRedCoin != b->isRedCoin) return a->isRedCoin > b->isRedCoin;
                return a->enemySlotId < b->enemySlotId;
            });

            const Option* evadePick = nullptr;
            for (const ThreatInfo* targetThreat : safeTargets) {
                for (const auto& o : ec.options) {
                    if (o.index == evadeSkillIdx && o.target == targetThreat->enemySlotId) {
                        evadePick = &o;
                        break;
                    }
                }
                if (evadePick) break;
            }
            // 若唯一来袭是「队友正在拼点的广域红币」且我方闪避比敌方更快，则挂无指向闪避（target = -1），
            // 避免把广域红币从队友的拼点里强行拉偏！
            if (!evadePick) {
                for (const auto& o : ec.options) {
                    if (o.index == evadeSkillIdx && o.target < 0) {
                        evadePick = &o;
                        break;
                    }
                }
            }
            if (!evadePick) {
                evadePick = defense(ec, evadeSkillId);
            }
            if (evadePick) {
                select(ec, *evadePick, "gen.solo_evade", plan.actions[evadeSlotIdx], plan);
            }
        }

        anyUnitHandledBySolo = true;
        for (size_t idx : mySlotIndices) registerSlotCommitment(idx);
        pendingEvadeUnits.erase(soloUnit);
    }

    // 8. 少人模式（2~3 人）收尾：若场上有无闪避队友（如防御/反击型罪人），
    //    在闪避角色完成接管后，修复其未锁定槽位上可能残留的重复拼点、抢断队友闪避目标或自身露空来袭。
    if (!isAutoSolo && anyUnitHandledBySolo) {
        for (const UnitView* u : slotUnits) {
            if (evadeUnitSet.count(u)) continue;
            std::vector<size_t> uSlots;
            for (size_t i = 0; i < snap.mySlots.size(); ++i) {
                if (snap.FindUnitForSlot(snap.mySlots[i]) == u && !isLockedSlotAction(plan.actions[i])) {
                    uSlots.push_back(i);
                }
            }
            if (uSlots.empty()) continue;

            std::vector<ThreatInfo> uThreats;
            std::set<int> uOwnThreatIds;
            for (const auto& e : snap.enemySlots) {
                const auto* foe = snap.FindUnitForSlot(e);
                if (foe && !foe->alive) continue;
                const auto* es = e.GetEnemyPlannedSkill();
                if (!es || (!es->IsAttack() && es->defType != DefenseType::Counter)) continue;
                auto it = pass.effectiveThreatIndex.find(e.slotId);
                if (it == pass.effectiveThreatIndex.end()) continue;
                bool targetsU = false;
                for (int tid : it->second) {
                    const auto* ms = snap.FindMySlot(tid);
                    if (ms && snap.FindUnitForSlot(*ms) == u) { targetsU = true; break; }
                }
                if (!targetsU) continue;
                const bool red = es->HasTag("SuperCoin");
                const bool multiAoe = isEnemyMultiAllyAoe(e.slotId);
                const bool clashedByOther = isClashedByCommittedOther(e.slotId, u);
                if (clashedByOther && !(red && multiAoe)) continue;
                uThreats.push_back({e.slotId, e.speed, red, multiAoe, clashedByOther, 0.0,
                                    (red ? 200.0 : 0.0) + e.speed, &e, foe, es});
                uOwnThreatIds.insert(e.slotId);
            }
            reconcileNonEvadeUnit(u, uSlots, uThreats, uOwnThreatIds, nullptr, false);
            for (size_t idx : uSlots) registerSlotCommitment(idx);
        }
    }
}

void protectCounts(const Snapshot& snap, const ToggleState& state, const CompiledRulePass& pass, TurnPlan& plan) {
    const bool rupture = enabled(state, "team.rupture_count"), sinking = enabled(state, "team.sinking_count");
    Ledger ledger;
    for (const auto& u : snap.units) if (!u.isAlly && u.alive) {
        auto r = rupture ? u.GetBuffTurn("Burst") : 0, s = sinking ? u.GetBuffTurn("Sinking") : 0;
        if (r > 0 || s > 0) ledger[&u] = {r,s};
    }
    if (ledger.empty()) return;
    std::vector<size_t> order(plan.actions.size());
    std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b){return snap.mySlots[a].speed > snap.mySlots[b].speed;});
    std::map<const UnitView*,std::pair<int,int>> deferred;
    int groupSpeed = order.empty() ? 0 : snap.mySlots[order.front()].speed;
    for (auto idx : order) {
        auto& a = plan.actions[idx];
        const auto& slot = snap.mySlots[idx];
        if (slot.speed != groupSpeed) {
            for (const auto& item : deferred) {
                auto& counts = ledger.at(item.first);
                if (counts.first > 0) counts.first += item.second.first;
                if (counts.second > 0) counts.second += item.second.second;
            }
            deferred.clear();
            groupSpeed = slot.speed;
        }
        auto* u = snap.FindUnitForSlot(slot);
        if (!u || !u->IsActionable() || a.chosenSkillIndex < 0) continue;
        Choices c(snap,slot,*u,pass,plan);
        auto* pick = c.current(a);
        if (!pick) continue;
        auto eff = impact(c,*pick,ledger);
        if ((eff.rupture || eff.sinking) && (state.protectCountsFirst || a.ruleId != "id.index_prescript")) {
            bool cover = pick->clash && !c.coveredElsewhere(pick->target);
            auto* better = c.best([&](const Option& o) {
                const auto& k = c.skill(o);
                if (k.IsEgo() && o.index != pick->index) return skip;
                bool saves = cover && o.clash && o.target == pick->target;
                if (cover && !state.protectCountsFirst && !saves) return skip;
                if (o.target < 0 && snap.encounterType != EncounterType::AbnormalityFocused) return skip;
                const auto other = impact(c,o,ledger);
                if (other.rupture || other.sinking) return skip;
                return (saves ? 10000.0 : 0.0) + (k.IsAttack() ? 1000 : 0)
                       + (o.target == pick->target && o.target >= 0 ? 100 : 0)
                       + (o.clash ? 10 : 0) + std::min(9.0,c.value(o) / 100);
            });
            if (better) {
                select(c,*better,eff.rupture ? "team.rupture_count" : "team.sinking_count",a,plan);
                pick = better;
                eff = impact(c,*pick,ledger);
            }
        }
        for (auto* t : eff.targets) {
            auto it = ledger.find(t);
            if (it == ledger.end()) continue;
            auto& [r,s] = it->second;
            // An uncertain retaliation can consume layers, but cannot guarantee replenishment.
            bool conditional = eff.targets.size() > 1 || (c.skill(*pick).defType == DefenseType::Counter && !pick->clash);
            int nr = remaining(c.skill(*pick),false,r), ns = remaining(c.skill(*pick),true,s);
            // Equal speed gives no guaranteed order. Only slower slots can rely on a net grant.
            if (!conditional) {
                auto& later = deferred[t];
                later.first += std::max(0,nr-r);
                later.second += std::max(0,ns-s);
            }
            r = std::min(r,nr);
            s = std::min(s,ns);
        }
    }
}

} // namespace

bool isMiddleAll(const UnitView& u) {
    const int pid = u.personalityId;
    return pid == 10306 || pid == 10507 || pid == 10715 || pid == 10814 || pid == 11012 || pid == 11115 ||
           u.HasKeyword("MIDDLE_FINGER");
}

bool skillIsEnvy(const SkillView& k) {
    if (!k.sinAffinity.empty()) return detail::ToLowerAscii(k.sinAffinity) == "envy";
    // 兜底：中指 6 人反击技（1030604/1050704/1071504/1081404/1101204/1111504）在 6 嫉妒完全共鸣下均属嫉妒反击。
    switch (k.id) {
    case 1030604: case 1050704: case 1071504: case 1081404: case 1101204: case 1111504: return true;
    default: return false;
    }
}

void assignMiddleTeam(const Snapshot& snap, const ToggleState& state,
                      const CompiledRulePass& pass, TurnPlan& plan) {
    if (!enabled(state, "team.middle_all_counter")) return;

    // 场上至少有敌方攻击/反击来袭时，中指反击转三技才有收益；全员举盾时直接攻击破盾。
    bool anyEnemyAttacking = false;
    for (const auto& es : snap.enemySlots) {
        const auto* eu = snap.FindUnitForSlot(es);
        if (eu && !eu->alive) continue;
        const auto* esk = es.GetEnemyPlannedSkill();
        if (!esk || esk->IsAttack() || esk->defType == DefenseType::Counter) {
            anyEnemyAttacking = true;
            break;
        }
    }
    if (!anyEnemyAttacking) return;

    const auto order = dashboardOrder(snap);
    if (order.size() < 6) return;

    auto pickEnvyAttack = [&](const Choices& c, bool s3Only) -> const Option* {
        return c.best([&](const Option& o) {
            const auto& k = c.skill(o);
            if (!k.IsAttack() || k.IsEgo() || !skillIsEnvy(k)) return skip;
            if (s3Only && k.tier != 3) return skip;
            const bool fresh = o.clash && !c.coveredElsewhere(o.target);
            return (fresh ? 100.0 + 40.0 * o.win : 0.0) + k.tier * 10.0 + c.value(o);
        });
    };

    auto pickMiddleCounter = [&](const Choices& c, int pid) -> const Option* {
        const int expectedId = pid * 100 + 4;
        if (const auto* o = defense(c, expectedId)) return o;
        return c.best([&](const Option& o) {
            const auto& k = c.skill(o);
            if (k.defType != DefenseType::Counter || !skillIsEnvy(k)) return skip;
            return (o.clash && !c.coveredElsewhere(o.target) ? 2.0 + o.win : (o.target >= 0 ? 1.0 : 0.0));
        });
    };

    auto pickEnvyDefense = [&](const Choices& c) -> const Option* {
        return c.best([&](const Option& o) {
            const auto& k = c.skill(o);
            if (!k.IsDefense() || !skillIsEnvy(k)) return skip;
            if (o.clash && !c.coveredElsewhere(o.target)) return 200.0 + 40.0 * o.win;
            if (o.target >= 0 && c.isIncoming(o.target)) {
                const auto* esSlot = snap.FindEnemySlot(o.target);
                const auto* es = esSlot ? esSlot->GetEnemyPlannedSkill() : nullptr;
                const bool realAtk = !es || es->IsAttack() || es->defType == DefenseType::Counter;
                if (realAtk) {
                    return (k.defType == DefenseType::Evade ? 120.0 + (esSlot ? esSlot->speed * 2.0 : 0.0)
                                                            : 100.0 + std::min(10.0, c.value(o) * 0.01));
                }
            }
            if (o.target >= 0) return 50.0;
            return 10.0;
        });
    };

    auto pickEnvyEgo = [&](const Choices& c, bool equippedOnly) -> const Option* {
        return c.best([&](const Option& o) {
            const auto& k = c.skill(o);
            if (!k.IsAttack() || !k.IsEgo() || k.HasTag("EgoCorrosion") || !skillIsEnvy(k)) return skip;
            if (equippedOnly && !k.HasTag("EquippedEgo")) return skip;
            const bool fresh = o.clash && !c.coveredElsewhere(o.target);
            return (fresh ? 100.0 + 40.0 * o.win : 0.0) + c.value(o);
        });
    };

    // 1. 按仪表盘速度序（从左到右）评估每个槽位的嫉妒能力：
    //    既支持纯中指多槽（5人涨6+槽/6人多槽），也支持中指混编其他拥有嫉妒攻击/嫉妒守备/嫉妒EGO的队友！
    enum class EnvyRole { None, Ego, Defense, Attack, Middle };
    const size_t N = order.size();
    std::vector<EnvyRole> roles(N, EnvyRole::None);
    std::vector<bool> slotHasEnvyS3(N, false);
    std::vector<bool> slotHasMidCounter(N, false);
    std::vector<bool> weakEnvyAtk(N, false);
    std::map<const UnitView*, bool> unitThreat;

    for (size_t pos = 0; pos < N; ++pos) {
        const size_t idx = order[pos];
        const auto& sl = snap.mySlots[idx];
        const auto* u = snap.FindUnitForSlot(sl);
        if (!u || !u->IsActionable()) continue;
        Choices c(snap, sl, *u, pass, plan);

        if (isMiddleAll(*u)) {
            const bool hasS3Envy = (pickEnvyAttack(c, true) != nullptr);
            const bool hasAtkEnvy = hasS3Envy || (pickEnvyAttack(c, false) != nullptr);
            const bool hasCnt = (pickMiddleCounter(c, u->personalityId) != nullptr);
            const bool hasEgo = (pickEnvyEgo(c, false) != nullptr);
            if (hasAtkEnvy || hasCnt || hasEgo) {
                roles[pos] = EnvyRole::Middle;
                slotHasEnvyS3[pos] = hasS3Envy;
                slotHasMidCounter[pos] = hasCnt;
                if (!unitThreat.count(u)) {
                    unitThreat[u] = snap.hasThreatData ? unitHasIncomingAttackThreat(snap, pass, *u) : anyEnemyAttacking;
                }
            }
        } else {
            if (pickEnvyEgo(c, true) != nullptr) {
                // 玩家已手动在槽位上装备了嫉妒 EGO：视为零额外牺牲的嫉妒槽。
                roles[pos] = EnvyRole::Attack;
            } else if (const auto* atk = pickEnvyAttack(c, false)) {
                roles[pos] = EnvyRole::Attack;
                const auto* base = c.current(plan.actions[idx]);
                const double baseWin = (base && base->clash) ? base->win : 0.0;
                if (atk->clash && atk->win < 0.45 && baseWin >= 0.65) {
                    weakEnvyAtk[pos] = true;
                }
            } else if (pickEnvyDefense(c) != nullptr) {
                roles[pos] = EnvyRole::Defense;
            } else if (pickEnvyEgo(c, false) != nullptr) {
                roles[pos] = EnvyRole::Ego;
            }
        }
    }

    std::vector<bool> inEnvy(N, false);
    for (size_t pos = 0; pos < N; ++pos) inEnvy[pos] = (roles[pos] != EnvyRole::None);
    if (envyAResonSum(inEnvy) < 6) return;

    // 2. 裁剪非必要的牺牲型非中指槽位：若去掉该非中指 EGO / 守备 / 劣势拼点嫉妒技后，
    //    全队嫉妒完全共鸣之和仍 >= 6，则不强迫该队友牺牲原有进攻或资源。
    for (size_t pos = N; pos-- > 0;) {
        if (roles[pos] != EnvyRole::Ego) continue;
        inEnvy[pos] = false;
        if (envyAResonSum(inEnvy) < 6) inEnvy[pos] = true;
    }
    for (size_t pos = N; pos-- > 0;) {
        if (roles[pos] != EnvyRole::Defense) continue;
        inEnvy[pos] = false;
        if (envyAResonSum(inEnvy) < 6) inEnvy[pos] = true;
    }
    for (size_t pos = N; pos-- > 0;) {
        if (roles[pos] != EnvyRole::Attack || !weakEnvyAtk[pos]) continue;
        inEnvy[pos] = false;
        if (envyAResonSum(inEnvy) < 6) inEnvy[pos] = true;
    }

    // 标记真正构成 >= 3 连续嫉妒完全共鸣段的槽位。
    std::vector<bool> inQualifiedRun(N, false);
    size_t runStart = 0;
    for (size_t pos = 0; pos <= N; ++pos) {
        if (pos == N || !inEnvy[pos]) {
            if (pos - runStart >= 3) {
                for (size_t k = runStart; k < pos; ++k) inQualifiedRun[k] = true;
            }
            runStart = pos + 1;
        }
    }

    // 3. 验证「至少会触发一个中指反击转大」：若全队没有任何可转大的中指槽位能触发转大
    //    （如无中指、或中指全被举盾无来袭、或所有中指槽本身都直接打三技），则不强行凑嫉妒共鸣。
    std::map<const UnitView*, int> simCounter;
    int conversionCount = 0;
    for (size_t pos = 0; pos < N; ++pos) {
        if (roles[pos] != EnvyRole::Middle) continue;
        const auto* u = snap.FindUnitForSlot(snap.mySlots[order[pos]]);
        if (!u || !isMiddle(u->personalityId)) continue;
        if (!unitThreat[u] || simCounter[u] >= 2) continue;
        if (slotHasEnvyS3[pos] || !slotHasMidCounter[pos]) continue;
        ++simCounter[u];
        ++conversionCount;
    }
    if (conversionCount == 0) return;

    // 4. 按仪表盘从左到右执行分配（左侧中指反击优先触发，每人每回合最多 2 次转大）：
    std::map<const UnitView*, int> counterCount;
    for (size_t pos = 0; pos < N; ++pos) {
        const size_t idx = order[pos];
        const auto& sl = snap.mySlots[idx];
        const auto* u = snap.FindUnitForSlot(sl);
        if (!u || !u->IsActionable()) continue;

        if (roles[pos] == EnvyRole::Middle) {
            const int pid = u->personalityId;
            const bool canConvert = isMiddle(pid) && unitThreat[u] && counterCount[u] < 2;
            if (!inQualifiedRun[pos] && !canConvert) continue;

            Choices c(snap, sl, *u, pass, plan);
            // 1) 本槽有可用嫉妒三技时优先直接打嫉妒三技（保共鸣且不耗转大次数）
            if (const auto* s3 = pickEnvyAttack(c, true)) {
                select(c, *s3, "team.middle_all_counter", plan.actions[idx], plan);
                continue;
            }
            // 2) 可转大且有敌方来袭且未满 2 次上限 -> 切嫉妒反击转三技
            if (canConvert) {
                if (const auto* cnt = pickMiddleCounter(c, pid)) {
                    select(c, *cnt, "team.middle_all_counter", plan.actions[idx], plan);
                    ++counterCount[u];
                    continue;
                }
            }
            // 3) 已满 2 次上限 / 10507 默尔索 / 本角色未被攻击 -> 优先打嫉妒攻击技保链并输出
            if (const auto* envyAtk = pickEnvyAttack(c, false)) {
                select(c, *envyAtk, "team.middle_all_counter", plan.actions[idx], plan);
                continue;
            }
            // 4) 无嫉妒攻击技且位于完全共鸣段内 -> 切嫉妒反击（或已配嫉妒 EGO）保链
            if (inQualifiedRun[pos]) {
                if (const auto* cnt = pickMiddleCounter(c, pid)) {
                    select(c, *cnt, "team.middle_all_counter", plan.actions[idx], plan);
                    ++counterCount[u];
                } else if (const auto* ego = pickEnvyEgo(c, false)) {
                    select(c, *ego, "team.middle_all_counter", plan.actions[idx], plan);
                }
            }
        } else if (inQualifiedRun[pos]) {
            // 非中指队友凑嫉妒完全共鸣：尊重已手动装备的嫉妒 EGO -> 嫉妒攻击技 -> 嫉妒守备 -> 嫉妒 EGO。
            Choices c(snap, sl, *u, pass, plan);
            if (const auto* eqEgo = pickEnvyEgo(c, true)) {
                select(c, *eqEgo, "team.middle_all_counter", plan.actions[idx], plan);
            } else if (const auto* envyAtk = pickEnvyAttack(c, false)) {
                select(c, *envyAtk, "team.middle_all_counter", plan.actions[idx], plan);
            } else if (const auto* envyDef = pickEnvyDefense(c)) {
                select(c, *envyDef, "team.middle_all_counter", plan.actions[idx], plan);
            } else if (const auto* ego = pickEnvyEgo(c, false)) {
                select(c, *ego, "team.middle_all_counter", plan.actions[idx], plan);
            }
        }
    }
}

bool AllowLegacySetup(const Snapshot& snap, const SlotView& slot, const UnitView* unit,
                      const std::string& rule, const ToggleState& state, const TurnPlan& plan) {
    if (!unit) return true;
    // These setups compare slots or require the full team's completed plan.
    if (rule == "team.middle_all_counter" ||
        rule == "id.faust_10212_s3_2" || rule == "id.meursault_10512" ||
        (rule == "id.heathcliff_10710_dullahan" && !has(*unit,"NightPathfinding"))) return false;
    bool conversion = rule == "id.don_10315" || rule == "id.rodion_10902" ||
                      (rule == "id.heathcliff_10710_dullahan" && has(*unit,"NightPathfinding"));
    if (!conversion) return true;
    if (hasS3(slot)) return false;
    int skill = unit->personalityId * 100 + 4;
    if (!hasDefense(slot, skill)) return false;
    for (const auto& a : plan.actions) {
        auto* s = snap.FindMySlot(a.mySlotId);
        if (s && sameOwner(*s,slot) && a.ruleId == rule) return false;
    }
    return true;
}

void assignHauteCouture(const Snapshot& snap, const ToggleState& state,
                        const CompiledRulePass& pass, TurnPlan& plan) {
    if (!enabled(state, "id.haute_couture")) return;

    // 统计是否还有其他存活非助战队友，以及场上敌方攻击槽。
    int aliveNonAssistAllies = 0;
    for (const auto& u : snap.units) {
        if (u.isAlly && u.alive && !u.isAssistance) ++aliveNonAssistAllies;
    }
    bool anyEnemyAttacking = false;
    for (const auto& es : snap.enemySlots) {
        const auto* eu = snap.FindUnitForSlot(es);
        if (eu && !eu->alive) continue;
        const auto* esk = es.GetEnemyPlannedSkill();
        if (!esk || esk->IsAttack() || esk->defType == DefenseType::Counter) {
            anyEnemyAttacking = true;
            break;
        }
    }

    // 预计算每个敌方单位的「最左攻击槽」（速度最高者优先，同速按槽序）与管制员禁令（RuleDontA/B/C）及最高违规层数。
    std::map<const UnitView*, int> enemyLeftmostAtkSlot;
    std::map<const UnitView*, int> enemyLeftmostSpeed;
    int maxEnemyViolation = 0;
    for (const auto& es : snap.enemySlots) {
        const auto* eu = snap.FindUnitForSlot(es);
        if (!eu || !eu->alive) continue;
        maxEnemyViolation = std::max(maxEnemyViolation, eu->GetBuffStack("RuleViolation"));
        const auto* esk = es.GetEnemyPlannedSkill();
        if (!esk || !esk->IsAttack()) continue;
        auto it = enemyLeftmostAtkSlot.find(eu);
        if (it == enemyLeftmostAtkSlot.end() || es.speed > enemyLeftmostSpeed[eu]) {
            enemyLeftmostAtkSlot[eu] = es.slotId;
            enemyLeftmostSpeed[eu] = es.speed;
        }
    }

    auto isLeNoirUnit = [](const UnitView* u) -> bool {
        if (!u) return false;
        return u->personalityId == 10117 || u->personalityId == 10617 || u->personalityId == 10315 ||
               u->HasKeyword("LE_NOIR") || u->HasKeyword("LeNoir") || u->HasActiveBuff("ChargeNoirAlly");
    };

    auto isEnemyLeftmostWithBuff = [&](int enemySlotId, const char* buffName) -> bool {
        const auto* es = snap.FindEnemySlot(enemySlotId);
        if (!es) return false;
        const auto* eu = snap.FindUnitForSlot(*es);
        if (!eu || !eu->alive || !has(*eu, buffName)) return false;
        auto it = enemyLeftmostAtkSlot.find(eu);
        return it != enemyLeftmostAtkSlot.end() && it->second == enemySlotId;
    };

    std::set<const UnitView*> visited;
    for (size_t i = 0; i < snap.mySlots.size(); ++i) {
        const auto* u = snap.FindUnitForSlot(snap.mySlots[i]);
        if (!u || !u->IsActionable() || visited.count(u)) continue;
        const int pid = u->personalityId;
        if (pid != 10617 && pid != 11016 && pid != 10117) continue;
        visited.insert(u);

        std::vector<size_t> unitSlots;
        for (size_t j = 0; j < snap.mySlots.size(); ++j) {
            if (snap.FindUnitForSlot(snap.mySlots[j]) == u && !isSlotLockedByCorrosion(snap.mySlots[j])) {
                unitSlots.push_back(j);
            }
        }
        if (unitSlots.empty()) continue;

        // ════════════════════════════════════════════════════════════════════
        // A. 黑派鸿璐 (10617 — Haute Couture:: Le Noir 3F Public Address Room)
        //    1) 倾听时刻 (TimeToListenHonglu) 期间：优先三技 1061703；若无三技且层数 >= 2，
        //       切可拼点反击 1061704（[BeforeUse] 直接转为三技 1061703！）；余槽优先二技 1061702（末币重用）。
        //    2) 援护防御 (SupportProtect) 启动与续层：无 SupportProtect 且场上有队友在承受敌方攻击时，
        //       挑损失最小 1 槽切可拼点反击 1061704（[StartBattle] 挂 1 层 SupportProtect，触发 1061705 援护
        //       拿 +1 ReadyToListenHonglu 并消耗 6 层 ChargeNoirAlly 续下回合 SupportProtect）。
        //       已有 SupportProtect 时绝不重复切 1061704！
        // ════════════════════════════════════════════════════════════════════
        if (pid == 10617) {
            const int listenStacks = u->GetBuffStack("TimeToListenHonglu");
            const bool hasAssistDef = has(*u, "SupportProtect");

            // 查找当前所有将由其他队友（非守备槽）承受且尚未被拼走的敌方单方面攻击槽。
            std::set<int> allyUnopposedTargets;
            if (snap.hasThreatData && aliveNonAssistAllies >= 2) {
                for (const auto& entry : pass.effectiveThreatIndex) {
                    const auto* es = snap.FindEnemySlot(entry.first);
                    if (!es) continue;
                    const auto* eu = snap.FindUnitForSlot(*es);
                    if (eu && !eu->alive) continue;
                    const auto* esk = es->GetEnemyPlannedSkill();
                    if (esk && (esk->defType == DefenseType::Guard || esk->defType == DefenseType::Evade)) continue;
                    // 检查是否已被任一己方槽位拼走
                    bool alreadyClashed = false;
                    for (size_t k = 0; k < plan.actions.size(); ++k) {
                        const auto& a = plan.actions[k];
                        if (a.targetEnemySlotId != es->slotId) continue;
                        if (a.kind != ActionKind::Clash && a.kind != ActionKind::RuleForce) continue;
                        if (a.chosenSkillIndex < 0 || size_t(a.chosenSkillIndex) >= snap.mySlots[k].availableSkills.size()) continue;
                        if (snap.mySlots[k].availableSkills[a.chosenSkillIndex].canDuel) { alreadyClashed = true; break; }
                    }
                    if (alreadyClashed) continue;
                    for (int tid : entry.second) {
                        const auto* allySl = snap.FindMySlot(tid);
                        if (!allySl || snap.FindUnitForSlot(*allySl) == u) continue;
                        const auto* allyAct = plan.FindActionForSlot(tid);
                        // SupportProtect 明确对已装备守备技能的队友不生效。
                        if (allyAct && allyAct->useDefenseSkill) continue;
                        allyUnopposedTargets.insert(es->slotId);
                        break;
                    }
                }
            }

            bool hasUsableS3 = false;
            size_t s3CommittedSlot = size_t(-1);
            for (size_t idx : unitSlots) {
                Choices c(snap, snap.mySlots[idx], *u, pass, plan);
                if (const auto* o = c.best([&](const Option& opt) {
                    const auto& k = c.skill(opt);
                    if (!k.IsAttack() || k.id != 1061703) return skip;
                    const bool fresh = opt.clash && !c.coveredElsewhere(opt.target);
                    return (fresh ? 100.0 + 40.0 * opt.win : 0.0) + c.value(opt);
                })) {
                    hasUsableS3 = true;
                    // 倾听时刻或尚未进入倾听（打三技可 +1 ReadyToListenHonglu）时优先打出三技 1061703。
                    if (listenStacks > 0 || hasAssistDef || !anyEnemyAttacking) {
                        if (!o->clash || o->win >= 0.45) {
                            select(c, *o, "id.haute_couture", plan.actions[idx], plan);
                            s3CommittedSlot = idx;
                        }
                    }
                }
            }

            // 需要切 1061704 的两种场景：
            // 1) 倾听时刻首回合（TimeToListenHonglu >= 2）且手里无三技 -> 1061704 [BeforeUse] 自动转三技 1061703！
            // 2) 身上无 SupportProtect 且场上有队友 + 敌方在进攻（尤其有队友即将吃单方面攻击）-> 切 1061704 挂援护启动循环！
            const bool wantListenConvert = (listenStacks >= 2 && !hasUsableS3);
            const bool wantAssistSetup = (!hasAssistDef && aliveNonAssistAllies >= 2 && anyEnemyAttacking);

            if (wantListenConvert || wantAssistSetup) {
                size_t bestSlot = size_t(-1);
                Option bestDefOpt{};
                double bestScore = -1e30;
                const int noirPot = u->GetBuffPotency("ChargeNoirAlly");
                const int defCoinBonus = std::min(2, noirPot / 3);

                for (size_t idx : unitSlots) {
                    if (idx == s3CommittedSlot) continue;
                    const auto& sl = snap.mySlots[idx];
                    if (hasS3(sl) && !wantListenConvert) continue; // 有三技的槽不浪费给普通援护启动
                    Choices c(snap, sl, *u, pass, plan);
                    const auto* opt = c.best([&](const Option& o) {
                        const auto& k = c.skill(o);
                        if (!k.IsDefense() || k.id != 1061704) return skip;
                        double win = o.win;
                        if (o.clash && defCoinBonus > 0) {
                            if (const auto* esSlot = snap.FindEnemySlot(o.target)) {
                                if (const auto* es = esSlot->GetEnemyPlannedSkill()) {
                                    SkillView adj = k;
                                    for (auto& coin : adj.coins) coin.power += defCoinBonus;
                                    win = EstimateClashWinRate(adj, *es, u, c.foe(o));
                                }
                            }
                        }
                        const bool fresh = o.clash && !c.coveredElsewhere(o.target);
                        // 若只有一个队友待援护单方面攻击槽，尽量不要用 1061704 把它自己拼走（留给 SupportProtect 触发 1061705 拿 ReadyToListen + 续层！）
                        const bool stealsSoleAssist = (wantAssistSetup && !wantListenConvert &&
                                                       allyUnopposedTargets.size() == 1 &&
                                                       allyUnopposedTargets.count(o.target) > 0 && o.clash);
                        double sc = 0.0;
                        if (fresh) sc += 120.0 + 40.0 * win;
                        else if (o.target >= 0) sc += 60.0 + std::min(20.0, c.value(o) * 0.1);
                        if (c.isIncoming(o.target)) sc += 25.0; // 优先拼瞄准自己的敌槽
                        if (stealsSoleAssist) sc -= 80.0;
                        return sc;
                    });
                    if (!opt) continue;
                    const double slotScore = (opt->target >= 0 ? 500.0 : 0.0)
                                           - (hasS3(sl) ? 300.0 : 0.0)
                                           - plan.actions[idx].expectedDealt * 0.5;
                    if (slotScore > bestScore) {
                        bestScore = slotScore;
                        bestSlot = idx;
                        bestDefOpt = *opt;
                    }
                }
                if (bestSlot != size_t(-1)) {
                    Choices c(snap, snap.mySlots[bestSlot], *u, pass, plan);
                    select(c, bestDefOpt, "id.haute_couture", plan.actions[bestSlot], plan);
                }
            }

            // 倾听时刻期间，未锁定的其余槽位若同时有二技 1061702（末币重用+降抗）与一技 1061701，优先二技。
            if (listenStacks > 0) {
                for (size_t idx : unitSlots) {
                    if (plan.actions[idx].ruleId == "id.haute_couture") continue;
                    if (plan.actions[idx].chosenSkillId != 1061701) continue;
                    Choices c(snap, snap.mySlots[idx], *u, pass, plan);
                    if (const auto* o = c.best([&](const Option& opt) {
                        const auto& k = c.skill(opt);
                        if (!k.IsAttack() || k.id != 1061702) return skip;
                        if (opt.clash && opt.win < 0.50) return skip;
                        const bool fresh = opt.clash && !c.coveredElsewhere(opt.target);
                        return (fresh ? 100.0 + 40.0 * opt.win : 0.0) + c.value(opt);
                    })) {
                        select(c, *o, "id.haute_couture", plan.actions[idx], plan);
                    }
                }
            }
            continue;
        }

        // ════════════════════════════════════════════════════════════════════
        // B. 红派辛克莱 (11016 — Haute Couture:: The Crimson God of Le Rouge)
        //    1) 槽内有 1101611 (150饥饿终极全红币大招) 或 1101610 (首次装备立刻变身 TransformSinclair！) 时最高优先打出！
        //    2) 无 BuffetSinclair 且 ChargeRougeAlly Count < 15 且血量安全（>25%）时：
        //       挑 1 个非大招槽切守备 1101604 (未变身闪避) 或 1101613 (变身后可拼点反击)，
        //       [StartBattle] 瞬间将脉冲拉满到 15 层 -> 回合末直接进 3 层 BuffetSinclair + 冲 15 层饥饿！
        //    3) 已在 BuffetSinclair 期间：绝不再切守备启动，优先爆发三技 1101603 / 1101610 / 1101611。
        // ════════════════════════════════════════════════════════════════════
        if (pid == 11016) {
            const bool inBuffet = has(*u, "BuffetSinclair");
            const bool transformed = has(*u, "TransformSinclair");
            const int rougeCount = u->GetBuffTurn("ChargeRougeAlly");
            const bool hpSafe = (u->maxHp <= 0 || u->hp * 100 > u->maxHp * 25);

            std::set<size_t> ultCommitted;
            for (size_t idx : unitSlots) {
                Choices c(snap, snap.mySlots[idx], *u, pass, plan);
                const int priorityIds[] = {1101611, 1101610, inBuffet ? 1101603 : 0};
                for (int wantId : priorityIds) {
                    if (wantId == 0) continue;
                    if (const auto* o = c.best([&](const Option& opt) {
                        const auto& k = c.skill(opt);
                        if (!k.IsAttack() || k.id != wantId) return skip;
                        const bool fresh = opt.clash && !c.coveredElsewhere(opt.target);
                        return (fresh ? 100.0 + 40.0 * opt.win : 0.0) + c.value(opt);
                    })) {
                        select(c, *o, "id.haute_couture", plan.actions[idx], plan);
                        ultCommitted.insert(idx);
                        break;
                    }
                }
            }

            if (!inBuffet && rougeCount < 15 && hpSafe) {
                size_t bestSlot = size_t(-1);
                Option bestDefOpt{};
                double bestScore = -1e30;
                for (size_t idx : unitSlots) {
                    if (ultCommitted.count(idx)) continue;
                    const auto& sl = snap.mySlots[idx];
                    const int defId = hasDefense(sl, 1101613) ? 1101613
                                    : (hasDefense(sl, 1101604) ? 1101604 : (transformed ? 1101613 : 1101604));
                    Choices c(snap, sl, *u, pass, plan);
                    const auto* opt = c.best([&](const Option& o) {
                        const auto& k = c.skill(o);
                        if (!k.IsDefense() || k.id != defId) return skip;
                        if (k.id == 1101613) {
                            const bool fresh = o.clash && !c.coveredElsewhere(o.target);
                            if (fresh) return 200.0 + 40.0 * o.win;
                            if (o.target >= 0) return 100.0 + std::min(20.0, c.value(o) * 0.1);
                            return 10.0;
                        }
                        // 1101604 闪避：有来袭优先指最高速来袭（顺带闪避再赚 +2 脉冲），无来袭也允许空挂吃 [StartBattle] 拉满 15 层。
                        if (o.target >= 0 && c.isIncoming(o.target)) {
                            const auto* es = snap.FindEnemySlot(o.target);
                            return 150.0 + (es ? es->speed * 2.0 : 0.0);
                        }
                        return (o.target < 0) ? 50.0 : 20.0;
                    });
                    if (!opt) continue;
                    const double slotScore = (opt->target >= 0 ? 100.0 : 0.0)
                                           - (hasS3(sl) ? 400.0 : 0.0)
                                           - plan.actions[idx].expectedDealt * 0.5;
                    if (slotScore > bestScore) {
                        bestScore = slotScore;
                        bestSlot = idx;
                        bestDefOpt = *opt;
                    }
                }
                if (bestSlot != size_t(-1)) {
                    Choices c(snap, snap.mySlots[bestSlot], *u, pass, plan);
                    select(c, bestDefOpt, "id.haute_couture", plan.actions[bestSlot], plan);
                }
            }
            continue;
        }

        // ════════════════════════════════════════════════════════════════════
        // C. 管制员李箱 (10117 — Haute Couture:: Le Noir B3F Drying Room)
        //    1) 满 3 层 RuleSanction 时确保至少有 1 槽打基础攻击技，触发 1011705 巨伤追击！
        //    2) 6 发 BulletJoesu 且有可用三技 1011703 时优先打出群攻三技。
        //    3) 精准配合 3 条禁令：
        //       - RuleDontC（禁最左攻击槽打我方守备）：优先用 1011704 [CanDuelGuard] 拼该敌槽，一回合双吃违规+制裁+充能！
        //       - RuleDontB（禁最左攻击槽打我方攻击）：绝不用 1011704 接该敌槽，保持用攻击技接！
        //       - RuleDontA（禁最左攻击槽打黑派）：若未被黑派接走且李箱可拼，优先由李箱拉走拼点诱发违规！
        //    4) 常规启动：场上尚无 3 违规敌方或急缺 ChargeNoirAlly 时，在保证不卡 3 制裁追击前提下，
        //       挑 1 个非三技槽切 1011704 与敌方拼点（[StartBattle]+4充能、[StartDuel]+1制裁、[WinDuel]+1违规）。
        // ════════════════════════════════════════════════════════════════════
        if (pid == 10117) {
            const int sanction = u->GetBuffStack("RuleSanction");
            const int bullets = u->GetBuffStack("BulletJoesu");
            const int noirPot = u->GetBuffPotency("ChargeNoirAlly");
            const int noirCount = u->GetBuffTurn("ChargeNoirAlly");

            auto adjustedGuardWin = [&](const Choices& c, const Option& o) -> double {
                if (!o.clash) return 0.0;
                const auto* esSlot = snap.FindEnemySlot(o.target);
                const auto* es = esSlot ? esSlot->GetEnemyPlannedSkill() : nullptr;
                if (!es) return o.win;
                const auto* foe = c.foe(o);
                SkillView adj = c.skill(o);
                if (noirPot >= 3) adj.basePower += 1;
                const int coinBonus = foe ? std::min(3, foe->GetBuffStack("MoodooJoesu") / 2) : 0;
                if (coinBonus > 0) {
                    for (auto& coin : adj.coins) coin.power += coinBonus;
                }
                return EstimateClashWinRate(adj, *es, u, foe);
            };

            // 1) 6 发子弹三技 1011703 群攻优先保留/打出
            size_t s3Slot = size_t(-1);
            if (bullets >= 6) {
                for (size_t idx : unitSlots) {
                    Choices c(snap, snap.mySlots[idx], *u, pass, plan);
                    if (const auto* o = c.best([&](const Option& opt) {
                        const auto& k = c.skill(opt);
                        if (!k.IsAttack() || k.id != 1011703) return skip;
                        const bool fresh = opt.clash && !c.coveredElsewhere(opt.target);
                        const double ruleABonus = (opt.clash && isEnemyLeftmostWithBuff(opt.target, "RuleDontA")) ? 60.0 : 0.0;
                        return (fresh ? 100.0 + 40.0 * opt.win : 0.0) + ruleABonus + c.value(opt);
                    })) {
                        if (!o->clash || o->win >= 0.45) {
                            select(c, *o, "id.haute_couture", plan.actions[idx], plan);
                            s3Slot = idx;
                            break;
                        }
                    }
                }
            }

            // 2) 满 3 层 RuleSanction 且全部槽都在守备时，至少翻回 1 个槽打基础攻击技以触发 1011705 追击！
            bool hasAttackSlot = false;
            for (size_t idx : unitSlots) {
                if (!plan.actions[idx].useDefenseSkill) { hasAttackSlot = true; break; }
            }
            if (sanction >= 3 && !hasAttackSlot) {
                size_t bestAtkSlot = size_t(-1);
                Option bestAtkOpt{};
                double bestAtkScore = -1e30;
                for (size_t idx : unitSlots) {
                    Choices c(snap, snap.mySlots[idx], *u, pass, plan);
                    if (const auto* o = c.best([&](const Option& opt) {
                        const auto& k = c.skill(opt);
                        if (!k.IsAttack() || k.IsEgo()) return skip;
                        if (opt.clash && opt.win < 0.40) return skip;
                        const auto* foe = c.foe(opt);
                        const int viol = foe ? foe->GetBuffStack("RuleViolation") : 0;
                        const bool fresh = opt.clash && !c.coveredElsewhere(opt.target);
                        return (fresh ? 100.0 + 40.0 * opt.win : 0.0) + viol * 25.0 + c.value(opt);
                    })) {
                        const double sc = (o->clash ? 100.0 * o->win : 50.0) + c.value(*o);
                        if (sc > bestAtkScore) {
                            bestAtkScore = sc;
                            bestAtkSlot = idx;
                            bestAtkOpt = *o;
                        }
                    }
                }
                if (bestAtkSlot != size_t(-1)) {
                    Choices c(snap, snap.mySlots[bestAtkSlot], *u, pass, plan);
                    select(c, bestAtkOpt, "id.haute_couture", plan.actions[bestAtkSlot], plan);
                    hasAttackSlot = true;
                }
            }

            // 3) 若某敌方最左攻击槽挂着 RuleDontA 且当前未被黑派角色接走，尝试让李箱（黑派）用进攻技拉走拼点诱发违规！
            size_t ruleACommittedSlot = size_t(-1);
            for (const auto& kv : enemyLeftmostAtkSlot) {
                const UnitView* eu = kv.first;
                const int leftSlotId = kv.second;
                if (!eu || !has(*eu, "RuleDontA")) continue;
                bool alreadyTargetedByNoir = false;
                // 检查敌方原定目标或已接拼点角色是否为黑派
                for (size_t k = 0; k < plan.actions.size(); ++k) {
                    const auto& a = plan.actions[k];
                    if (a.targetEnemySlotId != leftSlotId) continue;
                    if (a.kind != ActionKind::Clash && a.kind != ActionKind::RuleForce) continue;
                    if (isLeNoirUnit(snap.FindUnitForSlot(snap.mySlots[k]))) { alreadyTargetedByNoir = true; break; }
                }
                if (alreadyTargetedByNoir) continue;
                for (size_t idx : unitSlots) {
                    if (idx == s3Slot) continue;
                    Choices c(snap, snap.mySlots[idx], *u, pass, plan);
                    if (const auto* o = c.best([&](const Option& opt) {
                        const auto& k = c.skill(opt);
                        if (!k.IsAttack() || k.IsEgo() || !opt.clash || opt.target != leftSlotId) return skip;
                        if (opt.win < 0.50) return skip;
                        return 100.0 * opt.win + c.value(opt);
                    })) {
                        select(c, *o, "id.haute_couture", plan.actions[idx], plan);
                        ruleACommittedSlot = idx;
                        hasAttackSlot = true;
                        break;
                    }
                }
                if (ruleACommittedSlot != size_t(-1)) break;
            }

            // 4) 可拼点防御 1011704 启动（RuleDontC 双吃优先，其次 3 违规前/缺充能叠层；严禁碰 RuleDontB 最左槽，
            //    且满 3 层 RuleSanction 时单槽必须留给进攻打追击 1011705！）
            const bool canSpareGuardSlot = (sanction < 3) || (unitSlots.size() >= 2);
            const bool needStartup = (maxEnemyViolation < 3) || (noirPot < 3 && noirCount < 6);
            bool hasRuleDontC = false;
            for (const auto& kv : enemyLeftmostAtkSlot) {
                if (kv.first && has(*kv.first, "RuleDontC")) { hasRuleDontC = true; break; }
            }

            if (canSpareGuardSlot && (hasRuleDontC || needStartup)) {
                size_t bestGuardSlot = size_t(-1);
                Option bestGuardOpt{};
                double bestGuardScore = -1e30;

                for (size_t idx : unitSlots) {
                    if (idx == s3Slot || idx == ruleACommittedSlot) continue;
                    // 若满 3 层制裁，确保翻成守备后李箱至少还剩 1 个进攻槽触发 1011705！
                    if (sanction >= 3) {
                        int otherAttacks = 0;
                        for (size_t oIdx : unitSlots) {
                            if (oIdx != idx && !plan.actions[oIdx].useDefenseSkill) ++otherAttacks;
                        }
                        if (otherAttacks == 0) continue;
                    }
                    const auto& sl = snap.mySlots[idx];
                    if (hasS3(sl) && !hasRuleDontC) continue;
                    Choices c(snap, sl, *u, pass, plan);
                    const auto* opt = c.best([&](const Option& o) {
                        const auto& k = c.skill(o);
                        if (!k.IsDefense() || k.id != 1011704 || !o.clash) return skip;
                        // 严禁用守备接带 RuleDontB 的敌方最左攻击槽（会破坏 RuleDontB 违规触发！）
                        if (isEnemyLeftmostWithBuff(o.target, "RuleDontB")) return skip;
                        if (c.coveredElsewhere(o.target)) return skip;
                        const bool hitsRuleC = isEnemyLeftmostWithBuff(o.target, "RuleDontC");
                        const double win = adjustedGuardWin(c, o);
                        if (win < (hitsRuleC ? 0.40 : 0.45)) return skip;
                        const auto* foe = c.foe(o);
                        const int viol = foe ? foe->GetBuffStack("RuleViolation") : 0;
                        return (hitsRuleC ? 300.0 : 0.0) + (viol < 3 ? 60.0 : 0.0) + 100.0 * win;
                    });
                    if (!opt) continue;
                    const bool hitsRuleC = isEnemyLeftmostWithBuff(opt->target, "RuleDontC");
                    const double sc = (hitsRuleC ? 1000.0 : 200.0)
                                    - (hasS3(sl) ? 300.0 : 0.0)
                                    - plan.actions[idx].expectedDealt * 0.5;
                    if (sc > bestGuardScore) {
                        bestGuardScore = sc;
                        bestGuardSlot = idx;
                        bestGuardOpt = *opt;
                    }
                }
                if (bestGuardSlot != size_t(-1)) {
                    Choices c(snap, snap.mySlots[bestGuardSlot], *u, pass, plan);
                    select(c, bestGuardOpt, "id.haute_couture", plan.actions[bestGuardSlot], plan);
                }
            }
        }
    }
}

void ApplyTacticalRules(const Snapshot& snap, const ToggleState& state, const CompiledRulePass& pass, TurnPlan& plan) {
    if (!snap.hasBuffData || !state.masterEnabled || plan.bypassedToNative) return;
    if (enabled(state,"id.thumb_hunt") && snap.hasThreatData) assignHunts(snap,pass,plan);
    assignMiddleTeam(snap,state,pass,plan);
    if (enabled(state,"gen.defense_s3")) assignDawnConversions(snap,pass,plan);
    assignWedgeCombos(snap,state,pass,plan);
    assignHauteCouture(snap,state,pass,plan);
    assignSpiderBlade(snap,state,pass,plan);
    std::map<const UnitView*, std::pair<double,size_t>> startup;
    std::map<size_t,std::pair<int,const char*>> setupIds;
    std::map<const UnitView*,int> conversions;
    std::set<const UnitView*> prescriptCommitted;
    std::set<const UnitView*> prescriptGuardFirst;
    for (size_t i = 0; i < plan.actions.size(); ++i) {
        auto& a = plan.actions[i];
        const auto& slot = snap.mySlots[i];
        auto* u = snap.FindUnitForSlot(slot);
        if (!u || !u->IsActionable() || !needsIdentityPass(u->personalityId)) continue;
        Choices c(snap,slot,*u,pass,plan);
        const int pid = u->personalityId;
        const Option* pick = nullptr;
        const char* id = nullptr;
        int setup = 0;
        if ((pid == 10115 || pid == 10314 || pid == 10214) && enabled(state,"id.index_prescript")) {
            auto idxDec = indexCommand(c);
            id = idxDec.ruleId;
            pick = idxDec.option;
            if (pick && !idxDec.yieldedToClash) prescriptCommitted.insert(u);
            bool guardFirst = (pid == 10115 && state.indexYiGuardFirst) || (pid == 10314 && state.indexDonGuardFirst);
            if (guardFirst) prescriptGuardFirst.insert(u);
            if ((guardFirst || !pick) && !idxDec.yieldedToClash) {
                id = "id.index_prescript";
                if (pid == 10115 && unlock(*u) < 2 && !has(*u,"IndexEvadeConsumed")) setup = 1011504;
                if (pid == 10314 && unlock(*u) < 3 && hasDefense(slot,1031408)) setup = 1031408;
                else if (pid == 10314 && unlock(*u) == 0) setup = 1031404;
            }
        } else if (pid == 10813 && enabled(state,"id.ding_cards")) {
            id = "id.ding_cards"; pick = ding(c,state);
        } else if (pid == 10512 && enabled(state,"id.thumb_overheat") && has(*u,"BeastEyesAlly") && snap.hasThreatData) {
            auto* base = c.current(a);
            if (base && base->clash && c.skill(*base).IsAttack() && !c.skill(*base).IsEgo() &&
                !c.skill(*base).HasTag("ClashNeutral") && !c.skill(*base).HasTag("ClashFavored") &&
                !c.skill(*base).HasTag("ClashDominating") &&
                (c.skill(*base).HasTag("ClashDisadvantage") || base->win < 0.40)) {
                id = "id.thumb_overheat";
                for (const auto& o : c.options) if (o.target == base->target && o.clash && c.skill(o).id == 1051204) pick = &o;
            }
        }
        if (!pick && !setup && pid == 10212 && enabled(state,"id.faust_10212_s3_2") && !hasS3(slot) &&
            u->GetBuffStack("EnhanceZilu") >= 10 && supportReady(c)) {
            setup = 1021204; id = "id.faust_10212_s3_2";
        }
        if (!pick && !setup && enabled(state,"gen.defense_s3") && a.ruleId != "team.middle_all_counter") {
            if (int converted = convertSkill(c)) {
                if (conversions[u] < (isMiddle(pid) ? 2 : 1)) {
                    id = "gen.defense_s3"; pick = defense(c,converted);
                    if (pick) ++conversions[u];
                }
            }
        }
        if (!pick && !setup && a.ruleId.empty()) {
            if (pid == 10710 && enabled(state,"id.heathcliff_10710_dullahan") && !has(*u,"NightPathfinding")) {
                setup = 1071004; id = "id.heathcliff_10710_dullahan";
            } else if (pid == 10512 && enabled(state,"id.meursault_10512") && snap.round == 1 &&
                       !u->reloadTriggered && !has(*u,"BulletPropellantSpecialAlly") && !hasS3(slot)) {
                setup = 1051204; id = "id.meursault_10512";
            } else if (enabled(state,"id.defense_setup")) {
                setup = setupSkill(c);
                if (setup) id = "id.defense_setup";
            }
        }
        if (pick) select(c,*pick,id,a,plan);
        if (setup && defense(c,setup)) {
            // Save a marked command or a valuable attack when another slot can perform startup.
            double cost = (pick ? 1000 : 0) + a.expectedDealt + (hasS3(slot) ? 20 : 0);
            setupIds[i] = {setup,id};
            auto it = startup.find(u);
            if (it == startup.end() || it->second.first > cost) startup[u] = {cost,i};
        }
    }
    for (const auto& entry : startup) {
        size_t i = entry.second.second;
        auto [skill,id] = setupIds[i];
        // 指令优先模式：只要本回合已有任一行动槽在执行指令，未带印记的其它槽位就不要强行切守备/闪避吃业。
        if (std::string(id) == "id.index_prescript" &&
            !prescriptGuardFirst.count(entry.first) &&
            prescriptCommitted.count(entry.first)) {
            continue;
        }
        Choices c(snap,snap.mySlots[i],*entry.first,pass,plan);
        if (auto o = defense(c,skill)) select(c,*o,id,plan.actions[i],plan);
    }
    assignSoloEvade(snap,state,pass,plan);
    assignSoloSpecials(snap,state,pass,plan);
    protectCounts(snap,state,pass,plan);
}
} // namespace smartp
