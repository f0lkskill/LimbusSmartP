// SmartP v2 — Pure C++17 rule predicate evaluator.
// ZERO <windows.h>, ZERO game memory access.

#include "smartp/rule_model.h"

#include <algorithm>

namespace smartp {

bool CompareInt(int lhs, CompareOp op, int rhs) noexcept {
    switch (op) {
        case CompareOp::Eq: return lhs == rhs;
        case CompareOp::Ne: return lhs != rhs;
        case CompareOp::Lt: return lhs < rhs;
        case CompareOp::Le: return lhs <= rhs;
        case CompareOp::Gt: return lhs > rhs;
        case CompareOp::Ge: return lhs >= rhs;
        default:            return false;
    }
}

namespace {

int MaxBuffStackAcross(const UnitView* unit, const std::vector<std::string>& names) noexcept {
    if (!unit) return 0;
    int best = 0;
    for (const auto& kw : names) {
        const BuffView* b = unit->FindBuff(kw);
        if (!b) continue;
        const int val = (b->stack != 0) ? b->stack : b->potency;
        if (val > best) best = val;
    }
    return best;
}

int MaxBuffPotencyAcross(const UnitView* unit, const std::vector<std::string>& names) noexcept {
    if (!unit) return 0;
    int best = 0;
    for (const auto& kw : names) {
        const int val = unit->GetBuffPotency(kw);
        if (val > best) best = val;
    }
    return best;
}

int MaxBuffCountAcross(const UnitView* unit, const std::vector<std::string>& names) noexcept {
    if (!unit) return 0;
    int best = 0;
    for (const auto& kw : names) {
        const BuffView* b = unit->FindBuff(kw);
        if (!b) continue;
        if (b->turn > best) best = b->turn;
    }
    return best;
}

int CountDistinctMatchingAllies(const Snapshot& snap,
                                const std::vector<int>& intArgs,
                                const std::vector<std::string>& strArgs) noexcept {
    int count = 0;
    std::vector<uint64_t> seenInstances;
    for (const auto& u : snap.units) {
        if (!u.isAlly || !u.alive || u.isAssistance) continue;
        bool match = false;
        for (int pid : intArgs) {
            if (u.personalityId == pid) {
                match = true;
                break;
            }
        }
        if (!match) {
            for (const auto& kw : strArgs) {
                if (u.HasKeyword(kw)) {
                    match = true;
                    break;
                }
            }
        }
        if (!match) continue;
        if (u.instanceId != 0) {
            bool dup = false;
            for (uint64_t id : seenInstances) {
                if (id == u.instanceId) {
                    dup = true;
                    break;
                }
            }
            if (dup) continue;
            seenInstances.push_back(u.instanceId);
        }
        ++count;
    }
    return count;
}

bool AnyEnemyHasBuffAtLeast(const Snapshot& snap,
                            const std::vector<std::string>& names,
                            int threshold) noexcept {
    for (const auto& u : snap.units) {
        if (u.isAlly || !u.alive) continue;
        for (const auto& kw : names) {
            const BuffView* b = u.FindBuff(kw);
            if (!b) continue;
            const int val = std::max(b->stack, b->potency);
            if (val >= threshold) return true;
        }
    }
    return false;
}

} // namespace

bool EvaluatePredicate(const PredicateSpec& pred,
                       const Snapshot& snap,
                       const SlotView& slot,
                       const UnitView* unit,
                       const std::map<int, std::vector<int>>& effectiveThreatIndex) {
    const int pid = unit ? unit->personalityId : slot.ownerPersonalityId;

    switch (pred.kind) {
        case PredicateKind::AlwaysTrue:
            return true;

        case PredicateKind::PersonalityIdIn:
            for (int id : pred.intArgs) {
                if (pid == id) return true;
            }
            return false;

        case PredicateKind::PersonalityIdOrKeyword:
            for (int id : pred.intArgs) {
                if (pid == id) return true;
            }
            if (unit) {
                for (const auto& kw : pred.strArgs) {
                    if (unit->HasKeyword(kw)) return true;
                }
            }
            return false;

        case PredicateKind::UnitHasKeyword:
            if (!unit) return false;
            for (const auto& kw : pred.strArgs) {
                if (unit->HasKeyword(kw)) return true;
            }
            return false;

        case PredicateKind::TeamHasKeyword:
            for (const auto& kw : pred.strArgs) {
                if (snap.HasTeamKeyword(kw)) return true;
            }
            return false;

        case PredicateKind::UnitHasKeywordOrBuff:
            for (const auto& kw : pred.strArgs) {
                if (unit && (unit->HasKeyword(kw) || unit->FindBuff(kw) != nullptr)) {
                    return true;
                }
                for (const auto& sk : slot.availableSkills) {
                    if (sk.HasTag(kw)) return true;
                }
            }
            return false;

        case PredicateKind::RoundCompare:
            return CompareInt(snap.round, pred.op, pred.threshold);

        case PredicateKind::SelfBuffStack:
            if (!unit) return false;
            return CompareInt(MaxBuffStackAcross(unit, pred.strArgs), pred.op, pred.threshold);

        case PredicateKind::SelfBuffPotency:
            if (!unit) return false;
            return CompareInt(MaxBuffPotencyAcross(unit, pred.strArgs), pred.op, pred.threshold);

        case PredicateKind::SelfBuffAnyAbsent:
            if (!unit) return false;
            for (const auto& kw : pred.strArgs) {
                if (unit->HasActiveBuff(kw)) return false;
            }
            return true;

        case PredicateKind::SelfBuffAbsent:
            if (!unit || pred.strArgs.empty()) return false;
            return !unit->HasActiveBuff(pred.strArgs[0]);

        case PredicateKind::AnyEnemyHasBuff:
            return AnyEnemyHasBuffAtLeast(snap, pred.strArgs, std::max(1, pred.threshold));

        case PredicateKind::NoEnemyHasBuff:
            return !AnyEnemyHasBuffAtLeast(snap, pred.strArgs, std::max(1, pred.threshold));

        case PredicateKind::HasIncomingThreat:
            for (const auto& kv : effectiveThreatIndex) {
                for (int targetMySlot : kv.second) {
                    if (targetMySlot == slot.slotId) return true;
                }
            }
            return false;

        case PredicateKind::RemainingCountersCompare:
            if (!unit) return false;
            return CompareInt(unit->remainingCounters, pred.op, pred.threshold);

        case PredicateKind::CocoonUnused:
            if (!unit) return false;
            return !unit->cocoonPassiveConsumed &&
                   !unit->HasActiveBuff("RougeIshmaelCocoon") &&
                   !unit->HasActiveBuff("RougeIshmaelEclose");

        case PredicateKind::ReloadNotTriggered:
            if (!unit) return false;
            return !unit->reloadTriggered && !unit->HasActiveBuff("BulletPropellantSpecialAlly");

        case PredicateKind::HasUsableSkillTier:
            for (const auto& sk : slot.availableSkills) {
                if (sk.usable && sk.IsAttack() && !sk.IsEgo() && sk.tier == pred.threshold) return true;
            }
            return false;

        case PredicateKind::HasDefenseSkill:
            for (const auto& sk : slot.availableSkills) {
                if (sk.usable && sk.IsDefense()) return true;
            }
            return false;

        case PredicateKind::EncounterIs:
            return static_cast<int>(snap.encounterType) == pred.threshold;

        case PredicateKind::SelfBuffCount:
            if (!unit) return false;
            return CompareInt(MaxBuffCountAcross(unit, pred.strArgs), pred.op, pred.threshold);

        case PredicateKind::SelfSpCompare:
            if (!unit) return false;
            return CompareInt(unit->sp, pred.op, pred.threshold);

        case PredicateKind::TeamPersonalityCount:
            return CompareInt(CountDistinctMatchingAllies(snap, pred.intArgs, pred.strArgs),
                              pred.op, pred.threshold);

        case PredicateKind::SlotNoUsableSkillTier:
            for (const auto& sk : slot.availableSkills) {
                if (sk.usable && sk.IsAttack() && !sk.IsEgo() && sk.tier == pred.threshold) return false;
            }
            return true;

        case PredicateKind::SelfBuffMissingOrSpGe:
            if (!unit) return false;
            {
                bool anyActive = false;
                for (const auto& kw : pred.strArgs) {
                    if (unit->HasActiveBuff(kw)) {
                        anyActive = true;
                        break;
                    }
                }
                if (!anyActive) return true;
                return unit->sp >= pred.threshold;
            }

        default:
            return false;
    }
}

bool EvaluateAllPredicates(const RuleSpec& rule,
                           const Snapshot& snap,
                           const SlotView& slot,
                           const UnitView* unit,
                           const std::map<int, std::vector<int>>& effectiveThreatIndex) {
    for (const auto& pred : rule.predicates) {
        if (!EvaluatePredicate(pred, snap, slot, unit, effectiveThreatIndex)) {
            return false;
        }
    }
    return true;
}

} // namespace smartp
