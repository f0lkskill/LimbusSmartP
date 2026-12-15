// SmartP v2 — Pure C++17 rule model AST (predicates, actions, parameter overrides, rule specs).
// ZERO <windows.h>, ZERO raw memory access.
#pragma once

#include "smartp/snapshot.h"
#include "smartp/toggles.h"

#include <cstdint>
#include <string>
#include <vector>

namespace smartp {

enum class CompareOp : uint8_t {
    Eq = 0,
    Ne = 1,
    Lt = 2,
    Le = 3,
    Gt = 4,
    Ge = 5
};

enum class RuleScope : uint8_t {
    Global = 0,
    Team = 1,
    Identity = 2
};

enum class PredicateKind : uint8_t {
    AlwaysTrue = 0,
    PersonalityIdIn = 1,         // unit.personalityId in intArgs
    UnitHasKeyword = 2,          // unit has any keyword in strArgs
    TeamHasKeyword = 3,          // any alive ally has keyword in strArgs
    UnitHasKeywordOrBuff = 4,    // unit has keyword or buff or skill tag matching strArgs
    RoundCompare = 5,            // snap.round <op> threshold
    SelfBuffStack = 6,           // max stack among buff keywords in strArgs <op> threshold
    SelfBuffPotency = 7,         // max potency among buff keywords in strArgs <op> threshold
    SelfBuffAnyAbsent = 8,       // true if NONE of strArgs buffs are active (>0) on unit
    SelfBuffAbsent = 9,          // true if buff strArgs[0] has stack==0 && potency==0
    AnyEnemyHasBuff = 10,        // true if any alive enemy has active buff in strArgs (>= threshold)
    NoEnemyHasBuff = 11,         // true if NO alive enemy has active buff in strArgs (>= threshold)
    HasIncomingThreat = 12,      // true if >=1 enemy slot threatens this slot
    RemainingCountersCompare = 13, // unit.remainingCounters <op> threshold
    CocoonUnused = 14,           // !unit.cocoonPassiveConsumed && !HasActiveBuff("RougeIshmaelCocoon")
    ReloadNotTriggered = 15,     // !unit.reloadTriggered && SelfBuffStack("BulletPropellantSpecialAlly") == 0
    HasUsableSkillTier = 16,     // slot has usable attack skill of tier == threshold
    HasDefenseSkill = 17,        // slot has usable defense skill (optionally of defType)
    EncounterIs = 18,            // snap.encounterType == EncounterType(threshold)
    PersonalityIdOrKeyword = 19, // unit.personalityId in intArgs OR unit has any keyword in strArgs
    SelfBuffCount = 20,          // max turn (Count) among buff keywords in strArgs <op> threshold
    SelfSpCompare = 21,          // unit.sp <op> threshold
    TeamPersonalityCount = 22,   // count of distinct alive non-assistance allies matching intArgs or strArgs <op> threshold
    SlotNoUsableSkillTier = 23,  // true if slot has NO usable Attack skill with tier == threshold
    SelfBuffMissingOrSpGe = 24   // true if NONE of strArgs buffs are active OR unit.sp >= threshold
};

struct PredicateSpec {
    PredicateKind kind = PredicateKind::AlwaysTrue;
    CompareOp op = CompareOp::Ge;
    int threshold = 0;
    std::vector<int> intArgs;
    std::vector<std::string> strArgs;
};

enum class RuleActionKind : uint8_t {
    None = 0,
    BranchToggle = 1,      // Core decision stage enable/disable (handled directly by decider)
    ForceSkill = 2,        // Force specific skillId or tier
    ForceDefense = 3,      // Force any available defense skill (preferring skillId if set)
    ForceCounter = 4,      // Force COUNTER defense skill (preferring canDuel if preferCanDuel)
    ForceGuard = 5,        // Force GUARD defense skill
    ForceEvade = 6,        // Force EVADE defense skill
    ForbidSkillTier = 7,   // Forbid attack skills of a given tier (or matching skillTag if present)
    ForbidDefense = 8,     // Forbid defense skills (all, or specific defType when filterDefType=true)
    ParamOverride = 9      // Override decision thresholds within scope
};

struct ParamOverrideSpec {
    bool hasThetaWin = false;
    double thetaWin = 0.60;

    bool hasThetaAmb = false;
    double thetaAmb = 0.35;

    bool hasThetaHopeless = false;
    double thetaHopeless = 0.10;

    bool hasBailoutWinRate = false;
    double bailoutWinRate = 0.0; // e.g., 0.45 for gen.def_bailout

    bool hasCostLambda = false;
    double costLambda = 0.35;

    bool hasStealRho = false;
    double stealRho = 0.60;

    bool allowRelaxedGuardBailout = false; // allows Guard when pWin < bailoutWinRate
};

struct ActionSpec {
    RuleActionKind kind = RuleActionKind::None;
    int skillId = 0;                 // optional exact skillId preference
    int skillTier = 0;               // for ForceSkill / ForbidSkillTier
    bool preferCanDuel = false;      // for ForceCounter / ForceDefense
    bool filterDefType = false;      // for ForbidDefense: only forbid specific defType
    DefenseType targetDefType = DefenseType::Guard;
    std::string skillTag;            // optional tag filter (e.g. "TremorBurst", "SinkingDeluge")
    std::string targetMissingBuff;   // if non-empty, FORBID applies per-target when target buff < targetBuffThreshold
    std::vector<std::string> targetBuffKeywords; // alternative keywords for per-target buff check
    int targetBuffThreshold = 1;     // minimum required buff value on target to avoid FORBID
    ParamOverrideSpec params;
};

struct RuleSpec {
    std::string id;
    std::string displayNameUtf8;
    std::string summaryUtf8;
    std::string dependencyUtf8;
    RuleGroup group = RuleGroup::Core;
    RuleEffectKind effectKind = RuleEffectKind::Branch;
    RuleScope scope = RuleScope::Global;
    int specificity = 1; // 1 = general/core, 2 = team, 3 = identity
    int priority = 50;
    bool defaultEnabled = true;
    std::string dependencyTag; // "", "buff", "threat_focused", "death_prevent", "awaken"
    std::vector<PredicateSpec> predicates;
    ActionSpec action;
};

// Predicate evaluation helpers (implemented in src/rules/predicates.cpp).
bool CompareInt(int lhs, CompareOp op, int rhs) noexcept;
bool EvaluatePredicate(const PredicateSpec& pred,
                       const Snapshot& snap,
                       const SlotView& slot,
                       const UnitView* unit,
                       const std::map<int, std::vector<int>>& effectiveThreatIndex);
bool EvaluateAllPredicates(const RuleSpec& rule,
                           const Snapshot& snap,
                           const SlotView& slot,
                           const UnitView* unit,
                           const std::map<int, std::vector<int>>& effectiveThreatIndex);

} // namespace smartp
