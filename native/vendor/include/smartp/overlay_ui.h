#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <memory>

namespace smartp {

class ToggleBus;

// Independent Win32 layered window + Direct2D/DirectWrite overlay UI for SmartP v2.
// Renders on a dedicated UI thread via ID2D1DCRenderTarget + premultiplied 32-bit BGRA
// DIBSection + UpdateLayeredWindow. Never hooks DirectX Present or injects into Unity UGUI.
class OverlayUi {
public:
    OverlayUi();
    ~OverlayUi();

    OverlayUi(const OverlayUi&) = delete;
    OverlayUi& operator=(const OverlayUi&) = delete;
    OverlayUi(OverlayUi&&) = delete;
    OverlayUi& operator=(OverlayUi&&) = delete;

    // Launches the dedicated UI thread and creates the topmost layered overlay window.
    // Safe to call once; returns false if bus is null or window/D2D initialization fails.
    bool Start(ToggleBus* bus, HWND targetGameHwnd = nullptr, void (*userExit)() = nullptr, bool showOnStart = true);

    // Stops the UI thread, unregisters hotkeys, destroys the window, and joins cleanly.
    void Stop();

    void SetVisible(bool visible);
    void ToggleVisible();
    bool IsVisible() const;

    void SetCollapsed(bool collapsed);
    bool IsCollapsed() const;

    bool IsRunning() const;

    // Renders the exact Direct2D overlay surface offscreen to a PNG (via Windows Imaging
    // Component) or 32-bit BGRA BMP file (when outPath ends with .bmp).
    // If this OverlayUi was started with a bus, uses that bus; returns false if unbound.
    bool RenderOnceToPngOrBmp(const wchar_t* outPath, bool collapsed = false) const;

    // Static helper to render a snapshot directly from any ToggleBus without starting a thread.
    static bool RenderSnapshotToFile(ToggleBus* bus,
                                     const wchar_t* outPath,
                                     bool collapsed = false,
                                     float dpiScale = 1.0f);

    // Runs the live interactive overlay window synchronously on the calling thread
    // (for standalone SmartP.UiPreview.exe). Exits cleanly on WM_CLOSE / Esc / Quit.
    int RunStandalonePreview(ToggleBus* bus);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace smartp
