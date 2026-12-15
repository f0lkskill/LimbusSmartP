/* smartp_main.cpp —— SmartP 原生闭环。
 *
 * 职责：P 键拦截、指令阶段检测、快照、调用 SmartPEngine.exe、写回、UI 同步。
 * WarpHook 只提供三样通用原语：主线程 tick、方法指针、本地句柄 Arena；
 * 所有战斗语义都在这里。
 *
 * 线程模型：
 *   - 游戏主线程（WarpPlugin tick）：Arena 读写、写回、UI 同步；
 *   - watcher：等宿主就绪、装 P 钩子、注册 tick；
 *   - engine worker：只跑 SmartPEngine.exe（纯计算，不碰游戏内存）。
 */
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include "MinHook.h"
#include "warp_plugin_api.h"

#include "smartp_arena.h"
#include "smartp_engine.h"
#include "smartp_engine_inproc.h"
#include "smartp_overlay.h"
#include "smartp_log.h"
#include "smartp_native.h"
#include "smartp_snapshot.h"
#include "smartp_wire.h"
#include "smartp_writeback.h"

namespace {

constexpr wchar_t kMapName[] = L"Local\\SmartP_Plugin";

HMODULE g_hinst = nullptr;
HANDLE g_map = nullptr;
SmartPConfig *g_cfg = nullptr;
HANDLE g_stop_event = nullptr;

struct HostApi {
    HMODULE module = nullptr;
    int (*api_version)() = nullptr;
    int (*host_ready)() = nullptr;
    void *(*method_pointer)(const char *, const char *, int) = nullptr;
    int (*register_tick)(WarpPluginTickFn) = nullptr;
    int (*unregister_tick)(WarpPluginTickFn) = nullptr;
    int (*run_arena)(const WarpPluginArenaRec *, int, uint64_t *, int *) = nullptr;
    int (*read_attach)(void) = nullptr;
    void (*read_detach)(void) = nullptr;
    int (*run_arena_read)(const WarpPluginArenaRec *, int, uint64_t *,
                          int *) = nullptr;
};

HostApi g_api;
bool g_tick_registered = false;
bool g_hook_installed = false;
bool g_hook_error_logged = false;
wchar_t g_dir[MAX_PATH] = {0};
wchar_t g_engine_path[MAX_PATH] = {0};
wchar_t g_rules_path[MAX_PATH] = {0};

typedef void(__fastcall *SelectByWinRateFn)(void *self, void *method_info);
/* 两个入口都要挂钩:
 *   SinManager.AutoSelectByWinRate      —— 游戏里 P 键真正调用的入口;
 *   SinManager.AutoTargetManager.SelectByWinRate —— 入口内部的选目标实现,
 *   老版本游戏/其它 UI 可能直接走它。
 * 只挂内部实现时, P 键可能根本不经过这里, 表现就和没装插件一样。 */
SelectByWinRateFn g_p_original_outer = nullptr;
SelectByWinRateFn g_p_original_inner = nullptr;
void *g_p_target_outer = nullptr;
void *g_p_target_inner = nullptr;
bool g_mh_initialized = false;
bool g_hook_outer_installed = false;
bool g_hook_inner_installed = false;
DWORD g_last_hook_try = 0;
volatile LONG g_p_hits = 0;
volatile LONG g_p_pending = 0;

std::mutex g_message_mutex;

smartp::SkillCache g_skill_cache; /* 仅主线程访问 */
smartp::UnitStaticCache g_unit_cache; /* unit static cache */
uint64_t g_unit_cache_battle = 0;
DWORD g_last_auto_check = 0;
DWORD g_engine_started = 0;
DWORD g_engine_ms = 0;
DWORD g_apply_ms = 0;
uint64_t g_auto_key_stage = 0;
int g_auto_key_round = -1;
DWORD g_auto_last_send = 0;
int g_auto_attempts = 0;
/* 最近一次真正完成接管的回合，用于判断自动 P 是否已被游戏处理。 */
uint64_t g_takeover_stage = 0;
int g_takeover_round = -1;

uint64_t MakeAutoKey(const smartp::BattleState &state) {
    uint64_t key = state.battle_manager
                       ? state.battle_manager
                       : ((uint64_t)state.stage << 32) | (uint32_t)state.round;
    return key << 32 | (uint32_t)state.round;
}

/* 同一线程重入保护：原版 P 内部可能再次走到被挂钩的入口。 */
thread_local bool t_in_takeover = false;

/* ------------------------------------------------------------------ */
/* 日志                                                                */
/* ------------------------------------------------------------------ */

void UpdateMessage(const char *text) {
    if (g_cfg && text) {
        std::lock_guard<std::mutex> lock(g_message_mutex);
        std::snprintf(g_cfg->message, sizeof(g_cfg->message), "%s", text);
        if (g_cfg->debug)
            OutputDebugStringA(text);
    }
}

std::mutex g_log_file_mutex;

/* 把日志追加到插件目录 smartp.log：崩溃发生在游戏进程里，只写共享内存
 * 的话事后什么都看不到。只在有日志时按行追加，开销很小。 */
void AppendLogFile(const char *text) {
    if (!g_dir[0])
        return;
    std::lock_guard<std::mutex> lock(g_log_file_mutex);
    std::wstring path = std::wstring(g_dir) + L"\\smartp.log";
    FILE *file = _wfopen(path.c_str(), L"ab");
    if (!file)
        return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::fprintf(file, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s\r\n",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                 st.wSecond, st.wMilliseconds, text);
    std::fclose(file);
}

void LogSink(const char *text) {
    if (!text)
        return;
    UpdateMessage(text);
    OutputDebugStringA("[SmartP] ");
    OutputDebugStringA(text);
    OutputDebugStringA("\n");
    AppendLogFile(text);
}

void SetMessagef(const char *fmt, ...) {
    char buffer[192];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, ap);
    va_end(ap);
    UpdateMessage(buffer);
}

std::string NarrowPath(const wchar_t *text) {
    if (!text || !*text)
        return std::string();
    int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (size <= 1)
        return std::string();
    std::string out((size_t)(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, &out[0], size, NULL, NULL);
    return out;
}

/* ------------------------------------------------------------------ */
/* 共享内存                                                            */
/* ------------------------------------------------------------------ */

bool OpenSharedConfig() {
    HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kMapName);
    bool created = false;
    if (!map) {
        map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                 SMARTP_CONFIG_SIZE, kMapName);
        created = true;
    }
    if (!map)
        return false;
    void *view = MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0,
                               SMARTP_CONFIG_SIZE);
    if (!view) {
        CloseHandle(map);
        return false;
    }
    g_map = map;
    g_cfg = (SmartPConfig *)view;
    if (created || g_cfg->magic != SMARTP_MAGIC) {
        std::memset(g_cfg, 0, SMARTP_CONFIG_SIZE);
        g_cfg->magic = (int32_t)SMARTP_MAGIC;
        g_cfg->index_target_weight = 6.0f;
        g_cfg->marked_skill_weight = 8.0f;
    }
    if (g_cfg->index_target_weight <= 0.0f ||
        g_cfg->index_target_weight > 100.0f)
        g_cfg->index_target_weight = 6.0f;
    if (g_cfg->marked_skill_weight <= 0.0f ||
        g_cfg->marked_skill_weight > 100.0f)
        g_cfg->marked_skill_weight = 8.0f;
    return true;
}

