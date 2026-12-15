# -*- coding: utf-8 -*-
"""智能P键：P 键拦截、快照、决策和写回全部在 smartp.dll 内完成。

Python 只负责：
- PaneLib 总开关 / 托盘菜单 / 设置面板；
- 把开关、权重、自动战斗写进共享内存；
- 通过 WarpHook 的 ``plugin.Runtime`` / ``Service`` 注入 DLL 并读回状态。

DLL 通过 WarpHook 的 ``WarpPlugin_RunArena`` 在游戏主线程读写对象，
决策仍调用插件目录里的 ``native/SmartPEngine.exe``（纯计算，不接触游戏）。
"""
from __future__ import annotations

import ctypes
import json
import os
import sys
import threading
from pathlib import Path

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

from smartp import rules, settings  # noqa: E402

ADDON_NAME = ADDON_ARG['AddonName']  # type: ignore  # noqa: F821
NAMESPACES = ADDON_ARG.get('Namespaces')  # type: ignore  # noqa: F821

STATE_FILE = _HERE / 'state.json'
DLL_NAME = 'smartp.dll'
PENDING_DLL = 'smartp.new.dll'
MAP_NAME = r'Local\SmartP_Plugin'
SMARTP_MAGIC = 0x50544D53  # "SMTP"
CONFIG_SIZE = 288

STATUS_TEXT = {
    0: '未连接（总开关关闭或 DLL 未注入）',
    1: '等待 WarpHook',
    2: '已连接，等待指令阶段',
    3: '正在接管',
    4: '已接管本回合',
    5: '未在指令阶段',
    6: '接管失败',
    7: '运行错误',
}

ERROR_TEXT = {
    0: '正常',
    1: '共享内存不可用',
    2: 'WarpHook 尚未就绪',
    3: 'Arena 读写失败',
    4: '找不到 SmartPEngine.exe',
    5: '决策引擎执行失败',
    6: 'PLAN 解析失败',
    7: '写回失败',
    8: 'P 键挂钩失败',
}


# ========== 共享内存结构（必须与 native/smartp_native.h 一致） ==========

class SmartPConfig(ctypes.Structure):
    _fields_ = [
        ('magic', ctypes.c_int32),
        ('enabled', ctypes.c_int32),
        ('auto_battle', ctypes.c_int32),
        ('debug', ctypes.c_int32),
        ('hooked', ctypes.c_int32),
        ('status', ctypes.c_int32),
        ('last_error', ctypes.c_int32),
        ('p_hits', ctypes.c_int32),
        ('last_round', ctypes.c_int32),
        ('applied', ctypes.c_int32),
        ('skipped', ctypes.c_int32),
        ('failed', ctypes.c_int32),
        ('slot_count', ctypes.c_int32),
        ('unit_count', ctypes.c_int32),
        ('command_active', ctypes.c_int32),
        ('busy', ctypes.c_int32),
        ('index_target_weight', ctypes.c_float),
        ('marked_skill_weight', ctypes.c_float),
        ('tick_count', ctypes.c_int32),
        ('arena_ready', ctypes.c_int32),
        ('request_seq', ctypes.c_int32),
        ('request_ack', ctypes.c_int32),
        ('heartbeat', ctypes.c_int32),
        ('last_ms', ctypes.c_int32),
        ('message', ctypes.c_char * 192),
    ]


assert ctypes.sizeof(SmartPConfig) == CONFIG_SIZE, (
    f'SmartPConfig 大小 {ctypes.sizeof(SmartPConfig)} != {CONFIG_SIZE}'
)


def log(text: str) -> None:
    print(f'[智能P键] {text}', flush=True)


def _manager():
    return ADDON_ARG.get('AddonManager')  # type: ignore  # noqa: F821


def _setting(name, default=False):
    manager = _manager()
    try:
        info = manager.get_addon_info(ADDON_NAME) if manager else {}
        return (info or {}).get('settings', {}).get(name, default)
    except Exception:
        return default


def _debug_enabled() -> bool:
    return bool(_setting('开发调试', False))


def load_state() -> bool:
    try:
        raw = json.loads(STATE_FILE.read_text(encoding='utf-8'))
        enabled = bool(raw.get('enabled'))
        log(f'读取总开关：{enabled}')
        return enabled
    except Exception:
        return bool(_setting('enable', True))


def save_state(enabled: bool) -> None:
    try:
        STATE_FILE.write_text(
            json.dumps({'enabled': bool(enabled)}, ensure_ascii=False),
            encoding='utf-8')
    except OSError:
        pass


ENABLED = load_state()


