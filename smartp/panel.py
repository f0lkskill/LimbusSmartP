# -*- coding: utf-8 -*-
"""SmartP 独立设置面板：本地面板服务 + pywebview 窗口。

沿用 PaneLib 的 webview 方案：本机 HTTP 服务只监听 127.0.0.1，页面带一次性
token；窗口由独立 python 子进程（ui/launch_webview.py）承载，宿主退出或重载
时窗口会自动关闭。

面板只负责展示和保存规则开关（rules.py）；实际决策仍由引擎读同一份
rules.json 完成，改完开关从下一次决策开始生效。
"""
from __future__ import annotations

import json
import os
import secrets
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from . import rules, settings

ADDON_NAME = '智能P键'
# 本文件在 smartp/ 包内，插件根目录是它的上一级。
ROOT = Path(__file__).resolve().parent.parent
PROJECT_ROOT = ROOT.parents[1]
UI_FILE = ROOT / 'ui' / 'index.html'
WEBVIEW_SCRIPT = ROOT / 'ui' / 'launch_webview.py'
LOG_DIR = PROJECT_ROOT / 'logs'
TOKEN = secrets.token_urlsafe(24)

_LOCK = threading.RLock()
_SERVER = None
_URL = ''
_PROCESS = None
_SESSION = None
_LOG_LINES: list[str] = []
_HOOKS = {'get_master': lambda: True, 'set_master': lambda _v: None,
          'on_change': lambda: None}


def log(message: str) -> None:
    line = time.strftime('%Y-%m-%d %H:%M:%S ') + str(message)
    _LOG_LINES.append(line)
    del _LOG_LINES[:-100]
    print(f'[{ADDON_NAME}] {message}', flush=True)


def bind(*, get_master=None, set_master=None, on_change=None) -> None:
    """由 scr.py 注入总开关的读写回调。"""
    if callable(get_master):
        _HOOKS['get_master'] = get_master
    if callable(set_master):
        _HOOKS['set_master'] = set_master
    if callable(on_change):
        _HOOKS['on_change'] = on_change


def _status() -> dict:
    try:
        master = bool(_HOOKS['get_master']())
    except Exception:
        master = True
    return {
        'name': ADDON_NAME,
        'enabled': master,
        'index_weight': float(settings.load().get('index_target_weight', 6.0)),
        'marked_weight': float(settings.load().get('marked_skill_weight', 8.0)),
        'auto_battle': bool(settings.load().get('auto_battle', False)),
        'groups': rules.groups(),
        'rules': rules.states(),
        'log': _LOG_LINES[-30:],
    }


def _apply(payload: dict) -> dict:
    if 'index_weight' in payload or 'marked_weight' in payload:
        values = {}
        if 'index_weight' in payload:
            values['index_target_weight'] = payload['index_weight']
        if 'marked_weight' in payload:
            values['marked_skill_weight'] = payload['marked_weight']
        settings.save(values)
        current = settings.load()
        log(f'权重 -> 目标 {current.get("index_target_weight")} / '
            f'标记技能 {current.get("marked_skill_weight")}')
    elif 'auto_battle' in payload:
        settings.save({'auto_battle': bool(payload['auto_battle'])})
        log(f'自动战斗 -> {settings.load().get("auto_battle")}')
    elif 'rule' in payload:
        rule_id = str(payload['rule'])
        if rule_id not in rules.RULE_IDS:
            return {'ok': False, 'error': f'未知规则：{rule_id}'}
        current = rules.load()
        current[rule_id] = bool(payload.get('enabled'))
        rules.save(current)
        log(f'规则 {rule_id} -> {current[rule_id]}')
    elif payload.get('reset'):
        rules.save(dict(rules.DEFAULTS))
        log('规则已恢复默认')
    elif 'enabled' in payload:
        _HOOKS['set_master'](bool(payload['enabled']))
        log(f'总开关 -> {bool(payload["enabled"])}')
    else:
        return {'ok': False, 'error': '没有可应用的字段'}
    # 规则 / 权重 / 自动战斗改完立刻推给游戏里的 DLL，不必重载插件。
    try:
        _HOOKS['on_change']()
    except Exception as exc:  # noqa: BLE001
        log(f'推送设置失败：{exc!r}')
    return {'ok': True, **_status()}


