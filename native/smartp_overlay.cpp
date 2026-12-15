#include "smartp_overlay.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstring>
#include <mutex>
#include <string>

namespace smartp {
namespace {

constexpr wchar_t kClassName[] = L"SmartPLoadingOverlay";
constexpr int kWidth = 380;
constexpr int kHeight = 72;
constexpr UINT_PTR kSubclassId = 0x5350;

HWND g_hwnd = nullptr;
HANDLE g_ready = nullptr;
std::mutex g_text_lock;
wchar_t g_text[128] = L"";

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(RGB(23, 25, 29));
        FillRect(dc, &rc, bg);
        DeleteObject(bg);

        HBRUSH border = CreateSolidBrush(RGB(70, 130, 190));
        FrameRect(dc, &rc, border);
        DeleteObject(border);

        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(236, 241, 248));
        HFONT font = CreateFontW(
            20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH, L"Microsoft YaHei UI");
        HGDIOBJ old = SelectObject(dc, font);
        wchar_t text[128];
        {
            std::lock_guard<std::mutex> lock(g_text_lock);
            std::wcsncpy(text, g_text, 127);
            text[127] = L'\0';
        }
        DrawTextW(dc, text, -1, &rc,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, old);
        DeleteObject(font);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (msg == WM_ERASEBKGND)
        return 1;
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void PlaceOverOverlay(HWND hwnd) {
    HWND target = GetForegroundWindow();
    RECT rect = {0, 0, 0, 0};
    if (!target || !GetWindowRect(target, &rect) ||
        rect.right - rect.left < 200) {
        rect.left = 0;
        rect.top = 0;
        rect.right = GetSystemMetrics(SM_CXSCREEN);
        rect.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    int x = rect.left + ((rect.right - rect.left) - kWidth) / 2;
    int y = rect.top + 96;
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, kWidth, kHeight,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

DWORD WINAPI OverlayThread(LPVOID) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
            WS_EX_TRANSPARENT,
        kClassName, L"SmartP", WS_POPUP, 0, 0, kWidth, kHeight, nullptr,
        nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        SetEvent(g_ready);
        return 0;
    }
    SetLayeredWindowAttributes(hwnd, 0, 238, LWA_ALPHA);
    g_hwnd = hwnd;
    SetEvent(g_ready);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

void EnsureOverlay() {
    if (g_hwnd)
        return;
    if (!g_ready)
        g_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD tid = 0;
    HANDLE thread = CreateThread(nullptr, 0, OverlayThread, nullptr, 0, &tid);
    if (!thread)
        return;
    CloseHandle(thread);
    if (g_ready)
        WaitForSingleObject(g_ready, 500);
}

}  // namespace

void OverlayShow(const wchar_t *text) {
    EnsureOverlay();
    if (!g_hwnd)
        return;
    {
        std::lock_guard<std::mutex> lock(g_text_lock);
        std::wcsncpy(g_text, text ? text : L"", 127);
        g_text[127] = L'\0';
    }
    PlaceOverOverlay(g_hwnd);
    InvalidateRect(g_hwnd, nullptr, TRUE);
}

void OverlayHide() {
    if (!g_hwnd)
        return;
    ShowWindow(g_hwnd, SW_HIDE);
}

}  // namespace smartp
