/* 进程内决策接口。
 *
 * 与 SmartPEngine.exe 使用同一套 vendor 决策核心，但直接在当前进程内计算：
 * 每回合启动一个外部进程会把游戏主线程卡住几百毫秒，表现为渲染卡顿。
 * 本文件只做「Snapshot v1 JSON -> plan.v1 JSON」，不接触游戏内存。
 */
#pragma once

#include <string>

namespace smartp {

bool DecideInline(const std::string &snapshot_json,
                  const std::wstring &rules_path, double index_weight,
                  double marked_weight, std::string &plan_json,
                  std::string &error);

}  // namespace smartp
