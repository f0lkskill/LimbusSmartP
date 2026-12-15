/* smartp_writeback.h —— PLAN 写回与指令槽 UI 同步。 */
#pragma once

#include <string>
#include <vector>

#include "smartp_arena.h"
#include "smartp_snapshot.h"
#include "smartp_wire.h"

namespace smartp {

struct WriteStats {
    int tried = 0;
    int applied = 0;
    int skipped = 0;
    int failed = 0;
    int native_count = 0;
    bool reveal = false;
    bool ui_synced = false;
    int recheck_failed = 0;
    std::vector<std::string> errors;
};

/* 把引擎 PLAN 写到游戏；必须由游戏主线程调用。 */
void ApplyPlan(Arena &arena, const Snapshot &snap, const Plan &plan,
               WriteStats &out, bool verbose);

}  // namespace smartp