class _Handler(BaseHTTPRequestHandler):
    def log_message(self, *unused):
        pass

    def _reply(self, status: int, data: bytes, kind: str) -> None:
        self.send_response(status)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(data)))
        self.send_header('Cache-Control', 'no-store')
        self.end_headers()
        self.wfile.write(data)

    def _authorized(self) -> bool:
        host = self.headers.get('Host', '')
        return host == f'127.0.0.1:{self.server.server_port}' and TOKEN in self.path

    def do_GET(self) -> None:
        if not self._authorized():
            return self._reply(403, b'forbidden', 'text/plain; charset=utf-8')
        if self.path.startswith('/api/status'):
            data = json.dumps(_status(), ensure_ascii=False).encode('utf-8')
            return self._reply(200, data, 'application/json; charset=utf-8')
        try:
            page = UI_FILE.read_bytes()
        except OSError as exc:
            return self._reply(500, str(exc).encode('utf-8', 'replace'),
                               'text/plain; charset=utf-8')
        return self._reply(200, page.replace(b'__TOKEN__', TOKEN.encode()),
                           'text/html; charset=utf-8')

    def do_POST(self) -> None:
        if not self._authorized():
            return self._reply(403, b'forbidden', 'text/plain; charset=utf-8')
        try:
            size = int(self.headers.get('Content-Length') or 0)
            if size <= 0 or size > 4096:
                raise ValueError('请求体为空或过大')
            payload = json.loads(self.rfile.read(size).decode('utf-8'))
            result = _apply(payload if isinstance(payload, dict) else {})
            data = json.dumps(result, ensure_ascii=False).encode('utf-8')
            return self._reply(200, data, 'application/json; charset=utf-8')
        except Exception as exc:  # noqa: BLE001
            data = json.dumps({'ok': False, 'error': str(exc)},
                              ensure_ascii=False).encode('utf-8')
            return self._reply(400, data, 'application/json; charset=utf-8')


def _start_server() -> str:
    global _SERVER, _URL
    if _SERVER is not None and _URL:
        return _URL
    server = ThreadingHTTPServer(('127.0.0.1', 0), _Handler)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, name='SmartP-panel-http',
                     daemon=True).start()
    _SERVER = server
    _URL = f'http://127.0.0.1:{server.server_port}/?t={TOKEN}'
    return _URL


def _powershell() -> str:
    root = os.environ.get('SystemRoot') or r'C:\Windows'
    return str(Path(root) / 'System32' / 'WindowsPowerShell' / 'v1.0' /
               'powershell.exe')


def _notify_failure(reason: str) -> None:
    """面板打不开时给用户一个可见提示（后台线程弹窗，不阻塞启动器）。"""
    log(f'面板打开失败：{reason}')
    try:
        import ctypes

        def _box():
            try:
                ctypes.windll.user32.MessageBoxW(
                    None,
                    '设置面板未能打开。\n'
                    '请查看启动器日志中的原因。',
                    '智能P键', 0x40010)
            except Exception:
                pass

        threading.Thread(target=_box, name='SmartP-panel-error',
                         daemon=True).start()
    except Exception:
        pass


def _monitor_webview(session):
    """pywebview 模式的监控：只等窗口锁出现，不生成日志文件。"""
    deadline = time.monotonic() + 12
    lock = session / 'smartp-webview-window.json'
    while time.monotonic() < deadline:
        if lock.is_file():
            log('面板窗口（pywebview）已启动')
            return
        time.sleep(0.2)
    _notify_failure('pywebview 未启动（未找到窗口锁）')


