// SmartP v2 — Pure C++17 5-stage decision engine (Rules -> Clash First -> Steal -> Guard Gate -> Global Repair).
// ZERO <windows.h>, ZERO game memory access.

#include "smartp/decider.h"
#include "tactical_planner.h"
#include "smartp/clash_dp.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <vector>

namespace smartp {

namespace {

struct ClashCandidate {
    int skillIdx = -1;
    int skillId = 0;
    int enemySlotId = -1;
    double pWin = 0.0;
    double l0Win = 0.0;
    double eDealt = 0.0;
    double eTaken = 0.0;
    double net = 0.0;
};

struct StealCandidate {
    int skillIdx = -1;
    int skillId = 0;
    int enemySlotId = -1;
    double eDealt = 0.0;
    double eTaken = 0.0;
    double net = 0.0;
};

struct GuardCandidate {
    int skillIdx = -1;
    int skillId = 0;
    DefenseType defType = DefenseType::Guard;
    bool canDuel = false;
    int priorityTier = 0; // 3 = clashable defense, 2 = Guard, 1 = Counter
    int evadeBonus = 0;
    double surviveScore = 0.0;
    double eTaken = 0.0;
    int preferredTargetEnemySlotId = -1;
};

bool IsSlotTargetedByEnemy(const std::map<int, std::vector<int>>& threatIndex,
                           int enemySlotId,
                           int mySlotId) noexcept {
    auto it = threatIndex.find(enemySlotId);
    if (it == threatIndex.end()) return false;
    for (int id : it->second) {
        if (id == mySlotId) return true;
    }
    return false;
}

double EstimateEnemySlotDamage(const Snapshot& snap,
                               const SlotView& enemySlot,
                               const UnitView* allyUnit) noexcept {
    const SkillView* esk = enemySlot.GetEnemyPlannedSkill();
    if (!esk || esk->defType == DefenseType::Guard || esk->defType == DefenseType::Evade) {
        return 0.0;
    }
    const UnitView* eu = snap.FindUnitForSlot(enemySlot);
    if (eu && !eu->alive) return 0.0;
    const int spE = eu ? eu->sp : 0;
    const int lvlE = (eu ? eu->offenseLevel : 0) + esk->skillLevelCorrection;
    const int lvlA = allyUnit ? allyUnit->defenseLevel : 0;
    return EstimateSkillDamageProxy(*esk, spE, lvlE - lvlA);
}

int ResolveForcedDefenseSkill(const SlotView& slot,
                              const ActionSpec& action,
                              const SlotBanSet& ban) {
    auto matchesKind = [&](const SkillView& sk) -> bool {
        if (!sk.usable || !sk.IsDefense()) return false;
        if (ban.IsDefenseBanned(sk.defType)) return false;
        switch (action.kind) {
            case RuleActionKind::ForceDefense: return true;
            case RuleActionKind::ForceCounter: return sk.defType == DefenseType::Counter;
            case RuleActionKind::ForceGuard:   return sk.defType == DefenseType::Guard;
            case RuleActionKind::ForceEvade:   return sk.defType == DefenseType::Evade;
            default:                           return false;
        }
    };

    int bestIdx = -1;
    int bestRank = -1;

    for (int i = 0; i < static_cast<int>(slot.availableSkills.size()); ++i) {
        const SkillView& sk = slot.availableSkills[static_cast<size_t>(i)];
        if (!matchesKind(sk)) continue;

        int rank = 10;
        if (action.skillId != 0 && sk.id == action.skillId) rank += 100;
        if (action.preferCanDuel && sk.canDuel) rank += 30;
        if (i == slot.equippedDefenseSkillIndex) rank += 10;
        if (sk.isDefenseSlot) rank += 5;

        if (rank > bestRank) {
            bestRank = rank;
            bestIdx = i;
        }
    }
    return bestIdx;
}

bool TryBuildForceAction(const Snapshot& snap,
                         const SlotView& slot,
                         const UnitView* unit,
                         const ForceMatch& fm,
                         const SlotBanSet& ban,
                         const std::vector<const SlotView*>& threats,
                         PlannedSlotAction& outAction) {
    const ActionSpec& a = fm.action;

    if (a.kind == RuleActionKind::ForceDefense ||
        a.kind == RuleActionKind::ForceCounter ||
        a.kind == RuleActionKind::ForceGuard ||
        a.kind == RuleActionKind::ForceEvade) {
        (void)unit;
        const int idx = ResolveForcedDefenseSkill(slot, a, ban);
        if (idx < 0) return false;
        const SkillView& sk = slot.availableSkills[static_cast<size_t>(idx)];
        if (a.skillId && sk.id != a.skillId &&
            (fm.ruleId == "id.don_10315" || fm.ruleId == "id.rodion_10902" ||
             fm.ruleId == "id.heathcliff_10710_dullahan")) return false;

        int targetId = -1;
        if (sk.canDuel) {
            if (!threats.empty()) {
                targetId = threats[0]->slotId;
            } else if (sk.defType == DefenseType::Counter &&
                       snap.encounterType == EncounterType::AbnormalityFocused) {
                for (const auto& es : snap.enemySlots) {
                    const UnitView* eu = snap.FindUnitForSlot(es);
                    if (eu && !eu->alive) continue;
                    targetId = es.slotId;
                    break;
                }
            }
        }

        outAction.kind = ActionKind::RuleForce;
        outAction.tier = DecisionTier::RuleForce;
        outAction.chosenSkillIndex = idx;
        outAction.chosenSkillId = sk.id;
        outAction.useDefenseSkill = true;
        outAction.targetEnemySlotId = targetId;
        outAction.ruleId = fm.ruleId;
        outAction.reason = "FORCE:" + fm.ruleId;
        return true;
    }

    if (a.kind == RuleActionKind::ForceSkill) {
        int chosenIdx = -1;
        for (int i = 0; i < static_cast<int>(slot.availableSkills.size()); ++i) {
            const SkillView& sk = slot.availableSkills[static_cast<size_t>(i)];
            if (!sk.usable) continue;
            if (a.skillId != 0 && sk.id != a.skillId) continue;
            if (sk.IsEgo()) continue;
            if (!a.skillTag.empty() && !sk.HasTag(a.skillTag)) continue;
            if (a.skillId == 0 && a.skillTier > 0 && sk.tier != a.skillTier) continue;
            if (ban.IsSkillBanned(sk, slot, nullptr)) continue;
            chosenIdx = i;
            break;
        }
        if (chosenIdx < 0) return false;
        const SkillView& sk = slot.availableSkills[static_cast<size_t>(chosenIdx)];

        int targetId = -1;
        for (const SlotView* es : threats) {
            const UnitView* eu = snap.FindUnitForSlot(*es);
            if (eu && !eu->alive) continue;
            if (!ban.IsSkillBanned(sk, slot, eu)) {
                targetId = es->slotId;
                break;
            }
        }
        if (targetId < 0) {
            for (const auto& es : snap.enemySlots) {
                const UnitView* eu = snap.FindUnitForSlot(es);
                if (eu && !eu->alive) continue;
                if (!ban.IsSkillBanned(sk, slot, eu)) {
                    targetId = es.slotId;
                    break;
                }
            }
        }
        if (sk.IsAttack() && targetId < 0) return false;

        outAction.kind = ActionKind::RuleForce;
        outAction.tier = DecisionTier::RuleForce;
        outAction.chosenSkillIndex = chosenIdx;
        outAction.chosenSkillId = sk.id;
        outAction.useDefenseSkill = sk.IsDefense();
        outAction.targetEnemySlotId = targetId;
        outAction.ruleId = fm.ruleId;
        outAction.reason = "FORCE:" + fm.ruleId;
        return true;
    }

    return false;
}

bool IsSlotLockedByCorrosion(const SlotView& slot) {
    for (const auto& sk : slot.availableSkills) {
        if (sk.HasTag("EgoCorrosion")) return true;
    }
    return false;
}

bool IsDefenseBlockedByCorrosion(const SlotView& slot, const UnitView* unit) {
    if (IsSlotLockedByCorrosion(slot)) return true;
    if (unit && (!unit->IsActionable() || unit->HasKeyword("EgoCorrosion") ||
                 unit->HasActiveBuff("EgoErosion") || unit->HasActiveBuff("Erosion"))) {
        return true;
    }
    return false;
}

PlannedSlotAction MakeNativeSlotAction(const SlotView& slot,
                                       DecisionTier tier,
                                       const std::string& reason) {
    PlannedSlotAction a;
    a.mySlotId = slot.slotId;
    a.ownerInstanceId = slot.ownerInstanceId;
    a.ownerPersonalityId = slot.ownerPersonalityId;
    a.kind = ActionKind::Native;
    a.tier = tier;
    a.reason = reason;
    return a;
}

} // namespace

TurnPlan DecideTurn(const Snapshot& snap,
                    const ToggleState& toggles,
                    AutoSelectMode mode,
                    ToggleState* outDegraded) {
    TurnPlan plan;
    plan.round = snap.round;
    plan.mode = mode;

    // ── Stage 0: Fast-Path Native Equivalence Bypass ────────────────────────
    if (snap.isSchemaBuildMode) {
        plan.bypassedToNative = true;
        plan.bypassReason = "SCHEMA_BUILD_MODE";
        for (const auto& u : snap.mySlots) {
            plan.actions.push_back(MakeNativeSlotAction(u, DecisionTier::NativeFallback, "SCHEMA_BUILD_MODE"));
        }
        return plan;
    }
    if (!toggles.masterEnabled) {
        plan.bypassedToNative = true;
        plan.bypassReason = "MASTER_OFF";
        for (const auto& u : snap.mySlots) {
            plan.actions.push_back(MakeNativeSlotAction(u, DecisionTier::NativeFallback, "MASTER_OFF"));
        }
        return plan;
    }
    if (!toggles.AnyRuleOrCoreEnabled()) {
        plan.bypassedToNative = true;
        plan.bypassReason = "ALL_RULES_OFF";
        for (const auto& u : snap.mySlots) {
            plan.actions.push_back(MakeNativeSlotAction(u, DecisionTier::NativeFallback, "ALL_RULES_OFF"));
        }
        return plan;
    }

    // ── Compile active rules & check dependencies ───────────────────────────
    const CompiledRulePass pass = PrepareRulePass(snap, toggles, outDegraded);
    std::set<int> occupiedEnemyClashSlots;
    plan.actions.reserve(snap.mySlots.size());

    // ── Per-slot 4-stage pipeline ───────────────────────────────────────────
    for (const auto& slot : snap.mySlots) {
        const UnitView* unit = snap.FindUnitForSlot(slot);

        // Inactive / dead / staggered / panic / E.G.O Corrosion units & corroded slots fall back to native
        // (game forbids pressing Defense or overriding E.G.O Corrosion state).
        if (IsDefenseBlockedByCorrosion(slot, unit)) {
            const bool corroded = IsSlotLockedByCorrosion(slot) ||
                (unit && (unit->HasKeyword("EgoCorrosion") || unit->HasActiveBuff("EgoErosion") || unit->HasActiveBuff("Erosion")));
            plan.actions.push_back(MakeNativeSlotAction(
                slot, DecisionTier::UnitInactive, corroded ? "EGO_CORROSION_NATIVE" : "UNIT_INACTIVE"));
            continue;
        }

        // Gather incoming ATTACK/COUNTER threats targeting this ally slot.
        // Enemies using Guard or Evade deal 0 damage and cannot be clashed; treating them as
        // threats falsely blocks Unopposed Attack and trips Guard Gate into useless Counter/Guard.
        std::vector<const SlotView*> threats;
        double totalIncomingDmg = 0.0;
        for (const auto& es : snap.enemySlots) {
            const UnitView* eu = snap.FindUnitForSlot(es);
            if (eu && !eu->alive) continue;
            if (IsSlotTargetedByEnemy(pass.effectiveThreatIndex, es.slotId, slot.slotId)) {
                const SkillView* esk = es.GetEnemyPlannedSkill();
                if (esk && (esk->defType == DefenseType::Guard || esk->defType == DefenseType::Evade)) {
                    continue;
                }
                threats.push_back(&es);
                totalIncomingDmg += EstimateEnemySlotDamage(snap, es, unit);
            }
        }
        // Sort threats by descending incoming damage for deterministic primary threat selection.
        std::sort(threats.begin(), threats.end(), [&](const SlotView* a, const SlotView* b) {
            const double dA = EstimateEnemySlotDamage(snap, *a, unit);
            const double dB = EstimateEnemySlotDamage(snap, *b, unit);
            if (std::fabs(dA - dB) > 1e-6) return dA > dB;
            return a->slotId < b->slotId;
        });

        // ── Stage ①: Rules (FORBID union + ordered FORCE; FORBID overrides FORCE)
        const SlotBanSet ban = pass.ComputeBanSet(snap, slot, unit);
        const EffectiveParams params = pass.ComputeEffectiveParams(snap, slot, unit);
        const auto forceMatches = pass.MatchForceRules(snap, slot, unit);

        bool decided = false;
        for (const auto& fm : forceMatches) {
            if (!AllowLegacySetup(snap, slot, unit, fm.ruleId, toggles, plan)) continue;
            PlannedSlotAction forced = MakeNativeSlotAction(slot, DecisionTier::RuleForce, "");
            if (TryBuildForceAction(snap, slot, unit, fm, ban, threats, forced)) {
                if (forced.targetEnemySlotId >= 0 &&
                    IsSlotTargetedByEnemy(pass.effectiveThreatIndex, forced.targetEnemySlotId, slot.slotId)) {
                    occupiedEnemyClashSlots.insert(forced.targetEnemySlotId);
                }
                ++plan.ruleHitCount;
                plan.actions.push_back(std::move(forced));
                decided = true;
                break;
            } else {
                ++plan.ruleDemotedCount;
                plan.notes.push_back("FORCE_DEMOTED:" + fm.ruleId + "@slot" + std::to_string(slot.slotId));
            }
        }
        if (decided) continue;

        // ── Enumerate filtered candidates (CLASH / STEAL / GUARD) ───────────
        const int spU = unit ? unit->sp : 0;
        const int offU = unit ? unit->offenseLevel : 0;
        const double hp = (unit && unit->hp > 0) ? static_cast<double>(unit->hp) : 100.0;

        std::vector<ClashCandidate> clashCands;
        std::vector<StealCandidate> stealCands;
        std::vector<GuardCandidate> guardCands;

        for (int i = 0; i < static_cast<int>(slot.availableSkills.size()); ++i) {
            const SkillView& sk = slot.availableSkills[static_cast<size_t>(i)];
            if (!sk.usable) continue;

            if (sk.IsAttack()) {
                if (sk.IsEgo()) continue;
                // CLASH candidates against enemy slots threatening us.
                for (const SlotView* es : threats) {
                    if (occupiedEnemyClashSlots.count(es->slotId) > 0) continue;
                    const SkillView* esk = es->GetEnemyPlannedSkill();
                    if (!esk || !esk->canDuel) continue;
                    const UnitView* eu = snap.FindUnitForSlot(*es);
                    if (eu && !eu->alive) continue;
                    if (ban.IsSkillBanned(sk, slot, eu)) continue;

                    ClashCandidate c;
                    c.skillIdx = i;
                    c.skillId = sk.id;
                    c.enemySlotId = es->slotId;
                    c.pWin = EstimateClashWinRate(sk, *esk, unit, eu);
                    const int lvlDiff = (offU + sk.skillLevelCorrection) -
                                        ((eu ? eu->offenseLevel : 0) + esk->skillLevelCorrection);
                    c.l0Win = EstimateClashWinRateL0(sk, *esk, spU, eu ? eu->sp : 0, lvlDiff);

                    const int dmgLvlDiff = (offU + sk.skillLevelCorrection) - (eu ? eu->defenseLevel : 0);
                    const double rawDealt = EstimateSkillDamageProxy(sk, spU, dmgLvlDiff);
                    const double thisEnemyDmg = EstimateEnemySlotDamage(snap, *es, unit);
                    c.eDealt = c.pWin * rawDealt;
                    c.eTaken = (totalIncomingDmg - thisEnemyDmg) + (1.0 - c.pWin) * thisEnemyDmg;
                    c.net = c.eDealt - c.eTaken;
                    clashCands.push_back(c);
                }

                // STEAL / UNOPPOSED candidates against non-threatening (or Guarding/Evading) enemy slots.
                for (const auto& es : snap.enemySlots) {
                    const UnitView* eu = snap.FindUnitForSlot(es);
                    if (eu && !eu->alive) continue;
                    if (occupiedEnemyClashSlots.count(es.slotId) > 0) continue;
                    const SkillView* esk = es.GetEnemyPlannedSkill();
                    const bool enemyNonAttack = esk && (esk->defType == DefenseType::Guard || esk->defType == DefenseType::Evade);
                    if (IsSlotTargetedByEnemy(pass.effectiveThreatIndex, es.slotId, slot.slotId) && !enemyNonAttack) continue;
                    if (ban.IsSkillBanned(sk, slot, eu)) continue;

                    if (esk) {
                        if (esk->defType == DefenseType::Counter) continue;
                        if (esk->defType == DefenseType::Evade) continue;
                        if (esk->targetFixed && !IsSlotTargetedByEnemy(pass.effectiveThreatIndex, es.slotId, slot.slotId)) continue;
                    }

                    StealCandidate s;
                    s.skillIdx = i;
                    s.skillId = sk.id;
                    s.enemySlotId = es.slotId;
                    const int dmgLvlDiff = (offU + sk.skillLevelCorrection) - (eu ? eu->defenseLevel : 0);
                    s.eDealt = EstimateSkillDamageProxy(sk, spU, dmgLvlDiff);
                    s.eTaken = totalIncomingDmg;
                    s.net = s.eDealt - s.eTaken;
                    stealCands.push_back(s);
                }
            } else if (sk.IsDefense()) {
                if (ban.IsDefenseBanned(sk.defType) || IsDefenseBlockedByCorrosion(slot, unit)) continue;

                GuardCandidate g;
                g.skillIdx = i;
                g.skillId = sk.id;
                g.defType = sk.defType;
                g.canDuel = sk.canDuel;
                // Strict Guard priority: clashable defense > Guard > Counter.
                if (sk.canDuel) {
                    g.priorityTier = 3;
                    g.evadeBonus = (sk.defType == DefenseType::Evade) ? 1 : 0;
                } else if (sk.defType == DefenseType::Guard) {
                    g.priorityTier = 2;
                } else {
                    g.priorityTier = 1;
                }
                const double expPower = EstimateExpectedPower(sk, spU, 0);
                g.surviveScore = static_cast<double>(g.priorityTier) * 1000.0 +
                                 static_cast<double>(g.evadeBonus) * 50.0 +
                                 expPower;
                const double mitigation = sk.canDuel ? 0.35 : (sk.defType == DefenseType::Guard ? 0.50 : 0.85);
                g.eTaken = totalIncomingDmg * mitigation;
                g.preferredTargetEnemySlotId =
                    (sk.canDuel && !threats.empty()) ? threats[0]->slotId : -1;
                guardCands.push_back(g);
            }
        }

        // Sort CLASH candidates based on AutoSelectMode.
        std::sort(clashCands.begin(), clashCands.end(), [&](const ClashCandidate& a, const ClashCandidate& b) {
            if (mode == AutoSelectMode::MaxDamage) {
                const bool aWin = a.pWin >= params.thetaWin;
                const bool bWin = b.pWin >= params.thetaWin;
                if (aWin != bWin) return aWin > bWin;
                if (std::fabs(a.eDealt - b.eDealt) > 1e-6) return a.eDealt > b.eDealt;
                if (std::fabs(a.pWin - b.pWin) > 1e-6) return a.pWin > b.pWin;
            } else {
                if (std::fabs(a.pWin - b.pWin) > 1e-6) return a.pWin > b.pWin;
                if (std::fabs(a.net - b.net) > 1e-6) return a.net > b.net;
                if (std::fabs(a.eDealt - b.eDealt) > 1e-6) return a.eDealt > b.eDealt;
            }
            if (a.enemySlotId != b.enemySlotId) return a.enemySlotId < b.enemySlotId;
            return a.skillIdx < b.skillIdx;
        });

        // Sort STEAL candidates by net desc, then eDealt desc.
        std::sort(stealCands.begin(), stealCands.end(), [](const StealCandidate& a, const StealCandidate& b) {
            if (std::fabs(a.net - b.net) > 1e-6) return a.net > b.net;
            if (std::fabs(a.eDealt - b.eDealt) > 1e-6) return a.eDealt > b.eDealt;
            if (a.enemySlotId != b.enemySlotId) return a.enemySlotId < b.enemySlotId;
            return a.skillIdx < b.skillIdx;
        });

        // Sort GUARD candidates strictly: clashable defense > Guard > Counter.
        std::sort(guardCands.begin(), guardCands.end(), [](const GuardCandidate& a, const GuardCandidate& b) {
            if (a.priorityTier != b.priorityTier) return a.priorityTier > b.priorityTier;
            if (a.evadeBonus != b.evadeBonus) return a.evadeBonus > b.evadeBonus;
            if (std::fabs(a.surviveScore - b.surviveScore) > 1e-6) return a.surviveScore > b.surviveScore;
            return a.skillIdx < b.skillIdx;
        });

        // ── Stage ②: Clash First ────────────────────────────────────────────
        if (!clashCands.empty() && pass.coreClashFirst) {
            const ClashCandidate& c0 = clashCands[0];
            if (c0.pWin >= params.thetaWin) {
                PlannedSlotAction act = MakeNativeSlotAction(slot, DecisionTier::ClashWin, "CLASH_FAVORED");
                act.kind = ActionKind::Clash;
                act.chosenSkillIndex = c0.skillIdx;
                act.chosenSkillId = c0.skillId;
                act.targetEnemySlotId = c0.enemySlotId;
                act.winRate = c0.pWin;
                act.l0WinRate = c0.l0Win;
                act.expectedDealt = c0.eDealt;
                act.expectedTaken = c0.eTaken;
                act.netScore = c0.net;
                occupiedEnemyClashSlots.insert(c0.enemySlotId);
                plan.actions.push_back(std::move(act));
                continue;
            }

            const bool bailoutBlocked =
                params.relaxedGuardBailout && c0.pWin < params.bailoutWinRate &&
                pass.coreGuardGate && !guardCands.empty();

            if (!bailoutBlocked && c0.pWin >= params.thetaAmb) {
                const double bestStealNet =
                    (pass.coreSteal && !stealCands.empty()) ? stealCands[0].net : -1e9;
                if (c0.net >= bestStealNet - 1e-6) {
                    PlannedSlotAction act = MakeNativeSlotAction(slot, DecisionTier::ClashMarginal, "CLASH_MARGINAL");
                    act.kind = ActionKind::Clash;
                    act.chosenSkillIndex = c0.skillIdx;
                    act.chosenSkillId = c0.skillId;
                    act.targetEnemySlotId = c0.enemySlotId;
                    act.winRate = c0.pWin;
                    act.l0WinRate = c0.l0Win;
                    act.expectedDealt = c0.eDealt;
                    act.expectedTaken = c0.eTaken;
                    act.netScore = c0.net;
                    occupiedEnemyClashSlots.insert(c0.enemySlotId);
                    plan.actions.push_back(std::move(act));
                    continue;
                }
            }
        }

        // ── Stage ③: Steal (hopeless) & Unopposed (no threats) ──────────────
        const bool hopeless = !clashCands.empty() &&
                              (clashCands[0].pWin < params.thetaHopeless ||
                               clashCands[0].eTaken >= params.costLambda * hp);

        if (hopeless && pass.coreSteal && !stealCands.empty()) {
            const StealCandidate& s0 = stealCands[0];
            const bool stealSurvivable = (s0.eTaken <= params.stealRho * hp);
            const bool canGuardInstead = (pass.coreGuardGate && !guardCands.empty() && !threats.empty());
            if (stealSurvivable ||
                (!canGuardInstead && s0.eTaken <= clashCands[0].eTaken + 1e-6)) {
                PlannedSlotAction act = MakeNativeSlotAction(slot, DecisionTier::Steal, "HOPELESS_STEAL");
                act.kind = ActionKind::Steal;
                act.chosenSkillIndex = s0.skillIdx;
                act.chosenSkillId = s0.skillId;
                act.targetEnemySlotId = s0.enemySlotId;
                act.winRate = 1.0;
                act.l0WinRate = 1.0;
                act.expectedDealt = s0.eDealt;
                act.expectedTaken = s0.eTaken;
                act.netScore = s0.net;
                plan.actions.push_back(std::move(act));
                continue;
            }
        }

        if (threats.empty() && clashCands.empty() && pass.coreSteal && !stealCands.empty()) {
            const StealCandidate& s0 = stealCands[0];
            PlannedSlotAction act = MakeNativeSlotAction(slot, DecisionTier::Unopposed, "UNOPPOSED_BEST");
            act.kind = ActionKind::Unopposed;
            act.chosenSkillIndex = s0.skillIdx;
            act.chosenSkillId = s0.skillId;
            act.targetEnemySlotId = s0.enemySlotId;
            act.winRate = 1.0;
            act.l0WinRate = 1.0;
            act.expectedDealt = s0.eDealt;
            act.expectedTaken = 0.0;
            act.netScore = s0.net;
            plan.actions.push_back(std::move(act));
            continue;
        }

        // ── Stage ④: Guard Gate (strict 7-gate check) ───────────────────────
        if (pass.coreGuardGate && !guardCands.empty()) {
            bool guardAllowed = false;
            std::string guardReason = "GUARD_7GATE";

            // Gates 1 & 2 satisfied by non-empty unbanned guardCands.
            // Gate 3: must have incoming attack threat dealing > 0 damage.
            if (!threats.empty() && totalIncomingDmg > 0.0) {
                if (params.relaxedGuardBailout &&
                    !clashCands.empty() &&
                    clashCands[0].pWin < params.bailoutWinRate) {
                    guardAllowed = true;
                    guardReason = "GUARD_BAILOUT";
                } else {
                    const bool gate4Ok = clashCands.empty() || (clashCands[0].pWin < params.thetaAmb);
                    const bool gate5Ok = !(pass.coreSteal && !stealCands.empty() &&
                                           stealCands[0].eTaken <= params.stealRho * hp);
                    const bool gate6Ok = !clashCands.empty() || !stealCands.empty();
                    const bool gate7Ok = clashCands.empty() ||
                                         (clashCands[0].eTaken >= params.guardCostMin * hp);
                    if (gate4Ok && gate5Ok && gate6Ok && gate7Ok) {
                        guardAllowed = true;
                    }
                }
            }

            if (guardAllowed) {
                const GuardCandidate& g0 = guardCands[0];
                PlannedSlotAction act = MakeNativeSlotAction(slot, DecisionTier::Guard, guardReason);
                act.kind = ActionKind::Guard;
                act.chosenSkillIndex = g0.skillIdx;
                act.chosenSkillId = g0.skillId;
                act.useDefenseSkill = true;
                act.targetEnemySlotId = g0.preferredTargetEnemySlotId;
                act.expectedDealt = 0.0;
                act.expectedTaken = g0.eTaken;
                act.netScore = -g0.eTaken;
                if (guardReason == "GUARD_BAILOUT") {
                    act.ruleId = !params.bailoutRuleId.empty() ? params.bailoutRuleId : "gen.def_bailout";
                }
                plan.actions.push_back(std::move(act));
                continue;
            }
        }

        // ── Fallback: Native ────────────────────────────────────────────────
        plan.actions.push_back(MakeNativeSlotAction(slot, DecisionTier::NativeFallback, "FALLBACK"));
    }

    // ── Stage ⑤: Global Pairing Repair ──────────────────────────────────────
    RunGlobalRepair(snap, pass, mode, plan);
    ApplyTacticalRules(snap, toggles, pass, plan);

    // ── Coverage & Win-Coverage Metrics ─────────────────────────────────────
    ComputeCoverageMetrics(snap, pass, plan);

    return plan;
}

} // namespace smartp
