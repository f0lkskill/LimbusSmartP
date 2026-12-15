// SmartP v2 — Stage 5 Global Pairing Repair & Coverage Metrics.
// Pure C++17 STL only (ZERO <windows.h>, ZERO game memory access).

#include "smartp/decider.h"
#include "smartp/clash_dp.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <vector>

namespace smartp {

namespace {

bool IsEnemyTargetingSlot(const std::map<int, std::vector<int>>& threatIndex,
                          int enemySlotId,
                          int mySlotId) noexcept {
    auto it = threatIndex.find(enemySlotId);
    if (it == threatIndex.end()) return false;
    for (int id : it->second) {
        if (id == mySlotId) return true;
    }
    return false;
}

double EstimateEnemyThreatDamage(const Snapshot& snap,
                                 const SlotView& enemySlot,
                                 const std::vector<int>& targetMySlotIds) noexcept {
    const SkillView* esk = enemySlot.GetEnemyPlannedSkill();
    if (!esk || esk->defType == DefenseType::Guard || esk->defType == DefenseType::Evade) {
        return 0.0;
    }
    const UnitView* eu = snap.FindUnitForSlot(enemySlot);
    if (eu && !eu->alive) return 0.0;
    const int spE = eu ? eu->sp : 0;
    const int lvlE = (eu ? eu->offenseLevel : 0) + esk->skillLevelCorrection;

    int lvlTarget = 0;
    if (!targetMySlotIds.empty()) {
        if (const SlotView* ms = snap.FindMySlot(targetMySlotIds[0])) {
            if (const UnitView* mu = snap.FindUnitForSlot(*ms)) {
                lvlTarget = mu->defenseLevel;
            }
        }
    }
    return EstimateSkillDamageProxy(*esk, spE, lvlE - lvlTarget);
}

bool CanInterceptEnemySlot(const SlotView& mySlot,
                           const SlotView& enemySlot,
                           bool alreadyTargetingMe) noexcept {
    if (alreadyTargetingMe) return true;
    // In Focused encounters, faster ally can redirect an enemy slot targeting a teammate.
    // If both speeds are 0 (unspecified in minimal fixtures), permit interception.
    if (mySlot.speed == 0 && enemySlot.speed == 0) return true;
    return mySlot.speed > enemySlot.speed;
}

} // namespace

void RunGlobalRepair(const Snapshot& snap,
                     const CompiledRulePass& pass,
                     AutoSelectMode mode,
                     TurnPlan& plan) {
    (void)mode;
    if (plan.bypassedToNative) return;
    if (!pass.coreClashFirst) return;
    if (!snap.hasThreatData) return;
    if (snap.encounterType != EncounterType::AbnormalityFocused) return;

    // Collect enemy slots already clashed by an ally in the initial plan.
    std::set<int> clashedEnemies;
    for (const auto& act : plan.actions) {
        if ((act.kind == ActionKind::Clash || act.kind == ActionKind::RuleForce) &&
            act.targetEnemySlotId >= 0) {
            auto it = pass.effectiveThreatIndex.find(act.targetEnemySlotId);
            if (it != pass.effectiveThreatIndex.end() && !it->second.empty()) {
                clashedEnemies.insert(act.targetEnemySlotId);
            }
        }
    }

    // Gather uncovered threatening enemy slots, sorted by descending expected damage.
    struct UncoveredThreat {
        const SlotView* enemySlot = nullptr;
        double expectedDmg = 0.0;
    };
    std::vector<UncoveredThreat> uncovered;
    for (const auto& es : snap.enemySlots) {
        if (clashedEnemies.count(es.slotId) > 0) continue;
        const UnitView* eu = snap.FindUnitForSlot(es);
        if (eu && !eu->alive) continue;

        auto it = pass.effectiveThreatIndex.find(es.slotId);
        if (it == pass.effectiveThreatIndex.end() || it->second.empty()) continue;

        const SkillView* esk = es.GetEnemyPlannedSkill();
        if (!esk || !esk->canDuel || esk->targetFixed) continue;

        UncoveredThreat ut;
        ut.enemySlot = &es;
        ut.expectedDmg = EstimateEnemyThreatDamage(snap, es, it->second);
        uncovered.push_back(ut);
    }

    std::sort(uncovered.begin(), uncovered.end(), [](const UncoveredThreat& a, const UncoveredThreat& b) {
        if (std::fabs(a.expectedDmg - b.expectedDmg) > 1e-6) return a.expectedDmg > b.expectedDmg;
        return a.enemySlot->slotId < b.enemySlot->slotId;
    });

    for (const auto& ut : uncovered) {
        const SlotView& es = *ut.enemySlot;
        const SkillView* esk = es.GetEnemyPlannedSkill();
        const UnitView* eu = snap.FindUnitForSlot(es);
        if (!esk) continue;

        struct RepairCandidate {
            size_t actionIdx = 0;
            int skillIdx = -1;
            int skillId = 0;
            double pWin = 0.0;
            double l0Win = 0.0;
            double eDealt = 0.0;
            double eTaken = 0.0;
            double newSlotNet = 0.0;
            double teamGain = 0.0;
        };

        bool foundBest = false;
        RepairCandidate best;

        for (size_t idx = 0; idx < snap.mySlots.size() && idx < plan.actions.size(); ++idx) {
            const SlotView& u = snap.mySlots[idx];
            const PlannedSlotAction& curAct = plan.actions[idx];

            // Never override FORCE rules, already-clashing slots, or inactive units.
            if (curAct.kind == ActionKind::RuleForce) continue;
            if (curAct.kind == ActionKind::Clash) continue;
            if (curAct.tier == DecisionTier::UnitInactive) continue;

            const UnitView* unit = snap.FindUnitForSlot(u);
            if (unit && !unit->IsActionable()) continue;

            const bool targetingMe = IsEnemyTargetingSlot(pass.effectiveThreatIndex, es.slotId, u.slotId);
            if (!CanInterceptEnemySlot(u, es, targetingMe)) continue;

            const SlotBanSet ban = pass.ComputeBanSet(snap, u, unit);
            const EffectiveParams params = pass.ComputeEffectiveParams(snap, u, unit);

            const int spU = unit ? unit->sp : 0;
            const int offU = unit ? unit->offenseLevel : 0;

            // Compute other incoming damage on u (excluding es itself).
            double otherIncomingOnU = 0.0;
            for (const auto& otherEs : snap.enemySlots) {
                if (otherEs.slotId == es.slotId) continue;
                if (IsEnemyTargetingSlot(pass.effectiveThreatIndex, otherEs.slotId, u.slotId)) {
                    otherIncomingOnU += EstimateEnemyThreatDamage(snap, otherEs, {u.slotId});
                }
            }

            for (int skIdx = 0; skIdx < static_cast<int>(u.availableSkills.size()); ++skIdx) {
                const SkillView& sk = u.availableSkills[static_cast<size_t>(skIdx)];
                if (!sk.usable || !sk.IsAttack() || sk.IsEgo()) continue;
                if (ban.IsSkillBanned(sk, u, eu)) continue;

                const double pWin = EstimateClashWinRate(sk, *esk, unit, eu);
                if (pWin < params.thetaHopeless) continue;

                const int clashLvlDiff = (offU + sk.skillLevelCorrection) -
                                         ((eu ? eu->offenseLevel : 0) + esk->skillLevelCorrection);
                const double l0 = EstimateClashWinRateL0(sk, *esk, spU, eu ? eu->sp : 0, clashLvlDiff);
                const int dmgLvlDiff = (offU + sk.skillLevelCorrection) - (eu ? eu->defenseLevel : 0);
                const double eDealt = pWin * EstimateSkillDamageProxy(sk, spU, dmgLvlDiff);
                const double eTaken = otherIncomingOnU + (1.0 - pWin) * ut.expectedDmg;
                const double newSlotNet = eDealt - eTaken;

                // Team net gain = (new dealt - old dealt) + (saved incoming damage on team).
                const double oldTeamTaken = targetingMe
                                                ? curAct.expectedTaken
                                                : (curAct.expectedTaken + ut.expectedDmg);
                const double oldTeamNet = curAct.expectedDealt - oldTeamTaken;
                const double newTeamNet = eDealt - eTaken;
                const double teamGain = newTeamNet - oldTeamNet;

                if (teamGain <= params.repairEpsilon) continue;

                if (!foundBest || teamGain > best.teamGain + 1e-6) {
                    foundBest = true;
                    best.actionIdx = idx;
                    best.skillIdx = skIdx;
                    best.skillId = sk.id;
                    best.pWin = pWin;
                    best.l0Win = l0;
                    best.eDealt = eDealt;
                    best.eTaken = eTaken;
                    best.newSlotNet = newSlotNet;
                    best.teamGain = teamGain;
                }
            }
        }

        if (foundBest) {
            PlannedSlotAction& targetAct = plan.actions[best.actionIdx];
            targetAct.kind = ActionKind::Clash;
            targetAct.tier = DecisionTier::GlobalRepair;
            targetAct.chosenSkillIndex = best.skillIdx;
            targetAct.chosenSkillId = best.skillId;
            targetAct.useDefenseSkill = false;
            targetAct.targetEnemySlotId = es.slotId;
            targetAct.winRate = best.pWin;
            targetAct.l0WinRate = best.l0Win;
            targetAct.expectedDealt = best.eDealt;
            targetAct.expectedTaken = best.eTaken;
            targetAct.netScore = best.newSlotNet;
            targetAct.ruleId.clear();
            targetAct.reason = "GLOBAL_REPAIR";
            clashedEnemies.insert(es.slotId);
            ++plan.repairCount;
            plan.notes.push_back(
                "REPAIR:slot" + std::to_string(targetAct.mySlotId) +
                "->enemy" + std::to_string(es.slotId));
        }
    }
}

void ComputeCoverageMetrics(const Snapshot& snap,
                            const CompiledRulePass& pass,
                            TurnPlan& plan) {
    CoverageMetrics m;

    std::set<int> threatenedEnemies;
    for (const auto& es : snap.enemySlots) {
        const UnitView* eu = snap.FindUnitForSlot(es);
        if (eu && !eu->alive) continue;
        auto it = pass.effectiveThreatIndex.find(es.slotId);
        if (it != pass.effectiveThreatIndex.end() && !it->second.empty()) {
            threatenedEnemies.insert(es.slotId);
        }
    }

    std::set<int> clashedThreatEnemies;
    std::set<int> favoredThreatEnemies;
    for (const auto& act : plan.actions) {
        if ((act.kind == ActionKind::Clash || act.kind == ActionKind::RuleForce) &&
            act.targetEnemySlotId >= 0) {
            if (threatenedEnemies.count(act.targetEnemySlotId) > 0) {
                clashedThreatEnemies.insert(act.targetEnemySlotId);
                if (act.kind == ActionKind::Clash && act.winRate >= 0.60) {
                    favoredThreatEnemies.insert(act.targetEnemySlotId);
                }
            }
        }
    }

    m.threatenedEnemySlots = static_cast<int>(threatenedEnemies.size());
    m.clashedEnemySlots = static_cast<int>(clashedThreatEnemies.size());
    m.favoredClashSlots = static_cast<int>(favoredThreatEnemies.size());
    m.unopposedIncomingCount = m.threatenedEnemySlots - m.clashedEnemySlots;
    if (m.threatenedEnemySlots > 0) {
        m.coverage = static_cast<double>(m.clashedEnemySlots) / static_cast<double>(m.threatenedEnemySlots);
        m.winCoverage = static_cast<double>(m.favoredClashSlots) / static_cast<double>(m.threatenedEnemySlots);
    } else {
        m.coverage = 1.0;
        m.winCoverage = 1.0;
    }

    plan.metrics = m;
}

} // namespace smartp
