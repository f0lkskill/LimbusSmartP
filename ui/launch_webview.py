# -*- coding: utf-8 -*-
"""打开 SmartP 设置面板窗口（pywebview / Edge Chromium）。

由 panel.py 以独立进程启动：
    --url        面板地址（含 token）
    --server-pid 宿主进程号；它退出时本窗口自动关闭
    --data-root  会话目录（锁文件、日志）
    --log-dir    日志目录（默认同 data-root）
"""
import argparse
import ctypes
import json
import os
import pathlib
import threading
import time


def _alive(pid):
    try:
        kernel = ctypes.windll.kernel32
        handle = kernel.OpenProcess(0x1000, False, int(pid))
        if not handle:
            return False
        kernel.CloseHandle(handle)
        return True
    except Exception:
        return False


def _log(root, message):
    """不创建日志文件：只输出到 stdout（由宿主丢弃或捕获）。"""
    print(f'[SmartP-webview] {message}', flush=True)


def _acquire_lock(path, server_pid):
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
    except Exception:
        data = {}
    if data.get('server_pid') == server_pid and _alive(data.get('pid', 0)):
        return False
    try:
        path.unlink(missing_ok=True)
    except OSError:
        pass
    try:
        fd = os.open(str(path), os.O_CREAT | os.O_EXCL | os.O_WRONLY)
        os.write(fd, json.dumps({'pid': os.getpid(),
                                 'server_pid': server_pid}).encode('utf-8'))
        os.close(fd)
        return True
    except OSError:
        return False


def _dpi():
    try:
        user32 = ctypes.windll.user32
        try:
            if user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4)):
                return
        except AttributeError:
            pass
        try:
            ctypes.windll.shcore.SetProcessDpiAwareness(2)
        except Exception:
            user32.SetProcessDPIAware()
    except Exception:
        pass


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--url', required=True)
    parser.add_argument('--server-pid', type=int, required=True)
    parser.add_argument('--data-root', required=True)
    parser.add_argument('--log-dir', default='')
    args = parser.parse_args()
    root = pathlib.Path(args.log_dir or args.data_root)
    root.mkdir(parents=True, exist_ok=True)
    _log(root, f'start pid={os.getpid()} server={args.server_pid}')
    if not _alive(args.server_pid):
        _log(root, 'server pid not alive, exit')
        return 0
    lock = root / 'smartp-webview-window.json'
    if not _acquire_lock(lock, args.server_pid):
        _log(root, 'window already exists, exit')
        return 0
    _dpi()
    try:
        import webview
    except Exception as exc:
        _log(root, f'pywebview import failed: {exc}')
        return 1
    window = webview.create_window(
        '智能P键 设置', args.url,
        width=920, height=720, min_size=(720, 520),
        background_color='#17191d', text_select=True)
    finished = threading.Event()

    def watch_server():
        while not finished.is_set():
            if not _alive(args.server_pid) or not lock.is_file():
                try:
                    window.destroy()
                except Exception:
                    pass
                return
            time.sleep(0.4)

    try:
        webview.start(watch_server, gui='edgechromium')
    finally:
        finished.set()
        try:
            if lock.is_file():
                data = json.loads(lock.read_text(encoding='utf-8'))
                if data.get('pid') == os.getpid():
                    lock.unlink()
        except Exception:
            pass
        _log(root, 'exit')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
