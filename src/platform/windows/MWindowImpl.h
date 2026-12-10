#ifndef M_WINDOWIMPL_H
#define M_WINDOWIMPL_H

#ifndef MPLATFORM_WINDOWS
    #error "src/platform/windows/MWindowImpl.h should not be included on the current platform!"
#endif

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <mutex>

#include "MWindow/MWindow.h"

namespace MW {
    class MGlobal;

    class MWindowImpl : public MWindow {
    public:
        struct MWindowState {
            bool focused = false;
            DWORD windowStyle = 0;      // saved before entering fullscreen
            RECT currentRect{};         // draw area, physical screen px; avoids comparing floats
            RECT frameRect{};           // whole window (GetWindowRect equivalent), physical
            RECT preFullscreenRect{};   // draw area, not adjusted for physical DPI
                                        // exstyle is always WS_EX_APPWINDOW
            MWindowDesc desc{};

            uint64_t iconVersion = 0;
            uint64_t cursorVersion = 0;
        };

    private:
        // Backend and identity
        MGlobal* global = nullptr;
        HWND hwnd = nullptr;
        MWindowID id = 0;

        // State synchronization
        std::atomic<bool> alive;
        std::atomic<bool> state_change;
        mutable std::mutex back_state_lock;

        // Double-buffered window state
        MWindowState* back_state = nullptr;
        MWindowState* front_state = nullptr;
        MWindowState state1{};
        MWindowState state2{};

        HICON icon_handle = nullptr;     // owned; DestroyIcon'd on replace/destroy
        HCURSOR cursor_handle = nullptr; // owned; DestroyCursor'd on replace/destroy

        // Draw area in physical screen px as last reported by the OS. Main thread only,
        // written by creation, WM_MOVE and WM_SIZE; never holds a pending request.
        RECT liveClientRect{};

        // DPI Windows currently uses for this window's title bar and borders. Read once at
        // creation, then kept up to date by WM_DPICHANGED. Main thread only.
        UINT windowDpi = 96;

        // Requested draw area (physical), set only while placeWindow() is inside SetWindowPos
        std::optional<RECT> placement;

        // SetWindowPos for a requested draw area, safe across monitors with different DPI
        void placeWindow(const RECT& client, DWORD style, UINT flags);

        bool mouseCaptured = false;
        bool captureHidCursor = false;   // whether *this* capture session called ShowCursor(FALSE)

        bool mouseTracking = false;      // WM_MOUSELEAVE armed state (per-window, TrackMouseEvent)
        wchar_t pendingSurrogate = 0;    // for WM_CHAR surrogate pair handling (per-window, since
                                          // keyboard focus — and thus WM_CHAR delivery — is per-window)

        void releaseMouseCaptureInternal();

    public:
        MWindowImpl(const MWindowDesc& desc);
        ~MWindowImpl() override;

        MWindowID getId() const override;

        inline MWindowState const* getFrontStatePtr() const;
        inline MWindowState* getBackStatePtr() const;
        void setStateChange();
        void handleStateRequests();
        void syncState();
        void onMonitorChange();

        // Lifecycle
        void show() override;
        void hide() override;
        void close() override;

        [[nodiscard]] bool isAlive() const override;
        [[nodiscard]] bool isVisible() const override;  // false when minimized

        // Properties (all logical)
        void setTitle(const std::string& title) override;
        std::string getTitle() const override;

        void setIcon(const MIconData& icon) override;
        void setCursor(const MCursorData& cursor) override;
        HCURSOR getCursorHandle() const { return cursor_handle; }

        void setTextInputEnabled(bool enabled) override;
        [[nodiscard]] bool isTextInputEnabled() const override;


        bool startMouseCapture(bool hideCursor) override;
        void endMouseCapture() override;
        [[nodiscard]] bool isMouseCaptured() const override;
        void updateCaptureClip();   // recomputes/re-applies ClipCursor; called from MWindowWndProc too

        // Internal WndProc bookkeeping — used only from MGlobalImpl.cpp's MWindowWndProc
        bool isMouseTracking() const { return mouseTracking; }
        void setMouseTracking(bool tracking) { mouseTracking = tracking; }
        wchar_t getPendingSurrogate() const { return pendingSurrogate; }
        void setPendingSurrogate(wchar_t s) { pendingSurrogate = s; }

        void resize(MSize sz) override;
        MSize getSize() const override; 

        void setTopLeftCorner(MPoint p) override;
        MPoint getTopLeftCorner() const override;

        MRect getRect() const override;
        MRect getFullBounds() const override;

        void setPointerCoordSpace(MCoordSpace space) override;
        MCoordSpace getPointerCoordSpace() const override;
        MPoint getCursorPos() const override;

        // Main thread only. `global` is the logical desktop position of the physical
        // point `phys`; returns the position to put into this window's events.
        MPoint toEventSpace(POINT phys, MPoint global) const;
        RECT& getLiveClientRect() { return liveClientRect; }
        void setWindowDpi(UINT dpi) { windowDpi = dpi; }
        // For WM_DPICHANGED: the placement in progress, handed out at most once so a window
        // straddling two monitors can't bounce between their scales forever.
        std::optional<RECT> takePlacement() {
            auto p = placement;
            placement.reset();
            return p;
        }

        void setWindowMode(MWindowMode mode) override;
        MWindowMode getWindowMode() const override;

        // Which monitor this window currently lives on (dominant monitor)
        MMonitorID getCurrentMonitorID() const override;

        // DPI scale of the current monitor
        float getDpiScale() const override;

        // Rendering
        MSize getPhysicalSize() const override;

        MNativeWindow getNativeWindow() const override;
    };
}

#endif