/* ------------------------------------------------------------------ */
/* 宿主发现                                                            */
/* ------------------------------------------------------------------ */

bool BindHost(HMODULE host, HostApi &api) {
    api = HostApi();
    api.module = host;
    api.api_version = (int (*)())GetProcAddress(
        host, WARP_PLUGIN_EXPORT_API_VERSION);
    api.host_ready = (int (*)())GetProcAddress(
        host, WARP_PLUGIN_EXPORT_HOST_READY);
    api.method_pointer = (void *(*)(const char *, const char *, int))
        GetProcAddress(host, WARP_PLUGIN_EXPORT_METHOD_PTR);
    api.register_tick = (int (*)(WarpPluginTickFn))GetProcAddress(
        host, WARP_PLUGIN_EXPORT_REGISTER_TICK);
    api.unregister_tick = (int (*)(WarpPluginTickFn))GetProcAddress(
        host, WARP_PLUGIN_EXPORT_UNREGISTER_TICK);
    api.run_arena = (int (*)(const WarpPluginArenaRec *, int, uint64_t *, int *))
        GetProcAddress(host, WARP_PLUGIN_EXPORT_RUN_ARENA);
    api.read_attach = (int (*)(void))GetProcAddress(
        host, WARP_PLUGIN_EXPORT_READ_ATTACH);
    api.read_detach = (void (*)(void))GetProcAddress(
        host, WARP_PLUGIN_EXPORT_READ_DETACH);
    api.run_arena_read = (int (*)(const WarpPluginArenaRec *, int, uint64_t *,
                                  int *))
        GetProcAddress(host, WARP_PLUGIN_EXPORT_RUN_ARENA_READ);
    if (!api.api_version || !api.host_ready || !api.method_pointer ||
        !api.register_tick || !api.unregister_tick || !api.run_arena ||
        !api.read_attach || !api.read_detach || !api.run_arena_read)
        return false;
    return api.api_version() == WARP_PLUGIN_API_VERSION;
}

