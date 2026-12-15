// SmartP v2 — Pure C++17 5-stage decision engine & global pairing repair.
// ZERO <windows.h>, ZERO game memory access.
#pragma once

#include "smartp/decision.h"
#include "smartp/rule_engine.h"
#include "smartp/snapshot.h"
#include "smartp/toggles.h"

namespace smartp {

// Pure 5-stage decision pipeline:
//   0. Fast-path Native bypass: !toggles.masterEnabled || !toggles.AnyRuleOrCoreEnabled() || snap.isSchemaBuildMode
//   1. Rules: FORBID union + FORCE ordered by (specificity desc, priority desc, id asc); FORBID overrides FORCE
//   2. Clash First: exact DP (theta_win=0.60, theta_amb=0.35)
//   3. Steal: hopeless (pWin < 0.10 or eTaken >= 0.35*hp) in Focused mode, excludes COUNTER/EVADE/targetFixed;
//             also Unopposed when no incoming threats
//   4. Guard Gate: strict 7-gate check; priority: clashable defense > Guard > Counter
//   5. Global Repair: strict net gain > epsilon + Native fallback
TurnPlan DecideTurn(const Snapshot& snap,
                    const ToggleState& toggles,
                    AutoSelectMode mode = AutoSelectMode::WinRate,
                    ToggleState* outDegraded = nullptr);

// Stage 5: Global pairing repair to eliminate avoidable mutual one-sided trades.
void RunGlobalRepair(const Snapshot& snap,
                     const CompiledRulePass& pass,
                     AutoSelectMode mode,
                     TurnPlan& plan);

// Computes coverage / winCoverage / unopposedIncomingCount diagnostics for a TurnPlan.
void ComputeCoverageMetrics(const Snapshot& snap,
                            const CompiledRulePass& pass,
                            TurnPlan& plan);

} // namespace smartp
