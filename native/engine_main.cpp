// SmartP decision helper.
//
// 复用「玻璃窗」MIT 许可的 C++17 决策引擎（vendor/ 下原样收录），
// 只在外面套一层最小 I/O：从 stdin 读入 Snapshot v1 JSON，向 stdout 输出
// plan.v1 JSON。所有游戏读写仍由 WarpHook 通用原语负责，本进程不接触游戏内存。
//
// 用法:
//   SmartPEngine.exe [win|damage]        < snapshot.json > plan.json
//
// 退出码 0 表示成功；非 0 时 stdout 为空，诊断写在 stderr。

#include "smartp/decider.h"
#include "plan_wire.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace {

void DumpDebug(const char* name, const std::string& data) {
    const char* temp = std::getenv("TEMP");
    std::string path = std::string(temp ? temp : ".") + "\\" + name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (out)
        out.write(data.data(), (std::streamsize)data.size());
}

// 读取设置面板保存的 rules.json（顶层 { "ruleId": true/false }），
// 覆盖内置规则的默认开关。格式不合法时保持默认，不影响决策。
void ApplyRuleOverrides(smartp::ToggleState& state, const std::string& path) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        std::fprintf(stderr, "SmartPEngine: rules file not found: %s\n",
                     path.c_str());
        return;
    }
    std::string text;
    char buffer[4096];
    size_t got;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        text.append(buffer, got);
    }
    std::fclose(file);

    size_t metaCount = 0;
    const smartp::RuleMeta* metas = smartp::GetBuiltinRuleMetas(metaCount);
    if (!metas) {
        return;
    }
    size_t pos = 0;
    while (pos < text.size()) {
        if (text[pos] != '"') {
            ++pos;
            continue;
        }
        const size_t keyBegin = ++pos;
        while (pos < text.size() && text[pos] != '"') {
            ++pos;
        }
        if (pos >= text.size()) {
            break;
        }
        const std::string key = text.substr(keyBegin, pos - keyBegin);
        ++pos;
        while (pos < text.size() && text[pos] != ':') {
            ++pos;
        }
        if (pos >= text.size()) {
            break;
        }
        ++pos;
        while (pos < text.size() &&
               std::isspace(static_cast<unsigned char>(text[pos]))) {
            ++pos;
        }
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
        for (size_t i = 0; i < metaCount && i < smartp::kMaxRules; ++i) {
            if (key == metas[i].id) {
                state.enabled[i] = value;
                break;
            }
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    smartp::AutoSelectMode mode = smartp::AutoSelectMode::WinRate;
    std::string rulesPath;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--rules" && i + 1 < argc) {
            rulesPath = argv[++i];
        } else if (arg == "damage" || arg == "damage_max" ||
                   arg == "maxdamage") {
            mode = smartp::AutoSelectMode::MaxDamage;
        }
    }

    std::ios::sync_with_stdio(false);
    std::string text((std::istreambuf_iterator<char>(std::cin)),
                     std::istreambuf_iterator<char>());
    if (text.empty()) {
        std::fprintf(stderr, "SmartPEngine: empty snapshot on stdin\n");
        return 2;
    }
    DumpDebug("smartp_last_snapshot.json", text);

    smartp::Snapshot snap;
    std::string err;
    if (!smartp::DeserializeSnapshotJson(text, snap, &err)) {
        std::fprintf(stderr, "SmartPEngine: snapshot parse error: %s\n", err.c_str());
        return 3;
    }

    // 内置规则集的默认启用状态；与「智能P键」首次启动时一致。
    smartp::ToggleBus bus;
    bus.InitFromRegistry();
    smartp::ToggleState state = bus.GetSnapshot();
    if (!rulesPath.empty()) {
        ApplyRuleOverrides(state, rulesPath);
    }

    if (!state.AnyRuleOrCoreEnabled()) {
        // 没有可用规则时直接输出 NATIVE，交由游戏原版处理。
        std::string nativePlan = "{\"round\":" + std::to_string(snap.round) +
            ",\"native\":true,\"reason\":\"NO_RULES\",\"hits\":0,"
            "\"repairs\":0,\"demotions\":0,\"actions\":[],"
            "\"metrics\":[0,0,0,0,1,1],\"notes\":[]}\n";
        DumpDebug("smartp_last_plan.json", nativePlan);
        std::fwrite(nativePlan.data(), 1, nativePlan.size(), stdout);
        return 0;
    }

    const smartp::TurnPlan plan = smartp::DecideTurn(snap, state, mode);
    const std::string out = smartp::wire::EncodePlan(plan);
    DumpDebug("smartp_last_plan.json", out);
    std::fwrite(out.data(), 1, out.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
    return 0;
}
