// SmartP v2 — Pure C++17 rule pass compilation, dependency degradation & arbitration.
// ZERO <windows.h>, ZERO game memory access.

#include "smartp/rule_engine.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>

namespace smartp {

namespace {

bool SlotHasSkillWithTag(const SlotView& slot, const std::string& tag) noexcept {
    if (tag.empty()) return false;
    for (const auto& sk : slot.availableSkills) {
        if (sk.HasTag(tag)) return true;
    }
    return false;
}

bool UnitHasAnyBuffAtLeast(const UnitView* unit,
                           const std::vector<std::string>& keywords,
                           int threshold) noexcept {
    if (!unit) return false;
    for (const auto& kw : keywords) {
        const BuffView* b = unit->FindBuff(kw);
        if (!b) continue;
        const int val = (threshold <= 1)
                            ? std::max(std::max(b->stack, b->potency), b->turn)
                            : std::max(b->stack, b->potency);
        if (val >= threshold) return true;
    }
    return false;
}

bool CheckRuleDependency(const RuleSpec& rule,
                         const Snapshot& snap,
                         const char*& outReasonUtf8) noexcept {
    outReasonUtf8 = nullptr;
    if (rule.dependencyTag.empty()) return true;

    if (rule.dependencyTag == "threat_focused") {
        if (!snap.hasThreatData) {
            outReasonUtf8 = u8"缺少敌方意图数据";
            return false;
        }
        if (snap.encounterType == EncounterType::Normal) {
            outReasonUtf8 = u8"仅限集中战";
            return false;
        }
        return true;
    }
    if (rule.dependencyTag == "buff") {
        if (!snap.hasBuffData) {
            outReasonUtf8 = u8"缺少战斗状态数据";
            return false;
        }
        return true;
    }
    if (rule.dependencyTag == "death_prevent") {
        if (!snap.hasBuffData) {
            outReasonUtf8 = u8"缺少战斗状态数据";
            return false;
        }
        if (!snap.hasDeathPreventData) {
            outReasonUtf8 = u8"缺少免死状态标记";
            return false;
        }
        return true;
    }
    if (rule.dependencyTag == "awaken") {
        if (!snap.hasAwakenData) {
            outReasonUtf8 = u8"缺少同步觉醒数据";
            return false;
        }
        return true;
    }
    return true;
}

} // namespace

bool SlotBanSet::IsDefenseBanned(DefenseType defType) const noexcept {
    if (defType == DefenseType::Attack) return false;
    if (forbidAllDefense) return true;
    for (DefenseType dt : bannedDefenseTypes) {
        if (dt == defType) return true;
    }
    return false;
}

bool SlotBanSet::IsAllDefenseBanned() const noexcept {
    if (forbidAllDefense) return true;
    return IsDefenseBanned(DefenseType::Guard) &&
           IsDefenseBanned(DefenseType::Evade) &&
           IsDefenseBanned(DefenseType::Counter);
}

bool SlotBanSet::IsSkillBanned(const SkillView& skill,
                               const SlotView& slot,
                               const UnitView* targetUnit) const {
    if (skill.IsDefense()) {
        return IsDefenseBanned(skill.defType);
    }

    for (int id : bannedSkillIds) {
        if (skill.id == id) return true;
    }
    for (const auto& tag : bannedSkillTags) {
        if (skill.HasTag(tag)) return true;
    }
    for (int tier : bannedSkillTiers) {
        if (skill.tier == tier) return true;
    }

    for (const auto& tb : targetBuffBans) {
        bool matchesSkill = false;
        if (!tb.skillTag.empty() && SlotHasSkillWithTag(slot, tb.skillTag)) {
            matchesSkill = skill.HasTag(tb.skillTag);
        } else if (tb.skillTag != "TremorBurst" && tb.fallbackTier > 0) {
            matchesSkill = (skill.tier == tb.fallbackTier);
        }
        if (!matchesSkill) continue;

        if (targetUnit != nullptr) {
            if (!UnitHasAnyBuffAtLeast(targetUnit, tb.requiredBuffs, tb.minThreshold)) {
                return true;
            }
        } else if (tb.bannedAgainstAllEnemies) {
            return true;
        }
    }

    return false;
}

SlotBanSet CompiledRulePass::ComputeBanSet(const Snapshot& snap,
                                           const SlotView& slot,
                                           const UnitView* unit) const {
    SlotBanSet ban;
    for (const RuleSpec* rule : activeForbidRules) {
        if (!rule) continue;
        if (!EvaluateAllPredicates(*rule, snap, slot, unit, effectiveThreatIndex)) {
            continue;
        }

        const ActionSpec& a = rule->action;
        bool added = false;

        if (a.kind == RuleActionKind::ForbidDefense) {
            if (!a.filterDefType) {
                ban.forbidAllDefense = true;
            } else {
                ban.bannedDefenseTypes.push_back(a.targetDefType);
            }
            added = true;
        } else if (a.kind == RuleActionKind::ForbidSkillTier) {
            if (!a.targetBuffKeywords.empty()) {
                TargetBuffBan tb;
                tb.skillTag = a.skillTag;
                tb.fallbackTier = a.skillTier;
                tb.requiredBuffs = a.targetBuffKeywords;
                tb.minThreshold = std::max(1, a.targetBuffThreshold);
                tb.ruleId = rule->id;

                bool anyEnemySatisfies = false;
                for (const auto& eu : snap.units) {
                    if (eu.isAlly || !eu.alive) continue;
                    if (UnitHasAnyBuffAtLeast(&eu, tb.requiredBuffs, tb.minThreshold)) {
                        anyEnemySatisfies = true;
                        break;
                    }
                }
                tb.bannedAgainstAllEnemies = !anyEnemySatisfies;
                ban.targetBuffBans.push_back(std::move(tb));
                added = true;
            } else {
                if (a.skillId > 0) {
                    ban.bannedSkillIds.push_back(a.skillId);
                    added = true;
                }
                if (!a.skillTag.empty() && SlotHasSkillWithTag(slot, a.skillTag)) {
                    ban.bannedSkillTags.push_back(a.skillTag);
                    added = true;
                } else if (a.skillTier > 0) {
                    ban.bannedSkillTiers.push_back(a.skillTier);
                    added = true;
                }
            }
        }

        if (added) {
            ban.appliedRuleIds.push_back(rule->id);
        }
    }
    return ban;
}

std::vector<ForceMatch> CompiledRulePass::MatchForceRules(const Snapshot& snap,
                                                          const SlotView& slot,
                                                          const UnitView* unit) const {
    std::vector<ForceMatch> matches;
    for (const RuleSpec* rule : activeForceRules) {
        if (!rule) continue;
        if (!EvaluateAllPredicates(*rule, snap, slot, unit, effectiveThreatIndex)) {
            continue;
        }
        ForceMatch fm;
        fm.rule = rule;
        fm.ruleId = rule->id;
        fm.action = rule->action;
        fm.specificity = rule->specificity;
        fm.priority = rule->priority;
        matches.push_back(std::move(fm));
    }
    return matches;
}

EffectiveParams CompiledRulePass::ComputeEffectiveParams(const Snapshot& snap,
                                                         const SlotView& slot,
                                                         const UnitView* unit) const {
    EffectiveParams p;
    for (const RuleSpec* rule : activeParamRules) {
        if (!rule) continue;
        if (!EvaluateAllPredicates(*rule, snap, slot, unit, effectiveThreatIndex)) {
            continue;
        }
        const ParamOverrideSpec& ov = rule->action.params;
        if (ov.hasThetaWin) p.thetaWin = ov.thetaWin;
        if (ov.hasThetaAmb) p.thetaAmb = ov.thetaAmb;
        if (ov.hasThetaHopeless) p.thetaHopeless = ov.thetaHopeless;
        if (ov.hasBailoutWinRate) {
            p.bailoutWinRate = ov.bailoutWinRate;
            p.bailoutRuleId = rule->id;
        }
        if (ov.hasCostLambda) p.costLambda = ov.costLambda;
        if (ov.hasStealRho) p.stealRho = ov.stealRho;
        if (ov.allowRelaxedGuardBailout) {
            p.relaxedGuardBailout = true;
            p.bailoutRuleId = rule->id;
        }
        p.appliedParamRules.push_back(rule->id);
    }
    return p;
}

CompiledRulePass PrepareRulePass(const Snapshot& snap,
                                 const ToggleState& toggles,
                                 ToggleState* outDegraded) {
    CompiledRulePass pass;
    if (outDegraded) {
        *outDegraded = toggles;
        outDegraded->ClearDegraded();
    }

    if (snap.hasThreatData) {
        pass.effectiveThreatIndex = snap.BuildEffectiveThreatIndex();
    }

    if (!toggles.masterEnabled) {
        return pass;
    }

    const auto& rules = RuleRegistry::BuiltinRules();
    const size_t builtinCount = rules.size();
    const size_t nBuiltin = std::min(builtinCount, std::min(toggles.ruleCount, kMaxRules));

    for (size_t i = 0; i < nBuiltin; ++i) {
        if (!toggles.enabled[i]) continue;
        const RuleSpec& rule = rules[i];

        const char* degradeReason = nullptr;
        if (!CheckRuleDependency(rule, snap, degradeReason)) {
            if (outDegraded) {
                outDegraded->SetDegraded(i, true, degradeReason);
            }
            continue;
        }

        if (rule.effectKind == RuleEffectKind::Branch) {
            if (rule.id == "core.clash_first") pass.coreClashFirst = true;
            else if (rule.id == "core.steal") pass.coreSteal = true;
            else if (rule.id == "core.guard_gate") pass.coreGuardGate = true;
        } else if (rule.effectKind == RuleEffectKind::Force) {
            if (rule.action.kind != RuleActionKind::None) pass.activeForceRules.push_back(&rule);
        } else if (rule.effectKind == RuleEffectKind::Forbid) {
            pass.activeForbidRules.push_back(&rule);
        } else if (rule.effectKind == RuleEffectKind::Param) {
            pass.activeParamRules.push_back(&rule);
        }
    }

    pass.externalRulesOwner = RuleRegistry::ExternalSnapshot();
    if (pass.externalRulesOwner) {
        const auto& extRules = pass.externalRulesOwner->rules;
        for (size_t j = 0; j < extRules.size(); ++j) {
            const size_t idx = builtinCount + j;
            if (idx >= toggles.ruleCount || idx >= kMaxRules) break;
            if (!toggles.enabled[idx]) continue;

            const RuleSpec& rule = extRules[j];
            const char* degradeReason = nullptr;
            if (!CheckRuleDependency(rule, snap, degradeReason)) {
                if (outDegraded) {
                    outDegraded->SetDegraded(idx, true, degradeReason);
                }
                continue;
            }

            if (rule.effectKind == RuleEffectKind::Force) {
                if (rule.action.kind != RuleActionKind::None) pass.activeForceRules.push_back(&rule);
            } else if (rule.effectKind == RuleEffectKind::Forbid) {
                pass.activeForbidRules.push_back(&rule);
            } else if (rule.effectKind == RuleEffectKind::Param) {
                pass.activeParamRules.push_back(&rule);
            }
        }
    }

    // Deterministic FORCE order: specificity desc -> priority desc -> id asc.
    std::sort(pass.activeForceRules.begin(), pass.activeForceRules.end(),
              [](const RuleSpec* a, const RuleSpec* b) {
                  if (a->specificity != b->specificity) return a->specificity > b->specificity;
                  if (a->priority != b->priority) return a->priority > b->priority;
                  return a->id < b->id;
              });

    // PARAM order: lower specificity applied first so higher specificity wins.
    std::sort(pass.activeParamRules.begin(), pass.activeParamRules.end(),
              [](const RuleSpec* a, const RuleSpec* b) {
                  if (a->specificity != b->specificity) return a->specificity < b->specificity;
                  if (a->priority != b->priority) return a->priority < b->priority;
                  return a->id < b->id;
              });

    return pass;
}

namespace {

std::string SanitizeDiagText(std::string s) {
    for (char& c : s) {
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
    }
    return s;
}

void PushExtWarning(std::vector<ExternalRuleLoadDiagnostic>& out,
                    const std::string& fileLabel,
                    const std::string& reason) {
    out.push_back({SanitizeDiagText(fileLabel), SanitizeDiagText(reason)});
}

bool IsValidIdSuffix(const std::string& s, size_t offset) noexcept {
    if (offset >= s.size()) return false;
    const size_t len = s.size() - offset;
    if (len < 1 || len > 64) return false;
    auto isLowerAlnum = [](unsigned char c) noexcept {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    if (!isLowerAlnum(static_cast<unsigned char>(s[offset]))) return false;
    for (size_t i = offset + 1; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (!isLowerAlnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

bool IsValidPackId(const std::string& s) noexcept {
    return IsValidIdSuffix(s, 0);
}

bool IsValidExternalRuleId(const std::string& s) noexcept {
    return s.size() > 4 && s.compare(0, 4, "ext.") == 0 && IsValidIdSuffix(s, 4);
}

bool CheckAllowedKeys(const detail::JsonValue& obj,
                      std::initializer_list<const char*> allowed,
                      std::string& badKey) {
    for (const auto& kv : obj.objVal) {
        bool ok = false;
        for (const char* k : allowed) {
            if (kv.first == k) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            badKey = kv.first;
            return false;
        }
    }
    return true;
}

bool ReadStrictInt(const detail::JsonValue& v, int& out) noexcept {
    if (v.type != detail::JsonValue::Type::Int) return false;
    if (v.intVal < std::numeric_limits<int>::min() || v.intVal > std::numeric_limits<int>::max()) return false;
    out = static_cast<int>(v.intVal);
    return true;
}

bool ReadStrictDouble(const detail::JsonValue& v, double& out) noexcept {
    if (v.type == detail::JsonValue::Type::Double) {
        if (!std::isfinite(v.doubleVal)) return false;
        out = v.doubleVal;
        return true;
    }
    if (v.type == detail::JsonValue::Type::Int) {
        out = static_cast<double>(v.intVal);
        return true;
    }
    return false;
}

bool ParseCompareOpStrict(const std::string& s, CompareOp& out) noexcept {
    if (s == "Eq") { out = CompareOp::Eq; return true; }
    if (s == "Ne") { out = CompareOp::Ne; return true; }
    if (s == "Lt") { out = CompareOp::Lt; return true; }
    if (s == "Le") { out = CompareOp::Le; return true; }
    if (s == "Gt") { out = CompareOp::Gt; return true; }
    if (s == "Ge") { out = CompareOp::Ge; return true; }
    return false;
}

bool ParsePredicateKindStrict(const std::string& s, PredicateKind& out) noexcept {
    if (s == "AlwaysTrue")               { out = PredicateKind::AlwaysTrue; return true; }
    if (s == "PersonalityIdIn")          { out = PredicateKind::PersonalityIdIn; return true; }
    if (s == "UnitHasKeyword")           { out = PredicateKind::UnitHasKeyword; return true; }
    if (s == "TeamHasKeyword")           { out = PredicateKind::TeamHasKeyword; return true; }
    if (s == "UnitHasKeywordOrBuff")     { out = PredicateKind::UnitHasKeywordOrBuff; return true; }
    if (s == "RoundCompare")             { out = PredicateKind::RoundCompare; return true; }
    if (s == "SelfBuffStack")            { out = PredicateKind::SelfBuffStack; return true; }
    if (s == "SelfBuffPotency")          { out = PredicateKind::SelfBuffPotency; return true; }
    if (s == "SelfBuffAnyAbsent")        { out = PredicateKind::SelfBuffAnyAbsent; return true; }
    if (s == "SelfBuffAbsent")           { out = PredicateKind::SelfBuffAbsent; return true; }
    if (s == "AnyEnemyHasBuff")          { out = PredicateKind::AnyEnemyHasBuff; return true; }
    if (s == "NoEnemyHasBuff")           { out = PredicateKind::NoEnemyHasBuff; return true; }
    if (s == "HasIncomingThreat")        { out = PredicateKind::HasIncomingThreat; return true; }
    if (s == "RemainingCountersCompare") { out = PredicateKind::RemainingCountersCompare; return true; }
    if (s == "CocoonUnused")             { out = PredicateKind::CocoonUnused; return true; }
    if (s == "ReloadNotTriggered")       { out = PredicateKind::ReloadNotTriggered; return true; }
    if (s == "HasUsableSkillTier")       { out = PredicateKind::HasUsableSkillTier; return true; }
    if (s == "HasDefenseSkill")          { out = PredicateKind::HasDefenseSkill; return true; }
    if (s == "EncounterIs")              { out = PredicateKind::EncounterIs; return true; }
    if (s == "PersonalityIdOrKeyword")   { out = PredicateKind::PersonalityIdOrKeyword; return true; }
    if (s == "SelfBuffCount")            { out = PredicateKind::SelfBuffCount; return true; }
    if (s == "SelfSpCompare")            { out = PredicateKind::SelfSpCompare; return true; }
    if (s == "TeamPersonalityCount")     { out = PredicateKind::TeamPersonalityCount; return true; }
    if (s == "SlotNoUsableSkillTier")    { out = PredicateKind::SlotNoUsableSkillTier; return true; }
    if (s == "SelfBuffMissingOrSpGe")    { out = PredicateKind::SelfBuffMissingOrSpGe; return true; }
    return false;
}

bool ParseActionKindStrict(const std::string& s, RuleActionKind& out) noexcept {
    if (s == "ForceSkill")      { out = RuleActionKind::ForceSkill; return true; }
    if (s == "ForceDefense")    { out = RuleActionKind::ForceDefense; return true; }
    if (s == "ForceCounter")    { out = RuleActionKind::ForceCounter; return true; }
    if (s == "ForceGuard")      { out = RuleActionKind::ForceGuard; return true; }
    if (s == "ForceEvade")      { out = RuleActionKind::ForceEvade; return true; }
    if (s == "ForbidSkillTier") { out = RuleActionKind::ForbidSkillTier; return true; }
    if (s == "ForbidDefense")   { out = RuleActionKind::ForbidDefense; return true; }
    if (s == "ParamOverride")   { out = RuleActionKind::ParamOverride; return true; }
    return false;
}

bool ParseDefenseTypeStrict(const std::string& s, DefenseType& out) noexcept {
    if (s == "Attack")  { out = DefenseType::Attack; return true; }
    if (s == "Guard")   { out = DefenseType::Guard; return true; }
    if (s == "Evade")   { out = DefenseType::Evade; return true; }
    if (s == "Counter") { out = DefenseType::Counter; return true; }
    return false;
}

bool EffectMatchesAction(RuleEffectKind effect, RuleActionKind action) noexcept {
    switch (effect) {
        case RuleEffectKind::Force:
            return action == RuleActionKind::ForceSkill ||
                   action == RuleActionKind::ForceDefense ||
                   action == RuleActionKind::ForceCounter ||
                   action == RuleActionKind::ForceGuard ||
                   action == RuleActionKind::ForceEvade;
        case RuleEffectKind::Forbid:
            return action == RuleActionKind::ForbidSkillTier ||
                   action == RuleActionKind::ForbidDefense;
        case RuleEffectKind::Param:
            return action == RuleActionKind::ParamOverride;
        default:
            return false;
    }
}

std::string DependencyLabelForTag(const std::string& tag) {
    if (tag == "buff") return u8"需要状态数据";
    if (tag == "threat_focused") return u8"敌方意图与集中战";
    if (tag == "death_prevent") return u8"需要免死状态标记";
    if (tag == "awaken") return u8"需要同步觉醒数据";
    return {};
}

bool ParsePredicateObject(const detail::JsonValue& obj, PredicateSpec& out, std::string& err) {
    using detail::JsonValue;
    if (obj.type != JsonValue::Type::Object) {
        err = "predicate must be an object";
        return false;
    }
    std::string badKey;
    if (!CheckAllowedKeys(obj, {"kind", "op", "threshold", "intArgs", "strArgs"}, badKey)) {
        err = "unknown predicate property '" + badKey + "'";
        return false;
    }
    const auto* kindVal = obj.Get("kind");
    if (!kindVal || kindVal->type != JsonValue::Type::String) {
        err = "predicate.kind must be a string";
        return false;
    }
    if (!ParsePredicateKindStrict(kindVal->strVal, out.kind)) {
        err = "unknown predicate.kind '" + kindVal->strVal + "'";
        return false;
    }
    if (const auto* opVal = obj.Get("op")) {
        if (opVal->type != JsonValue::Type::String || !ParseCompareOpStrict(opVal->strVal, out.op)) {
            err = "invalid predicate.op";
            return false;
        }
    }
    if (const auto* thVal = obj.Get("threshold")) {
        if (!ReadStrictInt(*thVal, out.threshold)) {
            err = "predicate.threshold must be an integer";
            return false;
        }
    }
    if (const auto* iaVal = obj.Get("intArgs")) {
        if (iaVal->type != JsonValue::Type::Array) {
            err = "predicate.intArgs must be an array";
            return false;
        }
        out.intArgs.reserve(iaVal->arrVal.size());
        for (const auto& elem : iaVal->arrVal) {
            int iv = 0;
            if (!ReadStrictInt(elem, iv)) {
                err = "predicate.intArgs elements must be integers";
                return false;
            }
            out.intArgs.push_back(iv);
        }
    }
    if (const auto* saVal = obj.Get("strArgs")) {
        if (saVal->type != JsonValue::Type::Array) {
            err = "predicate.strArgs must be an array";
            return false;
        }
        out.strArgs.reserve(saVal->arrVal.size());
        for (const auto& elem : saVal->arrVal) {
            if (elem.type != JsonValue::Type::String) {
                err = "predicate.strArgs elements must be strings";
                return false;
            }
            out.strArgs.push_back(elem.strVal);
        }
    }
    return true;
}

bool ParseParamOverrideObject(const detail::JsonValue& obj, ParamOverrideSpec& out, std::string& err) {
    using detail::JsonValue;
    if (obj.type != JsonValue::Type::Object) {
        err = "action.params must be an object";
        return false;
    }
    std::string badKey;
    if (!CheckAllowedKeys(obj,
                          {"thetaWin", "thetaAmb", "thetaHopeless", "bailoutWinRate",
                           "costLambda", "stealRho", "allowRelaxedGuardBailout"},
                          badKey)) {
        err = "unknown action.params property '" + badKey + "'";
        return false;
    }
    auto readRanged = [&](const char* key, double minV, double maxV, bool& hasFlag, double& dst) -> bool {
        const auto* v = obj.Get(key);
        if (!v) return true;
        double d = 0.0;
        if (!ReadStrictDouble(*v, d) || d < minV || d > maxV) {
            err = std::string("action.params.") + key + " out of range";
            return false;
        }
        hasFlag = true;
        dst = d;
        return true;
    };
    if (!readRanged("thetaWin", 0.0, 1.0, out.hasThetaWin, out.thetaWin)) return false;
    if (!readRanged("thetaAmb", 0.0, 1.0, out.hasThetaAmb, out.thetaAmb)) return false;
    if (!readRanged("thetaHopeless", 0.0, 1.0, out.hasThetaHopeless, out.thetaHopeless)) return false;
    if (!readRanged("bailoutWinRate", 0.0, 1.0, out.hasBailoutWinRate, out.bailoutWinRate)) return false;
    if (!readRanged("costLambda", 0.0, 5.0, out.hasCostLambda, out.costLambda)) return false;
    if (!readRanged("stealRho", 0.0, 1.0, out.hasStealRho, out.stealRho)) return false;
    if (const auto* v = obj.Get("allowRelaxedGuardBailout")) {
        if (v->type != JsonValue::Type::Bool) {
            err = "action.params.allowRelaxedGuardBailout must be boolean";
            return false;
        }
        out.allowRelaxedGuardBailout = v->boolVal;
    }
    return true;
}

bool ParseActionObject(const detail::JsonValue& obj, RuleEffectKind effect, ActionSpec& out, std::string& err) {
    using detail::JsonValue;
    if (obj.type != JsonValue::Type::Object) {
        err = "action must be an object";
        return false;
    }
    std::string badKey;
    if (!CheckAllowedKeys(obj,
                          {"kind", "skillId", "skillTier", "preferCanDuel", "filterDefType",
                           "targetDefType", "skillTag", "targetMissingBuff", "targetBuffKeywords",
                           "targetBuffThreshold", "params"},
                          badKey)) {
        err = "unknown action property '" + badKey + "'";
        return false;
    }
    const auto* kindVal = obj.Get("kind");
    if (!kindVal || kindVal->type != JsonValue::Type::String) {
        err = "action.kind must be a string";
        return false;
    }
    if (!ParseActionKindStrict(kindVal->strVal, out.kind)) {
        err = "unknown action.kind '" + kindVal->strVal + "'";
        return false;
    }
    if (!EffectMatchesAction(effect, out.kind)) {
        err = "effect does not match action.kind '" + kindVal->strVal + "'";
        return false;
    }
    if (const auto* v = obj.Get("skillId")) {
        if (!ReadStrictInt(*v, out.skillId) || out.skillId < 0) {
            err = "action.skillId must be integer >= 0";
            return false;
        }
    }
    if (const auto* v = obj.Get("skillTier")) {
        if (!ReadStrictInt(*v, out.skillTier) || out.skillTier < 0 || out.skillTier > 3) {
            err = "action.skillTier must be integer 0..3";
            return false;
        }
    }
    if (const auto* v = obj.Get("preferCanDuel")) {
        if (v->type != JsonValue::Type::Bool) {
            err = "action.preferCanDuel must be boolean";
            return false;
        }
        out.preferCanDuel = v->boolVal;
    }
    if (const auto* v = obj.Get("filterDefType")) {
        if (v->type != JsonValue::Type::Bool) {
            err = "action.filterDefType must be boolean";
            return false;
        }
        out.filterDefType = v->boolVal;
    }
    if (const auto* v = obj.Get("targetDefType")) {
        if (v->type != JsonValue::Type::String || !ParseDefenseTypeStrict(v->strVal, out.targetDefType)) {
            err = "invalid action.targetDefType";
            return false;
        }
    }
    if (const auto* v = obj.Get("skillTag")) {
        if (v->type != JsonValue::Type::String) {
            err = "action.skillTag must be string";
            return false;
        }
        out.skillTag = v->strVal;
    }
    if (const auto* v = obj.Get("targetMissingBuff")) {
        if (v->type != JsonValue::Type::String) {
            err = "action.targetMissingBuff must be string";
            return false;
        }
        out.targetMissingBuff = v->strVal;
    }
    if (const auto* v = obj.Get("targetBuffKeywords")) {
        if (v->type != JsonValue::Type::Array) {
            err = "action.targetBuffKeywords must be array";
            return false;
        }
        for (const auto& elem : v->arrVal) {
            if (elem.type != JsonValue::Type::String) {
                err = "action.targetBuffKeywords elements must be strings";
                return false;
            }
            out.targetBuffKeywords.push_back(elem.strVal);
        }
    }
    if (!out.targetMissingBuff.empty()) {
        bool exists = false;
        for (const auto& kw : out.targetBuffKeywords) {
            if (kw == out.targetMissingBuff) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            out.targetBuffKeywords.push_back(out.targetMissingBuff);
        }
    }
    if (const auto* v = obj.Get("targetBuffThreshold")) {
        if (!ReadStrictInt(*v, out.targetBuffThreshold) || out.targetBuffThreshold < 1) {
            err = "action.targetBuffThreshold must be integer >= 1";
            return false;
        }
    }
    if (const auto* v = obj.Get("params")) {
        if (!ParseParamOverrideObject(*v, out.params, err)) return false;
    }
    return true;
}

bool ParseRuleObject(const detail::JsonValue& obj, RuleSpec& out, std::string& err) {
    using detail::JsonValue;
    if (obj.type != JsonValue::Type::Object) {
        err = "rule entry must be an object";
        return false;
    }
    std::string badKey;
    if (!CheckAllowedKeys(obj,
                          {"id", "name", "summary", "group", "effect", "scope",
                           "specificity", "priority", "enabled", "dependencyTag",
                           "predicates", "action"},
                          badKey)) {
        err = "unknown rule property '" + badKey + "'";
        return false;
    }

    const auto* idVal = obj.Get("id");
    if (!idVal || idVal->type != JsonValue::Type::String || !IsValidExternalRuleId(idVal->strVal)) {
        err = "rule.id must match ^ext\\.[a-z0-9][a-z0-9._-]{0,63}$";
        return false;
    }
    out.id = idVal->strVal;

    if (const auto* v = obj.Get("name")) {
        if (v->type != JsonValue::Type::String) {
            err = "rule.name must be string";
            return false;
        }
        out.displayNameUtf8 = v->strVal;
    }
    if (out.displayNameUtf8.empty()) {
        out.displayNameUtf8 = out.id;
    }

    if (const auto* v = obj.Get("summary")) {
        if (v->type != JsonValue::Type::String) {
            err = "rule.summary must be string";
            return false;
        }
        out.summaryUtf8 = v->strVal;
    }

    out.group = RuleGroup::Identity;
    if (const auto* v = obj.Get("group")) {
        if (v->type != JsonValue::Type::String) {
            err = "rule.group must be string";
            return false;
        }
        if (v->strVal == "general") out.group = RuleGroup::General;
        else if (v->strVal == "team") out.group = RuleGroup::Team;
        else if (v->strVal == "identity") out.group = RuleGroup::Identity;
        else {
            err = "invalid rule.group '" + v->strVal + "'";
            return false;
        }
    }

    const auto* effectVal = obj.Get("effect");
    if (!effectVal || effectVal->type != JsonValue::Type::String) {
        err = "rule.effect must be string";
        return false;
    }
    if (effectVal->strVal == "Force") out.effectKind = RuleEffectKind::Force;
    else if (effectVal->strVal == "Forbid") out.effectKind = RuleEffectKind::Forbid;
    else if (effectVal->strVal == "Param") out.effectKind = RuleEffectKind::Param;
    else {
        err = "invalid rule.effect '" + effectVal->strVal + "'";
        return false;
    }

    out.scope = RuleScope::Identity;
    if (const auto* v = obj.Get("scope")) {
        if (v->type != JsonValue::Type::String) {
            err = "rule.scope must be string";
            return false;
        }
        if (v->strVal == "Global") out.scope = RuleScope::Global;
        else if (v->strVal == "Team") out.scope = RuleScope::Team;
        else if (v->strVal == "Identity") out.scope = RuleScope::Identity;
        else {
            err = "invalid rule.scope '" + v->strVal + "'";
            return false;
        }
    }

    out.specificity = 3;
    if (const auto* v = obj.Get("specificity")) {
        if (!ReadStrictInt(*v, out.specificity) || out.specificity < 1 || out.specificity > 3) {
            err = "rule.specificity must be integer 1..3";
            return false;
        }
    }

    out.priority = 50;
    if (const auto* v = obj.Get("priority")) {
        if (!ReadStrictInt(*v, out.priority) || out.priority < 0 || out.priority > 1000) {
            err = "rule.priority must be integer 0..1000";
            return false;
        }
    }

    out.defaultEnabled = true;
    if (const auto* v = obj.Get("enabled")) {
        if (v->type != JsonValue::Type::Bool) {
            err = "rule.enabled must be boolean";
            return false;
        }
        out.defaultEnabled = v->boolVal;
    }

    out.dependencyTag.clear();
    if (const auto* v = obj.Get("dependencyTag")) {
        if (v->type != JsonValue::Type::String) {
            err = "rule.dependencyTag must be string";
            return false;
        }
        const std::string& tag = v->strVal;
        if (!tag.empty() && tag != "buff" && tag != "threat_focused" &&
            tag != "death_prevent" && tag != "awaken") {
            err = "invalid rule.dependencyTag '" + tag + "'";
            return false;
        }
        out.dependencyTag = tag;
    }
    out.dependencyUtf8 = DependencyLabelForTag(out.dependencyTag);

    const auto* predsVal = obj.Get("predicates");
    if (!predsVal || predsVal->type != JsonValue::Type::Array || predsVal->arrVal.empty()) {
        err = "rule.predicates must be a non-empty array";
        return false;
    }
    out.predicates.reserve(predsVal->arrVal.size());
    for (size_t i = 0; i < predsVal->arrVal.size(); ++i) {
        PredicateSpec p;
        std::string pErr;
        if (!ParsePredicateObject(predsVal->arrVal[i], p, pErr)) {
            err = "predicate[" + std::to_string(i) + "]: " + pErr;
            return false;
        }
        out.predicates.push_back(std::move(p));
    }

    const auto* actionVal = obj.Get("action");
    if (!actionVal) {
        err = "rule.action is required";
        return false;
    }
    if (!ParseActionObject(*actionVal, out.effectKind, out.action, err)) {
        return false;
    }

    return true;
}

bool HasJsonExtensionAscii(const std::string& name) noexcept {
    if (name.size() < 5) return false;
    const size_t n = name.size();
    auto lower = [](unsigned char c) noexcept -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    };
    return name[n - 5] == '.' &&
           lower(static_cast<unsigned char>(name[n - 4])) == 'j' &&
           lower(static_cast<unsigned char>(name[n - 3])) == 's' &&
           lower(static_cast<unsigned char>(name[n - 2])) == 'o' &&
           lower(static_cast<unsigned char>(name[n - 1])) == 'n';
}

} // namespace

bool ParseExternalRulePackJson(const std::string& jsonText,
                               const std::string& fileLabel,
                               std::vector<RuleSpec>& outRules,
                               std::set<std::string>& seenIds,
                               std::vector<ExternalRuleLoadDiagnostic>& outWarnings,
                               size_t maxTotalRules) {
    using detail::JsonValue;
    if (jsonText.size() > kMaxExternalRuleFileBytes) {
        PushExtWarning(outWarnings, fileLabel, "file exceeds 256 KiB limit");
        return false;
    }

    JsonValue root;
    std::string parseErr;
    if (!detail::MiniJsonParser(jsonText).Parse(root, parseErr)) {
        PushExtWarning(outWarnings, fileLabel, "invalid JSON: " + parseErr);
        return false;
    }
    if (root.type != JsonValue::Type::Object) {
        PushExtWarning(outWarnings, fileLabel, "root must be a JSON object");
        return false;
    }

    std::string badKey;
    if (!CheckAllowedKeys(root,
                          {"schemaVersion", "packId", "name", "version", "description", "enabled", "rules"},
                          badKey)) {
        PushExtWarning(outWarnings, fileLabel, "unknown root property '" + badKey + "'");
        return false;
    }

    const auto* verVal = root.Get("schemaVersion");
    if (!verVal || verVal->type != JsonValue::Type::Int || verVal->intVal != 1) {
        PushExtWarning(outWarnings, fileLabel, "schemaVersion must be integer 1");
        return false;
    }

    const auto* packIdVal = root.Get("packId");
    if (!packIdVal || packIdVal->type != JsonValue::Type::String || !IsValidPackId(packIdVal->strVal)) {
        PushExtWarning(outWarnings, fileLabel, "packId must match ^[a-z0-9][a-z0-9._-]{0,63}$");
        return false;
    }

    if (const auto* nameVal = root.Get("name")) {
        if (nameVal->type != JsonValue::Type::String || nameVal->strVal.empty()) {
            PushExtWarning(outWarnings, fileLabel, "name must be a non-empty string");
            return false;
        }
    }
    if (const auto* pvVal = root.Get("version")) {
        if (pvVal->type != JsonValue::Type::String || pvVal->strVal.empty()) {
            PushExtWarning(outWarnings, fileLabel, "version must be a non-empty string");
            return false;
        }
    }
    if (const auto* descVal = root.Get("description")) {
        if (descVal->type != JsonValue::Type::String) {
            PushExtWarning(outWarnings, fileLabel, "description must be a string");
            return false;
        }
    }
    if (const auto* enVal = root.Get("enabled")) {
        if (enVal->type != JsonValue::Type::Bool) {
            PushExtWarning(outWarnings, fileLabel, "enabled must be a boolean");
            return false;
        }
        if (!enVal->boolVal) {
            return true;  // Pack intentionally disabled.
        }
    }

    const auto* rulesVal = root.Get("rules");
    if (!rulesVal || rulesVal->type != JsonValue::Type::Array) {
        PushExtWarning(outWarnings, fileLabel, "rules must be an array");
        return false;
    }
    if (rulesVal->arrVal.size() > kMaxExternalRules) {
        PushExtWarning(outWarnings, fileLabel, "rules array exceeds maxItems (64)");
        return false;
    }

    for (size_t i = 0; i < rulesVal->arrVal.size(); ++i) {
        if (outRules.size() >= maxTotalRules) {
            PushExtWarning(outWarnings, fileLabel, "global external rule limit (64) reached");
            break;
        }
        RuleSpec spec;
        std::string ruleErr;
        if (!ParseRuleObject(rulesVal->arrVal[i], spec, ruleErr)) {
            PushExtWarning(outWarnings, fileLabel, "rules[" + std::to_string(i) + "]: " + ruleErr);
            continue;
        }
        if (seenIds.count(spec.id) > 0) {
            PushExtWarning(outWarnings, fileLabel, "duplicate external rule id '" + spec.id + "'");
            continue;
        }
        seenIds.insert(spec.id);
        outRules.push_back(std::move(spec));
    }
    return true;
}

std::shared_ptr<const ExternalRuleSnapshot> LoadExternalRulePacks(
    const std::vector<std::wstring>& directories) {
    namespace fs = std::filesystem;
    auto snap = std::make_shared<ExternalRuleSnapshot>();
    std::set<std::string> seenIds;

    for (const auto& dirW : directories) {
        if (dirW.empty()) continue;
        std::error_code ec;
        const fs::path dirPath(dirW);
        if (!fs::exists(dirPath, ec) || !fs::is_directory(dirPath, ec)) {
            continue;
        }

        std::vector<std::pair<std::string, fs::path>> files;
        for (const auto& entry : fs::directory_iterator(dirPath, ec)) {
            if (ec) break;
            std::error_code fileEc;
            if (!entry.is_regular_file(fileEc) || fileEc) continue;
            const std::string fname = entry.path().filename().u8string();
            if (!HasJsonExtensionAscii(fname)) continue;
            files.emplace_back(fname, entry.path());
        }
        std::sort(files.begin(), files.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });

        for (const auto& item : files) {
            const std::string& fname = item.first;
            const fs::path& filePath = item.second;
            std::error_code szEc;
            const auto sz = fs::file_size(filePath, szEc);
            if (szEc) {
                PushExtWarning(snap->warnings, fname, "failed to stat file");
                continue;
            }
            if (sz > kMaxExternalRuleFileBytes) {
                PushExtWarning(snap->warnings, fname, "file exceeds 256 KiB limit");
                continue;
            }

            std::ifstream in(filePath, std::ios::binary);
            if (!in) {
                PushExtWarning(snap->warnings, fname, "failed to open file");
                continue;
            }
            std::string content;
            content.resize(static_cast<size_t>(sz));
            if (sz > 0) {
                in.read(&content[0], static_cast<std::streamsize>(sz));
                const std::streamsize got = in.gcount();
                if (got < 0) {
                    PushExtWarning(snap->warnings, fname, "failed to read file");
                    continue;
                }
                content.resize(static_cast<size_t>(got));
            }
            ParseExternalRulePackJson(content, fname, snap->rules, seenIds, snap->warnings, kMaxExternalRules);
        }
    }

    // Build stable RuleMeta table pointing into snap->rules strings (never resized afterwards).
    snap->metas.reserve(snap->rules.size());
    for (const auto& r : snap->rules) {
        RuleMeta m;
        m.id = r.id.c_str();
        m.displayNameUtf8 = r.displayNameUtf8.c_str();
        m.summaryUtf8 = r.summaryUtf8.c_str();
        m.dependencyUtf8 = r.dependencyUtf8.c_str();
        m.group = r.group;
        m.effectKind = r.effectKind;
        m.defaultEnabled = r.defaultEnabled;
        snap->metas.push_back(m);
    }

    return snap;
}

} // namespace smartp
