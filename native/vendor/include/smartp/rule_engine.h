// SmartP v2 — Pure C++17 rule registry & rule pass evaluator.
// ZERO <windows.h>, ZERO game memory access.
#pragma once

#include "smartp/external_rules.h"
#include "smartp/rule_model.h"
#include "smartp/snapshot.h"
#include "smartp/toggles.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace smartp {

class RuleRegistry {
public:
    static const std::vector<RuleSpec>& BuiltinRules();
    static const RuleSpec* FindById(const std::string& id);
    static size_t Count() noexcept;

    static std::shared_ptr<const ExternalRuleSnapshot> ExternalSnapshot();
    static void SetExternalSnapshot(std::shared_ptr<const ExternalRuleSnapshot> snap);
    static size_t ExternalCount() noexcept;
    static std::vector<RuleMeta> BuildCombinedRuleMetas(std::shared_ptr<const ExternalRuleSnapshot>& outOwner);
};

struct TargetBuffBan {
    std::string skillTag;
    int fallbackTier = 0;
    std::vector<std::string> requiredBuffs;
    int minThreshold = 1;
    std::string ruleId;
    bool bannedAgainstAllEnemies = false;
};

struct SlotBanSet {
    std::vector<int> bannedSkillIds;
    std::vector<int> bannedSkillTiers;
    std::vector<std::string> bannedSkillTags;
    bool forbidAllDefense = false;
    std::vector<DefenseType> bannedDefenseTypes;
    std::vector<TargetBuffBan> targetBuffBans;
    std::vector<std::string> appliedRuleIds;

    bool IsDefenseBanned(DefenseType defType) const noexcept;
    bool IsAllDefenseBanned() const noexcept;
    bool IsSkillBanned(const SkillView& skill,
                       const SlotView& slot,
                       const UnitView* targetUnit = nullptr) const;
};

struct ForceMatch {
    const RuleSpec* rule = nullptr;
    std::string ruleId;
    ActionSpec action;
    int specificity = 0;
    int priority = 0;
};

struct EffectiveParams {
    double thetaWin = 0.60;
    double thetaAmb = 0.35;
    double thetaHopeless = 0.10;
    double costLambda = 0.35;
    double stealRho = 0.60;
    double guardCostMin = 0.25;
    double repairEpsilon = 0.50;
    double bailoutWinRate = 0.0;
    bool relaxedGuardBailout = false;
    std::string bailoutRuleId;
    std::vector<std::string> appliedParamRules;
};

struct CompiledRulePass {
    std::shared_ptr<const ExternalRuleSnapshot> externalRulesOwner;
    bool coreClashFirst = false;
    bool coreSteal = false;
    bool coreGuardGate = false;

    std::vector<const RuleSpec*> activeForceRules;  // Sorted: specificity desc, priority desc, id asc
    std::vector<const RuleSpec*> activeForbidRules;
    std::vector<const RuleSpec*> activeParamRules;

    std::map<int, std::vector<int>> effectiveThreatIndex;

    SlotBanSet ComputeBanSet(const Snapshot& snap,
                             const SlotView& slot,
                             const UnitView* unit) const;

    std::vector<ForceMatch> MatchForceRules(const Snapshot& snap,
                                            const SlotView& slot,
                                            const UnitView* unit) const;

    EffectiveParams ComputeEffectiveParams(const Snapshot& snap,
                                           const SlotView& slot,
                                           const UnitView* unit) const;
};

// Compiles the active rules for this turn's Snapshot & ToggleState.
// Evaluates rule dependencies and populates `outDegraded` (if provided) with degradation reasons.
CompiledRulePass PrepareRulePass(const Snapshot& snap,
                                 const ToggleState& toggles,
                                 ToggleState* outDegraded = nullptr);

} // namespace smartp