bool LoadHostApi() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,
                                               GetCurrentProcessId());
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;
    MODULEENTRY32W entry;
    std::memset(&entry, 0, sizeof(entry));
    entry.dwSize = sizeof(entry);
    HostApi selected;
    bool found = false;
    if (Module32FirstW(snapshot, &entry)) {
        do {
            const wchar_t *name = entry.szModule;
            if (_wcsnicmp(name, L"WarpHost_", 9) != 0 &&
                _wcsicmp(name, L"warp_host.dll") != 0)
                continue;
            HostApi candidate;
            if (!BindHost(entry.hModule, candidate))
                continue;
            selected = candidate;
            found = true;
            break;
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    if (!found)
        return false;
    g_api = selected;
    smartp::Arena::SetRunner(selected.run_arena);
    smartp::Arena::SetReadRunner(selected.run_arena_read);
    return true;
}

/* ------------------------------------------------------------------ */
/* P 钩子                                                              */
/* ------------------------------------------------------------------ */

void NotePHit() {
    InterlockedIncrement(&g_p_hits);
    InterlockedExchange(&g_p_pending, 1);
}

bool PluginEnabled() { return g_cfg && g_cfg->enabled; }

void SafeCallOriginal(SelectByWinRateFn original, void *self,
                      void *method_info) {
    if (!original)
        return;
    try {
        original(self, method_info);
    } catch (...) {
        /* 原版实现的异常也不让它穿过钩子边界。 */
    }
}

bool RunTakeover(void *self, void *method_info, SelectByWinRateFn original);

void __fastcall HookAutoSelectByWinRate(void *self, void *method_info) {
    NotePHit();
    /* 总开关关闭时放行原版 P；开启时在游戏主线程内同步完成接管。 */
    if (!PluginEnabled()) {
        SafeCallOriginal(g_p_original_outer, self, method_info);
        return;
    }
    RunTakeover(self, method_info, g_p_original_outer);
}

void __fastcall HookSelectByWinRate(void *self, void *method_info) {
    NotePHit();
    if (!PluginEnabled()) {
        SafeCallOriginal(g_p_original_inner, self, method_info);
        return;
    }
    RunTakeover(self, method_info, g_p_original_inner);
}

bool InstallOneHook(const char *klass, const char *method,
                    SelectByWinRateFn hook, SelectByWinRateFn *original,
                    void **target) {
    void *address = g_api.method_pointer(klass, method, 0);
    if (!address)
        return false;
    if (!g_mh_initialized) {
        if (MH_Initialize() != MH_OK)
            return false;
        g_mh_initialized = true;
    }
    if (MH_CreateHook(address, (void *)hook, (void **)original) != MH_OK)
        return false;
    if (MH_EnableHook(address) != MH_OK) {
        MH_RemoveHook(address);
        *original = nullptr;
        return false;
    }
    *target = address;
    return true;
}

bool InstallPHook() {
    if (!g_hook_outer_installed) {
        g_hook_outer_installed = InstallOneHook(
            "SinManager", "AutoSelectByWinRate", &HookAutoSelectByWinRate,
            &g_p_original_outer, &g_p_target_outer);
    }
    if (!g_hook_inner_installed) {
        g_hook_inner_installed = InstallOneHook(
            "SinManager.AutoTargetManager", "SelectByWinRate",
            &HookSelectByWinRate, &g_p_original_inner, &g_p_target_inner);
    }
    g_hook_installed = g_hook_outer_installed || g_hook_inner_installed;
    return g_hook_installed;
}

/* ------------------------------------------------------------------ */
/* 自动战斗：给游戏窗口发回车（Unity 不认后台 PostMessage）            */
/* ------------------------------------------------------------------ */

HWND g_game_window = nullptr;

BOOL CALLBACK EnumGameWindow(HWND hwnd, LPARAM) {
    DWORD owner = 0;
    GetWindowThreadProcessId(hwnd, &owner);
    if (owner != GetCurrentProcessId() || !IsWindowVisible(hwnd))
        return TRUE;
    RECT rect;
    if (GetWindowRect(hwnd, &rect) && (rect.right - rect.left) > 300 &&
        (rect.bottom - rect.top) > 200) {
        g_game_window = hwnd;
        return FALSE;
    }
    return TRUE;
}

bool SendKeyToGame(WORD vk) {
    g_game_window = nullptr;
    EnumWindows(EnumGameWindow, 0);
    HWND target = g_game_window;
    if (!target)
        return false;
    HWND previous = GetForegroundWindow();
    if (IsIconic(target))
        ShowWindow(target, SW_RESTORE);
    DWORD foreground_thread = previous
                                  ? GetWindowThreadProcessId(previous, NULL)
                                  : 0;
    DWORD current_thread = GetCurrentThreadId();
    bool attached = false;
    if (foreground_thread && foreground_thread != current_thread)
        attached = AttachThreadInput(current_thread, foreground_thread, TRUE) != 0;
    SetForegroundWindow(target);
    BringWindowToTop(target);
    if (attached)
        AttachThreadInput(current_thread, foreground_thread, FALSE);
    Sleep(120);
    if (GetForegroundWindow() != target) {
        keybd_event(VK_MENU, 0, 0, 0);
        keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
        SetForegroundWindow(target);
        Sleep(80);
    }
    keybd_event(vk, 0, 0, 0);
    Sleep(50);
    keybd_event(vk, 0, KEYEVENTF_KEYUP, 0);
    if (previous && previous != target)
        SetForegroundWindow(previous);
    return true;
}

bool SendEnterToGame() { return SendKeyToGame(VK_RETURN); }
bool SendPKeyToGame() { return SendKeyToGame((WORD)'P'); }

/* ------------------------------------------------------------------ */
/* 管线                                                                */
/* ------------------------------------------------------------------ */

void SetStatus(int status, int error = SMARTP_ERR_NONE) {
    if (!g_cfg)
        return;
    g_cfg->status = status;
    g_cfg->last_error = error;
}

/* 接管期间在屏幕上方显示「正在计算」：主线程被阻塞时游戏 UI 画不出来，
 * 这个独立线程的小窗由 DWM 合成，仍然可见。 */
struct LoadingOverlayGuard {
    LoadingOverlayGuard() {
        smartp::OverlayShow(L"智能P键：正在计算最佳行动…");
    }
    ~LoadingOverlayGuard() { smartp::OverlayHide(); }
};

bool RunTakeover(void *self, void *method_info, SelectByWinRateFn original) {
    /* 参考「玻璃窗」v2.2 runtime 的硬约束：快照、决策、写回全部在游戏主线程
     * 的同一次按键回调内同步完成，中间不跨帧、不交给后台线程。
     *
     * 旧实现把快照放后台线程、写回推迟到后续 Tick：两段之间战斗状态和对象
     * 指针早已变化，写回会踩到失效对象，表现为按 P 一段时间后游戏崩溃。
     */
    if (!g_cfg)
        return false;
    if (t_in_takeover) {
        /* 原版 P 内部再次走到被挂钩的入口：直接放行原版实现，避免递归。 */
        SafeCallOriginal(original, self, method_info);
        return false;
    }
    t_in_takeover = true;
    DWORD started = GetTickCount();
    try {
        smartp::Arena read_arena;
        smartp::BattleState state;
        if (!smartp::ReadBattleState(read_arena, state)) {
            SetStatus(SMARTP_STATUS_ERROR, SMARTP_ERR_ARENA_FAILED);
            SetMessagef("读取战斗状态失败，放行原版");
            SafeCallOriginal(original, self, method_info);
            t_in_takeover = false;
            return false;
        }
        if (!state.active) {
            SetStatus(SMARTP_STATUS_NO_ACTIVE);
            g_cfg->command_active = 0;
            SetMessagef("未在指令阶段，放行原版");
            SafeCallOriginal(original, self, method_info);
            t_in_takeover = false;
            return false;
        }
        g_cfg->command_active = 1;
        g_cfg->busy = 1;
        LoadingOverlayGuard loading_overlay;

        if (state.battle_manager &&
            state.battle_manager != g_unit_cache_battle) {
            g_unit_cache.clear();
            g_unit_cache_battle = state.battle_manager;
        }

        smartp::Snapshot snapshot;
        if (!smartp::BuildSnapshot(read_arena, g_skill_cache, g_unit_cache,
                                   snapshot)) {
            SetStatus(SMARTP_STATUS_FAILED, SMARTP_ERR_ARENA_FAILED);
            g_cfg->busy = 0;
            SetMessagef("快照读取失败，放行原版");
            SafeCallOriginal(original, self, method_info);
            t_in_takeover = false;
            return false;
        }
        g_cfg->slot_count = (int)snapshot.slots.size();
        g_cfg->unit_count = (int)snapshot.units.size();

        std::string payload = smartp::BuildPayloadJson(snapshot);
        g_engine_started = GetTickCount();
        DWORD snapshot_ms = g_engine_started - started;
        /* 进程内决策：不启动外部进程，避免阻塞游戏主线程造成渲染卡顿。 */
        smartp::EngineOutcome outcome;
        {
            std::string plan_json;
            std::string engine_error;
            if (smartp::DecideInline(payload, g_rules_path,
                                     g_cfg->index_target_weight,
                                     g_cfg->marked_skill_weight, plan_json,
                                     engine_error) &&
                smartp::ParsePlanJson(plan_json, outcome.plan, engine_error)) {
                outcome.ok = true;
            } else if (outcome.error.empty()) {
                outcome.error = engine_error.empty() ? "决策失败" : engine_error;
            }
        }
        g_engine_ms = GetTickCount() - g_engine_started;
        if (!outcome.ok) {
            SetStatus(SMARTP_STATUS_FAILED, SMARTP_ERR_ENGINE_FAILED);
            g_cfg->busy = 0;
            SetMessagef("决策引擎失败：%s，放行原版", outcome.error.c_str());
            SafeCallOriginal(original, self, method_info);
            t_in_takeover = false;
            return false;
        }

        /* 先跑一遍原版 P 作为基线（UI 与内部结构都被正常初始化），
         * 再只覆盖计划里明确改写的槽位；kind==0 的槽位已经选中会被跳过。 */
        SafeCallOriginal(original, self, method_info);

        smartp::Arena apply_arena;
        smartp::WriteStats stats;
        DWORD apply_started = GetTickCount();
        smartp::ApplyPlan(apply_arena, snapshot, outcome.plan, stats,
                          g_cfg->debug != 0);
        g_apply_ms = GetTickCount() - apply_started;
        g_takeover_stage = MakeAutoKey(state);
        g_takeover_round = snapshot.round;
        g_cfg->last_round = snapshot.round;
        g_cfg->applied = stats.applied;
        g_cfg->skipped = stats.skipped;
        g_cfg->failed = stats.failed;
        g_cfg->last_ms = (int32_t)(GetTickCount() - started);
        g_cfg->busy = 0;
        if (stats.applied || stats.skipped) {
            SetStatus(SMARTP_STATUS_APPLIED);
            SetMessagef("第 %d 回合接管：应用 %d / 尝试 %d，跳过 %d，失败 %d，"
                        "引擎 %d ms / 应用 %d ms；ui=%d recheck=%d",
                        snapshot.round, stats.applied, stats.tried,
                        stats.skipped, stats.failed, (int)g_engine_ms,
                        (int)g_apply_ms, stats.ui_synced ? 1 : 0,
                        stats.recheck_failed);
        } else if (stats.failed == 0 && stats.native_count > 0) {
            /* 计划里全是「保持原版」：原版 P 已经选好，本次没有任何覆盖。 */
            SetStatus(SMARTP_STATUS_APPLIED);
            SetMessagef("第 %d 回合无需覆盖（与原版一致），引擎 %d ms",
                        snapshot.round, (int)g_engine_ms);
        } else {
            SetStatus(SMARTP_STATUS_FAILED, SMARTP_ERR_WRITEBACK_FAILED);
            SetMessagef("第 %d 回合接管失败：尝试 %d，失败 %d；引擎 %d ms",
                        snapshot.round, stats.tried, stats.failed,
                        (int)g_engine_ms);
        }
        smartp::Logf("turn %d: snap=%dms engine=%dms apply=%dms total=%dms "
                     "applied=%d skipped=%d failed=%d native=%d",
                     snapshot.round, (int)snapshot_ms, (int)g_engine_ms,
                     (int)g_apply_ms, (int)(GetTickCount() - started),
                     stats.applied, stats.skipped, stats.failed,
                     stats.native_count);
        for (const auto &act : outcome.plan.actions)
            smartp::Logf("plan: slot %d kind=%d def=%d skill=%d target=%d "
                         "rule=%s reason=%s",
                         act.slot, act.kind, act.defense ? 1 : 0, act.skill,
                         act.target, act.rule.c_str(), act.reason.c_str());
        for (const std::string &error : stats.errors)
            smartp::Logf("writeback: %s", error.c_str());
        if (stats.recheck_failed > 0 && original) {
            /* 写回未通过回读校验：整轮退回原版，避免留下半改状态。 */
            SafeCallOriginal(original, self, method_info);
            SetStatus(SMARTP_STATUS_FAILED, SMARTP_ERR_WRITEBACK_FAILED);
            SetMessagef("第 %d 回合写回校验失败 (%d 槽)，已整轮回滚原版",
                        snapshot.round, stats.recheck_failed);
            smartp::Log("apply: recheck failed, whole turn rolled back to native");
        }
        if (g_cfg->auto_battle && stats.failed == 0 && SendEnterToGame())
            smartp::Log("auto: 已按回车开始回合");
        t_in_takeover = false;
        return stats.applied > 0;
    } catch (const std::exception &ex) {
        /* 异常不能穿过钩子边界：先回退原版，保证游戏至少保持原生行为。 */
        SafeCallOriginal(original, self, method_info);
        if (g_cfg) {
            SetStatus(SMARTP_STATUS_ERROR, SMARTP_ERR_WRITEBACK_FAILED);
            SetMessagef("选招异常已隔离并回退原版：%s", ex.what());
            g_cfg->busy = 0;
        }
        t_in_takeover = false;
        return false;
    } catch (...) {
        SafeCallOriginal(original, self, method_info);
        if (g_cfg) {
            SetStatus(SMARTP_STATUS_ERROR, SMARTP_ERR_WRITEBACK_FAILED);
            SetMessagef("选招异常已隔离并回退原版");
            g_cfg->busy = 0;
        }
        t_in_takeover = false;
        return false;
    }
}

void Tick() {
    if (!g_cfg || g_cfg->magic != SMARTP_MAGIC)
        return;
    if (!g_api.host_ready || !g_api.host_ready()) {
        SetStatus(SMARTP_STATUS_WAITING, SMARTP_ERR_HOST_NOT_READY);
        return;
    }
    g_cfg->tick_count++;
    g_cfg->arena_ready = 1;

    if (!g_hook_outer_installed || !g_hook_inner_installed) {
        DWORD hook_now = GetTickCount();
        if (hook_now - g_last_hook_try >= 1000) {
            g_last_hook_try = hook_now;
            bool had_any = g_hook_installed;
            if (!InstallPHook()) {
                if (!g_hook_error_logged) {
                    smartp::Log("P 键挂钩失败，保持原版");
                    g_hook_error_logged = true;
                }
                SetStatus(SMARTP_STATUS_ERROR, SMARTP_ERR_HOOK_FAILED);
                return;
            }
            if (!had_any) {
                g_hook_error_logged = false;
                smartp::Log(g_hook_outer_installed && g_hook_inner_installed
                                ? "已挂钩原版 P（AutoSelectByWinRate + SelectByWinRate）"
                                : (g_hook_outer_installed
                                       ? "已挂钩原版 P（AutoSelectByWinRate）"
                                       : "已挂钩原版 P（SelectByWinRate）"));
            }
        } else if (!g_hook_installed) {
            SetStatus(SMARTP_STATUS_ERROR, SMARTP_ERR_HOOK_FAILED);
            return;
        }
    }
    if (g_hook_installed)
        g_cfg->hooked = 1;

    if (!g_cfg->enabled) {
        SetStatus(SMARTP_STATUS_OFFLINE);
        g_cfg->busy = 0;
        g_cfg->command_active = 0;
        g_p_pending = 0;
        return;
    }

    g_cfg->p_hits = g_p_hits;

    /* P 键路径由钩子同步处理；这里只负责「自动战斗」：
     * 每个新回合的指令阶段直接同步接管一次，期间不跨帧写回。 */
    if (!g_cfg->auto_battle)
        return;
    DWORD now = GetTickCount();
    if (now - g_last_auto_check < 600)
        return;
    g_last_auto_check = now;
    smartp::Arena arena;
    smartp::BattleState state;
    if (!smartp::ReadBattleState(arena, state) || !state.active)
        return;
    uint64_t key = MakeAutoKey(state);
    bool same_round = (key == g_auto_key_stage &&
                       state.round == g_auto_key_round);
    if (same_round) {
        /* 已经处理过本回合就不再按。P 发出后如果游戏没进管线（例如指令
         * UI 还没准备好、窗口没拿到焦点），隔一会儿补按，最多 4 次。 */
        if (g_takeover_stage == key && g_takeover_round == state.round)
            return;
        if (g_auto_attempts >= 4)
            return;
        if (now - g_auto_last_send < 800)
            return;
        g_auto_last_send = now;
        g_auto_attempts++;
        if (SendPKeyToGame())
            smartp::Logf("auto: 补按 P（第 %d 次）", g_auto_attempts);
        return;
    }
    g_auto_key_stage = key;
    g_auto_key_round = state.round;
    g_auto_last_send = now;
    g_auto_attempts = 1;
    /* 自动战斗等价于帮玩家按一次 P：走同一条被挂钩的同步管线，
     * 保留原版基线，避免整轮盲写。 */
    if (SendPKeyToGame())
        smartp::Log("auto: 已按 P 接管本回合");
}

/* ------------------------------------------------------------------ */
/* 初始化 / 卸载                                                       */
/* ------------------------------------------------------------------ */

void ResolvePaths() {
    wchar_t path[MAX_PATH];
    DWORD length = GetModuleFileNameW(g_hinst, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return;
    wcsncpy(g_dir, path, MAX_PATH - 1);
    g_dir[MAX_PATH - 1] = L'\0';
    wchar_t *slash = wcsrchr(g_dir, L'\\');
    if (slash)
        *slash = L'\0';
    // 不要用 std::swprintf(L"%s", wchar_t*)：MinGW g++ 下 %s 按窄字符串解释，
    // 会把 L"D:\\...\\SmartP" 截成 "D" 之类的错误路径。用 wstring 拼接。
    std::wstring dir(g_dir);
    std::wstring engine = dir + L"\\native\\SmartPEngine.exe";
    std::wstring rules = dir + L"\\rules.json";
    wcsncpy(g_engine_path, engine.c_str(), MAX_PATH - 1);
    g_engine_path[MAX_PATH - 1] = L'\0';
    wcsncpy(g_rules_path, rules.c_str(), MAX_PATH - 1);
    g_rules_path[MAX_PATH - 1] = L'\0';
}

DWORD WINAPI WatcherThread(LPVOID) {
    ResolvePaths();
    if (!OpenSharedConfig()) {
        smartp::Log("shared memory unavailable");
        return 0;
    }
    smartp::SetLogSink(&LogSink);
    if (g_cfg) {
        g_cfg->status = SMARTP_STATUS_WAITING;
        g_cfg->hooked = 0;
        g_cfg->arena_ready = 0;
    }
    while (WaitForSingleObject(g_stop_event, 200) == WAIT_TIMEOUT) {
        if (!LoadHostApi())
            continue;
        if (!g_api.host_ready())
            continue;
        if (!g_tick_registered) {
            if (g_api.register_tick(&Tick) < 0) {
                SetStatus(SMARTP_STATUS_ERROR, SMARTP_ERR_HOST_NOT_READY);
                continue;
            }
            g_tick_registered = true;
        }
        /* P 钩子在 Tick（游戏主线程）里装，不在 watcher 线程碰 MinHook。 */
        g_cfg->arena_ready = 1;
        g_cfg->status = SMARTP_STATUS_READY;
        smartp::Log("已连接 WarpHook，等待指令阶段");
        return 0;
    }
    return 0;
}

void Shutdown() {
    if (g_stop_event)
        SetEvent(g_stop_event);
    if (g_tick_registered && g_api.unregister_tick) {
        g_api.unregister_tick(&Tick);
        g_tick_registered = false;
    }
    if (g_hook_outer_installed) {
        if (g_p_target_outer) {
            MH_DisableHook(g_p_target_outer);
            MH_RemoveHook(g_p_target_outer);
        }
        g_hook_outer_installed = false;
    }
    if (g_hook_inner_installed) {
        if (g_p_target_inner) {
            MH_DisableHook(g_p_target_inner);
            MH_RemoveHook(g_p_target_inner);
        }
        g_hook_inner_installed = false;
    }
    if (g_mh_initialized) {
        MH_Uninitialize();
        g_mh_initialized = false;
    }
    g_hook_installed = false;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = module;
        DisableThreadLibraryCalls(module);
        g_stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (g_stop_event) {
            HANDLE thread = CreateThread(NULL, 0, WatcherThread, NULL, 0, NULL);
            if (thread)
                CloseHandle(thread);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        Shutdown();
    }
    return TRUE;
}
