# SmartP 原生 DLL（0.9.0）

0.9.0 起 SmartP 的主链路在 `smartp.dll` 内完成：

```
插件根目录/
  addon_info.json
  scr.py                 # 入口：PaneLib / 面板 / 总开关 / 注入托管
  smartp/                # Python 模块（面板、规则、设置、旧路径对照实现）
  ui/                    # 设置面板页面与窗口启动脚本
  smartp.dll             # 发布产物（build_native.ps1 生成）
  native/
    smartp_main.cpp      # DllMain、watcher、P 钩子、tick、管线状态机
    smartp_snapshot.cpp  # 快照读取（snapshot.py 的 C++ 移植）
    smartp_writeback.cpp # PLAN 写回 + 指令槽 UI 同步
    smartp_engine.cpp    # 调 SmartPEngine.exe（临时文件 stdin + stdout 管道）
    smartp_engine_inproc.cpp # 进程内决策核心（避免每回合起进程）
    smartp_wire.cpp      # Snapshot v1 JSON 编码 / plan.v1 解析
    smartp_native.h      # 与 scr.py 共享的 288 字节配置结构
    smartp_arena.h       # WarpPlugin_RunArena 薄封装
    smartp_log.h         # 日志出口（写入共享内存 message）
    build_native.ps1     # x64 MinGW 构建
    generated/           # buff 枚举表（由 Python 生成）
    third_party/minhook/ # MIT，P 键挂钩
    third_party/warphook/include/
                         # WarpHook 原生插件 ABI 头（固定副本）
    vendor/              # 玻璃窗决策核心（编译进 DLL / SmartPEngine.exe）
    SmartPEngine.exe
```

## 依赖的 WarpHook 能力（1.0.23 / native API v1）

- `WarpPlugin_RegisterTick(fn)`：游戏主线程每帧回调。快照、写回、UI 同步都在这里。
- `WarpPlugin_RunArena(recs, count, handles, failed)`：在宿主内执行一串
  本地句柄 Arena 记录。字段/方法解析仍由 WarpHook 完成，插件不重复解析
  il2cpp 导出名，也不跨进程传裸指针。
- `WarpPlugin_MethodPointer("SinManager.AutoTargetManager",
  "SelectByWinRate", 0)`：拿原版 P 键入口，`smartp.dll` 用自己的 MinHook
  挂 detour。总开关关闭时调用原函数，开启时拦截并触发接管。

## 线程模型

1. `DllMain(PROCESS_ATTACH)` 只创建 watcher 线程。
2. watcher：找 `WarpHost_*.dll` → 绑定导出 → 打开共享内存 →
   等 `HostReady` → 注册 tick。
3. 游戏主线程 tick：安装并检查 P 钩子；总开关、自动战斗等状态同步。
4. 按 P 的钩子回调在同一主线程内同步完成：
   - Arena 读快照（单位静态数据跨回合缓存，技能详情按 skill id 缓存）；
   - 进程内决策核心直接算 PLAN，不启动外部进程；
   - Arena 写回有差异的槽位，只刷新改动过的指令槽 UI，再回读校验。
   - 全程不跨帧，避免写回踩到失效对象。
5. `native/SmartPEngine.exe` 仅作为独立调试/对照工具保留，DLL 正常路径不调用。

## 不可行动判定（唯一来源）

```
alive  = IsAliveOnBattleField()（缺失时回退 !IsDead()）
eroded = IsErodedThisTurn() || IsErodedOrPanicThisTurn()
         || IsErosion() || IsEgoErosion()
canAct = alive && !IsDead() && !IsBreak() && !IsPanic()
         && !eroded && !IsUncontrollable() && IsActionable()
```

侵蚀单位带 `EgoCorrosion` 关键字。原版 `CheckEquipDefense()` 返回值不稳定且每槽
都要一次 INVOKE，已不再调用；快照默认允许守备，`usable` 由侵蚀/可行动状态决定，
真正写回时 `ApplyPlan` 还会再校验。

## 构建

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File addons\SmartP\native\build_native.ps1 -O2
```

脚本会先运行 `tools/dev/gen_smartp_buff_table.py` 生成 buff 枚举表，再用
x64 MinGW 编译 DLL 和 MinHook，产物落到 `addons/SmartP/smartp.dll`。
`SmartPEngine.exe` 由 `native/build_engine.ps1` 单独构建，发布时随目录分发。
