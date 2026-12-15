// SmartP v2 — External declarative JSON rule pack loader (ext_rule.v1.schema.json).
// Pure C++17 STL only (ZERO <windows.h>, ZERO third-party dependencies).
#pragma once

#include "smartp/rule_model.h"
#include "smartp/toggles.h"

#include <cstddef>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace smartp {

constexpr size_t kMaxExternalRuleFileBytes = 256u * 1024u;
constexpr size_t kMaxExternalRules = 64u;

struct ExternalRuleLoadDiagnostic {
    std::string file;
    std::string reason;
};

struct ExternalRuleSnapshot {
    // Immutable after construction; metas[i] pointers reference rules[i] strings.
    std::vector<RuleSpec> rules;
    std::vector<RuleMeta> metas;
    std::vector<ExternalRuleLoadDiagnostic> warnings;
};

// Parses and validates a single external JSON rule pack against ext_rule.v1.schema.json.
// Appends valid RuleSpec entries into outRules (bounded by maxTotalRules and deduplicated via seenIds).
// Malformed files or invalid rules emit diagnostics into outWarnings and are safely skipped.
bool ParseExternalRulePackJson(const std::string& jsonText,
                               const std::string& fileLabel,
                               std::vector<RuleSpec>& outRules,
                               std::set<std::string>& seenIds,
                               std::vector<ExternalRuleLoadDiagnostic>& outWarnings,
                               size_t maxTotalRules = kMaxExternalRules);

// Scans the provided directories in order (loading *.json files in ASCII filename ascending order),
// validates each pack with strict size/schema/isolation checks, and returns an immutable snapshot.
std::shared_ptr<const ExternalRuleSnapshot> LoadExternalRulePacks(
    const std::vector<std::wstring>& directories);

} // namespace smartp
