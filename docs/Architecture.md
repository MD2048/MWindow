# Architecture

## The Hidden Singleton

MWindow is backed by a hidden singleton called `MGlobal`. It is never exposed publicly. All interaction goes through free functions in the `MW` namespace, which forward to it internally.

`MGlobal` owns:
- The event queue (ring buffer)
- Monitor list and HDR info
- Global input state — keyboard bits, cursor position, mouse buttons, touch, stylus
- Gamepad device list
- Window entry list

```cpp
MW::init();     // constructs MGlobal
MW::poll();     // forwards to MGlobal
MW::shutdown(); // destroys MGlobal
```

## Window Identity

Every window has a unique id stored in MGlobal:

```cpp
using MWindowID = uint64_t;
```

Windows, like most other things, are stored in a flat `std::vector`. Linear search is used for lookup — window counts are always small enough that this is irrelevant.

## Lifetime

`MGlobal` owns every window. `MW::MWindow::create()` (main thread only) returns an `MW::MWindowView`: a non-owning view that holds nothing but the window's id. Copy it, store it, capture it in handlers or hand it to other threads.

Every view call looks the window up first. Once the window is gone, calls do nothing and getters return default values. Ids are never reused, so an old view can never reach a newer window. A default-constructed view, or the one returned when creation fails, refers to no window.

`close()` is a request. It marks the window closed, so `isAlive()` returns false straight away, and the next `MW::poll()` destroys it. `MW::shutdown()` destroys any window still open.

`close()` does not push an event. `MCloseRequestEvent` comes from the OS (the user clicked the close button or pressed Alt+F4), and it's up to your handler whether to call `close()`.

```cpp
MW::MWindowView window = MW::MWindow::create(desc);
// ...
window.close();   // isAlive() is false from now on
MW::poll();       // the window is destroyed here
window.getSize(); // safe: returns {0, 0}
```

**Why it's safe across threads:** each view call holds the window list's shared lock for the whole call. `poll()` takes the exclusive lock to remove closed windows from the list, then destroys them, so a window is never destroyed while a call is using it.

## Poll Loop

`MW::poll()` does the following each frame:

1. Destroy windows that were closed since the last `poll()`
2. Execute queued window state commands (resize, mode change, etc.)
3. Drain the OS message queue (platform-specific)
4. Poll gamepad state
5. Drain the MWindow event ring buffer — walk each event through its handler chain

A window closed by a handler in step 5 is destroyed in step 1 of the next `poll()`.

## Game Loop

This is how a game loop should work using MWindow:

```cpp
bool runnning = true;
while(isRunning) {
  MW::poll(); // poll() will start calling your registered event handlers
              // if you want you can launch threads/jobs from there, if they don't need the full input
  startRendering(); // launch threads, jobs
}
```

## Command Queue for State Changes

Any thread can request window state changes. These are not applied immediately — they are enqueued and executed by `MW::poll()` on the main thread. This is required because most platform window APIs are main-thread only.

```cpp
// Safe to call from any thread
window.resize({ 1920, 1080 });
window.setWindowMode(MW::MWindowMode::Fullscreen);
// Applied at the end of the next MW::poll() call
```
**WindowWndProc** — attached to every real window. Handles per-window messages: resize, move, focus, touch, stylus, DPI change, close.

This keeps global input state and per-window state completely separate in the message handling path.
