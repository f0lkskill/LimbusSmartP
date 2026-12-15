/* smartp_engine.h —— 调用外部 SmartPEngine.exe（决策核心不编进 DLL）。 */
#pragma once

#include <string>

#include "smartp_wire.h"

namespace smartp {

struct EngineOutcome {
    bool ok = false;
    Plan plan;
    std::string error;
};

/* 同步执行一次决策。只应在工作线程调用：会阻塞最多 timeout_ms。
 * payload 是 Snapshot v1 JSON；rules_path 为空表示不传 --rules。 */
EngineOutcome RunEngine(const std::wstring &engine_path,
                        const std::wstring &rules_path,
                        const std::string &payload, double index_weight,
                        double marked_weight, int timeout_ms = 8000);

}  // namespace smartp
