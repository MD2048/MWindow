# Input

## Keyboard

Keyboard state is tracked globally by `MGlobal`. Query it at any time:

```cpp
bool held = MW::isKeyHeld(MW::MKey::Space);
MMods mods = MW::getMods();
```

Keyboard state exists only while one of your windows has keyboard focus. Keys typed into other applications are never recorded.

- **Focus loss:** the window that loses focus gets an `MKeyReleaseEvent` for every key still held, before its `MFocusChangeEvent{false}`. Then all keys and modifiers are cleared. This also happens when focus moves between two of your own windows: the new window starts with every key up.
- **Focus gain:** keys that are already down count as up until they are pressed again. For example, Alt from Alt+Tab doesn't stick.
- **While no window has focus:** `isKeyHeld()` returns `false` and `getMods()` reports no shift, ctrl, alt or gui.
- **Caps Lock and Num Lock:** read from the OS when your app gains focus, then tracked from key presses.

Mouse state keeps tracking even while none of your windows are focused.

Input events (`MKeyPressEvent`/`MKeyReleaseEvent`, raw mouse events, gamepad stick/trigger events) go only to the focused window. If none of your windows is focused, they are dropped. There is no way to receive input events in an unfocused window.

### MKey

`MKey` represents a physical key position (scancode-based). It is layout-independent — `MKey::A` always refers to the key in the A position regardless of the user's keyboard layout.

### MMods

```cpp
struct MMods {
    bool shift : 1;
    bool ctrl : 1;
    bool alt : 1;
    bool gui : 1;  // Win / Cmd
    bool caps : 1; // CapsLock state, not the key itself
    bool num : 1;  // NumLock state
};
```

Left and right variants of modifier keys collapse into one flag. Note: AltGr on European keyboards is reported as `RightAlt` — the synthetic LeftCtrl that Win32 generates alongside it is currently not filtered out.

### Text Input

Use `MCharEvent` for text input rather than `MKeyPressEvent`/`MKeyReleaseEvent`. It carries UTF-8 text and fires for every character including Backspace and Enter — the app decides their meaning in context.

```cpp
struct MCharEvent {
    std::string input;
};
```

Text input can be turned off per window — useful for a game that doesn't want the overhead (or IME composition popups) of text tracking during real-time gameplay. `MKeyPressEvent`/`MKeyReleaseEvent` (and all mouse/gamepad input) are unaffected — only `MCharEvent` is gated:

```cpp
window.setTextInputEnabled(false);   // async, like setTitle() — takes effect next poll()
bool enabled = window.isTextInputEnabled();
```

This also discards IME-composed text: by the time an IME composition commits, Windows synthesizes a normal `WM_CHAR` for it with no marker distinguishing it from a physically-typed character, so the same check that gates regular typing catches IME input too — no separate IME handling exists or is needed. Also settable at creation via `MWindowDesc::textInputEnabled` (default `true`).

## Mouse

```cpp
MPoint pos   = MW::getCursorPos();     // logical desktop space, sampled once per poll()
MPoint local = window.getCursorPos();  // in the window's pointer coordinate space
```

Cursor position is sampled once at the start of each `poll()` call. All events in a frame share this position.

The cached state (`MW::getCursorPos()`, `getInputState()`) is always in desktop space. Event positions and `window.getCursorPos()` follow the window's `MCoordSpace`, which is draw-area-local by default. See [Coordinates](Coordinates.md#pointer-coordinate-space).

While a window has mouse capture active (`window.startMouseCapture()`), `getCursorPos()` freezes at the position it had the instant capture began, regardless of physical mouse movement — `MMouseMoveEvent` deltas keep flowing normally. See [Threading](Threading.md#exception-mouse-capture--main-thread-only).

```cpp
enum class MMouseButton { Left, Middle, Right, X1, X2 };

struct MMouseMoveEvent { MMicroSec timestamp; float dx, dy; };
struct MMouseScrollEvent { MMicroSec timestamp; float dx; float dy; MMods mods; };
```

## Touch

Touch input is delivered per-finger via `MTouchPoint`. Each finger has a stable `id` for the duration of a gesture.
Touchpads are treated as mice.

## Stylus

Stylus events are tracked separately from touch. There is only one stylus at a time by design.

## Gamepad

MWindow exposes Gamepad slots, not gamepad devices.

```cpp
using MGamepadSlot = uint64_t;
std::vector<MGamepadSlot> slots = MW::getActiveGamepadSlots();
```

```cpp
enum class MGamepadButton : uint32_t {
    DpadUp, DpadDown, DpadLeft, DpadRight,
    ActionBottom, ActionRight, ActionLeft, ActionTop,
    BumperLeft, BumperRight,
    ThumbLeft, ThumbRight,
    Start, Select, Guide,
    Count
};

A radial deadzone is applied before storing, derived from the standard XInput constants (`XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE`/`RIGHT_THUMB_DEADZONE`, normalized by 32767) for both the XInput and GameInput backends: ~0.24 on the left stick, ~0.27 on the right stick. Button names use neutral labels — `ActionBottom` maps to A on Xbox, Cross on PlayStation.

```cpp
// Disable gamepad support entirely:
MInitConfig config;
config.ignoreGamepads = true;
MW::init(config);
```

## State Vector

You can query the current cached state from MWindow:
```cpp
struct MKeyboardState { std::bitset<static_cast<size_t>(MKey::Count)> held; MMods mods; };
struct MMouseState { MPoint p; std::bitset<static_cast<size_t>(MMouseButton::Count)> buttons; };
struct MTouchState { std::unordered_map<MTouchID, MPoint> activePoints; }; // touch id → point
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

// Query
const std::vector<MW::MDeviceState>& state = MW::getInputState();
```
**NOTE: You must requery this vector every frame!**

Index the vector with the `MDeviceType` enum class:
```cpp
enum class MDeviceType { Unknown = -1, Keyboard, Mouse, Touchscreen, Stylus, Gamepad };

auto& kbState = std::get<MKeyboardState>(state[static_cast<size_t>(MW::MDeviceType::Keyboard)]);
auto& msState = std::get<MMouseState>(state[static_cast<size_t>(MW::MDeviceType::Mouse)]);
auto& tcState = std::get<MTouchState>(state[static_cast<size_t>(MDeviceType::Touchscreen)]);
auto& stState = std::get<MStylusState>(state[static_cast<size_t>(MDeviceType::Stylus)]);
// All gamepad slots have different MGamepadStates
// Get them with this formula
MGamepadSlot slot = 2; // 0-4 usually but more is allowed
auto gpState = std::get<MGamepadState>(state[static_cast<size_t>(MDeviceType::Gamepad) + slot]);
```

## Monitors

```cpp
std::vector<MW::MMonitor> monitors = MW::getConnectedMonitors();
std::optional<MW::MMonitor> primary = MW::getPrimaryMonitor();
std::optional<MW::MMonitor> mon = MW::getMonitor(id);
```

```cpp
struct MMonitor {
    MMonitorID  id;
    std::string name;
    MRect    rect;       // logical virtual desktop space
    float    dpiScale;
    bool     isPrimary;
    std::size_t             currentModeIndex;
    std::vector<MVideoMode> availableModes;
    MHDRInfo hdr;
};

struct MHDRInfo {
    bool        supported;
    bool        active;
    float       maxLuminance;  // nits
    float       minLuminance;  // nits
    MColorGamut colorGamut;    // sRGB, DCI_P3, Rec2020
};
```
