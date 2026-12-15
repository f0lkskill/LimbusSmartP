# SmartP 原生 DLL（0.9.0）

0.9.0 起 SmartP 的主链路在 `smartp.dll` 内完成：

```
addons/SmartP/
  addon_info.json
  scr.py                 # PaneLib / 面板 / 总开关 / 注入托管
  smartp.dll             # 发布产物（build_native.ps1 生成）
  native/
    smartp_main.cpp      # DllMain、watcher、P 钩子、tick、管线状态机
    smartp_snapshot.cpp  # 快照读取（snapshot.py 的 C++ 移植）
    smartp_writeback.cpp # PLAN 写回 + 指令槽 UI 同步
    smartp_engine.cpp    # 调 SmartPEngine.exe（临时文件 stdin + stdout 管道）
    smartp_wire.cpp      # Snapshot v1 JSON 编码 / plan.v1 解析
    smartp_native.h      # 与 scr.py 共享的 288 字节配置结构
    smartp_arena.h       # WarpPlugin_RunArena 薄封装
    smartp_log.h         # 日志出口（写入共享内存 message）
    build_native.ps1     # x64 MinGW 构建
    generated/           # buff 枚举表（由 Python 生成）
    third_party/minhook/ # MIT，P 键挂钩
    vendor/              # 玻璃窗决策核心（只用于编译 SmartPEngine.exe）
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
3. 游戏主线程 tick：
   - 安装 P 钩子（第一次）；
   - 判断指令阶段、启动后台快照；
   - 引擎/快照返回后写回并刷新指令槽 UI。
4. 快照/引擎 worker（同一线程）：
   - `WarpPlugin_ReadArenaAttach()` 让线程进入 il2cpp；
   - 用只读 Arena 构建快照（不占主线程渲染）；
   - `WarpPlugin_ReadArenaDetach()`；
   - `CreateProcessW` 调 `native/SmartPEngine.exe`，不碰游戏内存。
5. 写回/UI 同步仍在主线程，通过 `WarpPlugin_RunArena` 执行。

## 不可行动判定（唯一来源）

```
alive  = IsAliveOnBattleField()（缺失时回退 !IsDead()）
eroded = IsErodedThisTurn() || IsErodedOrPanicThisTurn()
         || IsErosion() || IsEgoErosion()
canAct = alive && !IsDead() && !IsBreak() && !IsPanic()
         && !eroded && !IsUncontrollable() && IsActionable()
```

侵蚀单位带 `EgoCorrosion` 关键字；守备技能受
`SinActionModel_Player.CheckEquipDefense()` 约束，`usable=false` 时只展示不写回。

## 构建

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File addons\SmartP\native\build_native.ps1 -O2
```

脚本会先运行 `tools/dev/gen_smartp_buff_table.py` 生成 buff 枚举表，再用
x64 MinGW 编译 DLL 和 MinHook，产物落到 `addons/SmartP/smartp.dll`。
`SmartPEngine.exe` 由 `native/build_engine.ps1` 单独构建，发布时随目录分发。
