// SmartP v2 — Pure C++17 decision output contract, coverage metrics & log formatting.
// ZERO <windows.h>, ZERO game memory access.
#pragma once

#include "smartp/snapshot.h"

#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace smartp {

enum class ActionKind : uint8_t {
    Native = 0,
    Clash = 1,
    Steal = 2,
    Unopposed = 3,
    Guard = 4,
    RuleForce = 5
};

enum class DecisionTier : uint8_t {
    NativeFallback = 0,
    UnitInactive = 1,
    RuleForce = 2,
    ClashWin = 3,
    ClashMarginal = 4,
    Steal = 5,
    Unopposed = 6,
    Guard = 7,
    GlobalRepair = 8
};

inline const char* ActionKindToString(ActionKind k) noexcept {
    switch (k) {
        case ActionKind::Native:    return "NATIVE";
        case ActionKind::Clash:     return "CLASH";
        case ActionKind::Steal:     return "STEAL";
        case ActionKind::Unopposed: return "UNOPPOSED";
        case ActionKind::Guard:     return "GUARD";
        case ActionKind::RuleForce: return "RULE_FORCE";
        default:                    return "UNKNOWN";
    }
}

inline const char* DecisionTierToString(DecisionTier t) noexcept {
    switch (t) {
        case DecisionTier::NativeFallback: return "NATIVE_FALLBACK";
        case DecisionTier::UnitInactive:   return "UNIT_INACTIVE";
        case DecisionTier::RuleForce:      return "RULE_FORCE";
        case DecisionTier::ClashWin:       return "CLASH_WIN";
        case DecisionTier::ClashMarginal:  return "CLASH_MARGINAL";
        case DecisionTier::Steal:          return "STEAL";
        case DecisionTier::Unopposed:      return "UNOPPOSED";
        case DecisionTier::Guard:          return "GUARD";
        case DecisionTier::GlobalRepair:   return "GLOBAL_REPAIR";
        default:                           return "UNKNOWN";
    }
}

struct PlannedSlotAction {
    int mySlotId = 0;
    uint64_t ownerInstanceId = 0;
    int ownerPersonalityId = 0;
    ActionKind kind = ActionKind::Native;
    DecisionTier tier = DecisionTier::NativeFallback;
    int chosenSkillIndex = -1;
    int chosenSkillId = 0;
    bool useDefenseSkill = false;
    int targetEnemySlotId = -1;
    double winRate = 0.0;
    double l0WinRate = 0.0;
    double expectedDealt = 0.0;
    double expectedTaken = 0.0;
    double netScore = 0.0;
    std::string ruleId;
    std::string reason;
};

struct CoverageMetrics {
    int threatenedEnemySlots = 0;
    int clashedEnemySlots = 0;
    int favoredClashSlots = 0;
    int unopposedIncomingCount = 0;
    double coverage = 1.0;
    double winCoverage = 1.0;
};

struct TurnPlan {
    int round = 0;
    AutoSelectMode mode = AutoSelectMode::WinRate;
    bool bypassedToNative = false;
    std::string bypassReason;
    std::vector<PlannedSlotAction> actions;
    CoverageMetrics metrics;
    int ruleHitCount = 0;
    int ruleDemotedCount = 0;
    int repairCount = 0;
    std::vector<std::string> notes;

    bool HasAnyOverride() const noexcept {
        if (bypassedToNative) return false;
        for (const auto& a : actions) {
            if (a.kind != ActionKind::Native) return true;
        }
        return false;
    }

    int OverrideCount() const noexcept {
        if (bypassedToNative) return 0;
        int n = 0;
        for (const auto& a : actions) {
            if (a.kind != ActionKind::Native) ++n;
        }
        return n;
    }

    const PlannedSlotAction* FindActionForSlot(int mySlotId) const noexcept {
        for (const auto& a : actions) {
            if (a.mySlotId == mySlotId) return &a;
        }
        return nullptr;
    }

    std::string FormatOneLineSummary() const {
        std::ostringstream os;
        os << "[R" << round << " " << AutoSelectModeToString(mode) << "] ";
        if (bypassedToNative) {
            os << "BYPASS_NATIVE(" << bypassReason << ")";
            return os.str();
        }
        os << "overrides=" << OverrideCount() << "/" << actions.size()
           << " ruleHits=" << ruleHitCount
           << " repairs=" << repairCount
           << " cov=" << metrics.clashedEnemySlots << "/" << metrics.threatenedEnemySlots
           << " winCov=" << metrics.favoredClashSlots << "/" << metrics.threatenedEnemySlots
           << " unoppIn=" << metrics.unopposedIncomingCount;
        return os.str();
    }

    std::string FormatDetailedReport() const {
        std::ostringstream os;
        os << FormatOneLineSummary() << "\n";
        for (const auto& a : actions) {
            os << "  slot#" << a.mySlotId
               << " (pid=" << a.ownerPersonalityId << ")"
               << " -> " << ActionKindToString(a.kind)
               << " [" << DecisionTierToString(a.tier) << "]";
            if (a.chosenSkillIndex >= 0) {
                os << " skillIdx=" << a.chosenSkillIndex << "(id=" << a.chosenSkillId << ")";
            }
            if (a.useDefenseSkill) os << " [DEF]";
            if (a.targetEnemySlotId >= 0) os << " target=enemy#" << a.targetEnemySlotId;
            if (a.kind == ActionKind::Clash || a.tier == DecisionTier::GlobalRepair) {
                os << " pWin=" << std::fixed << std::setprecision(3) << a.winRate;
            }
            if (a.kind != ActionKind::Native) {
                os << " net=" << std::fixed << std::setprecision(2) << a.netScore;
            }
            if (!a.ruleId.empty()) os << " rule=" << a.ruleId;
            if (!a.reason.empty()) os << " (" << a.reason << ")";
            os << "\n";
        }
        return os.str();
    }
};

} // namespace smartp