def _apply_pending_dll() -> None:
    """把构建脚本产出的 smartp.new.dll 顶替成正式 DLL。

    游戏正在跑时 smartp.dll 被映射，替换会失败；脚本只在启动器启动、
    游戏还没开时顺手替换。失败就留着下次再试。
    """
    pending = _HERE / PENDING_DLL
    if not pending.is_file():
        return
    try:
        os.replace(pending, _HERE / DLL_NAME)
        log('已应用新版 smartp.dll')
    except OSError:
        pass


def _apply(block, enabled):
    """把当前设置写进 DLL 的共享内存配置。"""
    cfg = block.cfg
    values = settings.load()
    cfg.auto_battle = 1 if values.get('auto_battle') else 0
    cfg.debug = 1 if _debug_enabled() else 0
    cfg.index_target_weight = float(
        values.get('index_target_weight', 6.0))
    cfg.marked_skill_weight = float(
        values.get('marked_skill_weight', 8.0))
    cfg.enabled = 1 if enabled else 0
    return True, ('已开启' if enabled else '已关闭')


def _read(block):
    cfg = block.cfg
    try:
        message = bytes(cfg.message).split(b'\0', 1)[0].decode(
            'utf-8', 'replace')
    except Exception:
        message = ''
    return {
        'status_text': STATUS_TEXT.get(int(cfg.status), '未知'),
        'last_error_text': ERROR_TEXT.get(int(cfg.last_error), '未知'),
        'p_hits': int(cfg.p_hits),
        'last_round': int(cfg.last_round),
        'applied': int(cfg.applied),
        'skipped': int(cfg.skipped),
        'failed': int(cfg.failed),
        'slot_count': int(cfg.slot_count),
        'unit_count': int(cfg.unit_count),
        'command_active': bool(cfg.command_active),
        'busy': bool(cfg.busy),
        'arena_ready': bool(cfg.arena_ready),
        'tick_count': int(cfg.tick_count),
        'last_ms': int(cfg.last_ms),
        'message': message,
    }


def _format_line(st):
    if st.get('last_error'):
        return f"出错：{st.get('last_error_text')}（{st.get('message')}）"
    return st.get('status_text') or '等待游戏'


# ========== 运行骨架 ==========

def _warp_module():
    if NAMESPACES is None:
        return None
    warp = NAMESPACES.space('warp')
    return warp


_W = _warp_module()
if _W is None or not hasattr(_W, 'plugin'):
    raise RuntimeError('智能P键需要 WarpHook（warp.plugin 不可用）')

PLUGIN = _W.plugin.Runtime(
    addon_name=ADDON_NAME,
    map_name=MAP_NAME,
    struct_cls=SmartPConfig,
    magic=SMARTP_MAGIC,
    dll_name=DLL_NAME,
    exports=(),
    config_size=CONFIG_SIZE,
    log_prefix='[智能P键]',
    apply=_apply,
    read=_read,
    format_line=_format_line,
    menu_labels=('注入智能P', '解除智能P', '应用设置'),
    key_fields=('hooked', 'last_error', 'status'),
)


def _push():
    """Service / 面板改设置后推一次配置。"""
    ok, _message = PLUGIN.push(ENABLED)
    return ok


_PANEL = None


def _request_once():
    """手动让 DLL 立刻跑一次（不需要按 P）。"""
    block = PLUGIN.block()
    if block is None:
        log('立即执行失败：共享内存不可用')
        return False
    try:
        block.cfg.request_seq = int(block.cfg.request_seq) + 1
    except Exception as exc:  # noqa: BLE001
        log(f'立即执行失败：{exc!r}')
        return False
    log('已请求立即执行一次')
    return True


service = _W.plugin.Service(
    addon_name=ADDON_NAME,
    name='智能P键',
    sync=_push,
    auto=lambda: bool(_setting('自动注入', True)),
    host=PLUGIN,
    shared=False,
    menu=(
        ('注入智能P', lambda: service.start()),
        ('立即执行一次 P', _request_once),
        ('解除智能P', lambda: set_enabled(False)),
        ('应用设置', lambda: service.sync()),
    ),
)


def _describe(st):
    if st.get('last_error'):
        return f"出错：{st.get('last_error_text')}（{st.get('message')}）"
    if st.get('hooked'):
        return st.get('status_text') or '已连接'
    return st.get('status_text') or '等待游戏加载'


# Service.describe 的默认文案提到 evt_count/fired，SmartP 用不到，覆盖掉。
service.describe = _describe


def status():
    st = {}
    try:
        st = PLUGIN.status() or {}
    except Exception:
        st = {}
    status_code = int(st.get('status') or 0)
    return {
        'state': STATUS_TEXT.get(status_code, '未知'),
        'active': bool(st.get('command_active')),
        'slots': st.get('slot_count'),
        'round': st.get('last_round'),
        'hooked': bool(st.get('hooked')),
        'message': st.get('message') or '',
    }


