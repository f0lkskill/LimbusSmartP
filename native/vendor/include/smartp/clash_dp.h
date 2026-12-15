// SmartP v2 — Exact multi-round DP clash win-rate engine & L0 logistic fallback.
// Pure C++17 STL only (ZERO <windows.h>, ZERO randomness, deterministic offline testing).
#pragma once

#include "smartp/snapshot.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace smartp {

enum class TieRule : uint8_t {
    BothCrack = 0,         // Default: both sides lose 1 coin on tie (guaranteed convergence, symmetric)
    AttackerWins = 1,      // Side A wins ties (B cracks 1 coin)
    DefenderWins = 2,      // Side B wins ties (A cracks 1 coin)
    ProportionalReroll = 3 // Exact absorbing-state limit of infinite rerolls on tie
};

struct PowerDist {
    // Sorted by ascending clash power; probabilities sum to 1.0.
    std::vector<std::pair<int, double>> entries;

    double ExpectedPower() const noexcept {
        double sum = 0.0;
        for (const auto& kv : entries) {
            sum += static_cast<double>(kv.first) * kv.second;
        }
        return sum;
    }
};

struct RoundOutcome {
    double win = 0.0;
    double lose = 0.0;
    double tie = 0.0;
};

// pH(sp) = clamp(0.50 + sp / 100.0, 0.05, 0.95)
double CoinHeadsProb(int sp) noexcept;

// Offense level clash bonus: every +3 levels above opponent adds +1 clash power to the higher side.
void SplitOffenseLevelBonus(int levelA, int levelB, int& outBonusA, int& outBonusB) noexcept;

// Exact single-round clash power distribution for a skill with `coinsLeft` remaining coins.
PowerDist ComputePowerDist(const SkillView& skill,
                           int coinsLeft,
                           int sp,
                           int bonusPower = 0,
                           bool clampZero = true);

// Exact round comparison between two power distributions.
RoundOutcome ComparePowerDists(const PowerDist& distA, const PowerDist& distB) noexcept;

double EstimateClashDamage(const SkillView& attacker, const SkillView& defender,
                           const UnitView& ally, const UnitView& foe);

// Exact multi-round DP clash win rate for skillA (side A) vs skillB (side B).
double EstimateClashWinRate(const SkillView& skillA,
                            const SkillView& skillB,
                            int spA,
                            int spB,
                            int levelDiffA = 0,
                            int buffModA = 0,
                            int buffModB = 0,
                            TieRule tieRule = TieRule::BothCrack);

// Unit-aware convenience overload using UnitView::sp and UnitView::offenseLevel + skillLevelCorrection.
double EstimateClashWinRate(const SkillView& skillA,
                            const SkillView& skillB,
                            const UnitView* unitA,
                            const UnitView* unitB,
                            int buffModA = 0,
                            int buffModB = 0,
                            TieRule tieRule = TieRule::BothCrack);

// Expected single-round clash power (for L0 & diagnostics).
double EstimateExpectedPower(const SkillView& skill, int sp, int bonusPower = 0) noexcept;

// Closed-form L0 logistic clash win-rate fallback/diagnostic: 1 / (1 + exp(-delta / sigma)).
double EstimateClashWinRateL0(const SkillView& skillA,
                              const SkillView& skillB,
                              int spA,
                              int spB,
                              int levelDiffA = 0,
                              int buffModA = 0,
                              int buffModB = 0,
                              double sigma = 1.6) noexcept;

// Expected damage proxy for relative candidate ranking within a turn.
double EstimateSkillDamageProxy(const SkillView& skill, int sp, int levelDiff = 0) noexcept;

} // namespace smartp
