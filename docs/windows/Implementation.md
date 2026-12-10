# MWindow — Windows Implementation Design Document

This document captures every design decision made during the Windows (Win32) implementation of MWindow.

---

## 1. Overview

MWindow is a thin, cross-platform C++17 window abstraction. It creates windows, receives input events, and hands native surface handles to a renderer. It does not render anything itself.

**Namespace:** `MW`  
**Main class:** `MW::MWindow` (pure virtual)  
**Concrete Win32 class:** `MWindowImpl : public MW::MWindow`  
**Standard:** C++17  
**Build:** CMake 3.24+

---

## 2. Public API (Final — source of truth)

```cpp
namespace MW {

    void init(const MInitConfig& config = {});
    void shutdown();

    // Drains the event queue, walks each event through registered handler chains
    void poll();

    MEventHandlerID registerGlobalEventHandler(MEventHandler ha);
    void            unregisterGlobalEventHandler(MEventHandlerID id);

    std::vector<MMonitor>   getConnectedMonitors();
    std::optional<MMonitor> getMonitor(MMonitorID id);
    std::optional<MMonitor> getPrimaryMonitor();
    bool                    isMonitorConnected(MMonitorID id);

    bool isGamepadSlotActive(MGamepadSlot id);
    std::vector<MGamepadSlot> getActiveGamepadSlots();

    MPoint getCursorPos();
    MMods getMods();
    bool isKeyHeld(MKey key);

    const std::vector<MDeviceState>& getInputState(); // MUST re-query per frame !!!

    class MWindowView;

    // Owned by MWindow (MGlobal). User code never holds one: it uses MWindowView.
    class MWindow {
    public:
        void executeHandlerChain(const MEvent& ev); // Don't call this!

        MEventHandlerID registerEventHandler(MEventHandler ha);
        void            unregisterEventHandler(MEventHandlerID id);

        virtual ~MWindow() = default;

        virtual MWindowID getId() const = 0;

        virtual void show()  = 0;
        virtual void hide()  = 0;
        virtual void close() = 0;

        [[nodiscard]] virtual bool isAlive() const = 0;
        [[nodiscard]] virtual bool isVisible() const = 0;  // false when minimized too

        virtual void        setTitle(const std::string& title) = 0;
        virtual std::string getTitle() const = 0; // by value: the front state can be swapped at any poll()

        virtual void setIcon(const MIconData& icon) = 0;
        virtual void setCursor(const MCursorData& cursor) = 0;

        virtual void setTextInputEnabled(bool enabled) = 0;
        [[nodiscard]] virtual bool isTextInputEnabled() const = 0;

        // Every coordinate in logical desktop space. Size and position refer to the
        // draw area (client area). getFullBounds() is the whole window.

        virtual void     resize(MSize sz) = 0;
        virtual MSize getSize()  const = 0;

        virtual void  setTopLeftCorner(MPoint p) = 0;
        virtual MPoint getTopLeftCorner() const = 0;

        virtual MRect getRect() const = 0;
        virtual MRect getFullBounds() const = 0;

        virtual void        setPointerCoordSpace(MCoordSpace space) = 0;
        virtual MCoordSpace getPointerCoordSpace() const = 0;
        virtual MPoint      getCursorPos() const = 0;

        virtual void        setWindowMode(MWindowMode mode) = 0;
        virtual MWindowMode getWindowMode() const = 0;

        virtual MMonitorID getCurrentMonitorID() const = 0;

        virtual float getDpiScale() const = 0;

        // Physical pixels - cast to an integer type
        virtual MSize getPhysicalSize() const = 0;

        virtual MNativeWindow getNativeWindow() const = 0;

        // MAIN-THREAD ONLY — unlike every other method here. Executes synchronously:
        // returns false immediately unless this window is currently focused AND the
        // cursor is inside its client area. See docs/Threading.md.
        virtual bool startMouseCapture(bool hideCursor = true) = 0;
        virtual void endMouseCapture() = 0;
        [[nodiscard]] virtual bool isMouseCaptured() const = 0;

        // MAIN-THREAD ONLY. Returns an invalid view if CreateWindowExW fails.
        [[nodiscard]] static MWindowView create(const MWindowDesc& desc);
    };

    // Non-owning view: holds only the window id. Every method mirrors the MWindow
    // method of the same name (all const, getTitle() by value), plus:
    class MWindowView {
    public:
        static constexpr MWindowID       InvalidID        = std::numeric_limits<MWindowID>::max();
        static constexpr MEventHandlerID InvalidHandlerID = std::numeric_limits<MEventHandlerID>::max();

        MWindowView() = default;                       // refers to no window
        explicit MWindowView(MWindowID id);

        MWindowID getId() const;
        bool operator==(const MWindowView&) const;
        bool operator!=(const MWindowView&) const;
        explicit operator bool() const;                // isAlive()

        // ... show(), close(), resize(), getSize(), startMouseCapture() and so on.
        // On a window that is gone: setters do nothing, getters return defaults,
        // registerEventHandler() returns InvalidHandlerID.
    private:
        MWindowID id = InvalidID;
    };
}
```

How a view call reaches the window (`src/MWindow.cpp`):

```cpp
std::shared_lock lock(global->window_lock);          // held for the whole call
if(MWindow* w = global->findWindowUnlocked(id))
    w->resize(sz);
```

None of the methods a view calls take `window_lock` themselves, so holding it can't deadlock.

---

## 3. Coordinate System

### Rule
Everything in MWindow uses **logical pixels** except `getPhysicalSize()` which returns physical pixels for GPU APIs.

### Logical pixel definition
A logical pixel = 1/96th of an inch. On a 96 DPI screen: 1 logical = 1 physical. On a 192 DPI screen: 1 logical = 2 physical.

```
dpiScale = dpi / 96.f
physical = logical * dpiScale
logical  = physical / dpiScale
```

### Win32 PerMonitorV2 coordinate rules
**Everything Win32 gives you and everything you pass to Win32 is physical pixels. There are no logical coordinates anywhere in the Win32 API.** MWindow translates at every boundary.

| API | Coordinates |
|---|---|
| `CreateWindowExW` x,y,w,h | All physical |
| `SetWindowPos` x,y,w,h | All physical |
| `GetWindowRect` | Physical |
| `GetClientRect` | Physical |
| `WM_SIZE` lParam w,h | Physical |
| `WM_MOVE` lParam x,y | Physical |
| `WM_MOUSEMOVE` lParam | Physical |
| `GetCursorPos` | Physical always |
| `WM_DPICHANGED` lParam RECT | Physical |
| `AdjustWindowRectExForDpi` | Physical in, physical out |

**Translation pattern:**
```
App (logical) → multiply by dpiScale → Win32 (physical)
Win32 (physical) → divide by dpiScale → App (logical)
```

### Virtual desktop space
All monitors mapped into one unified 2D logical coordinate space. X right, Y down. Primary monitor top-left = (0,0).

---

## 4. Architecture

### MGlobal — the hidden singleton
Never exposed publicly. Owns:
- Event queue (ring buffer)
- Monitor list
- Global input state (keyboard bits, cursor pos, mouse buttons)
- Touch state
- Stylus state
- Gamepad device list
- Notification window HWND
- Window entry list

### MWindowEntry — triple identity
```cpp
struct MWindowEntry {
    MWindowID    id;      // for the user / event tagging
    HWND         hwnd;    // for WndProc lookup
    MWindowImpl* window;  // for interacting with the instance
};

std::vector<MWindowEntry> windows; // flat vector, linear search — N is tiny
```

Lookup helpers on MGlobal:
```cpp
std::optional<MWindowID> idFromHWND(void* hwnd);
std::optional<MWindowImpl*> ptrFromHWND(void* hwnd);
std::optional<MWindowImpl*> ptrFromID(MWindowID id);
std::optional<MWindowID> getFocusedID();
```

`GWLP_USERDATA` stores `MGlobal*` on every HWND (both notification window and real windows).

---

## 5. Init Sequence

```cpp
// Not the real code
void MGlobal::init(const MInitConfig& config) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // Tells Windows
                                                                               // not to lie about DPI
    EnableMouseInPointer(FALSE);        // touchscreen → WM_POINTER only, no mouse synthesis
                                        // touchpad   → Windows mouse emulation (correct)
    initClock();
    createNotificationWindow();         // Never shown, just to receive messages
    registerRawInputDevices();          // arm BEFORE enumerating
    enumerateMonitors(ptr->monitors);
    if(!ignoreGamepads)
        decideGamepadBackend();         // GameInput or XInput fallback

    setup_finished = true;
}
```

### registerRawInput
```cpp
void MGlobal::registerRawInput() {
    RAWINPUTDEVICE rids[2]{};

    // Keyboard
    rids[0].usUsagePage = 0x01; // HID Generic Desktop
    rids[0].usUsage     = 0x06; // Keyboard
    rids[0].dwFlags     = RIDEV_INPUTSINK;
    rids[0].hwndTarget  = reinterpret_cast<HWND>(notificationHWND);

    // Mouse
    rids[1].usUsagePage = 0x01;
    rids[1].usUsage     = 0x02; // Mouse
    rids[1].dwFlags     = RIDEV_INPUTSINK;
    rids[1].hwndTarget  = reinterpret_cast<HWND>(notificationHWND);

    RegisterRawInputDevices(rids, 2, sizeof(RAWINPUTDEVICE));
}
```
This registers **interest in device classes**, not individual devices. Covers all current and future keyboards/mice automatically. `RIDEV_DEVNOTIFY` sends `WM_INPUT_DEVICE_CHANGE` — but we ignore it for keyboards/mice since we don't track them individually anymore.

