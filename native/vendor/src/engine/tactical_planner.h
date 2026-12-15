#pragma once
#include "smartp/decision.h"
#include "smartp/rule_engine.h"
namespace smartp {
void ApplyTacticalRules(const Snapshot& snap, const ToggleState& state, const CompiledRulePass& pass, TurnPlan& plan);
bool AllowLegacySetup(const Snapshot& snap, const SlotView& slot, const UnitView* unit,
                      const std::string& rule, const ToggleState& state, const TurnPlan& plan);
}
