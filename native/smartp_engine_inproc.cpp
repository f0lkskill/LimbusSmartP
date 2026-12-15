/* 进程内决策实现（vendor 引擎）。
 *
 * 故意单独成一个 TU：这里只包含 vendor 的 smartp 头文件，不与插件自身的
 * smartp_snapshot.h 混用，两者虽然都叫 smartp::Snapshot，但布局不同。
 * 输入输出都走 JSON 字符串，跨 TU 不传递任何结构体。
 */
#include "smartp_engine_inproc.h"

#include "plan_wire.h"
#include "smartp/decider.h"
#include "smartp/snapshot.h"
#include "smartp/toggles.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace smartp {
namespace {

void ApplyRuleOverridesFile(ToggleState &state, const std::wstring &path) {
    if (path.empty())
        return;
    FILE *file = _wfopen(path.c_str(), L"rb");
    if (!file)
        return;
    std::string text;
    char buffer[4096];
    size_t got;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0)
        text.append(buffer, got);
    std::fclose(file);

    size_t metaCount = 0;
    const RuleMeta *metas = GetBuiltinRuleMetas(metaCount);
    if (!metas)
        return;
    size_t pos = 0;
    while (pos < text.size()) {
        if (text[pos] != '"') {
            ++pos;
            continue;
        }
        const size_t keyBegin = ++pos;
        while (pos < text.size() && text[pos] != '"')
            ++pos;
        if (pos >= text.size())
            break;
        const std::string key = text.substr(keyBegin, pos - keyBegin);
        ++pos;
        while (pos < text.size() && text[pos] != ':')
            ++pos;
        if (pos >= text.size())
            break;
        ++pos;
        while (pos < text.size() &&
               std::isspace(static_cast<unsigned char>(text[pos])))
            ++pos;
        bool value = false;
        if (text.compare(pos, 4, "true") == 0) {
            value = true;
            pos += 4;
        } else if (text.compare(pos, 5, "false") == 0) {
            value = false;
            pos += 5;
        } else {
            continue;
        }
        for (size_t i = 0; i < metaCount && i < kMaxRules; ++i) {
            if (key == metas[i].id) {
                state.enabled[i] = value;
                break;
            }
        }
    }
}

void SetWeightEnv(const char *name, double value) {
    if (!(value > 0.0) || value > 100.0)
        return;
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    _putenv_s(name, buffer);
}

}  // namespace

bool DecideInline(const std::string &snapshot_json,
                  const std::wstring &rules_path, double index_weight,
                  double marked_weight, std::string &plan_json,
                  std::string &error) {
    plan_json.clear();
    error.clear();
    if (snapshot_json.empty()) {
        error = "empty snapshot";
        return false;
    }

    Snapshot snap;
    std::string parse_error;
    if (!DeserializeSnapshotJson(snapshot_json, snap, &parse_error)) {
        error = "snapshot parse: " + parse_error;
        return false;
    }

    SetWeightEnv("SMARTP_INDEX_TARGET_WEIGHT", index_weight);
    SetWeightEnv("SMARTP_MARKED_SKILL_WEIGHT", marked_weight);

    ToggleBus bus;
    bus.InitFromRegistry();
    ToggleState state = bus.GetSnapshot();
    ApplyRuleOverridesFile(state, rules_path);

    if (!state.AnyRuleOrCoreEnabled()) {
        plan_json = "{\"round\":" + std::to_string(snap.round) +
                    ",\"native\":true,\"reason\":\"NO_RULES\",\"hits\":0,"
                    "\"repairs\":0,\"demotions\":0,\"actions\":[],"
                    "\"metrics\":[0,0,0,0,1,1],\"notes\":[]}";
        return true;
    }

    const TurnPlan plan = DecideTurn(snap, state, AutoSelectMode::WinRate);
    plan_json = wire::EncodePlan(plan);
    return !plan_json.empty();
}

}  // namespace smartp
