#include "windows/MWindowImpl.h"
#include "windows/MGlobalImpl.h"
#include "windows/MWindowsHelpers.h"

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwmapi.h>

#include <cassert>

namespace MW
{
    MWindowImpl::MWindowImpl(const MWindowDesc& desc)
    : global{MGlobal::Get()}
    , state1{}
    , state2{}
    {
        state_change.store(false,std::memory_order_release);
        alive.store(true,std::memory_order_release);
        front_state = &state1;
        back_state = &state2;

        state2.desc = desc;
        float scale = 0;

        // Windows forces a caption onto every overlapped window, even with decorated = false.
        // The cached style must include it, or draw area <-> frame conversions are wrong.
        state2.windowStyle |= WS_OVERLAPPED | WS_CAPTION;
        if(state2.desc.resizable)
            state2.windowStyle |= (WS_THICKFRAME | WS_MAXIMIZEBOX);
        if(state2.desc.decorated)
            state2.windowStyle |= (WS_SYSMENU | WS_MINIMIZEBOX);

        DWORD curStyle = 0;
        RECT createRect{};  // whole window, physical

        if(desc.mode == MWindowMode::Windowed)
        {
            curStyle = state2.windowStyle;
            scale = global->monitorFromPoint(desc.rect.topLeft()).dpiScale;

            state2.currentRect = MRectToRECT(desc.rect, scale);
            createRect = clientToFrame(state2.currentRect, curStyle, static_cast<UINT>(scale*96.0f));
        }
        else
        {
            auto m = global->getMonitor(desc.monitor);
            assert(m && "Fatal: Invalid Monitor ID passed at creation!");
            MMonitor& mon { m.value() };
            scale = mon.dpiScale;
            state2.desc.rect = mon.rect;
            state2.currentRect = MRectToRECT(mon.rect,scale);

            scale = mon.dpiScale;

            curStyle = WS_POPUP;
            createRect = state2.currentRect;

            state2.preFullscreenRect = MRectToRECT(desc.rect, scale);
        }

        if(desc.visible)
            curStyle |= WS_VISIBLE;

        HWND hw = CreateWindowExW(
            WS_EX_APPWINDOW,
            L"MWindow",
            toWide(desc.title).c_str(),
            curStyle,
            createRect.left,
            createRect.top,
            createRect.right - createRect.left,
            createRect.bottom - createRect.top,
            nullptr,
            nullptr,
            GetModuleHandle(nullptr),
            nullptr
        );
        if(!hw)
        {
            // Not registered, so MGlobal doesn't own it: MWindow::create() sees
            // isAlive() == false, deletes it and returns an invalid view.
            alive.store(false,std::memory_order_release);
            return;
        }
        id = global->registerWindow(reinterpret_cast<void*>(hw), this);
        windowDpi = GetDpiForWindow(hw); // once: no message has reported it yet

        SetWindowLongPtr(hw, GWLP_USERDATA, (LONG_PTR)global);

        // CreateWindowExW (with WS_VISIBLE) synchronously dispatches WM_SETFOCUS/WM_SIZE/etc.
        // before returning — before GWLP_USERDATA above was even set, so MWindowWndProc
        // couldn't resolve this window and silently dropped them. State is unaffected (it's
        // computed directly above/below, not from catching those messages), but the initial
        // MFocusChangeEvent is otherwise unrecoverable: there's no isFocused() accessor, so
        // this is the only way an app can ever learn it has focus. Query and push it now that
        // the window is registered and push() can resolve it.
        bool hasFocus = (GetFocus() == hw);
        state2.focused = hasFocus;
        if(hasFocus)
        {
            // The dropped WM_SETFOCUS also never reached onFocusGained(): without this the
            // keyboard gate stays closed. For the first window this is the app gaining focus,
            // so it also reads the real Caps/Num Lock state at startup.
            global->onFocusGained(id);
            global->push(MFocusChangeEvent{true}, hw);
        }

        MMonitor mon = global->monitorFromHandle(MonitorFromWindow(hw, MONITOR_DEFAULTTONEAREST)).value();
        state2.desc.monitor = mon.id;

        // Messages sent during CreateWindowExW were dropped (see above), so the cached
        // rects are computed here. Later changes arrive through WM_WINDOWPOSCHANGED,
        // WM_MOVE and WM_SIZE.
        if(desc.mode == MWindowMode::Windowed)
        {
            const UINT dpi = static_cast<UINT>(mon.dpiScale*96.0f);
            RECT client = MRectToRECT(state2.desc.rect, mon.dpiScale);
            RECT frame = clientToFrame(client, state2.windowStyle, dpi);

            if(state2.desc.centered)
            {
                // Centers the whole window; desc.rect's position only picks the monitor
                RECT mon_rc = MRectToRECT(mon.rect,mon.dpiScale);
                const LONG x = mon_rc.left + ((mon_rc.right - mon_rc.left) - (frame.right - frame.left)) / 2;
                const LONG y = mon_rc.top  + ((mon_rc.bottom - mon_rc.top) - (frame.bottom - frame.top)) / 2;
                OffsetRect(&client, x - frame.left, y - frame.top);
                OffsetRect(&frame,  x - frame.left, y - frame.top);
            }

            state2.currentRect = client;
            state2.frameRect = frame;
            state2.desc.rect = RECTToMRect(client, mon.dpiScale);

            SetWindowPos(hw,nullptr,
                frame.left, frame.top,
                frame.right-frame.left, frame.bottom-frame.top,
                SWP_NOZORDER | SWP_NOACTIVATE);
        }
        else
        {
            state2.frameRect = state2.currentRect;
            if(state2.desc.centered)
            {
                // Where the window goes when it leaves fullscreen
                RECT mon_rc = MRectToRECT(mon.rect,mon.dpiScale);
                RECT wa{ MRectToRECT(desc.rect,mon.dpiScale) };
                OffsetRect(&wa,
                    mon_rc.left + ((mon_rc.right - mon_rc.left) - (wa.right - wa.left)) / 2 - wa.left,
                    mon_rc.top  + ((mon_rc.bottom - mon_rc.top) - (wa.bottom - wa.top)) / 2 - wa.top);
                state2.preFullscreenRect = wa;
            }
        }
        liveClientRect = state2.currentRect;
        if(state2.desc.icon.has_value())
        {
            icon_handle = createHIconFromRGBA(*state2.desc.icon);
            if(icon_handle)
            {
                SendMessageW(hw, WM_SETICON, ICON_BIG,   (LPARAM)icon_handle);
                SendMessageW(hw, WM_SETICON, ICON_SMALL, (LPARAM)icon_handle);
            }
        }
        if(state2.desc.cursor.has_value())
        {
            // No message to send — the OS pulls the cursor via WM_SETCURSOR on every
            // mouse move over the client area, so just having cursor_handle ready is enough.
            cursor_handle = createHCursorFromRGBA(*state2.desc.cursor);
        }

        state1 = state2;
        hwnd = hw;
    }

