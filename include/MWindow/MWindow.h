#ifndef M_WINDOW_H
#define M_WINDOW_H

#include "MWindow/MEvents.h"
#include "MWindow/MMonitor.h"
#include "MWindow/MWindowInit.h"
#include "MWindow/MDef.h"
#include "MWindow/MNativeWindow.h"
#include "MWindow/MIcon.h"
#include "MWindow/MCursor.h"

#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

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

    // The window object itself. MWindow owns every instance: it is created by
    // MWindow::create(), destroyed by the poll() after close(), and any still
    // open are destroyed by shutdown(). User code never holds an MWindow
    // directly: it works through MWindowView, a non-owning view of a window.
    class MWindow {
    private:
        std::mutex handler_lock;
        std::vector<MEventHandlerEntry> handlers;
        MEventHandlerID nextID;
    protected:
        MWindow();
    public:

        void executeHandlerChain(const MEvent& ev);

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
        virtual std::string getTitle() const = 0;

        virtual void setIcon(const MIconData& icon) = 0;
        virtual void setCursor(const MCursorData& cursor) = 0;

        virtual void setTextInputEnabled(bool enabled) = 0;
        [[nodiscard]] virtual bool isTextInputEnabled() const = 0;

        // Every coordinate in logical desktop space. Size and position refer to the
        // draw area (client area), without title bar and borders. Use getFullBounds()
        // for the whole window.

        virtual void     resize(MSize sz) = 0;
        virtual MSize getSize()  const = 0;

        virtual void  setTopLeftCorner(MPoint p) = 0;
        virtual MPoint getTopLeftCorner() const = 0;

        virtual MRect getRect() const = 0;          // draw area
        virtual MRect getFullBounds() const = 0;    // including decorations and resize borders

        // Space of the pointer positions in this window's events, and of getCursorPos()
        virtual void        setPointerCoordSpace(MCoordSpace space) = 0;
        virtual MCoordSpace getPointerCoordSpace() const = 0;

        // Cursor position in this window's pointer coordinate space
        virtual MPoint getCursorPos() const = 0;

        virtual void        setWindowMode(MWindowMode mode) = 0;
        virtual MWindowMode getWindowMode() const = 0;

        virtual MMonitorID getCurrentMonitorID() const = 0;

        virtual float getDpiScale() const = 0;

        // Physical pixels - cast to an integer type
        virtual MSize getPhysicalSize() const = 0;

        virtual MNativeWindow getNativeWindow() const = 0;

        // MAIN-THREAD ONLY
        virtual bool startMouseCapture(bool hideCursor = true) = 0;
        virtual void endMouseCapture() = 0;
        [[nodiscard]] virtual bool isMouseCaptured() const = 0;

        // MAIN-THREAD ONLY. Returns an invalid view (isAlive() == false) if the
        // OS window could not be created.
        [[nodiscard]] static MWindowView create(const MWindowDesc& desc);
    };

    // Non-owning view of a window: it holds only the window's id. Copy it freely,
    // store it, capture it in handlers, pass it to other threads.
    //
    // Every call looks the window up first. Once the window is gone (destroyed
    // by poll() after close(), or by shutdown()), calls do nothing and getters
    // return default values. Ids are never reused, so an old view can never
    // reach a newer window. A default-constructed view refers to no window.
    //
    // Thread rules are the same as before (see docs/Threading.md): setters are
    // queued and safe from any thread, getters are safe from any thread, mouse
    // capture is main-thread only. No call may race with MW::shutdown().
    class MWindowView {
    public:
        static constexpr MWindowID       InvalidID        = std::numeric_limits<MWindowID>::max();
        static constexpr MEventHandlerID InvalidHandlerID = std::numeric_limits<MEventHandlerID>::max();

        MWindowView() = default;
        explicit MWindowView(MWindowID id) : id(id) {}

        [[nodiscard]] MWindowID getId() const { return id; }

        bool operator==(const MWindowView& other) const { return id == other.id; }
        bool operator!=(const MWindowView& other) const { return id != other.id; }

        // Same as isAlive()
        explicit operator bool() const { return isAlive(); }

        // Returns InvalidHandlerID if the window is gone
        MEventHandlerID registerEventHandler(MEventHandler ha) const;
        void            unregisterEventHandler(MEventHandlerID id) const;

        void show()  const;
        void hide()  const;
        void close() const; // request: the window is destroyed by the next poll()

        // false once close() has been called, or if the window is gone
        [[nodiscard]] bool isAlive() const;
        [[nodiscard]] bool isVisible() const;  // false when minimized too

        void        setTitle(const std::string& title) const;
        std::string getTitle() const;

        void setIcon(const MIconData& icon) const;
        void setCursor(const MCursorData& cursor) const;

        void setTextInputEnabled(bool enabled) const;
        [[nodiscard]] bool isTextInputEnabled() const;

        // Every coordinate in logical desktop space. Size and position refer to the
        // draw area (client area), without title bar and borders. Use getFullBounds()
        // for the whole window.

        void  resize(MSize sz) const;
        MSize getSize() const;

        void   setTopLeftCorner(MPoint p) const;
        MPoint getTopLeftCorner() const;

        MRect getRect() const;          // draw area
        MRect getFullBounds() const;    // including decorations and resize borders

        // Space of the pointer positions in this window's events, and of getCursorPos()
        void        setPointerCoordSpace(MCoordSpace space) const;
        MCoordSpace getPointerCoordSpace() const;   // Local if the window is gone

        // Cursor position in this window's pointer coordinate space
        MPoint getCursorPos() const;

        void        setWindowMode(MWindowMode mode) const;
        MWindowMode getWindowMode() const;

        MMonitorID getCurrentMonitorID() const;

        float getDpiScale() const;          // 1.0 if the window is gone

        // Physical pixels - cast to an integer type
        MSize getPhysicalSize() const;

        MNativeWindow getNativeWindow() const; // null handles if the window is gone

        // MAIN-THREAD ONLY
        bool startMouseCapture(bool hideCursor = true) const;
        void endMouseCapture() const;
        [[nodiscard]] bool isMouseCaptured() const;

    private:
        MWindowID id = InvalidID;
    };
}

#endif