---

## 6. Two WndProcs

### NotificationWndProc
Handles global state. Receives Raw Input via `RIDEV_INPUTSINK`.

```
WM_INPUT                →  keyboard + mouse events
WM_INPUT_DEVICE_CHANGE  →  ignored for keyboard/mouse; not used
WM_DISPLAYCHANGE        →  re-enumerate monitors
WM_DEVICECHANGE         →  re-enumerate monitors (hotplug)
```

### WindowWndProc
Handles per-window state. Registered for all real windows.

The shared `MWindow` class is registered with `CS_OWNDC` and no background brush. `CS_OWNDC` gives each window a private DC that lives as long as the window, so a renderer can `GetDC(hwnd)` once and keep the HDC (WGL's `wglMakeCurrent`/`SwapBuffers` expect that). There is no brush because the renderer owns every pixel.

```
WM_CLOSE              →  push MCloseRequestEvent only, do NOT DestroyWindow
WM_SIZE               →  update draw area size, visible flag; re-clip if capturing
WM_MOVE               →  update draw area origin (lParam); re-clip if capturing
WM_WINDOWPOSCHANGED   →  update frameRect from WINDOWPOS; always call DefWindowProc
WM_DPICHANGED         →  SetWindowPos with suggested rect, or with the requested rect if we caused it
WM_SETFOCUS           →  push MFocusChangeEvent{true}
WM_KILLFOCUS          →  push MFocusChangeEvent{false}; force-release mouse capture
WM_SHOWWINDOW         →  update visible state
WM_ERASEBKGND         →  return 1 (prevent GDI flicker)
WM_SETCURSOR          →  SetCursor(window's cursor_handle) when over HTCLIENT
WM_MOUSEMOVE          →  mouse enter/leave tracking + touchpad input
WM_MOUSELEAVE         →  push MMouseLeaveEvent
WM_CHAR               →  push MCharEvent (UTF-8)
WM_SYSCHAR            →  DefWindowProc only
WM_POINTERDOWN        →  touch begin / stylus down
WM_POINTERUPDATE      →  touch move / stylus move / stylus hover
WM_POINTERUP          →  touch end / stylus up
WM_POINTERENTER       →  stylus enter hover range
WM_POINTERLEAVE       →  stylus leave hover range
WM_POINTERCAPTURECHANGED → touch cancel / stylus cancel
```
`WM_DESTROY` is intentionally unhandled — a window is always removed from `MGlobal::windows` before `DestroyWindow()` runs (see "Window Lifecycle & Destruction" below), so by the time `WM_DESTROY` synchronously fires, `MWindowWndProc`'s own "unknown window" guard has already stopped it from reaching this switch at all.

---

## 7. State Caching

**All getters read from cached state. WndProc updates the cache. No syscalls at read time.**

```cpp
struct MWindowState {
    bool focused = false;
    DWORD windowStyle = 0;      // saved before entering fullscreen
    RECT currentRect{};         // draw area, physical screen px; avoids comparing floats
    RECT frameRect{};           // whole window (GetWindowRect equivalent), physical
    RECT preFullscreenRect{};   // draw area, not adjusted for physical DPI
                                // exstyle is always WS_EX_APPWINDOW
    MWindowDesc desc{};

    uint64_t iconVersion = 0;   // bumped by setIcon(); diffed front vs back — see section 10
    uint64_t cursorVersion = 0; // bumped by setCursor(); diffed front vs back — see section 11
};
struct MWindowDesc {
    std::string      title   = "MWindow";
    MRect            rect    = {100,100,800,600};
    MWindowMode      mode    = MWindowMode::Windowed;

    bool resizable  = true;     // best effort
    bool decorated  = true;     // best effort
    bool visible    = true;

    bool centered   = true;

    MMonitorID monitor;

    std::optional<MIconData> icon;   // nullopt = OS default icon — see section 10
    std::optional<MCursorData> cursor;   // nullopt = OS default cursor — see section 11

    bool textInputEnabled = true;   // if false, WM_CHAR (and IME-committed text) is discarded

    MCoordSpace pointerCoordSpace = MCoordSpace::Local;  // see "Draw area geometry" below
};
```

### Draw area geometry

Public position and size always mean the draw area (client area). Three physical-pixel rects are cached, all fed by messages:

| Rect | Where | Written by | Used for |
|---|---|---|---|
| `currentRect` | `MWindowState` (double-buffered) | `WM_MOVE` lParam (client origin), `WM_SIZE`, setters | `getRect()`, `getPhysicalSize()`, `window.getCursorPos()` |
| `frameRect` | `MWindowState` (double-buffered) | `WM_WINDOWPOSCHANGED` (`WINDOWPOS`) | `getFullBounds()` |
| `liveClientRect` | `MWindowImpl`, main thread only | creation, `WM_MOVE`, `WM_SIZE` | event position conversion, capture clip |

`liveClientRect` exists because `currentRect` in the back buffer already holds a pending `resize()` / `setTopLeftCorner()` target before the OS has applied it.

Setters take draw area values. Wherever `SetWindowPos` needs a window position, `clientToFrame()` (`AdjustWindowRectExForDpi` on the whole rect, pure computation) converts first. The cached `windowStyle` always contains `WS_CAPTION`, because Windows forces a caption onto overlapped windows even with `decorated = false`; without it the conversion would be wrong.

`resize()`, `setTopLeftCorner()` and leaving fullscreen go through `placeWindow()`. A request that lands on a monitor with another DPI is already sized for that monitor, but `SetWindowPos` still sends `WM_DPICHANGED` from inside the call, and its suggested rect would scale the size a second time. While `placeWindow()` runs, the handler keeps the requested draw area and only recomputes title bar and borders for the new DPI. `placeWindow()` itself computes them from `windowDpi`, the DPI Windows currently uses for the window (cached from `WM_DPICHANGED`), which near a monitor edge is not always the destination's. A resize and a move queued in the same frame are applied by one call. The handler does this once per call, so a window straddling two monitors can't loop. OS-driven moves (dragging, Win+Shift+arrow) still use the suggested rect.

`handleStateRequests()` leaves `state_change` set so that `syncState()` also publishes OS changes recorded between two `poll()` calls.

Pointer events: `MGlobal` caches the physical cursor (`cursorPhys`) next to the logical one. `MWindowImpl::toEventSpace()` returns the desktop position for `MCoordSpace::Global`, else `(physical - liveClientRect origin) / window DPI scale`. Cached device state stays in desktop space.

WndProc update examples:
```cpp
case WM_SIZE: {
    RECT& r {state->currentRect};
    LONG w = LOWORD(lParam);
    LONG h = HIWORD(lParam);

    if(!(r.right-r.left == w && r.bottom-r.top == h))
    {
        r.right += w - (r.right - r.left);
        r.bottom += h - (r.bottom - r.top);

        MMonitor new_mon = global->monitorFromHandle(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)).value();
        if(new_mon.id != state->desc.monitor)
        {
            global->push(MMonitorChangeEvent{state->desc.monitor,new_mon.id}, hwnd);
            state->desc.monitor = new_mon.id;
            mw->setStateChange();
        }
        state->desc.rect.width = (float)w / new_mon.dpiScale;
        state->desc.rect.height = (float)h / new_mon.dpiScale;
        mw->setStateChange();
        global->push(MResizeEvent{state->desc.rect.size()}, hwnd);
    }
}
case WM_DPICHANGED:
{
    const UINT dpi = LOWORD(wParam);
    RECT target = *reinterpret_cast<const RECT*>(lParam); // Windows' suggestion

    mw->setWindowDpi(dpi);
    if(auto client = mw->takePlacement()) // sent from inside our own SetWindowPos
        target = clientToFrame(*client, state->windowStyle, dpi);

    SetWindowPos(hwnd, nullptr, 
        target.left, target.top,
        target.right - target.left,
        target.bottom - target.top,
        SWP_NOZORDER | SWP_NOACTIVATE
    );
    return 1;
}
```

**Important:** Always call `DefWindowProc` for `WM_WINDOWPOSCHANGED` — it synthesizes `WM_SIZE` and `WM_MOVE` internally.

---

## 8. Window Lifecycle & Destruction

### Ownership — MGlobal is the only owner

`MWindow::create()` allocates the `MWindowImpl`. Its constructor registers it in `MGlobal::windows`, and from then on MGlobal owns it. User code only gets an `MWindowView` (the id). Nothing else ever deletes a window, so there is no double free. If `CreateWindowExW` fails, the constructor doesn't register, and `create()` deletes the object and returns an invalid view.

A window is deleted in exactly two places, and both remove the entry from the list **before** deleting:

- `MGlobal::destroyClosedWindows()`, the first step of `poll()`
- `MGlobal::~MGlobal()`, called by `shutdown()`, for windows still open

### close() — a request, carried out at the next poll()
```cpp
void MWindowImpl::close() {
    alive.store(false,std::memory_order_release); // isAlive() is false from now on
}

void MGlobal::destroyClosedWindows() {
    std::vector<MWindowImpl*> closed;
    {
        std::unique_lock lock(window_lock);       // waits for in-flight view calls
        // move every !isAlive() entry out of `windows` into `closed`
    }
    for(auto* window : closed)
        delete window;                            // outside the lock: see below
}

MWindowImpl::~MWindowImpl() {
    if(mouseCaptured) releaseMouseCaptureInternal(); // force-release before the HWND dies — see section 12
    alive.store(false,std::memory_order_release);
    if(hwnd)
        DestroyWindow(hwnd);
    hwnd = nullptr;
    // + DestroyIcon / DestroyCursor
}
```

The delete happens outside the lock because `DestroyWindow()` synchronously sends messages (`WM_KILLFOCUS`, `WM_DESTROY`, ...) to `MWindowWndProc`, which takes the shared lock. The entry is already gone by then, so those messages fall through to `DefWindowProc`.

The list is only modified on the main thread, by `create()`, `destroyClosedWindows()` and `~MGlobal`, so `poll()` can iterate it without a lock. Handlers that call `close()` only flip the flag, so nothing removes entries while `poll()` iterates.

### WM_CLOSE — notification only, never destroy
```cpp
case WM_CLOSE:
    global->pushEvent(entry->id, MCloseRequestEvent{});
    return 0; // do NOT call DefWindowProc — that calls DestroyWindow
```
The app decides whether to call `close()` after receiving `MCloseRequestEvent`. This is how "confirm quit" dialogs work.

### Message lifecycle
```
WM_CLOSE    → interception point, HWND still valid, interruptible
WM_DESTROY  → point of no return, HWND valid but dying
WM_NCDESTROY → HWND fully invalid, never use after this
```

### Window mode transitions
Both `Fullscreen` and `BorderlessFullscreen` are borderless at the MWindow level — exclusive fullscreen (mode switch) is the renderer's concern. Save/restore `GWL_STYLE` and window rect when transitioning.

---

## 9. Window Creation

```cpp
// scale is an assumption based on the top left of the window
// after there is a valid HWND the current monitor is queryable from the OS

HWND hw = CreateWindowExW(
    WS_EX_APPWINDOW,
    L"MWindow",
    toWide(desc.title).c_str(),
    curStyle,
    static_cast<int>(state2.desc.rect.x*scale),         // convert to physical
    static_cast<int>(state2.desc.rect.y*scale),
    static_cast<int>(state2.desc.rect.width*scale),
    static_cast<int>(state2.desc.rect.height*scale),
    nullptr,
    nullptr,
    GetModuleHandle(nullptr),
    nullptr
);

// Store MGlobal* for WndProc lookup
SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(global));

// Initialize state from desc BEFORE any getters are called
// Recalculate DPI, center window
```

### Initial messages are dropped, and why that's mostly fine
`CreateWindowExW` with `WS_VISIBLE` set synchronously dispatches several messages (`WM_SETFOCUS`, `WM_SIZE`, `WM_SHOWWINDOW`, ...) *before it returns* — before `GWLP_USERDATA` above is even set, so `MWindowWndProc` can't resolve the window yet and silently drops them via its "unknown window" guard.

This doesn't corrupt state: `MWindowState` is computed directly from `desc` and window-creation-time queries throughout this constructor, not by catching those particular messages. The one real, unrecoverable gap is the initial `MFocusChangeEvent` — there's no `isFocused()` accessor anywhere in the public API, so that event is the *only* way an app can ever learn its window has focus. (`MResizeEvent`/`MMoveEvent`/`MVisibilityChangeEvent` aren't similarly unrecoverable — `getRect()`/`getSize()`/`isVisible()` are synchronously queryable any time after `create()` returns.)

Fixed by querying and pushing it manually, right after the window is registered (so `push()` can resolve it) and `GWLP_USERDATA` is set:
```cpp
bool hasFocus = (GetFocus() == hw);
state2.focused = hasFocus;
if(hasFocus)
    global->push(MFocusChangeEvent{true}, hw);
```
Safe to query `GetFocus()` here specifically because every `SetWindowPos` call later in the constructor (centering, DPI rect adjustment) passes `SWP_NOACTIVATE`, so nothing after this point changes activation.

Considered and rejected: capturing `GWLP_USERDATA` earlier via `WM_NCCREATE`'s `lpCreateParams` (the general Win32-idiomatic fix, used by GLFW/SDL/Qt) would catch every dropped message, not just focus — but it also requires moving `registerWindow()` itself into the `WM_NCCREATE` handler, since `MWindowWndProc` needs both `global` *and* the registry entry to resolve `mw`. That's a real restructuring of window-creation/registration order for messages the app was never actually blind to (state-wise) in the first place — not worth it for the one gap that actually mattered.

---

## 10. Window Icon

### MIconData
```cpp
// include/MWindow/MIcon.h
// Raw RGBA8, row-major, top-to-bottom, straight (non-premultiplied) alpha.
// pixels.size() must equal width * height * 4.
struct MIconData {
    uint32_t              width  = 0;
    uint32_t              height = 0;
    std::vector<uint8_t>  pixels;
};
```
`MWindowDesc::icon` is `std::optional<MIconData>` — `nullopt` means "OS default icon." No `.ico`/`.png` parsing lives in MWindow; the caller supplies decoded pixels. One buffer is sent for both Win32 icon slots (`ICON_SMALL`, `ICON_BIG`) — no separate small/large variants.

### Building an HICON from raw RGBA8
```cpp
// src/platform/windows/MWindowsHelpers.h
HICON createHIconFromRGBA(const MIconData& icon);
```
- Builds a top-down 32bpp `BITMAPV5HEADER` DIB section via `CreateDIBSection`.
- Copies pixels swapping R and B — the DIB's `BI_BITFIELDS` layout stores bytes as B,G,R,A in memory, source is RGBA8.
- Builds an all-zero (opaque) 1bpp AND mask via `CreateBitmap` — standard technique for 32bpp icons whose alpha channel already carries real transparency.
- `CreateIconIndirect` **copies** both bitmaps internally — the two `HBITMAP`s must be `DeleteObject`'d immediately after regardless of success, or they leak.
- Returns `nullptr` on zero dimensions or a `pixels.size()` mismatch.

### Application timing — two different code paths
The icon is **not** applied through the usual diff machinery at construction time, because `state1 = state2;` (end of the `MWindowImpl` constructor) makes front/back state identical before `handleStateRequests()` ever runs — a diff would never fire for it. So:

- **At creation:** if `desc.icon` has a value, build the `HICON` and `SendMessageW(hwnd, WM_SETICON, ...)` directly, right after `CreateWindowExW` succeeds.
- **At runtime (`setIcon()`):** goes through the normal double-buffered diff path — an `iconVersion` counter (not `MIconData` equality) is bumped in the setter and diffed in `handleStateRequests()`, avoiding an O(n) buffer comparison on every unrelated state change.

```cpp
// MWindowState (see section 7) — internal bookkeeping only, not part of MWindowDesc
uint64_t iconVersion = 0;

void MWindowImpl::setIcon(const MIconData& icon) {
    assert(icon.pixels.size() == static_cast<size_t>(icon.width) * icon.height * 4);
    std::lock_guard<std::mutex> lock(back_state_lock);
    MWindowState& state = *getBackStatePtr();
    state.desc.icon = icon;   // copy — caller keeps ownership of their buffer
    state.iconVersion++;      // always bump — no early-out, unlike setTitle
    state_change.store(true, std::memory_order_release);
}
```

### Ownership and cleanup
The live `HICON` is a plain member of `MWindowImpl` (`icon_handle`), **not** stored inside the double-buffered `MWindowState` — `MWindowState` gets wholesale-copied (`state1 = state2` at construction, `*back = *front` in `syncState()`), and a raw handle must have exactly one owner responsible for `DestroyIcon`. The previous `icon_handle` is destroyed right before being replaced (both in the initial apply path — n/a, nothing to replace yet — and in `handleStateRequests()`), and once more in `~MWindowImpl()` for the final one.

### Known limitation
If `desc.visible == true`, the window is created with `WS_VISIBLE` already set, before the initial `WM_SETICON` call runs a few lines later — a possible one-frame flash of the default OS icon. Pre-existing category of race in window construction (nothing today defers visibility until fully configured); not fixed as a side effect of this feature.

### Shared WNDCLASSEXW — unaffected
`WM_SETICON` sent to a specific `HWND` overrides any class-level `hIcon`, and each window may want a different icon anyway — the shared `WNDCLASSEXW` registered once in `MGlobal::init()` needs no `hIcon`/`hIconSm` change.

---

## 11. Custom Cursor

### MCursorData
```cpp
// include/MWindow/MCursor.h
// Raw RGBA8, row-major, top-to-bottom, straight (non-premultiplied) alpha.
// pixels.size() must equal width * height * 4.
struct MCursorData {
    uint32_t              width  = 0;
    uint32_t              height = 0;
    std::vector<uint8_t>  pixels;
    uint32_t              hotspotX = 0;   // the pixel that tracks the actual pointer position
    uint32_t              hotspotY = 0;
};
```
Same shape and philosophy as `MIconData` (section 10) — raw pixels only, no `.cur` parsing — plus a hotspot, since a cursor's "position" is one specific pixel within the sprite (e.g. the tip of an arrow), not its bounding box.

### Building an HCURSOR from raw RGBA8
```cpp
// src/platform/windows/MWindowsHelpers.h
HCURSOR createHCursorFromRGBA(const MCursorData& cursor);
```
Identical DIB-building recipe to `createHIconFromRGBA` (top-down `BITMAPV5HEADER` DIB section, R/B channel swap, all-zero AND mask), with two differences in the final `ICONINFO`: `fIcon = FALSE`, and `xHotspot`/`yHotspot` set from the input. `CreateIconIndirect` returns the same handle type either way (`HICON`/`HCURSOR` are typedef-identical in Win32) — cast to `HCURSOR` for API clarity. Cleanup uses `DestroyCursor`, the semantically correct call for a `fIcon = FALSE` result (even though it's implemented identically to `DestroyIcon`).

### Application timing — pull, not push (this is the key difference from icons)
Icons are *pushed*: MWindow explicitly sends `WM_SETICON` whenever the icon changes. Cursors are *pulled*: Windows sends `WM_SETCURSOR` to a window every time the mouse moves over it, asking "what cursor do you want right now?" This means:

- **At creation:** just build `cursor_handle` — no message needs sending. It only needs to be ready by the time the OS asks.
- **New `WM_SETCURSOR` case in `MWindowWndProc`** (there was none before this feature):
```cpp
case WM_SETCURSOR:
{
    if(LOWORD(lParam) == HTCLIENT)
    {
        HCURSOR h = mw->getCursorHandle();
        SetCursor(h ? h : LoadCursor(nullptr, IDC_ARROW));
        return TRUE;
    }
    break; // let DefWindowProcW supply resize/move cursors over non-client areas
}
```
- **At runtime (`setCursor()`):** goes through the normal double-buffered diff path (a `cursorVersion` counter, exactly like `iconVersion`). Since there's no message to push, `handleStateRequests()` also proactively calls `SetCursor(cursor_handle)` if `GetCursorPos`+`WindowFromPoint(hwnd) == hwnd` shows the cursor is already hovering — otherwise the visible cursor wouldn't update until the next incidental mouse move.

### Ownership and cleanup
Same pattern as `icon_handle` (section 10): `cursor_handle` is a plain, singly-owned member of `MWindowImpl`, not stored in the double-buffered `MWindowState`. Destroyed and replaced in `handleStateRequests()`'s diff block, and once more in `~MWindowImpl()`.

---

## 12. Mouse Capture

Unlike every other state-mutating method (`setTitle`, `resize`, `setIcon`, `setCursor`, ...), mouse capture does **not** go through the async double-buffered command queue. `startMouseCapture()` must return `true`/`false` synchronously, describing success *right now* — so it runs its Win32 calls (`ClipCursor`, `ShowCursor`) directly on the calling thread. This is a deliberate, documented exception: **`startMouseCapture()`/`endMouseCapture()` must only be called from the main thread** (see `docs/Threading.md`).

### Precondition check
```cpp
bool MWindowImpl::startMouseCapture(bool hideCursor) {
    if(mouseCaptured) return true;                          // idempotent
    if(global->capturingWindowId.has_value()) return false;  // mutual exclusion: fail, no steal
    if(!getFrontStatePtr()->focused) return false;           // focus precondition

    POINT p{};
    if(!GetCursorPos(&p)) return false;
    if(!PtInRect(&liveClientRect, p)) return false;           // cursor-inside-client-area precondition
    ...
}
```
`focused` is read via `getFrontStatePtr()` (the last-synced/confirmed copy), not the back buffer being mutated mid-frame by `WM_SETFOCUS`/`WM_KILLFOCUS`. There's no existing "cursor inside window" flag reliable enough for a point-in-time synchronous check (`mouseTracking`, even as per-window state — see section 20, is enter/leave bookkeeping driven by message arrival, not something safe to sample synchronously at an arbitrary call time) — a direct `GetCursorPos` checked against the cached `liveClientRect` is cheap and correct instead.

### Why capturingWindowId is global, not per-window
Absolute cursor position (`MMouseState`, read by `MW::getCursorPos()`) is a single instance on `MGlobal`, not duplicated per window — so the "is anybody capturing" marker that gates freezing it must live there too:
```cpp
// MGlobalImpl.h
std::optional<MWindowID> capturingWindowId;
```
**Mutual exclusion — explicit decision:** a second `startMouseCapture()` call on a different window while one is already capturing returns `false` (no silent steal). Calling it again on the *same* already-capturing window is a no-op returning `true`.

### Clipping and hiding
```cpp
ClipCursor(&liveClientRect);   // confines the OS cursor to this window's draw area

if(hideCursor) ShowCursor(FALSE);
```
`ShowCursor` uses an internal per-thread reference count, not a simple bool — calling it unbalanced (e.g. hiding twice, or showing without a matching hide) corrupts that count for the whole thread. `captureHidCursor` (a bool on `MWindowImpl`) records whether *this* capture session actually hid the cursor, so release only calls `ShowCursor(TRUE)` when it's balanced.

### Why capture doesn't break relative mouse deltas
Raw Input's relative-mode delta calculation (`MGlobalImpl.cpp`, `WM_INPUT`'s `RIM_TYPEMOUSE` case) computes `dx`/`dy` straight from the HID report (`ms.lLastX`/`lLastY`), with no dependency on `GetCursorPos` or `ClipCursor` at all:
```cpp
} else {
    float scale = global->monitorFromPoint(msst.p).dpiScale;
    dx = ms.lLastX / scale;
    dy = ms.lLastY / scale;
}
```
This is why capture can freeze the *absolute* position while `MMouseMoveEvent` deltas keep flowing normally — they were never coupled in the first place.

### Freezing getCursorPos() — read-side only, not write-side
`msst.p` (`MMouseState::p`) does double duty: it's the delta-computation baseline for `WM_INPUT`'s absolute-mode branch (must advance every message, capture or not, or every subsequent sample diffs against a stale point instead of the previous one — see below), *and* it backs `MGlobal::getCursorPos()`. Gating the writes to `msst.p` behind `capturingWindowId` (an earlier version of this feature did exactly that) freezes both at once — which breaks absolute-mode delta computation for the whole capture session for any device that reports `MOUSE_MOVE_ABSOLUTE` (RDP sessions, tablets/VMs, some touchpad drivers).

The fix: `msst.p` is always kept live — both in `MGlobal::poll()`'s `GetCursorPos` snapshot and in `WM_INPUT`'s absolute-mode branch, unconditionally, regardless of capture state. The freeze is applied only at the read site:
```cpp
// MGlobalImpl.h
MPoint capturedCursorPos; // snapshot taken the instant capture starts

// MGlobalImpl.cpp
MPoint MGlobal::getCursorPos() {
    if(capturingWindowId.has_value())
        return capturedCursorPos;
    return std::get<MMouseState>((*getBackStatePtr())[(size_t)MW::MDeviceType::Mouse]).p;
}
```
`capturedCursorPos` is populated once, in `MWindowImpl::startMouseCapture()`, **before** `capturingWindowId` is set (order matters — reading `getCursorPos()` after would just see capture as already active and return the not-yet-initialized snapshot back into itself):
```cpp
global->capturedCursorPos = global->getCursorPos();
global->capturingWindowId = id;
```
This generalizes better than per-write-site guards: the freeze policy lives in exactly one place, so a future write site (like the absolute-mode branch, which got missed the first time this feature was built) can't silently reopen the bug.

### Force-release safety nets
An abandoned capture (hidden + clipped cursor, nobody left to release it) is a real trap-the-user bug. Three places force-release, all calling the same private `releaseMouseCaptureInternal()`:
- `endMouseCapture()` itself (the normal path).
- `WM_KILLFOCUS` in `MWindowWndProc` — losing focus invalidates the precondition that gated capture in the first place (Alt-Tab, etc.).
- `~MWindowImpl()` and `handleStateRequests()`'s `!alive` branch (window closing/destroyed while captured).

### Keeping the clip rect in sync
If the window moves or resizes while captured, the clipped region goes stale unless recomputed. Two sites call `updateCaptureClip()`:
- `handleStateRequests()`'s tail (after the `mode` diff block) — covers the async `resize()`/`setTopLeftCorner()`/`setWindowMode()` command-queue path.
- `WM_SIZE`/`WM_MOVE` in `MWindowWndProc`, inside the existing rect-change-detection branches — covers live OS-driven moves/resizes (Aero-snap, `Win+Arrow`, DPI-triggered `SetWindowPos`).

### On release, no cursor warp
`endMouseCapture()` calls `ClipCursor(nullptr)` and (if it was hidden) `ShowCursor(TRUE)`, then stops — the cursor simply reappears wherever it physically is. No `SetCursorPos` snap-back to where capture started (unlike GLFW's disabled-cursor-mode convention) — a deliberate choice, less jarring.

---

## 13. Monitor System

### MMonitor struct
```cpp
using MMonitorID = uint64_t;

struct MVideoMode {
    uint32_t widthPx;
    uint32_t heightPx;
    uint32_t refreshRate;
    uint32_t bitsPerChannel;  // typically 8, 10, or 16
};

enum class MColorGamut {
    Unknown,
    SRGB,       // standard, ~99% of monitors
    DCI_P3,     // wide gamut, most Apple displays
    Rec2020,    // ultra wide, high-end HDR monitors
};

struct MHDRInfo {
    bool         supported;
    bool         active;         // HDR currently enabled in OS settings
    float        maxLuminance;   // peak brightness in nits
    float        minLuminance;   // black level in nits
    MColorGamut  colorGamut;
};

struct MMonitor {
    MMonitorID  id;      // assigned by MWindow
    std::string name;

    MRect    rect;       // logical virtual desktop space
    float    dpiScale;
    bool     isPrimary;

    std::size_t             currentModeIndex;
    std::vector<MVideoMode> availableModes;

    MHDRInfo hdr;
};
```

### Enumeration
- `EnumDisplayMonitors` at init and on every `WM_DISPLAYCHANGE` / `WM_DEVICECHANGE`
- `EnumDisplaySettingsW(ENUM_CURRENT_SETTINGS)` for current mode
- `EnumDisplaySettingsW(i)` loop for available modes — deduplicate on all 4 fields
- `GetDpiForMonitor(MDT_EFFECTIVE_DPI)` for DPI
- `dmBitsPerPel`: 32→8bpc, 30→10bpc, 48→16bpc
- HDR capability from `IDXGIOutput6::GetDesc1`
- HDR active state from `DisplayConfigGetDeviceInfo(DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO)`
- DCI-P3 detected via red primary x coordinate > 0.670 (no DXGI constant exists)

### Change detection
After re-enumerating, diff against previous list. **Cannot rely on ordering** — always N×N match by `name`. Multiple monitors can change in one event — always scan the full list, never break early.

```cpp
struct MDisplayChangeFlags {
    bool rect        : 1;  // monitor moved in virtual desktop
    bool scale       : 1;  // DPId change
    bool resolution  : 1;  // widthPx / heightPx changed
    bool refreshRate : 1;  // refresh rate changed
    bool bitDepth    : 1;  // bitsPerChannel changed
    bool hdrState    : 1;  // HDR enabled/disabled
};

struct MDisplaySettingChangeEvent {
    MMonitor old;
    MDisplayChangeFlags what;
    MMonitorID new_id;
};
```

---

## 14. Event System

### Ring buffer
```cpp
struct MEventSlot {
    MEvent event = std::monostate{};
    bool global  = false;
    MWindowID id = std::numeric_limits<uint64_t>::max();
};
// Members of MGlobal
std::size_t mask;
std::size_t head;
std::size_t tail;
std::unique_ptr<MEventSlot[]> buffer;

```

`std::monostate` is the first type in `MEvent` variant — makes it default-constructible and serves as the "empty slot" sentinel.

**Overflow policy:** drop newest.

### Coalescing
```cpp             
bool shouldCoalesce(const MEvent& a);                                  // std::visit - determines if the event type is coalescable
bool canCoalesce(const MEventSlot& a, const MEventSlot& b);            // std::visit - determines if 2 events are coalescable
size_t findCoalescableEventIndex(const MEventSlot& ev);                // finds the right index for coalescing (matches on ev.id)
void coalesceEvent(size_t index, const MEvent& ev);                    // std::visit - coalescs
```

`findCoalescableEventIndex` scans backward through the *entire* pending range (`head-1` down to `tail`), not just the most recent slot — it deliberately reaches past intervening events of a different type/target. An earlier version stopped at the first non-matching slot to preserve strict cross-type delivery order, but that let two independently-frequent streams to the same target (touchpad `MMouseMoveEvent` samples and `MCharEvent` from a held key's auto-repeat both route to the same focused window's `id`) permanently block each other's coalescing whenever they interleaved — every raw sample of both ended up as its own uncoalesced ring-buffer slot, filling the fixed-size buffer fast enough to overflow it (silently dropping the newest events, since overflow policy is drop-newest) well before a real mouse's lower sample rate would. Coalescing across intervening different-type events means relative delivery order between *different* event types is no longer guaranteed by queue position — each event's own `MMicroSec timestamp` is the source of truth for that, not where it landed in the queue.

| Event | Policy | Notes |
|---|---|---|
| `MResizeEvent` | Replace | latest size wins |
| `MMoveEvent` | Replace | latest position wins |
| `MVisibilityChangeEvent` | Replace | latest state wins |
| `MFocusChangeEvent` | Replace | latest state wins |
| `MCharEvent` | Accumulate | all in one string |
| `MMouseMoveEvent` | Accumulate dx/dy | configurable |
| `MMouseScrollEvent` | Accumulate dx/dy | configurable |
| `MTouchMoveEvent` | Replace new_pos + Accumulate dx/dy, keyed on touchId | configurable |
| `MStylusHoverEvent` | Replace new_pos + Accumulate dx/dy | configurable |
| `MStylusMoveEvent` | Replace new_pos + Accumulate dx/dy | configurable | 
| `MGamepadTriggerEvent` | Accumulate dx/dy | configurable |
| `MGamepadStickEvent` | Accumulate dx/dy | configurable |
| All others | Never | every event preserved |

### Configurable coalescing
```cpp
struct MInitConfig {
    std::size_t     eventQueueCapacity = 256;  // must be power of 2
    bool ignoreGamepads         = false;
    bool mouseMoveCoalescing    = true;
    bool scrollCoalescing       = true;
    bool touchMoveCoalescing    = true;
    bool stylusMoveCoalescing   = true;
    bool gamepadCoalescing      = true;
};
```

### poll()
```cpp
void MW::poll() {
    // 0. Destroy windows closed since the last poll() — see section 8
    destroyClosedWindows();

    // 1. Consume state request from previous frame
    for(auto& entry : windows)
    {
        entry.window->handleStateRequests();
    }
    // 2. Snapshot cursor position — one syscall, used all frame
    POINT p{};
    GetCursorPos(&p);
    HANDLE hMon = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    float scale = dpiFromHandle(hMon);
    auto* state = getBackStatePtr();
    auto& msst = std::get<MMouseState>((*state)[(size_t)MW::MDeviceType::Mouse]);
    msst.p.x = (float)p.x / scale;
    msst.p.y = (float)p.y / scale;

    // 3. Drain OS messages
    MSG msg;
    while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    // 4. Poll gamepads
    if(!settings.ignoreGamepads)
    {
        if(usingXInput)
            getGamepadInputX();
        else
            getGamepadInputG();
    }
    // 5. Switch buffers, and flush events through the handler chains
    switchBuffers();
    consumeAll();
}
```

---

## 15. Event Types

```cpp
using MEvent = std::variant <
    std::monostate,

    // Visibibility
    MVisibilityChangeEvent, // coalescable
    // Window
    MCloseRequestEvent,
    MResizeEvent,           // coalescable
    MMoveEvent,             // coalescable
    MFocusChangeEvent,      // coalescable
    MMonitorChangeEvent,
    // Keyboard
    MKeyPressEvent,
    MKeyReleaseEvent,
    MCharEvent,             // coaleascable
    // Mouse
    MMouseMoveEvent,        // coalescable
    MMouseButtonPressEvent,
    MMouseButtonReleaseEvent,
    MMouseScrollEvent,      // coalescable
    MMouseEnterEvent,
    MMouseLeaveEvent,
    // Touch
    MTouchBeginEvent,
    MTouchMoveEvent,        // coalescable
    MTouchEndEvent,
    MTouchCancelEvent,
    // Gamepad
    MGamepadConnectedEvent,
    MGamepadDisconnectedEvent,
    MGamepadButtonPressEvent,
    MGamepadButtonReleaseEvent,
    MGamepadTriggerEvent,
    MGamepadStickEvent,
    // Stylus
    MStylusEnterEvent,
    MStylusHoverEvent,      // coalescable
    MStylusLeaveEvent,
    MStylusDownEvent,
    MStylusMoveEvent,       // coalescable
    MStylusUpEvent,
    MStylusCancelEvent,
    // Monitors
    MDisplaySettingChangeEvent,
    MDisplayConnectedEvent,
    MDisplayDisconnectedEvent
>;
```

### Event structs
```cpp
using MTouchID  = uint64_t;
using MMicroSec = uint64_t;
// Visibility
struct MVisibilityChangeEvent { bool isVisible; };

// Window
struct MCloseRequestEvent {};
struct MResizeEvent { MSize new_size; };
struct MMoveEvent { MPoint new_pos; };
struct MFocusChangeEvent { bool focused; };
struct MMonitorChangeEvent { MMonitorID old_mon; MMonitorID new_id; };

// Keyboard
struct MKeyPressEvent { MMicroSec timestamp; MKey key; MMods mods; };
struct MKeyReleaseEvent { MMicroSec timestamp; MKey key; MMods mods; };
struct MCharEvent { std::string input; };

// Mouse
struct MMouseMoveEvent { MMicroSec timestamp; float dx, dy; };
struct MMouseButtonPressEvent { MMicroSec timestamp; MMouseButton button; MPoint pos; MMods mods; };
struct MMouseButtonReleaseEvent { MMicroSec timestamp; MMouseButton button; MPoint pos; MMods mods; };
struct MMouseScrollEvent { MMicroSec timestamp; float dx; float dy; MMods mods; };
struct MMouseEnterEvent { MMicroSec timestamp; };
struct MMouseLeaveEvent { MMicroSec timestamp; };

// Touch
struct MTouchBeginEvent { MMicroSec timestamp; MTouchID id; MPoint pos; };
struct MTouchMoveEvent { MMicroSec timestamp; MTouchID id; MPoint new_pos; float dx; float dy; };
struct MTouchEndEvent { MMicroSec timestamp; MTouchID id; MPoint pos; };
struct MTouchCancelEvent { MMicroSec timestamp; MTouchID id; };

// Stylus
struct MStylusEnterEvent { MMicroSec timestamp; MPoint pos; };
struct MStylusHoverEvent { MMicroSec timestamp; MPoint new_pos; float dx, dy; };
struct MStylusLeaveEvent { MMicroSec timestamp; MPoint pos; };
struct MStylusDownEvent { MMicroSec timestamp; MPoint pos; };
struct MStylusMoveEvent { MMicroSec timestamp; MPoint new_pos; float dx, dy; };
struct MStylusUpEvent { MMicroSec timestamp; MPoint pos; };
struct MStylusCancelEvent { MMicroSec timestamp; };

// Gamepad
struct MGamepadConnectedEvent { MMicroSec timestamp; MGamepadSlot id; };
struct MGamepadDisconnectedEvent { MMicroSec timestamp; MGamepadSlot id; };
struct MGamepadButtonPressEvent { MMicroSec timestamp; MGamepadSlot id; MGamepadButton button; };
struct MGamepadButtonReleaseEvent { MMicroSec timestamp; MGamepadSlot id; MGamepadButton button; };
struct MGamepadTriggerEvent { MMicroSec timestamp; MGamepadSlot id; bool left; float new_val; float d; };
struct MGamepadStickEvent { MMicroSec timestamp; MGamepadSlot id; bool left; MStick new_val; float dx, dy; };

// Monitors
struct MDisplaySettingChangeEvent { MMonitor old; MDisplayChangeFlags what; MMonitorID new_id; };
struct MDisplayConnectedEvent { MMonitorID id; };
struct MDisplayDisconnectedEvent { MMonitorID id; };
```

### Cursor position
`getCursorPos()` returns the cached value from `poll()` — no syscall. All button events use this same per-frame snapshot, converted to the target window's coordinate space. This is acceptable because high-precision mice pair with high FPS.

---

## 16. Input Device Philosophy

**Keyboards and mice are merged — no per-device tracking.**

This matches GLFW, SDL, and every other windowing lib. Per-device keyboard/mouse distinction is impractical due to Win32 Raw Input noise (audio HID, webcams, RDP virtual devices, etc.).

**Only track connected gamepads.** MWindow exposes slots for gamepads, not IDs.

### Global input state
MGlobal uses double buffering. The state is stored in two ```std::vector<MDeviceState>```
```cpp
using MGamepadSlot = uint64_t;

enum class MDeviceType { Unknown = -1, Keyboard, Mouse, Touchscreen, Stylus, Gamepad };

struct MKeyboardState { std::bitset<static_cast<size_t>(MKey::Count)> held; MMods mods; };
struct MMouseState { MPoint p; std::bitset<static_cast<size_t>(MMouseButton::Count)> buttons; };
struct MTouchState { std::unordered_map<uint32_t, MPoint> activePoints; }; // touch id → point
struct MGamepadState {
    bool connected = false;
    std::bitset<static_cast<size_t>(MGamepadButton::Count)> held;
    MStick left;        // -1.f to 1.f
    MStick right;
    float leftTrigger = 0.f;  // 0.f to 1.f
    float rightTrigger = 0.f;
};
struct MStylusState { bool inRange = false; bool inContact = false; MPoint pos = {0, 0}; };

using MDeviceState = std::variant<MKeyboardState, MMouseState, MTouchState, MGamepadState, MStylusState>;
```
These vectors are indexed by the MDeviceType enum: so the first element(index 0) is ```MKeyboardState```, the second is ```MMouseState```.
The fifth, sixth, etc. are ```MGamepadState```. To get the gamepad's state in ```MGamepadSlot``` 1, write: 
```cpp
MGamepadSlot index = 1;
const std::vector<MDeviceState>& inputVec = getInputState(); // you must requery this vector, in every frame!
MGamepadState& gpst = std::get<MGamepadState>(inputVec[static_cast<size_t(MDeviceType::Gamepad)> + index]);
```

`isKeyHeld(MKey)` = single bitset lookup on this global state.

---

## 17. Raw Input (Keyboard + Mouse)

Raw Input goes to the **notification window** via `RIDEV_INPUTSINK`.

### Background input
`RIDEV_INPUTSINK` means the notification window receives `WM_INPUT` even when no window in the app is focused. Registering without it isn't a workable alternative: the notification window is never itself shown or focused, so it would stop receiving anything. Mouse packets are always processed, so mouse state stays live. Keyboard packets are gated on focus.

### Keyboard focus gate
Keyboard state exists only while one of our windows has keyboard focus, so keystrokes typed into other apps are never recorded. The only signal is `WM_SETFOCUS` / `WM_KILLFOCUS`. `WM_ACTIVATEAPP` isn't used: it doesn't fire on switches between our own windows, and it is broadcast to every top-level window. Losing the foreground always sends `WM_KILLFOCUS` first.

- **`MGlobal::focusedWindow`** (`std::optional<MWindowID>`, main thread only) caches which window has focus. `nullopt` means none of ours does. It is the keyboard gate, the event target used by `push()`, and the value `getFocusedID()` returns.
- **The gate:** the `RIM_TYPEKEYBOARD` case `break`s, so `DefWindowProcW` still runs, when `focusedWindow` is unset or `GET_RAWINPUT_CODE_WPARAM(wParam) == RIM_INPUTSINK`. The `RIM_INPUTSINK` check is a per-packet backup. The `focusedWindow` check also drops packets that were queued before a focus loss but processed after it.
- **`onFocusLost(id, gaining)`**, called from `WM_KILLFOCUS`:
  1. Pushes an `MKeyReleaseEvent` to `id` for every held key, with `mods` updated after each one. It uses `pushSlot()`, because `push()` routes by focus.
  2. Clears `held` and shift, ctrl, alt and gui, and keeps caps and num.
  3. If `focusedWindow` is still `id`, sets it to `gaining`. `gaining` is `idFromHWND(wParam)`: another of our windows for a handoff, otherwise `nullopt`.

  It runs before `MFocusChangeEvent{false}` is pushed, so the window sees its releases first. Every focus loss forgets, including a handoff between our windows.
- **`onFocusGained(id)`**, called from `WM_SETFOCUS`: sets `focusedWindow`. If it was `nullopt`, the app as a whole just gained focus, so it reads Caps Lock and Num Lock with `GetKeyState`. These are the only OS queries in this design. No message reports lock state on activation, and toggles made in other apps never reach us. A handoff doesn't query, because Raw Input kept the state current. Keys already held at focus gain are not seeded: their later release is ignored by the `held` guard in `WM_INPUT`.
- **Two places that bypass the WndProc:**
  - **Creation:** `CreateWindowExW` sends `WM_SETFOCUS` before the window is registered, so the constructor calls `onFocusGained` itself when `GetFocus() == hwnd`. For the first window this also sets the startup lock state.
  - **Destruction:** `DestroyWindow()`'s `WM_KILLFOCUS` arrives after the entry is gone, so `destroyClosedWindows()` calls `onFocusLost(id, nullopt, /*sendReleases*/ false)` for the focused window it removes. `~MGlobal` doesn't bother, because the state dies with it.

The resulting *events* go only to the focused window. For events where `isInputEvent()` is true and no `hwnd` was given, `push()` takes the focused window from `getFocusedID()` (the cached `focusedWindow`) and hands one slot to `pushSlot()`, which applies the capacity check and coalescing and then writes it. With no focused window the event is dropped. There is deliberately no opt-in for delivery to unfocused windows: it would let an app receive keystrokes typed into other applications.

### Discard rule
```cpp
// RIM_TYPEHID — discard entirely
// Touch/stylus come from WM_POINTER, gamepads from GameInput/XInput
if (raw->header.dwType == RIM_TYPEHID) return 0;
```

### Keyboard — MakeCode + E0 flag → MKey
```cpp
// PS/2 scan code translation
// index = makeCode | (E0 ? 0x100 : 0)
// Flat array of 512 entries, built once at init
static MKey sScanToMKey[512];

MKey translateMakeCode(USHORT makeCode, bool e0) {
    uint32_t index = makeCode | (e0 ? 0x100u : 0u);
    return (index < 512) ? sScanToMKey[index] : MKey::Unknown;
}

// Special case — Pause uses RI_KEY_E1, handle before table lookup
if (kb.Flags & RI_KEY_E1) 
    MKey key = MKey::Pause;

// L/R modifier resolution
USHORT vk = kb.VKey;
if (vk == VK_SHIFT)   vk = (kb.MakeCode == 0x2A) ? VK_LSHIFT   : VK_RSHIFT;
if (vk == VK_CONTROL) vk = (kb.Flags & RI_KEY_E0) ? VK_RCONTROL : VK_LCONTROL;
if (vk == VK_MENU)    vk = (kb.Flags & RI_KEY_E0) ? VK_RMENU    : VK_LMENU;

// Key pressed = !(kb.Flags & RI_KEY_BREAK)
```

### Mouse — absolute position from GetCursorPos, not Raw Input
Raw Input's strength is relative deltas. Absolute position always comes from the `GetCursorPos` snapshot taken at `poll()` start.

```cpp
// Relative delta — what Raw Input does well
if (!(ms.usFlags & MOUSE_MOVE_ABSOLUTE)) {
    float scale = global->monitorFromPoint(msst.p).dpiScale;

    dx = ms.lLastX / scale;
    dy = ms.lLastY / scale;
}
// MOUSE_MOVE_ABSOLUTE — leave dx/dy as 0, these devices go through WM_POINTER

// Buttons
// usButtonFlags bitmask — multiple buttons can change in one message
// RI_MOUSE_LEFT_BUTTON_DOWN / UP, RIGHT, MIDDLE, BUTTON_4, BUTTON_5

// Scroll
// RI_MOUSE_WHEEL  → dy = (short)usButtonData / WHEEL_DELTA
// RI_MOUSE_HWHEEL → dx = (short)usButtonData / WHEEL_DELTA
```

---

## 18. WM_CHAR → MCharEvent

`TranslateMessage` in `poll()` generates `WM_CHAR` from `WM_KEYDOWN`. Goes to focused window WndProc.

```
- Filter only null character (0x00)
- Keep Backspace, Tab, Enter, Escape — they are text editing intent
- Handle surrogate pairs: buffer high surrogate, combine with low surrogate
- Convert UTF-16 → UTF-8 via WideCharToMultiByte(CP_UTF8)
- WM_SYSCHAR → DefWindowProc only, no MCharEvent
```

`MWindowImpl` member: `wchar_t pendingSurrogate = 0`

### Disabling text input (`textInputEnabled`)
Two cooperating checks, not one — each covers a gap the other doesn't:

1. **`WM_CHAR` guard** (`MGlobalImpl.cpp`, top of the `WM_CHAR` case): `if(!state->desc.textInputEnabled) { mw->setPendingSurrogate(0); return 0; }`. This is the correctness guarantee — it catches *every* source of `WM_CHAR`, including IME composition. By the time an IME composition commits, Windows synthesizes a normal `WM_CHAR` with no marker distinguishing it from a physically-typed character, so this single check is sufficient; no separate `WM_IME_*`/`imm.h` handling exists or is needed. Resetting `pendingSurrogate` here avoids a stale high surrogate incorrectly combining with an unrelated low surrogate after re-enabling.
2. **`TranslateMessage` skip** (`MGlobal::poll()`'s message pump): for `WM_KEYDOWN`/`WM_SYSKEYDOWN` specifically, look up the target window via `ptrFromHWND(msg.hwnd)` and skip `TranslateMessage` if its `textInputEnabled` is false — avoids the keyboard-layout/dead-key lookup work and an extra `WM_CHAR` round-trip through the queue that the `WM_CHAR` guard alone wouldn't prevent. This is a pure optimization layered on top of (1), not a substitute for it — IME-injected `WM_CHAR` bypasses `WM_KEYDOWN`/`TranslateMessage` entirely, so only the `WM_CHAR`-level check actually stops it. `DispatchMessage` stays unconditional regardless — `WM_SYSKEYDOWN`'s default handling covers Alt+F4 and other system accelerators.

`textInputEnabled` lives on `MWindowDesc` (see section 7) and follows the exact `setTitle()`/`title` double-buffered pattern — async, per-window, applied by `handleStateRequests()` at the top of the next `poll()`. Deliberately **not** synchronous like `startMouseCapture()`: a toggle like this has no precondition to check "right now" and no immediate Win32 side effect — its only meaningful moment is the start of the next processed frame's input, which is exactly when the async pattern already applies changes.

Known, accepted edge case: toggling mid-dead-key-composition (e.g. partway through typing an accented character) could interrupt that composition. Narrow enough not to be worth guarding against.

---

## 19. WM_POINTER (Touch + Stylus)

Goes to focused **window WndProc**. `EnableMouseInPointer(FALSE)` ensures touchscreen does not also generate synthetic mouse messages.

### Device type filtering
```cpp
// Discard PT_MOUSE — handled via Raw Input
if (pi.pointerType == PT_MOUSE) return DefWindowProcW(hwnd, msg, wParam, lParam);
// PT_TOUCH  → touch path
// PT_PEN    → stylus path (PT_STYLUS constant does not exist in public SDK)
```

### Always check GetPointerInfo return value
Pointer ID can be stale if message was queued after pointer was cancelled.

### Touch state
```cpp
using MTouchID  = uint64_t;
struct MTouchState { std::unordered_map<MTouchID, MPoint> activePoints; };
```

### Stylus state
```cpp
struct MStylusState { bool inRange = false; bool inContact = false; MPoint pos = {0, 0}; };
```

One active stylus assumed — no map needed.

`POINTER_FLAG_INCONTACT` in `WM_POINTERUPDATE` distinguishes `MStylusMoveEvent` (in contact) from `MStylusHoverEvent` (hovering).

### Touchpad as mouse
Precision touchpads report as mouse with `hDevice = nullptr` in Raw Input. Windows emulates the touchpad as a regular mouse, which is the correct behavior. No special touchpad handling needed. This matches GLFW and SDL.
Touchpad clicks also handled in WM_INPUT.

---

## 20. Mouse Enter/Leave

Handled in window WndProc from `WM_MOUSEMOVE` / `WM_MOUSELEAVE`.

`mouseTracking` is a per-window `MWindowImpl` member (armed/reset via `isMouseTracking()`/`setMouseTracking()`), not on `MGlobal` — `TrackMouseEvent`'s armed state is inherently per-HWND in Win32, so a single shared flag on the singleton would let one window's enter/leave tracking suppress another's.

```cpp
// MWindowImpl member
bool mouseTracking = false;

case WM_MOUSEMOVE: {
    if (!mw->isMouseTracking()) {
        TRACKMOUSEEVENT tme{};
        tme.cbSize    = sizeof(tme);
        tme.dwFlags   = TME_LEAVE;
        tme.hwndTrack = hwnd;
        TrackMouseEvent(&tme);

        mw->setMouseTracking(true);
        global->push(MMouseEnterEvent{}, hwnd);
    }
    return 0;
}
case WM_MOUSELEAVE: {
    mw->setMouseTracking(false);
    global->push(MMouseLeaveEvent{}, hwnd);
    return 0;
}
```

---

## 21. MKey Enum

Indexed sequentially from 0. Used as bitset index in `MGlobalInputState::keysHeld`.

```cpp
enum class MKey : uint32_t {
    Unknown = 0,

    // Alphanumeric
    A, B, C, D, E, F, G, H, I, J, K, L, M,
    N, O, P, Q, R, S, T, U, V, W, X, Y, Z,

    Num0, Num1, Num2, Num3, Num4,
    Num5, Num6, Num7, Num8, Num9,

    // Function keys
    F1,  F2,  F3,  F4,  F5,  F6,
    F7,  F8,  F9,  F10, F11, F12,
    F13, F14, F15, F16, F17, F18,  // F13–F24 appear on extended keyboards
    F19, F20, F21, F22, F23, F24, 

    // Modifier
    LeftShift,  RightShift,
    LeftCtrl,   RightCtrl,
    LeftAlt,    RightAlt,   // RightAlt = AltGr on European keyboards 
    LeftGui,    RightGui,   // Windows key / Cmd key

    // Control & editing
    Escape,
    Tab,
    CapsLock,
    Enter,
    Backspace,
    Space,
    Insert,
    Delete,
    Home,
    End,
    PageUp,
    PageDown,

    // Arrow key
    Up,
    Down,
    Left,
    Right,

    // Lock / system
    NumLock,
    ScrollLock,
    PrintScreen,
    Pause,          // Arrives with RI_KEY_E1 flag — unique among all keys
    App,            // Application/Menu key — right of RightGui, opens context menu

    // Media key
    VolumeUp,       // Dedicated key on the top-right cluster of some keyboards
    VolumeDown,
    Mute,

    // Punctuation (position-based, US layout names)
    Grave,          // ` ~
    Minus,          // - _
    Equal,          // = +
    LeftBracket,    // [ {
    RightBracket,   // ] }
    Backslash,      // \ |   present on all ANSI and ISO keyboards
    Semicolon,      // ; :
    Apostrophe,     // ' "
    Comma,          // , 
    Period,         // . >
    Slash,          // / ?

    // ISO-only keys (absent on ANSI/US keyboards)─
    NonUSBackslash, // Extra key between LeftShift and Z on ISO keyboards.
                    // Typically < > on most European layouts, \ | on some others.
                    // Same MakeCode as Backslash but carries RI_KEY_E0.

    NonUSHash,      // Extra key between Apostrophe and Enter on ISO keyboards.
                    // Typically # ~ on UK layout.
                    // The larger ISO Enter key fills the space this occupies on ANSI.

    // Japanese layout keys (JIS keyboards only)
    Yen, Ro, Muhenkan,
    Henkan, KatakanaHiragana, 

    // Numpad
    KP0, KP1, KP2, KP3, KP4,
    KP5, KP6, KP7, KP8, KP9,
    KPDecimal,      // .  (comma on Brazilian and some European layouts — see KPComma)
    KPDivide,       // /  shares MakeCode with main Slash, distinguished by RI_KEY_E0
    KPMultiply,     // *
    KPSubtract,     // -
    KPAdd,          // +
    KPEnter,        // shares MakeCode with main Enter, distinguished by RI_KEY_E0
    KPEqual,        // =  found on Mac keyboards and some extended layouts
    KPComma,        // ,  used as decimal separator on Brazilian/some European numpad layouts

    Count
};
```

### PS/2 MakeCode → MKey translation table
```
index = makeCode | (E0 ? 0x100 : 0)
Array: static MKey sScanToMKey[512]  — built once at MGlobal init
Pause: RI_KEY_E1 flag → MKey::Pause (before table lookup, only key with E1)
```

Key E0 disambiguations:
```
0x1C no E0 → Enter       0x1C E0 → KPEnter
0x1D no E0 → LeftCtrl    0x1D E0 → RightCtrl
0x35 no E0 → Slash       0x35 E0 → KPDivide
0x38 no E0 → LeftAlt     0x38 E0 → RightAlt
0x47 no E0 → KP7         0x47 E0 → Home
0x48 no E0 → KP8         0x48 E0 → Up
0x49 no E0 → KP9         0x49 E0 → PageUp
0x4B no E0 → KP4         0x4B E0 → Left
0x4D no E0 → KP6         0x4D E0 → Right
0x4F no E0 → KP1         0x4F E0 → End
0x50 no E0 → KP2         0x50 E0 → Down
0x51 no E0 → KP3         0x51 E0 → PageDown
0x52 no E0 → KP0         0x52 E0 → Insert
0x53 no E0 → KPDecimal   0x53 E0 → Delete
0x5B E0    → LeftGui
0x5C E0    → RightGui
0x5D E0    → App
```

---

## 22. MMods Struct

```cpp
struct MMods {
    bool shift : 1;
    bool ctrl  : 1;
    bool alt   : 1;
    bool super : 1;
    bool caps  : 1; // CapsLock ON
    bool num   : 1; // NumLock ON
    bool none() const { return !shift && !ctrl && !alt && !super; }
};
```

Left/right variants collapse into single flags.

**AltGr:** Win32 reports AltGr as `RightAlt + synthetic LeftCtrl`. The synthetic LeftCtrl arrives as a Raw Input message with the same timestamp. This is a known pain point currently it doesn't get decoupled, treat RightAlt as AltGr

---

## 23. Gamepad Input

### Backend selection
```cpp
void MGlobal::decideGamepadBackend() {
    HRESULT hr = GameInputCreate(&gameInput);
    if (SUCCEEDED(hr)) {
        gamepadsGI = std::vector<MGameInputEntry>(DEFAULT_GAMEPAD_COUNT);
        usingXInput = false;
        registerDeviceCallback();
    }
    else {
        gamepadsXI = std::vector<MXInputEntry>(DEFAULT_GAMEPAD_COUNT);
        usingXInput = true;
        checkConnectedGamepads();
    }
}
```

### MGamepadState
```cpp
enum class MGamepadButton : uint32_t {
    DpadUp, DpadDown, DpadLeft, DpadRight,
    ActionBottom, ActionRight, ActionLeft, ActionTop, // Xbox: A, B, X, Y  PS: Cross, Circle, Square, Triangle
    BumperLeft, BumperRight,
    ThumbLeft, ThumbRight, // Stick clicks
    Start, Select, Guide,
    Count
};

struct MGamepadState {
    bool connected = false;
    std::bitset<static_cast<size_t>(MGamepadButton::Count)> held;
    MStick left;        // -1.f to 1.f
    MStick right;
    float leftTrigger = 0.f;  // 0.f to 1.f
    float rightTrigger = 0.f;
};
```

Deadzone, normalization applied before storing — radial deadzone derived from the standard XInput constants (`XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE`/`RIGHT_THUMB_DEADZONE`, normalized by 32767): ~0.24 left stick, ~0.27 right stick, shared by both the XInput and GameInput backends. Polled in `MW::poll()` — not event-driven. XInput and GameInput are both polled on the main/creator thread, sequential with `PeekMessage` drain — fast enough, no async needed.

---

## 24. Timestamps

All event timestamps are `using MMicroSec = uint64_t;` since `MW::init()`.

```cpp

void MGlobal::initClock() { // called at startup
    LARGE_INTEGER temp;
    QueryPerformanceFrequency(&temp);
    qpcFreq = temp.QuadPart;

    QueryPerformanceCounter(&temp);
    qpcStart = temp.QuadPart;
}

MMicroSec MGlobal::getTimeNow() {
    LARGE_INTEGER l;
    QueryPerformanceCounter(&l);
    return (l.QuadPart - qpcStart) * microSecConstant / qpcFreq;
}
```

Normal events get the timestamp when they are consumed, all gamepad events share the same timestamp per frame.

---

## 25. Threading Rules

**All Win32 window manipulation must be called from the creator thread** (the thread that called `CreateWindowExW`). Win32 windows have thread affinity — the message queue belongs to the creator thread.
That is why all the state changing function(```resize()```, ```setWindowMode()```) don't get executed immediately, just at the end of the frame.

**Exception: `startMouseCapture()`/`endMouseCapture()`** (section 12) don't follow this deferred pattern at all — they run their Win32 calls (`ClipCursor`, `ShowCursor`) inline, synchronously, on whatever thread calls them, because `startMouseCapture()` must return success/failure immediately rather than being queued. As a direct consequence, these two methods are the one part of the public API that must only be called from the main thread — every other setter is safe from any thread precisely because it defers to `handleStateRequests()`.

## 26. DPI Awareness Setup

Called at process start (before any windows are created):
```cpp
SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
```

In PerMonitorV2 mode Windows does not scale or virtualize anything — MWindow handles all DPI translation.

---

## 27. AdjustWindowRectExForDpi

Used in `resize()` to expand logical client size to physical window size including chrome:

```cpp
RECT r{ 0, 0, (LONG)(sz.width * scale), (LONG)(sz.height * scale) };
AdjustWindowRectExForDpi(&r, style, FALSE, exStyle, GetDpiForWindow(hwnd));
// r now = physical outer window size
SetWindowPos(hwnd, nullptr, 0, 0, r.right-r.left, r.bottom-r.top, SWP_NOMOVE|...);
```

**Must use `GetDpiForWindow(hwnd)` directly** — the ForDpi variant accounts for chrome size at the current monitor's DPI. The older `AdjustWindowRectEx` uses system DPI, wrong on multi-monitor setups.

---

## 28. Win32 Includes Required

```cpp
#include <Windows.h>        // Core Win32
#include <windowsx.h>       // WIN32_LEAN_AND_MEAN excludes this, but its needed
#include <Dbt.h>            // needed for WM_DEVICECHANGE
#include <dwmapi.h>         // DwmGetWindowAttribute (accurate rect on Win11)
                            // Link: dwmapi.lib
#include <shellscalingapi.h>// GetDpiForMonitor
                            // Link: Shcore.lib
#include <dxgi1_6.h>        // IDXGIOutput6 for HDR info
                            // Link: dxgi.lib
// GameInput (GDK):
#include <GameInput.h>      // Link: GameInput.lib
// XInput fallback:
#include <Xinput.h>         // Link: Xinput.lib
// Icon construction (CreateDIBSection, CreateIconIndirect, CreateBitmap):
// declared in wingdi.h, pulled in transitively via <Windows.h>
                            // Link: Gdi32.lib (verify at build time — not yet
                            // explicitly listed in target_link_libraries)
```

---

## 29. Key Design Decisions Summary

| Decision | Rationale |
|---|---|
| Keyboards/mice merged, no device IDs | Raw Input HID noise is unmanageable; matches SDL/GLFW |
| Track connected gamepads | It's useful to know which player uses which controller |
| WM_POINTER for touch/stylus | Raw Input HID touch is driver-specific and unreliable |
| EnableMouseInPointer(FALSE) | Touchscreen → WM_POINTER only; touchpad → mouse emulation |
| Touchpad treated as mouse | No public API exists for precision touchpad as touch |
| GetCursorPos once per poll | One syscall per frame; position consistent across all events in frame |
| No absolute pos in MMouseMoveEvent | Events express change, getCursorPos() expresses state |
| MCharEvent includes Backspace/Enter | Text editing intent; app decides what they mean |
| WM_CLOSE only pushes event | App controls destruction; supports confirm-quit dialogs |
| close() doesn't call DestroyWindow directly | Window stays alive for the end of the frame |
| State cached, getters read cache | No syscalls at read time; WndProc is the single writer |
| GameInput preferred, XInput fallback | GameInput: no 4-controller limit, proper identity, wheels/sticks |
| Timestamps in us via QueryPerformanceCounter() | No GetMessageTime() overflow, timestamps matter for ordering only |
| Icon input is raw RGBA8, not .ico/.png | No image codec dependency; matches the "thin library" philosophy |
| One icon buffer for ICON_SMALL and ICON_BIG | Simplest API; GDI scales it reasonably; can add dual-buffer variants later |
| Icon diffed via iconVersion counter, not MIconData equality | Avoids an O(n) buffer comparison on every unrelated state change |
| icon_handle owned by MWindowImpl, not MWindowState | MWindowState is wholesale-copied (double buffering); a raw HICON needs one owner |
| Cursor input is raw RGBA8 + hotspot, not .cur | Same "thin library" philosophy as icons |
| Cursor applied via WM_SETCURSOR, not pushed at set-time | OS re-queries the cursor on every HTCLIENT mouse move; pushing would be redundant/stale |
| Mouse capture executes synchronously, not queued | ClipCursor/ShowCursor must react to the current OS cursor position at call time |
| Initial focus queried via GetFocus() and pushed manually | Only unrecoverable dropped-message gap (no isFocused() accessor exists); simpler than moving GWLP_USERDATA setup into WM_NCCREATE |
| mouseTracking/pendingSurrogate moved to per-window MWindowImpl | Both were incorrectly shared across all windows via MGlobal, causing cross-window enter/leave and surrogate-pair bugs |
| Coalescing scans past intervening different-type events, not just the last slot | Prevents two concurrent high-frequency streams (e.g. touchpad move + key-repeat char input) from starving each other's coalescing and overflowing the buffer; timestamps, not queue position, are the ordering source of truth |
| MMouseMoveEvent coalesces via Accumulate, not Replace | It expresses a delta — replacing instead of summing silently discards real motion whenever multiple samples land between poll() calls |
| textInputEnabled toggle is async (setTitle-style), not synchronous | No precondition to check "right now" and no immediate side effect — only ever meaningful starting next poll() anyway |
| textInputEnabled scoped to WM_CHAR only, not all keyboard input | MKeyPressEvent/MKeyReleaseEvent (movement/action keys) are needed regardless; only the text-composition layer is dead weight during real-time control |
| No separate IME on/off mechanism | IME-committed text arrives as an ordinary WM_CHAR with no origin marker, so the single WM_CHAR guard already catches it |
| Capture requires focus + cursor-inside-client, checked via GetCursorPos+PtInRect | Cheap, correct, no dependency on message-timing-sensitive mouseTracking flag |
| Second startMouseCapture() call fails (no auto-steal) | Focus precondition already makes concurrent capture rare; silent steal is surprising |
| endMouseCapture() does not warp the cursor | Deliberate: less jarring than GLFW's snap-to-start-position |
| capturingWindowId lives on MGlobal, not per-window | MMouseState (getCursorPos's backing store) is a single global instance |
| Drop newest on queue overflow | Fastest, easiest |
| NotificationWndProc + WindowWndProc | Clean separation: global state vs per-window state |