    // Only MGlobal deletes windows, and it removes the entry from its list first,
    // so messages DestroyWindow() sends can no longer reach this object.
    MWindowImpl::~MWindowImpl() {
        if(mouseCaptured) releaseMouseCaptureInternal();
        alive.store(false,std::memory_order_release);
        if(hwnd)
            DestroyWindow(hwnd);
        hwnd = nullptr;
        if(icon_handle)
        {
            DestroyIcon(icon_handle);
            icon_handle = nullptr;
        }
        if(cursor_handle)
        {
            DestroyCursor(cursor_handle);
            cursor_handle = nullptr;
        }
    }

    MWindowID MWindowImpl::getId() const {
        return id;
    }

    MWindowImpl::MWindowState const* MWindowImpl::getFrontStatePtr() const {
        return front_state;
    }

    MWindowImpl::MWindowState* MWindowImpl::getBackStatePtr() const {
        return back_state;
    }

    void MWindowImpl::placeWindow(const RECT& client, DWORD style, UINT flags) {
        const RECT frame = clientToFrame(client, style, windowDpi);

        // Moving onto a monitor with another DPI sends WM_DPICHANGED from inside this call
        placement = client;
        SetWindowPos(hwnd, nullptr,
            frame.left, frame.top,
            frame.right - frame.left, frame.bottom - frame.top,
            flags | SWP_NOZORDER | SWP_NOACTIVATE);
        placement.reset();
    }