def _monitor_window(process, session):
    """WebView2 模式：窗口脚本是阻塞的，等 ready 信号即可。"""
    deadline = time.monotonic() + 25
    ready = session / 'ready'
    while time.monotonic() < deadline:
        if ready.is_file():
            log(f'面板窗口就绪 PID={process.pid}')
            return
        if process.poll() is not None:
            _notify_failure(f'窗口退出 PID={process.pid} '
                            f'退出码={process.poll()}')
            return
        time.sleep(0.2)
    _notify_failure(f'窗口就绪超时 PID={process.pid}')


def open_panel(*_unused) -> dict:
    """打开（或重开）设置面板窗口。

    与 PaneLib 一致：发布版优先用启动器自带的 WebView2（_internal/webview），
    开发环境回退到带 pywebview 的 python。两条路径都由 PowerShell 包装，
    失败原因只打印到启动器输出，不创建任何日志文件。
    """
    global _PROCESS, _SESSION
    with _LOCK:
        if _PROCESS is not None and _PROCESS.poll() is None:
            # 旧窗口连着旧的 token/端口，直接关掉再开，避免白屏。
            try:
                _PROCESS.terminate()
                _PROCESS.wait(timeout=3)
            except Exception:
                pass
        if not _start_server():
            _notify_failure('面板服务不可用')
            return {'ok': False, 'error': 'panel service unavailable'}
        try:
            _SESSION = Path(tempfile.mkdtemp(prefix='smartp-panel-'))
            native_lib = (PROJECT_ROOT / '_internal' / 'webview' / 'lib' /
                          'Microsoft.Web.WebView2.WinForms.dll')
            if native_lib.is_file():
                mode = 'WebView2'
                ps1 = ROOT / 'ui' / 'open_panel_native.ps1'
                ps_args = ['-OwnerId', str(os.getpid()), '-Url', _URL,
                           '-LauncherRoot', str(PROJECT_ROOT),
                           '-Session', str(_SESSION),
                           '-Profile', str(Path(tempfile.gettempdir()) /
                                           'SmartP-webview2')]
            else:
                mode = 'pywebview'
                ps1 = ROOT / 'ui' / 'open_panel.ps1'
                ps_args = [str(os.getpid()), _URL, str(_SESSION)]
            if not ps1.is_file():
                _notify_failure(f'面板窗口脚本缺失：{ps1}')
                return {'ok': False, 'error': 'window script missing'}
            cmd = [_powershell(), '-NoProfile', '-STA', '-ExecutionPolicy',
                   'Bypass', '-File', str(ps1), *ps_args]
            _PROCESS = subprocess.Popen(
                cmd, cwd=str(ROOT), stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
            log(f'面板窗口已启动 PID={_PROCESS.pid}（{mode}）')
            if mode == 'pywebview':
                threading.Thread(target=_monitor_webview,
                                 args=(_SESSION,),
                                 name='SmartP-panel-monitor',
                                 daemon=True).start()
            else:
                threading.Thread(target=_monitor_window,
                                 args=(_PROCESS, _SESSION),
                                 name='SmartP-panel-monitor',
                                 daemon=True).start()
            return {'ok': True, 'pid': _PROCESS.pid, 'mode': mode}
        except Exception as exc:  # noqa: BLE001
            _notify_failure(f'面板窗口启动失败：{exc!r}')
            return {'ok': False, 'error': str(exc)}


def close_panel() -> None:
    global _PROCESS
    with _LOCK:
        if _PROCESS is not None and _PROCESS.poll() is None:
            try:
                _PROCESS.terminate()
            except Exception:
                pass
        _PROCESS = None


def shutdown() -> None:
    global _SERVER
    close_panel()
    if _SERVER is not None:
        try:
            _SERVER.shutdown()
            _SERVER.server_close()
        except Exception:
            pass
        _SERVER = None
