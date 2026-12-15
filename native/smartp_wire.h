/* smartp_wire.h —— 快照 JSON 编码与 PLAN 解析。 */
#pragma once

#include <string>
#include <vector>

#include "smartp_snapshot.h"

namespace smartp {

struct PlanAction {
    int slot = -1;
    int kind = 0;
    int tier = 0;
    int index = -1;
    int skill = 0;
    int target = -1;
    bool defense = false;
    double win = 0.0;
    double net = 0.0;
    std::string rule;
    std::string reason;
};

struct Plan {
    int round = 0;
    bool native = false;
    std::string reason;
    int hits = 0;
    int repairs = 0;
    int demotions = 0;
    std::vector<PlanAction> actions;
};

/* 内部快照 -> 玻璃窗 Snapshot v1（与 engine.build_payload 一致）。 */
std::string BuildPayloadJson(const Snapshot &snap);

/* 解析 SmartPEngine 输出的 plan.v1；失败时 err 给出原因。 */
bool ParsePlanJson(const std::string &text, Plan &out, std::string &err);

}  // namespace smartp