    void MWindowImpl::setStateChange() { state_change.store(true,std::memory_order_release); }
        
    void MWindowImpl::handleStateRequests() {
        // The flag stays set: it also covers OS changes recorded since the last poll(),
        // which syncState() still has to publish.
        if(!state_change.load(std::memory_order_acquire)) return;

        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& back = *getBackStatePtr();
        MWindowState& front = *front_state;      // Only time this is allowed

        auto recalculateMonitor = 
        [](HANDLE& current,const RECT& rc)
        {
            HANDLE hMon = MonitorFromRect(&rc,MONITOR_DEFAULTTONEAREST);
            if(hMon == current)
                return false;
            else {
                current = hMon;
                return true;
            }
        };

        if(back.desc.visible != front.desc.visible)
        {
            if(back.desc.visible) 
            {
                ShowWindow(hwnd, SW_SHOW);
                front.desc.visible = true;
            }
            else
            {
                ShowWindow(hwnd, SW_HIDE);
                front.desc.visible = false;
            }
        }
        if(back.desc.title != front.desc.title)
        {
            SetWindowTextW(hwnd, toWide(back.desc.title).c_str());
            front.desc.title = back.desc.title;
        }
        if(back.desc.textInputEnabled != front.desc.textInputEnabled)
        {
            front.desc.textInputEnabled = back.desc.textInputEnabled;
        }
        if(back.desc.pointerCoordSpace != front.desc.pointerCoordSpace)
        {
            front.desc.pointerCoordSpace = back.desc.pointerCoordSpace;
        }
        if(back.iconVersion != front.iconVersion)
        {
            HICON newIcon = back.desc.icon.has_value() ? createHIconFromRGBA(*back.desc.icon) : nullptr;
            if(newIcon)
            {
                SendMessageW(hwnd, WM_SETICON, ICON_BIG,   (LPARAM)newIcon);
                SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)newIcon);

                if(icon_handle) DestroyIcon(icon_handle);
                icon_handle = newIcon;
            }
            front.desc.icon   = back.desc.icon;
            front.iconVersion = back.iconVersion;
        }
        if(back.cursorVersion != front.cursorVersion)
        {
            HCURSOR newCursor = back.desc.cursor.has_value() ? createHCursorFromRGBA(*back.desc.cursor) : nullptr;
            if(newCursor)
            {
                if(cursor_handle) DestroyCursor(cursor_handle);
                cursor_handle = newCursor;

                POINT p{};
                if(GetCursorPos(&p) && WindowFromPoint(p) == hwnd)
                    SetCursor(cursor_handle); // re-apply immediately if already hovered
            }
            front.desc.cursor   = back.desc.cursor;
            front.cursorVersion = back.cursorVersion;
        }
        if(back.desc.rect.size() != front.desc.rect.size())
        {   
            // Size only: the position is compared (and applied) separately below
            front.desc.rect.width = back.desc.rect.width;
            front.desc.rect.height = back.desc.rect.height;
            RECT r{0,0,0,0};
            UINT dpi = static_cast<UINT>((float)global->getMonitor(back.desc.monitor).value().dpiScale*96.0f);
            // With a move pending too, the move below applies both at once: sizing first,
            // on the old monitor, would record the size at the wrong DPI.
            if(back.desc.mode == MWindowMode::Windowed
                && back.desc.rect.topLeft() == front.desc.rect.topLeft())
            {
                r = back.currentRect;

                AdjustWindowRectExForDpi(&r, back.windowStyle, FALSE, 0, dpi);

                HANDLE h = global->handleFromID(back.desc.monitor).value();
                if(recalculateMonitor(h,r))
                {
                    MMonitor new_mon = global->monitorFromHandle(h).value();
                    dpi = static_cast<UINT>((float)new_mon.dpiScale*96.0f);
                    r = MRectToRECT(back.desc.rect,dpi/96.0f);
                    // A pure resize doesn't move the window, but its logical position
                    // changes with the scale
                    OffsetRect(&r, liveClientRect.left - r.left, liveClientRect.top - r.top);
                    back.desc.rect.x = r.left / new_mon.dpiScale;
                    back.desc.rect.y = r.top  / new_mon.dpiScale;
                    front.desc.rect.x = back.desc.rect.x;
                    front.desc.rect.y = back.desc.rect.y;
                    global->push(MMoveEvent{back.desc.rect.topLeft()}, hwnd);
                    front.currentRect = r;
                    back.currentRect = r;

                    global->push(MMonitorChangeEvent{back.desc.monitor,new_mon.id},hwnd);
                    back.desc.monitor = new_mon.id;
                    front.desc.monitor = back.desc.monitor;
                }

                placeWindow(back.currentRect, back.windowStyle, SWP_NOMOVE);
            }
        }
        if(back.preFullscreenRect != front.preFullscreenRect)
        {
            front.preFullscreenRect = back.preFullscreenRect;
        }
        if(back.desc.rect.topLeft() != front.desc.rect.topLeft())
        {
            UINT dpi = static_cast<UINT>((float)global->getMonitor(back.desc.monitor).value().dpiScale*96.0f);
            if(back.desc.mode == MWindowMode::Windowed)
            {
                front.desc.rect = back.desc.rect;
                RECT r = back.currentRect;

                HANDLE h = global->handleFromID(back.desc.monitor).value();
                if(recalculateMonitor(h,r))
                {
                    MMonitor new_mon = global->monitorFromHandle(h).value();
                    dpi = static_cast<UINT>((float)new_mon.dpiScale*96.0f);
                    r = MRectToRECT(back.desc.rect,dpi/96.0f);
                    front.currentRect = r;
                    back.currentRect = r;

                    global->push(MMonitorChangeEvent{back.desc.monitor,new_mon.id}, hwnd);
                    back.desc.monitor = new_mon.id;
                    front.desc.monitor = back.desc.monitor;
                }

                placeWindow(back.currentRect, back.windowStyle, 0);
            }
        }
        if(back.desc.mode != front.desc.mode)
        {
            front.desc.mode = back.desc.mode;
            UINT dpi = static_cast<UINT>(global->getMonitor(back.desc.monitor).value().dpiScale*96.0f);
            DWORD style = back.desc.visible ? WS_VISIBLE : 0;
            if(back.desc.mode == MWindowMode::Windowed)
            {
                style |= back.windowStyle;
                RECT client = back.preFullscreenRect;

                // setTopLeftCorner() during fullscreen may have put it on another monitor;
                // the rect is still expressed in this monitor's scale then.
                HANDLE h = global->handleFromID(back.desc.monitor).value();
                if(recalculateMonitor(h,client))
                {
                    MMonitor new_mon = global->monitorFromHandle(h).value();
                    const MRect logical = RECTToMRect(client, dpi/96.0f);
                    dpi = static_cast<UINT>(new_mon.dpiScale*96.0f);
                    client = MRectToRECT(logical, dpi/96.0f);

                    global->push(MMonitorChangeEvent{back.desc.monitor,new_mon.id}, hwnd);
                    back.desc.monitor = new_mon.id;
                    front.desc.monitor = back.desc.monitor;
                }

                SetWindowLongW(hwnd, GWL_STYLE, style);
                placeWindow(client, style, SWP_FRAMECHANGED);
                back.currentRect = client;
                front.currentRect = client;
                front.desc.rect = RECTToMRect(client,dpi/96.0f);
                back.desc.rect = front.desc.rect;
            }
            else
            {
                style |= WS_POPUP;
                back.preFullscreenRect = back.currentRect;
                front.preFullscreenRect = back.preFullscreenRect;
                front.desc.rect = global->getMonitor(back.desc.monitor).value().rect;
                back.desc.rect = front.desc.rect;
                RECT rect = MRectToRECT(back.desc.rect,dpi/96.0f);
                back.currentRect = rect;
                front.currentRect = rect;
                SetWindowLongW(hwnd, GWL_STYLE, style);
                SetWindowPos(hwnd, nullptr,
                    rect.left,
                    rect.top,
                    rect.right - rect.left,
                    rect.bottom - rect.top,
                    SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        if(mouseCaptured) updateCaptureClip();
    }

    void MWindowImpl::syncState() {
        if(!state_change.load(std::memory_order_acquire)) return;
        state_change.store(false, std::memory_order_release);

        std::lock_guard<std::mutex> lock(back_state_lock);

        auto* temp = back_state;
        back_state = front_state;
        front_state = temp;

        *back_state = *front_state;
    }

    void MWindowImpl::onMonitorChange() {
        auto* state = getBackStatePtr();
        MMonitor new_mon = global->monitorFromHandle(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST)).value();

        if(new_mon.id != state->desc.monitor)
        {
            global->push(MMonitorChangeEvent{state->desc.monitor, new_mon.id}, hwnd);
            state->desc.monitor = new_mon.id;
        }
        if(state->desc.mode == MWindowMode::Windowed)
        {
            RECT r{MRectToRECT(state->desc.rect,new_mon.dpiScale)};
            // The window isn't moved here, so keep the draw area origin the OS reported
            OffsetRect(&r, liveClientRect.left - r.left, liveClientRect.top - r.top);
            if(r != state->currentRect) {
                state->currentRect = r;
                state->desc.rect.x = liveClientRect.left / new_mon.dpiScale;
                state->desc.rect.y = liveClientRect.top  / new_mon.dpiScale;
                setStateChange();
                AdjustWindowRectExForDpi(&r, state->windowStyle,FALSE, 0,static_cast<UINT>(new_mon.dpiScale*96.f));
                SetWindowPos(hwnd, nullptr,0,0,
                        r.right-r.left, r.bottom-r. top,
                        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        else {
            if(new_mon.rect != state->desc.rect)
            {
                if(new_mon.rect.size() != state->desc.rect.size())
                {
                    state->desc.rect.width = new_mon.rect.width;
                    state->desc.rect.height = new_mon.rect.height;
                    global->push(MResizeEvent{state->desc.rect.size()}, hwnd);
                    state->currentRect = MRectToRECT(state->desc.rect,new_mon.dpiScale);
                    RECT& r = state->currentRect;
                    SetWindowPos(hwnd, nullptr, 0,0,
                        r.right - r.left,
                        r.bottom - r.top,
                        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE
                    );
                }
                if(new_mon.rect.topLeft() != state->desc.rect.topLeft())
                {
                    state->desc.rect.x = new_mon.rect.x;
                    state->desc.rect.y = new_mon.rect.y;
                    global->push(MMoveEvent{state->desc.rect.topLeft()}, hwnd);
                    state->currentRect = MRectToRECT(state->desc.rect,new_mon.dpiScale);
                    RECT& r = state->currentRect;
                    SetWindowPos(hwnd, nullptr,r.left,r.top,0,0,
                        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
                    );
                }
            }
        }
    }

    // Lifecycle

    void MWindowImpl::show() {
        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();

        if(state.desc.visible == true) return;
        state.desc.visible = true;
        state_change.store(true,std::memory_order_release);
    }

    void MWindowImpl::hide() {
        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();

        if(state.desc.visible == false) return;
        state.desc.visible = false;
        state_change.store(true,std::memory_order_release);
    }

    void MWindowImpl::close() {
        alive.store(false,std::memory_order_release);
    }

    bool MWindowImpl::isAlive() const {
        return alive.load(std::memory_order_acquire);
    }

    bool MWindowImpl::isVisible() const {
        return getFrontStatePtr()->desc.visible;
    }

    // Properties

    void MWindowImpl::setTitle(const std::string& title) {
        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();

        if(state.desc.title == title) return;
        state.desc.title = title;
        state_change.store(true,std::memory_order_release);
    }

    std::string MWindowImpl::getTitle() const {
        return getFrontStatePtr()->desc.title;
    }

    void MWindowImpl::setTextInputEnabled(bool enabled) {
        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();

        if(state.desc.textInputEnabled == enabled) return;
        state.desc.textInputEnabled = enabled;
        state_change.store(true,std::memory_order_release);
    }

    bool MWindowImpl::isTextInputEnabled() const {
        return getFrontStatePtr()->desc.textInputEnabled;
    }

    void MWindowImpl::setIcon(const MIconData& icon) {
        assert(icon.pixels.size() == static_cast<size_t>(icon.width) * icon.height * 4
            && "MWindowImpl::setIcon(): pixel buffer size must equal width * height * 4 (RGBA8)!");

        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();

        state.desc.icon = icon;   // copy — caller retains ownership of their own buffer
        state.iconVersion++;      // always bump; setIcon() is an explicit, deliberate call
        state_change.store(true,std::memory_order_release);
    }

    void MWindowImpl::setCursor(const MCursorData& cursor) {
        assert(cursor.pixels.size() == static_cast<size_t>(cursor.width) * cursor.height * 4
            && "MWindowImpl::setCursor(): pixel buffer size must equal width * height * 4 (RGBA8)!");

        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();

        state.desc.cursor = cursor; // copy — caller retains ownership of their own buffer
        state.cursorVersion++;      // always bump; setCursor() is an explicit, deliberate call
        state_change.store(true,std::memory_order_release);
    }

    void MWindowImpl::resize(MSize sz) {
        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();
        float scale = global->getMonitor(state.desc.monitor).value().dpiScale;

        if(state.desc.mode == MWindowMode::Windowed)
        {
            if(sz == state.desc.rect.size()) return;

            state.desc.rect.width = sz.width;
            state.desc.rect.height = sz.height;

            const RECT r = MRectToRECT(state.desc.rect,scale);
            state.currentRect.right  = state.currentRect.left + (r.right - r.left);
            state.currentRect.bottom = state.currentRect.top  + (r.bottom - r.top);
        }
        else
        {
            state.preFullscreenRect = {state.preFullscreenRect.left,state.preFullscreenRect.top,
                state.preFullscreenRect.left + static_cast<LONG>(sz.width*scale),
                state.preFullscreenRect.top + static_cast<LONG>(sz.height*scale)};
        }
        
        state_change.store(true,std::memory_order_release);
    }

    MSize MWindowImpl::getSize() const {
        return getFrontStatePtr()->desc.rect.size();
    }

    void MWindowImpl::setTopLeftCorner(MPoint p) {
        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();
        float scale = global->getMonitor(state.desc.monitor).value().dpiScale;

        if(state.desc.mode == MWindowMode::Windowed)
        {
            if(state.desc.rect.topLeft() == p) return;

            state.desc.rect.x = p.x;
            state.desc.rect.y = p.y;

            OffsetRect(&state.currentRect,
                static_cast<LONG>(p.x*scale) - state.currentRect.left,
                static_cast<LONG>(p.y*scale) - state.currentRect.top);
        }
        else
        {
            LONG width  = state.preFullscreenRect.right  - state.preFullscreenRect.left;
            LONG height = state.preFullscreenRect.bottom - state.preFullscreenRect.top;
            LONG left = static_cast<LONG>(p.x*scale);
            LONG top  = static_cast<LONG>(p.y*scale);
            state.preFullscreenRect = {left, top, left + width, top + height};
        }

        state_change.store(true,std::memory_order_release);
    }

    MPoint MWindowImpl::getTopLeftCorner() const {
        return getFrontStatePtr()->desc.rect.topLeft();
    }

    MRect MWindowImpl::getRect() const {
        return getFrontStatePtr()->desc.rect;
    }

    MRect MWindowImpl::getFullBounds() const {
        return RECTToMRect(getFrontStatePtr()->frameRect, getDpiScale());
    }

    void MWindowImpl::setPointerCoordSpace(MCoordSpace space) {
        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();

        if(state.desc.pointerCoordSpace == space) return;
        state.desc.pointerCoordSpace = space;
        state_change.store(true,std::memory_order_release);
    }

    MCoordSpace MWindowImpl::getPointerCoordSpace() const {
        return getFrontStatePtr()->desc.pointerCoordSpace;
    }

    MPoint MWindowImpl::getCursorPos() const {
        const MWindowState& state = *getFrontStatePtr();
        if(state.desc.pointerCoordSpace == MCoordSpace::Global)
            return global->getCursorPos();

        // Frozen while any window captures the mouse, like MW::getCursorPos()
        const POINT p = global->capturingWindowId.has_value() ? global->capturedCursorPhys : global->cursorPhys;
        const float scale = getDpiScale();
        return { (p.x - state.currentRect.left) / scale, (p.y - state.currentRect.top) / scale };
    }

    MPoint MWindowImpl::toEventSpace(POINT phys, MPoint globalPos) const {
        if(getFrontStatePtr()->desc.pointerCoordSpace == MCoordSpace::Global)
            return globalPos;

        // Subtract in physical px, then apply this window's scale: exact across mixed-DPI monitors
        const float scale = global->getMonitor(getBackStatePtr()->desc.monitor).value().dpiScale;
        return { (phys.x - liveClientRect.left) / scale, (phys.y - liveClientRect.top) / scale };
    }

    void MWindowImpl::setWindowMode(MWindowMode mode) {
        std::lock_guard<std::mutex> lock(back_state_lock);

        MWindowState& state = *getBackStatePtr();

        if(state.desc.mode == mode) return;
        if(state.desc.mode != MWindowMode::Windowed && mode != MWindowMode::Windowed) return;
        
        state.desc.mode = mode;
        state_change.store(true,std::memory_order_release);
    }
    MWindowMode MWindowImpl::getWindowMode() const {
        return getFrontStatePtr()->desc.mode;
    }

    MMonitorID MWindowImpl::getCurrentMonitorID() const {
        return getFrontStatePtr()->desc.monitor;
    }

    float MWindowImpl::getDpiScale() const {
        return global->getMonitor(getFrontStatePtr()->desc.monitor).value().dpiScale;
    }

    // Rendering

    MSize MWindowImpl::getPhysicalSize() const {
        auto& rc = getFrontStatePtr()->currentRect;
        return {static_cast<float>(rc.right-rc.left), static_cast<float>(rc.bottom-rc.top)};
    }

    MNativeWindow MWindowImpl::getNativeWindow() const {
        return MWindowsNativeWindow{reinterpret_cast<MOpaqueHandle>(hwnd),
            reinterpret_cast<MOpaqueHandle>(GetModuleHandle(nullptr))};
    }

    // Mouse capture — runs synchronously on the calling thread (main thread only),
    // unlike every other state-mutating method above which queues via back_state/state_change.

    bool MWindowImpl::startMouseCapture(bool hideCursor) {
        if(mouseCaptured) return true;                            // idempotent
        if(global->capturingWindowId.has_value()) return false;    // mutual exclusion: fail, no steal
        if(!getFrontStatePtr()->focused) return false;

        POINT p{};
        if(!GetCursorPos(&p)) return false;

        if(!PtInRect(&liveClientRect, p)) return false;            // cursor-inside-client-area check
        if(!ClipCursor(&liveClientRect)) return false;

        captureHidCursor = hideCursor;
        if(hideCursor) ShowCursor(FALSE);

        mouseCaptured = true;
        // Must snapshot BEFORE flipping capturingWindowId: getCursorPos() returns
        // capturedCursorPos once capturingWindowId is set, so reading it after would
        // just read the not-yet-initialized snapshot back into itself.
        global->capturedCursorPos = global->getCursorPos();
        global->capturedCursorPhys = global->cursorPhys;
        global->capturingWindowId = id;
        return true;
    }

    void MWindowImpl::endMouseCapture() {
        if(mouseCaptured) releaseMouseCaptureInternal();
    }

    bool MWindowImpl::isMouseCaptured() const {
        return mouseCaptured;
    }

    void MWindowImpl::releaseMouseCaptureInternal() {
        ClipCursor(nullptr);
        if(captureHidCursor)
        {
            ShowCursor(TRUE);
            captureHidCursor = false;
        }
        mouseCaptured = false;
        if(global->capturingWindowId == id)
            global->capturingWindowId.reset();
    }

    void MWindowImpl::updateCaptureClip() {
        if(!mouseCaptured) return;

        ClipCursor(&liveClientRect);
    }

} // namespace MW
