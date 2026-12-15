// SmartP v2 — Clean-room MIT C++17 shared toggle contracts & thread-safe bus.
// Pure C++17 STL only (ZERO <windows.h>, ZERO game memory access).
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace smartp {

enum class RuleGroup : uint8_t {
    Core = 0,
    General = 1,
    Team = 2,
    Identity = 3
};

enum class RuleEffectKind : uint8_t {
    Branch = 0,
    Force = 1,
    Forbid = 2,
    Param = 3
};

struct RuleMeta {
    const char* id = "";
    const char* displayNameUtf8 = "";
    const char* summaryUtf8 = "";
    const char* dependencyUtf8 = "";
    RuleGroup group = RuleGroup::Core;
    RuleEffectKind effectKind = RuleEffectKind::Branch;
    bool defaultEnabled = false;
};

constexpr size_t kMaxRules = 128;
constexpr size_t kMaxDegradedReasonBytes = 64;
constexpr size_t kMaxLastStatusBytes = 128;

inline const char* RuleGroupNameUtf8(RuleGroup g) noexcept {
    switch (g) {
        case RuleGroup::Core:     return u8"核心";
        case RuleGroup::General:  return u8"通用";
        case RuleGroup::Team:     return u8"体系";
        case RuleGroup::Identity: return u8"人格";
        default:                  return u8"未知";
    }
}

inline const char* RuleGroupKey(RuleGroup g) noexcept {
    switch (g) {
        case RuleGroup::Core:     return "core";
        case RuleGroup::General:  return "general";
        case RuleGroup::Team:     return "team";
        case RuleGroup::Identity: return "identity";
        default:                  return "unknown";
    }
}

inline const char* RuleEffectKindName(RuleEffectKind k) noexcept {
    switch (k) {
        case RuleEffectKind::Branch: return "Branch";
        case RuleEffectKind::Force:  return "Force";
        case RuleEffectKind::Forbid: return "Forbid";
        case RuleEffectKind::Param:  return "Param";
        default:                     return "Unknown";
    }
}

// Provided by src/rules/builtin_rules.cpp (backed by generated/builtin_rules.hpp).
const RuleMeta* GetBuiltinRuleMetas(size_t& outCount) noexcept;
size_t GetBuiltinRuleCount() noexcept;
const RuleMeta* GetBuiltinRuleMeta(size_t idx) noexcept;
int FindBuiltinRuleIndex(const char* id) noexcept;
int FindActiveRuleIndex(const char* id) noexcept;

inline void CopyCStringTrunc(char* dst, size_t dstSize, const char* src) noexcept {
    if (!dst || dstSize == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    while (i + 1 < dstSize && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

struct ToggleState {
    bool masterEnabled = true;
    bool protectCountsFirst = false;
    bool indexYiGuardFirst = false;
    bool indexDonGuardFirst = false;
    bool dingEgoFinisher = true;
    bool dingEgoRefill = false;
    bool autoPressP = false;
    bool soloForceEnable = false;
    bool soloRound1Evade = true;
    bool enabled[kMaxRules] = {};
    bool degraded[kMaxRules] = {};
    char degradedReason[kMaxRules][kMaxDegradedReasonBytes] = {};
    size_t ruleCount = 0;

    bool AnyRuleOrCoreEnabled() const noexcept {
        const size_t n = ruleCount <= kMaxRules ? ruleCount : kMaxRules;
        for (size_t i = 0; i < n; ++i) {
            if (enabled[i]) return true;
        }
        return false;
    }

    int FindIndex(const char* id) const noexcept {
        if (!id || id[0] == '\0') return -1;
        const int idx = FindActiveRuleIndex(id);
        if (idx < 0) return -1;
        if (ruleCount > 0 && static_cast<size_t>(idx) >= ruleCount) return -1;
        return idx;
    }

    bool IsEnabled(size_t idx) const noexcept {
        return idx < ruleCount && idx < kMaxRules && enabled[idx];
    }

    bool IsEnabled(const char* id) const noexcept {
        const int idx = FindIndex(id);
        return idx >= 0 && IsEnabled(static_cast<size_t>(idx));
    }

    bool IsEffective(size_t idx) const noexcept {
        return masterEnabled && idx < ruleCount && idx < kMaxRules &&
               enabled[idx] && !degraded[idx];
    }

    bool IsEffective(const char* id) const noexcept {
        const int idx = FindIndex(id);
        return idx >= 0 && IsEffective(static_cast<size_t>(idx));
    }

    void SetDegraded(size_t idx, bool isDegraded, const char* reason = nullptr) noexcept {
        if (idx >= kMaxRules) return;
        degraded[idx] = isDegraded;
        if (isDegraded && reason) {
            CopyCStringTrunc(degradedReason[idx], kMaxDegradedReasonBytes, reason);
        } else {
            degradedReason[idx][0] = '\0';
        }
    }

    void ClearDegraded() noexcept {
        for (size_t i = 0; i < kMaxRules; ++i) {
            degraded[i] = false;
            degradedReason[i][0] = '\0';
        }
    }

    void DisableAllForNative() noexcept {
        masterEnabled = false;
        for (size_t i = 0; i < kMaxRules; ++i) {
            enabled[i] = false;
        }
    }

    void ResetPriorityDefaults() noexcept {
        protectCountsFirst = false;
        indexYiGuardFirst = false;
        indexDonGuardFirst = false;
        dingEgoFinisher = true;
        dingEgoRefill = false;
        autoPressP = false;
        soloForceEnable = false;
        soloRound1Evade = true;
    }

    void ResetDefaults() noexcept {
        masterEnabled = true;
        ResetPriorityDefaults();
        for (size_t i = 0; i < kMaxRules; ++i) {
            enabled[i] = false;
            degraded[i] = false;
            degradedReason[i][0] = '\0';
        }
        size_t count = 0;
        const RuleMeta* metas = GetBuiltinRuleMetas(count);
        if (!metas) {
            ruleCount = 0;
            return;
        }
        if (count > kMaxRules) count = kMaxRules;
        ruleCount = count;
        for (size_t i = 0; i < count; ++i) {
            enabled[i] = metas[i].defaultEnabled;
        }
    }
};

struct RuntimeStats {
    uint64_t resolvedCount = 0;
    uint64_t ruleHitCount = 0;
    uint64_t missCount = 0;
    uint64_t fallbackNativeCount = 0;
    uint64_t overrideCount = 0;
    bool selfCheckOk = false;
    bool hooksInstalled = false;
    bool inBattle = false;
    char lastStatusUtf8[kMaxLastStatusBytes] = {};
};

class ToggleBus {
public:
    using ChangeCallback = std::function<void(const ToggleState&)>;

    ToggleBus() = default;
    ToggleBus(const ToggleBus&) = delete;
    ToggleBus& operator=(const ToggleBus&) = delete;

    void InitFromRegistry() {
        size_t count = 0;
        const RuleMeta* metas = GetBuiltinRuleMetas(count);
        InitFromMetas(metas, count);
    }

    void InitFromMetas(const RuleMeta* metas, size_t count) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (count > kMaxRules) count = kMaxRules;
        state_ = ToggleState{};
        state_.masterEnabled = true;
        state_.ruleCount = count;
        metaCount_ = count;
        metaOwner_.reset();
        for (size_t i = 0; i < count; ++i) {
            metas_[i] = metas[i];
            state_.enabled[i] = metas[i].defaultEnabled;
            state_.degraded[i] = false;
            state_.degradedReason[i][0] = '\0';
        }
        metaGeneration_.fetch_add(1, std::memory_order_release);
        generation_.fetch_add(1, std::memory_order_release);
    }

    void ReplaceMetas(const RuleMeta* metas,
                      size_t count,
                      std::shared_ptr<const void> owner,
                      const ToggleState& nextState,
                      bool notify = false) {
        ToggleState snap;
        std::vector<ChangeCallback> cbs;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (count > kMaxRules) count = kMaxRules;
            metaCount_ = count;
            metaOwner_ = std::move(owner);
            for (size_t i = 0; i < count; ++i) {
                metas_[i] = metas[i];
            }
            for (size_t i = count; i < kMaxRules; ++i) {
                metas_[i] = RuleMeta{};
            }
            state_ = nextState;
            state_.ruleCount = count;
            for (size_t i = count; i < kMaxRules; ++i) {
                state_.enabled[i] = false;
                state_.degraded[i] = false;
                state_.degradedReason[i][0] = '\0';
            }
            metaGeneration_.fetch_add(1, std::memory_order_release);
            generation_.fetch_add(1, std::memory_order_release);
            if (notify) {
                snap = state_;
                cbs = CollectCallbacksLocked();
            }
        }
        if (notify) InvokeCallbacks(cbs, snap);
    }

    std::pair<std::vector<RuleMeta>, std::shared_ptr<const void>> CopyRuleMetasWithOwner() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return {std::vector<RuleMeta>(metas_.begin(), metas_.begin() + metaCount_), metaOwner_};
    }

    uint64_t MetaGeneration() const noexcept {
        return metaGeneration_.load(std::memory_order_acquire);
    }

    ToggleState GetSnapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

    size_t RuleCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return metaCount_;
    }

    RuleMeta GetRuleMeta(size_t idx) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (idx < metaCount_) return metas_[idx];
        return RuleMeta{};
    }

    std::vector<RuleMeta> CopyRuleMetas() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::vector<RuleMeta>(metas_.begin(), metas_.begin() + metaCount_);
    }

    int FindRuleIndex(const char* id) const {
        if (!id || id[0] == '\0') return -1;
        std::lock_guard<std::mutex> lock(mutex_);
        for (size_t i = 0; i < metaCount_; ++i) {
            if (metas_[i].id && std::strcmp(metas_[i].id, id) == 0) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void ApplyState(const ToggleState& loaded, bool notify = false) {
        ToggleState snap;
        std::vector<ChangeCallback> cbs;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            state_.masterEnabled = loaded.masterEnabled;
            state_.protectCountsFirst = loaded.protectCountsFirst;
            state_.indexYiGuardFirst = loaded.indexYiGuardFirst;
            state_.indexDonGuardFirst = loaded.indexDonGuardFirst;
            state_.dingEgoFinisher = loaded.dingEgoFinisher;
            state_.dingEgoRefill = loaded.dingEgoRefill;
            state_.autoPressP = loaded.autoPressP;
            state_.soloForceEnable = loaded.soloForceEnable;
            state_.soloRound1Evade = loaded.soloRound1Evade;
            const size_t n = state_.ruleCount <= kMaxRules ? state_.ruleCount : kMaxRules;
            for (size_t i = 0; i < n; ++i) {
                state_.enabled[i] = loaded.enabled[i];
            }
            generation_.fetch_add(1, std::memory_order_release);
            if (notify) {
                snap = state_;
                cbs = CollectCallbacksLocked();
            }
        }
        if (notify) InvokeCallbacks(cbs, snap);
    }

    void SetMaster(bool enabled) {
        ToggleState snap;
        std::vector<ChangeCallback> cbs;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_.masterEnabled == enabled) return;
            state_.masterEnabled = enabled;
            generation_.fetch_add(1, std::memory_order_release);
            snap = state_;
            cbs = CollectCallbacksLocked();
        }
        InvokeCallbacks(cbs, snap);
    }

    void SetPriority(bool ToggleState::* field, bool rightChoice) {
        ToggleState snap;
        std::vector<ChangeCallback> cbs;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_.*field == rightChoice) return;
            state_.*field = rightChoice;
            generation_.fetch_add(1, std::memory_order_release);
            snap = state_;
            cbs = CollectCallbacksLocked();
        }
        InvokeCallbacks(cbs, snap);
    }

    void SetRuleEnabled(size_t idx, bool enabled) {
        ToggleState snap;
        std::vector<ChangeCallback> cbs;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (idx >= state_.ruleCount || idx >= kMaxRules) return;
            if (state_.enabled[idx] == enabled) return;
            state_.enabled[idx] = enabled;
            generation_.fetch_add(1, std::memory_order_release);
            snap = state_;
            cbs = CollectCallbacksLocked();
        }
        InvokeCallbacks(cbs, snap);
    }

    bool SetRuleEnabledById(const char* id, bool enabled) {
        const int idx = FindRuleIndex(id);
        if (idx < 0) return false;
        SetRuleEnabled(static_cast<size_t>(idx), enabled);
        return true;
    }

    void DisableAll() {
        ToggleState snap;
        std::vector<ChangeCallback> cbs;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            state_.DisableAllForNative();
            generation_.fetch_add(1, std::memory_order_release);
            snap = state_;
            cbs = CollectCallbacksLocked();
        }
        InvokeCallbacks(cbs, snap);
    }

    void ResetDefaults() {
        ToggleState snap;
        std::vector<ChangeCallback> cbs;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            state_.masterEnabled = true;
            state_.ResetPriorityDefaults();
            for (size_t i = 0; i < metaCount_ && i < kMaxRules; ++i) {
                state_.enabled[i] = metas_[i].defaultEnabled;
            }
            generation_.fetch_add(1, std::memory_order_release);
            snap = state_;
            cbs = CollectCallbacksLocked();
        }
        InvokeCallbacks(cbs, snap);
    }

    void SetDegraded(size_t idx, bool isDegraded, const char* reason = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (idx >= state_.ruleCount || idx >= kMaxRules) return;
        const bool sameFlag = (state_.degraded[idx] == isDegraded);
        const char* effectiveReason = (isDegraded && reason) ? reason : "";
        const bool sameReason = (std::strncmp(state_.degradedReason[idx], effectiveReason, kMaxDegradedReasonBytes - 1) == 0);
        if (sameFlag && sameReason) return;
        state_.SetDegraded(idx, isDegraded, reason);
        generation_.fetch_add(1, std::memory_order_release);
    }

    void ApplyDegradedFromState(const ToggleState& src) {
        std::lock_guard<std::mutex> lock(mutex_);
        bool changed = false;
        const size_t n = state_.ruleCount <= kMaxRules ? state_.ruleCount : kMaxRules;
        for (size_t i = 0; i < n; ++i) {
            if (state_.degraded[i] != src.degraded[i] ||
                std::strncmp(state_.degradedReason[i], src.degradedReason[i], kMaxDegradedReasonBytes) != 0) {
                state_.degraded[i] = src.degraded[i];
                CopyCStringTrunc(state_.degradedReason[i], kMaxDegradedReasonBytes, src.degradedReason[i]);
                changed = true;
            }
        }
        if (changed) {
            generation_.fetch_add(1, std::memory_order_release);
        }
    }

    void UpdateStats(const RuntimeStats& stats) {
        std::lock_guard<std::mutex> lock(mutex_);
        stats_ = stats;
        generation_.fetch_add(1, std::memory_order_release);
    }

    void AddDecisionStats(uint64_t resolvedDelta,
                          uint64_t ruleHitDelta,
                          uint64_t missDelta,
                          uint64_t fallbackNativeDelta,
                          uint64_t overrideDelta = 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        stats_.resolvedCount += resolvedDelta;
        stats_.ruleHitCount += ruleHitDelta;
        stats_.missCount += missDelta;
        stats_.fallbackNativeCount += fallbackNativeDelta;
        stats_.overrideCount += overrideDelta;
        generation_.fetch_add(1, std::memory_order_release);
    }

    void SetLastStatus(const char* utf8) {
        std::lock_guard<std::mutex> lock(mutex_);
        const char* incoming = utf8 ? utf8 : "";
        if (std::strncmp(stats_.lastStatusUtf8, incoming, kMaxLastStatusBytes - 1) == 0) {
            return;
        }
        CopyCStringTrunc(stats_.lastStatusUtf8, kMaxLastStatusBytes, incoming);
        generation_.fetch_add(1, std::memory_order_release);
    }

    void SetRuntimeFlags(bool selfCheckOk,
                         bool hooksInstalled,
                         bool inBattle,
                         const char* lastStatusUtf8 = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool sameFlags = (stats_.selfCheckOk == selfCheckOk &&
                                stats_.hooksInstalled == hooksInstalled &&
                                stats_.inBattle == inBattle);
        const bool sameStatus =
            (!lastStatusUtf8 ||
             std::strncmp(stats_.lastStatusUtf8, lastStatusUtf8, kMaxLastStatusBytes - 1) == 0);
        if (sameFlags && sameStatus) {
            return;
        }
        stats_.selfCheckOk = selfCheckOk;
        stats_.hooksInstalled = hooksInstalled;
        stats_.inBattle = inBattle;
        if (lastStatusUtf8) {
            CopyCStringTrunc(stats_.lastStatusUtf8, kMaxLastStatusBytes, lastStatusUtf8);
        }
        generation_.fetch_add(1, std::memory_order_release);
    }

    RuntimeStats GetStats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

    uint64_t Generation() const noexcept {
        return generation_.load(std::memory_order_acquire);
    }

    size_t AddChangeCallback(ChangeCallback cb) {
        if (!cb) return 0;
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t token = ++nextCallbackToken_;
        callbacks_.push_back({token, std::move(cb)});
        return token;
    }

    void RemoveChangeCallback(size_t token) {
        if (token == 0) return;
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = callbacks_.begin(); it != callbacks_.end(); ++it) {
            if (it->first == token) {
                callbacks_.erase(it);
                return;
            }
        }
    }

    void ClearChangeCallbacks() {
        std::lock_guard<std::mutex> lock(mutex_);
        callbacks_.clear();
    }

private:
    std::vector<ChangeCallback> CollectCallbacksLocked() const {
        std::vector<ChangeCallback> out;
        out.reserve(callbacks_.size());
        for (const auto& kv : callbacks_) {
            if (kv.second) out.push_back(kv.second);
        }
        return out;
    }

    static void InvokeCallbacks(const std::vector<ChangeCallback>& cbs, const ToggleState& snap) {
        for (const auto& cb : cbs) {
            cb(snap);
        }
    }

    mutable std::mutex mutex_;
    ToggleState state_;
    RuntimeStats stats_;
    std::array<RuleMeta, kMaxRules> metas_{};
    size_t metaCount_ = 0;
    std::shared_ptr<const void> metaOwner_;
    std::atomic<uint64_t> metaGeneration_{0};
    std::atomic<uint64_t> generation_{0};
    size_t nextCallbackToken_ = 0;
    std::vector<std::pair<size_t, ChangeCallback>> callbacks_;
};

} // namespace smartp