def set_enabled(enabled) -> None:
    global ENABLED
    ENABLED = bool(enabled)
    save_state(ENABLED)
    PLUGIN.set_enabled(ENABLED)
    log(f'总开关 -> {"开" if ENABLED else "关"}')


# ========== 面板 / 命名空间 ==========

def _register_panel() -> None:
    if NAMESPACES is None:
        return
    panelib = NAMESPACES.space('panelib')
    if panelib is None:
        log('PaneLib 命名空间不可用')
        return
    ok = panelib.register_feature(
        'smartp',
        title='智能P键',
        description='指令阶段按 P 接管自动选招（总开关）',
        get_status=status,
        set_enabled=set_enabled)
    log(f'PaneLib 注册：{"成功" if ok else "失败/重复"}')


def _register_ui() -> None:
    try:
        from smartp import panel as panel_mod
    except Exception as exc:  # noqa: BLE001
        log(f'设置面板模块加载失败：{exc!r}')
        return
    global _PANEL
    _PANEL = panel_mod
    panel_mod.bind(
        get_master=lambda: ENABLED,
        set_master=set_enabled,
        on_change=_push)
    if NAMESPACES is not None:
        try:
            NAMESPACES.provide(
                'smartp',
                open_panel=panel_mod.open_panel,
                rules_state=lambda: panel_mod._status()['rules'],
                rules_defaults=lambda: dict(rules.DEFAULTS),
            )
        except Exception as exc:  # noqa: BLE001
            log(f'命名空间注册失败：{exc!r}')
    manager = _manager()
    if manager is None:
        return
    register_run = getattr(manager, 'register_run_func', None)
    if callable(register_run):
        try:
            register_run(ADDON_NAME, panel_mod.open_panel, '打开智能P键设置')
            log('运行按钮注册：成功')
        except Exception as exc:  # noqa: BLE001
            log(f'运行按钮注册失败：{exc!r}')
    try:
        import pystray
        item = pystray.MenuItem(
            '智能P键设置', lambda *_: panel_mod.open_panel())
        if callable(getattr(manager, 'register_tray_item', None)):
            manager.register_tray_item(item)
            log('右键菜单注册：成功')
        else:
            manager.menu_items.append(item)
            refresh = getattr(manager, '_refresh_tray_menu', None)
            if callable(refresh):
                refresh()
            log('右键菜单注册：成功（menu_items）')
    except Exception as exc:  # noqa: BLE001
        log(f'右键菜单注册失败：{exc!r}')


def on_unload(*_unused) -> None:
    _DLL_SWAP_STOP.set()
    if _PANEL is not None:
        try:
            _PANEL.shutdown()
        except Exception:
            pass
    # 卸载后 DLL 仍留在游戏进程里；先把总开关推到 0，让 P detour 放行原版。
    # 若是设置保存导致的立即重载，新实例会按 state.json 再推回真实开关。
    try:
        PLUGIN.push(False)
    except Exception:
        pass
    try:
        service.stop()
    except Exception:
        pass


def _clear_legacy_hook() -> None:
    """0.8.x 用 WarpHook 的 P 钩子拦截；原生版必须把它清掉，否则 P 被吞掉。"""
    try:
        warp = _W
        host = warp.game.live(owner=ADDON_NAME).host()
        host.bind_owner(ADDON_NAME)
        host.clear_hooks()
        host.push(enabled=False)
    except Exception:
        pass


_register_panel()
_register_ui()
_clear_legacy_hook()

# 启动时把总开关与设置同步给共享内存；DLL 由 Service 在游戏启动后注入。
try:
    PLUGIN.push(ENABLED)
except Exception as exc:  # noqa: BLE001
    log(f'初始化共享内存失败：{exc!r}')

# 插件可能是在游戏已经运行时才被载入；Service 的 worker 会先找进程，
# 找到且宿主未挂钩时才注入，重复载入不会反复 LoadLibrary。
_apply_pending_dll()


_DLL_SWAP_STOP = threading.Event()


def _watch_pending_dll():
    """游戏运行期间 smartp.dll 被映射、无法替换；关掉游戏后自动补上。"""
    while not _DLL_SWAP_STOP.wait(2.0):
        pending = _HERE / PENDING_DLL
        if not pending.is_file():
            return
        _apply_pending_dll()
        if not pending.is_file():
            log('已应用待替换的 smartp.new.dll')


threading.Thread(target=_watch_pending_dll, name='SmartP-DllSwap',
                 daemon=True).start()
if bool(_setting('自动注入', True)):
    service.start()

log(f'已载入，总开关={"开" if ENABLED else "关"}，'
    f'开发调试={"开" if _debug_enabled() else "关"}')
