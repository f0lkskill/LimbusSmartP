# 智能P键

在战斗指令阶段按 P，自动替你选好每个角色的技能和目标。基于
[WarpHook](../WarpHook) 通用对象操作层：WarpHook 只提供通用原语（对象 / 容器 /
方法调用 / Arena），**不含任何战斗或场景语义**，所有战斗逻辑都在这层。

0.9.0 起主链路全部在 `smartp.dll` 内：

```
scr.py              入口：总开关、PaneLib / 面板、注入托管（不参与每次按 P）
smartp/             Python 侧模块
  panel.py          设置面板与本地 HTTP 服务
  rules.py          规则开关持久化
  settings.py       权重 / 自动战斗设置
  engine.py         SmartPEngine.exe 的 Python 调用封装（旧路径，备用）
  snapshot.py       快照的 Python 对照实现（旧路径，备用）
  writeback.py      写回的 Python 对照实现（旧路径，备用）
  bindings.py       WarpHook 句柄封装（旧路径，备用）
  buff_keywords.py  buff 枚举表（生成 C++ 表的数据源）
smartp.dll          P 键拦截 + 快照 + 写回 + 指令槽 UI 同步
native/             C/C++ 源码（随插件分发），见 native/NATIVE.md
native/SmartPEngine.exe
                    纯计算决策核心（玻璃窗 MIT），DLL 通过 JSON 调用
ui/                 设置面板页面与窗口启动脚本
```

Python 侧的 `snapshot.py` / `engine.py` / `writeback.py` 只作为移植对照和回归
测试用，运行期不再调用；实际快照/决策/写回都在 `smartp.dll` 内。

## 依赖

- WarpHook **>= 1.0.23**：提供原生插件 ABI、Arena 字段/方法缓存与后台只读 Arena
  （`WarpPlugin_RegisterTick` / `WarpPlugin_RunArena` / `WarpPlugin_MethodPointer`）。
- PaneLib：提供总开关与面板入口。
- `native/SmartPEngine.exe`：由 `native/engine_main.cpp` + `native/vendor/`（玻璃窗 MIT
  决策核心，保留其 LICENSE）编译。`native/build_engine.ps1` 重新构建。
- `smartp.dll`：`native/build_native.ps1` 构建，MinHook 已随 `native/third_party` 分发。

## 开关与面板

- 运行时状态：`state.json`（`{"enabled": true}`）。
- 设置面板：资源页 ▶ 运行按钮或托盘右键「智能P键设置」。
- 规则开关保存在 `rules.json`，引擎通过 `SmartPEngine.exe --rules <path>` 读取。

## 行为

- **拦截原版 P**：`smartp.dll` 用 MinHook 挂
  `SinManager.AutoTargetManager.SelectByWinRate`；总开关开启时不调用原函数，
  由 SmartP 完全接管，关闭时放行原版。
- **每次按 P 都重算**：DLL 的 detour 只记一次待处理标记，下一次主线程 tick
  重新读快照并决策，不做回合去重。
- **自动战斗**：设置里的「自动战斗」由 DLL 在回合开始时自动触发一次，
  成功后向游戏窗口发送回车。
- **完全填充**：引擎返回 `kind=0` 的空槽由本插件补第一个可用攻击（无攻击则守备），
  保证回合可以正常开始。
- **混乱/僵直/死亡（break）不填技能**：这类槽位保持原样，不强行选择。
- **不可行动判定按玻璃窗 v2.2 对齐**：除死亡/混乱/恐慌外，还读取
  `IsAliveOnBattleField`、`IsErodedThisTurn` / `IsErodedOrPanicThisTurn` /
  `IsErosion` / `IsEgoErosion`、`IsUncontrollable` 和游戏自己的
  `IsActionable`。任一命中都视为不可行动：引擎不替它出招，写回也不碰它的槽位，
  侵蚀单位会带上 `EgoCorrosion` 关键字。
- **侵蚀时关闭守备**：单位处于侵蚀状态（`Erosion` / `EgoErosion`）或不可行动时，
  守备技能仍然展示但 `usable=false`，避免写回一个游戏不允许的守备。原版
  `CheckEquipDefense()` 返回值不稳定且每个槽位都要一次 INVOKE，已不再调用，
  快照默认允许守备，真正写回时还会再做一次可行动校验。
- 写回顺序：先守备、后攻击（与玻璃窗一致）。
- 守备：`DeSelectSin` -> `EquipDefenseSin`（未装备时）-> 读 `currentSinList[0]` -> `SelectSin`。
- 攻击：`DeSelectSin` -> 必要时 `UnEquipDefenseSin` -> `SelectSin`。
- 写回只处理真正有差异的槽位：快照已带当前选招，已选对/已装备的槽直接跳过，
  不再为每个槽额外读一次 `ActionInfo`。
- 写回后只为改动过的槽刷新指令槽 UI（等价玻璃窗 `SyncOperationSlotUI`）。因为
  `NewOperationController._sinActionSlotList` 跨命令会重排，改为在一条 Arena 命令内
  读取全部 UI 槽、按 action 指针匹配出改动槽，再用各自的 action 调 `SetData`；
  空槽由守卫句柄跳过。回读校验也只查本次改写的槽位。
- 快照按单位指针缓存战斗内不变的数据（技能池、关键词、等级等），每回合只校验
  `instance_id`；Arena 每次往返最多处理 3 个 action，buff 只按实际数量展开。

## 安全

- hook 挂不上时自动降级：不接管，按 P 走原版。
- 快照读取有多层校验（槽数量、owner、单位 id、技能 id 上限），失败即放弃本次接管。
- 写回失败会记录原因；失败槽允许再次按 P 重试。

## 已验证（实机）

- 按 P 后原版不再执行，SmartP 全量选招，UI 与日志一致。
- 守备写回后 UI 立即显示防御图标，回合可正常开始。
- break 角色槽位保持空，不会被填充。
- 每次按 P 都重新决策。

## 已知限制

- 只拦截普通 P（`SelectByWinRate`）；原版另一个模式 `SelectByMaxDmg` 未接管。
- E.G.O 技能不参与自动选择。
- 关闭总开关不会撤销本次已经写入的选择。
