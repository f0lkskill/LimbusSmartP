// SmartP v2 — Exact multi-round DP clash win-rate engine & L0 logistic fallback.
// Pure C++17 STL only (ZERO <windows.h>, ZERO randomness).

#include "smartp/clash_dp.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <vector>

namespace smartp {

namespace {

constexpr int kMaxDpCoins = 12;

int ApplyCoinHeads(const CoinView& c, int cur) noexcept {
    switch (c.op) {
        case CoinOp::Add: return cur + c.power;
        case CoinOp::Sub: return cur - std::abs(c.power);
        case CoinOp::Mul: return (cur * c.power) / 100;
        default:          return cur;
    }
}

} // namespace

double CoinHeadsProb(int sp) noexcept {
    const double raw = 0.50 + static_cast<double>(sp) / 100.0;
    return std::clamp(raw, 0.05, 0.95);
}

void SplitOffenseLevelBonus(int levelA, int levelB, int& outBonusA, int& outBonusB) noexcept {
    const int diff = levelA - levelB;
    if (diff > 0) {
        outBonusA = diff / 3;
        outBonusB = 0;
    } else if (diff < 0) {
        outBonusA = 0;
        outBonusB = (-diff) / 3;
    } else {
        outBonusA = 0;
        outBonusB = 0;
    }
}

PowerDist ComputePowerDist(const SkillView& skill,
                           int coinsLeft,
                           int sp,
                           int bonusPower,
                           bool clampZero) {
    const int maxCoins = static_cast<int>(skill.coins.size());
    const int n = std::clamp(coinsLeft, 0, std::min(maxCoins, kMaxDpCoins));
    const double p = CoinHeadsProb(sp);
    const double q = 1.0 - p;

    std::map<int, double> dist;
    dist[skill.basePower] = 1.0;

    for (int i = 0; i < n; ++i) {
        const CoinView& c = skill.coins[static_cast<size_t>(i)];
        std::map<int, double> next;
        for (const auto& kv : dist) {
            const int headsVal = ApplyCoinHeads(c, kv.first);
            next[headsVal] += kv.second * p;
            next[kv.first] += kv.second * q;
        }
        dist.swap(next);
    }

    std::map<int, double> shifted;
    for (const auto& kv : dist) {
        int finalPower = kv.first + bonusPower;
        if (clampZero && finalPower < 0) finalPower = 0;
        shifted[finalPower] += kv.second;
    }

    PowerDist out;
    out.entries.reserve(shifted.size());
    for (const auto& kv : shifted) {
        out.entries.push_back(kv);
    }
    return out;
}

RoundOutcome ComparePowerDists(const PowerDist& distA, const PowerDist& distB) noexcept {
    RoundOutcome res;
    for (const auto& a : distA.entries) {
        for (const auto& b : distB.entries) {
            const double prob = a.second * b.second;
            if (a.first > b.first) res.win += prob;
            else if (a.first < b.first) res.lose += prob;
            else res.tie += prob;
        }
    }
    return res;
}

static double EvaluateClash(const SkillView& skillA,
                            const SkillView& skillB,
                            int spA,
                            int spB,
                            int levelDiffA,
                            int buffModA,
                            int buffModB,
                            TieRule tieRule, const std::vector<double>* damageByRemainingCoins) {
    const int nA = std::min(static_cast<int>(skillA.coins.size()), kMaxDpCoins);
    const int nB = std::min(static_cast<int>(skillB.coins.size()), kMaxDpCoins);
    if (nA <= 0 && nB <= 0) return damageByRemainingCoins ? 0.0 : 0.5;
    if (nA <= 0) return 0.0;
    if (nB <= 0) return damageByRemainingCoins ? (*damageByRemainingCoins)[nA] : 1.0;

    int lvlBonusA = 0;
    int lvlBonusB = 0;
    SplitOffenseLevelBonus(levelDiffA, 0, lvlBonusA, lvlBonusB);

    const int modA = lvlBonusA + buffModA;
    const int modB = lvlBonusB + buffModB;

    std::vector<PowerDist> distA(static_cast<size_t>(nA + 1));
    std::vector<PowerDist> distB(static_cast<size_t>(nB + 1));
    for (int n = 1; n <= nA; ++n) {
        distA[static_cast<size_t>(n)] = ComputePowerDist(skillA, n, spA, modA, true);
    }
    for (int m = 1; m <= nB; ++m) {
        distB[static_cast<size_t>(m)] = ComputePowerDist(skillB, m, spB, modB, true);
    }

    std::vector<std::vector<double>> dp(
        static_cast<size_t>(nA + 1),
        std::vector<double>(static_cast<size_t>(nB + 1), 0.0));

    dp[0][0] = damageByRemainingCoins ? 0.0 : 0.5;
    for (int n = 1; n <= nA; ++n) dp[static_cast<size_t>(n)][0] =
        damageByRemainingCoins ? (*damageByRemainingCoins)[n] : 1.0;
    for (int m = 1; m <= nB; ++m) dp[0][static_cast<size_t>(m)] = 0.0;

    for (int n = 1; n <= nA; ++n) {
        for (int m = 1; m <= nB; ++m) {
            const RoundOutcome o = ComparePowerDists(
                distA[static_cast<size_t>(n)],
                distB[static_cast<size_t>(m)]);
            const double winNext = dp[static_cast<size_t>(n)][static_cast<size_t>(m - 1)];
            const double loseNext = dp[static_cast<size_t>(n - 1)][static_cast<size_t>(m)];
            const double bothNext = dp[static_cast<size_t>(n - 1)][static_cast<size_t>(m - 1)];

            double val = 0.0;
            switch (tieRule) {
                case TieRule::BothCrack:
                    val = o.win * winNext + o.lose * loseNext + o.tie * bothNext;
                    break;
                case TieRule::AttackerWins:
                    val = (o.win + o.tie) * winNext + o.lose * loseNext;
                    break;
                case TieRule::DefenderWins:
                    val = o.win * winNext + (o.lose + o.tie) * loseNext;
                    break;
                case TieRule::ProportionalReroll: {
                    const double denom = 1.0 - o.tie;
                    if (denom > 1e-12) {
                        val = (o.win * winNext + o.lose * loseNext) / denom;
                    } else {
                        val = 0.5;
                    }
                    break;
                }
            }
            dp[static_cast<size_t>(n)][static_cast<size_t>(m)] = val;
        }
    }

    const double result = dp[static_cast<size_t>(nA)][static_cast<size_t>(nB)];
    return damageByRemainingCoins ? result : std::clamp(result, 0.0, 1.0);
}

double EstimateClashWinRate(const SkillView& a, const SkillView& b, int spA, int spB, int levelDiff,
                            int modA, int modB, TieRule ties) {
    return EvaluateClash(a,b,spA,spB,levelDiff,modA,modB,ties,nullptr);
}

double EstimateClashDamage(const SkillView& a, const SkillView& b, const UnitView& ally, const UnitView& foe) {
    const int attack = ally.offenseLevel + a.skillLevelCorrection;
    const int n = std::min(int(a.coins.size()),kMaxDpCoins);
    std::vector<double> payoff(n+1);
    SkillView surviving = a;
    for (int i = n; i > 0; --i) {
        surviving.coins.resize(i);
        payoff[i] = EstimateSkillDamageProxy(surviving,ally.sp,attack - foe.defenseLevel);
    }
    return EvaluateClash(a,b,ally.sp,foe.sp,attack - foe.offenseLevel - b.skillLevelCorrection,
                         0,0,TieRule::BothCrack,&payoff);
}

double EstimateClashWinRate(const SkillView& skillA,
                            const SkillView& skillB,
                            const UnitView* unitA,
                            const UnitView* unitB,
                            int buffModA,
                            int buffModB,
                            TieRule tieRule) {
    const int spA = unitA ? unitA->sp : 0;
    const int spB = unitB ? unitB->sp : 0;
    const int lvlA = (unitA ? unitA->offenseLevel : 0) + skillA.skillLevelCorrection;
    const int lvlB = (unitB ? unitB->offenseLevel : 0) + skillB.skillLevelCorrection;
    const int levelDiff = lvlA - lvlB;
    return EstimateClashWinRate(skillA, skillB, spA, spB, levelDiff, buffModA, buffModB, tieRule);
}

double EstimateExpectedPower(const SkillView& skill, int sp, int bonusPower) noexcept {
    const double p = CoinHeadsProb(sp);
    double cur = static_cast<double>(skill.basePower);
    for (const auto& c : skill.coins) {
        switch (c.op) {
            case CoinOp::Add:
                cur += static_cast<double>(c.power) * p;
                break;
            case CoinOp::Sub:
                cur -= static_cast<double>(std::abs(c.power)) * p;
                break;
            case CoinOp::Mul:
                cur = cur * (1.0 - p) + (cur * static_cast<double>(c.power) / 100.0) * p;
                break;
        }
    }
    return cur + static_cast<double>(bonusPower);
}

double EstimateClashWinRateL0(const SkillView& skillA,
                              const SkillView& skillB,
                              int spA,
                              int spB,
                              int levelDiffA,
                              int buffModA,
                              int buffModB,
                              double sigma) noexcept {
    int lvlBonusA = 0;
    int lvlBonusB = 0;
    SplitOffenseLevelBonus(levelDiffA, 0, lvlBonusA, lvlBonusB);

    const double eA = EstimateExpectedPower(skillA, spA, lvlBonusA + buffModA);
    const double eB = EstimateExpectedPower(skillB, spB, lvlBonusB + buffModB);
    const double safeSigma = sigma > 0.01 ? sigma : 1.6;
    const double z = (eA - eB) / safeSigma;
    return 1.0 / (1.0 + std::exp(-z));
}

double EstimateSkillDamageProxy(const SkillView& skill, int sp, int levelDiff) noexcept {
    if (skill.defType == DefenseType::Guard || skill.defType == DefenseType::Evade) {
        return 0.0;
    }
    const double p = CoinHeadsProb(sp);
    const double levelMod = static_cast<double>(levelDiff) / 3.0;
    double cur = static_cast<double>(skill.basePower) + levelMod;
    if (skill.coins.empty()) {
        return std::max(1.0, cur);
    }
    double total = 0.0;
    for (const auto& c : skill.coins) {
        switch (c.op) {
            case CoinOp::Add:
                cur += static_cast<double>(c.power) * p;
                break;
            case CoinOp::Sub:
                cur -= static_cast<double>(std::abs(c.power)) * p;
                break;
            case CoinOp::Mul:
                cur = cur * (1.0 - p) + (cur * static_cast<double>(c.power) / 100.0) * p;
                break;
        }
        total += std::max(1.0, cur);
    }
    return total;
}

} // namespace smartp
