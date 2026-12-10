#include "MWindow/MWindow.h"

#include <cassert>
#include <shared_mutex>

#ifdef MPLATFORM_WINDOWS
    #include "windows/MWindowImpl.h"
    #include "windows/MGlobalImpl.h"
#elif defined(MPLATFORM_LINUX)
#elif defined(MPLATFORM_MAC)
#elif defined(MPLATFORM_IOS)
#elif defined(MPLATFORM_ANDROID)
#endif

namespace MW {

    static MGlobal* ptr{ nullptr };

    void init(const MInitConfig& config) { ptr = MGlobal::init(config); }

    void shutdown() {
        assert(ptr && "MWindow::shutdown(): Initialize MWindow before calling this function!");
        MGlobal::shutdown();
        ptr = nullptr; // views used after shutdown() see "no window" instead of a freed MGlobal
    }

    void poll() { 
        assert(ptr && "MWindow::poll(): Initialize MWindow before calling this function!"); 
        ptr->poll(); 
    }

    MEventHandlerID registerGlobalEventHandler(MEventHandler ha) {
        assert(ptr && "MWindow::registerGlobalEventHandler(): Initialize MWindow before calling this function!"); 
        return ptr->registerGlobalEventHandler(ha);
    }
    
    void unregisterGlobalEventHandler(MEventHandlerID id) {
        assert(ptr && "MWindow::unregisterGlobalEventHandler(): Initialize MWindow before calling this function!"); 
        ptr->unregisterGlobalEventHandler(id);
    }

    std::vector<MMonitor> getConnectedMonitors() {
        assert(ptr && "MWindow::getConnectedMonitors(): Initialize MWindow before calling this function!"); 
        return ptr->getConnectedMonitors();
    }

    std::optional<MMonitor> getMonitor(MMonitorID id) { 
        assert(ptr && "MWindow::getMonitor(): Initialize MWindow before calling this function!"); 
        return ptr->getMonitor(id); }

    std::optional<MMonitor> getPrimaryMonitor() { 
        assert(ptr && "MWindow::getPrimaryMonitor(): Initialize MWindow before calling this function!"); 
        return ptr->getPrimaryMonitor(); }

    bool isMonitorConnected(MMonitorID id) { 
        assert(ptr && "MWindow::isMonitorConnected(): Initialize MWindow before calling this function!"); 
        return ptr->isMonitorConnected(id); }

    
    bool isGamepadSlotActive(MGamepadSlot id) {
        assert(ptr && "MWindow::isGamepadSlotActive(): Initialize MWindow before calling this function!"); 
        return ptr->isGamepadSlotActive(id);
    }

    std::vector<MGamepadSlot> getActiveGamepadSlots() {
        assert(ptr && "MWindow::getActiveGamepadSlots(): Initialize MWindow before calling this function!"); 
        return ptr->getActiveGamepadSlots();
    }


    MPoint getCursorPos() { 
        assert(ptr && "MWindow::getCursorPos(): Initialize MWindow before calling this function!"); 
        return ptr->getCursorPos(); 
    }

    MMods getMods() {
        assert(ptr && "MWindow::getMods(): Initialize MWindow before calling this function!"); 
        return ptr->getMods(); 
    }

    bool isKeyHeld(MKey key) {
        assert(ptr && "MWindow::isKeyHeld(): Initialize MWindow before calling this function!"); 
        return ptr->isKeyHeld(key); 
    }

    const std::vector<MDeviceState>& getInputState() {
        assert(ptr && "MWindow::getInputState(): Initialize MWindow before calling this function!"); 
        return *(ptr->getFrontStatePtr()); 
    }

    [[nodiscard]] MWindowView MWindow::create(const MWindowDesc& desc) {
        assert(ptr && "MWindow::create(): Initialize MWindow before calling this function!");
        // On success the constructor registers the window with MGlobal, which owns it from then on.
        auto* window = new MWindowImpl(desc);
        if(!window->isAlive()) // OS window creation failed; never registered, so it's still ours
        {
            delete window;
            return MWindowView{};
        }
        return MWindowView{window->getId()};
    }

    // MWindowView: every call looks the window up under the window list's shared lock
    // and keeps the lock for the duration of the call. MGlobal only frees a window after
    // removing it from the list under the exclusive lock, so the window cannot be freed
    // while a view call is using it.

    namespace {
        template<class F>
        void withWindow(MWindowID id, F&& f) {
            if(!ptr) return;
            std::shared_lock lock(ptr->window_lock);
            if(MWindow* w = ptr->findWindowUnlocked(id))
                f(*w);
        }

        template<class R, class F>
        R withWindowOr(MWindowID id, R fallback, F&& f) {
            if(!ptr) return fallback;
            std::shared_lock lock(ptr->window_lock);
            if(MWindow* w = ptr->findWindowUnlocked(id))
                return f(*w);
            return fallback;
        }
    }

    MEventHandlerID MWindowView::registerEventHandler(MEventHandler ha) const {
        return withWindowOr(id, InvalidHandlerID, [&](MWindow& w) { return w.registerEventHandler(std::move(ha)); });
    }
    void MWindowView::unregisterEventHandler(MEventHandlerID handlerId) const {
        withWindow(id, [&](MWindow& w) { w.unregisterEventHandler(handlerId); });
    }

    void MWindowView::show()  const { withWindow(id, [](MWindow& w) { w.show(); }); }
    void MWindowView::hide()  const { withWindow(id, [](MWindow& w) { w.hide(); }); }
    void MWindowView::close() const { withWindow(id, [](MWindow& w) { w.close(); }); }

    bool MWindowView::isAlive()   const { return withWindowOr(id, false, [](MWindow& w) { return w.isAlive(); }); }
    bool MWindowView::isVisible() const { return withWindowOr(id, false, [](MWindow& w) { return w.isVisible(); }); }

    void MWindowView::setTitle(const std::string& title) const { withWindow(id, [&](MWindow& w) { w.setTitle(title); }); }
    std::string MWindowView::getTitle() const { return withWindowOr(id, std::string{}, [](MWindow& w) { return w.getTitle(); }); }

    void MWindowView::setIcon(const MIconData& icon) const       { withWindow(id, [&](MWindow& w) { w.setIcon(icon); }); }
    void MWindowView::setCursor(const MCursorData& cursor) const { withWindow(id, [&](MWindow& w) { w.setCursor(cursor); }); }

    void MWindowView::setTextInputEnabled(bool enabled) const { withWindow(id, [=](MWindow& w) { w.setTextInputEnabled(enabled); }); }
    bool MWindowView::isTextInputEnabled() const { return withWindowOr(id, false, [](MWindow& w) { return w.isTextInputEnabled(); }); }


    void  MWindowView::resize(MSize sz) const { withWindow(id, [=](MWindow& w) { w.resize(sz); }); }
    MSize MWindowView::getSize() const { return withWindowOr(id, MSize{}, [](MWindow& w) { return w.getSize(); }); }

    void   MWindowView::setTopLeftCorner(MPoint p) const { withWindow(id, [=](MWindow& w) { w.setTopLeftCorner(p); }); }
    MPoint MWindowView::getTopLeftCorner() const { return withWindowOr(id, MPoint{}, [](MWindow& w) { return w.getTopLeftCorner(); }); }

    MRect MWindowView::getRect() const { return withWindowOr(id, MRect{}, [](MWindow& w) { return w.getRect(); }); }
    MRect MWindowView::getFullBounds() const { return withWindowOr(id, MRect{}, [](MWindow& w) { return w.getFullBounds(); }); }

    void MWindowView::setPointerCoordSpace(MCoordSpace space) const { withWindow(id, [=](MWindow& w) { w.setPointerCoordSpace(space); }); }
    MCoordSpace MWindowView::getPointerCoordSpace() const { return withWindowOr(id, MCoordSpace::Local, [](MWindow& w) { return w.getPointerCoordSpace(); }); }

    MPoint MWindowView::getCursorPos() const { return withWindowOr(id, MPoint{}, [](MWindow& w) { return w.getCursorPos(); }); }

    void        MWindowView::setWindowMode(MWindowMode mode) const { withWindow(id, [=](MWindow& w) { w.setWindowMode(mode); }); }
    MWindowMode MWindowView::getWindowMode() const { return withWindowOr(id, MWindowMode::Windowed, [](MWindow& w) { return w.getWindowMode(); }); }

    MMonitorID MWindowView::getCurrentMonitorID() const { return withWindowOr(id, MMonitorID{}, [](MWindow& w) { return w.getCurrentMonitorID(); }); }

    float MWindowView::getDpiScale() const { return withWindowOr(id, 1.0f, [](MWindow& w) { return w.getDpiScale(); }); }

    MSize MWindowView::getPhysicalSize() const { return withWindowOr(id, MSize{}, [](MWindow& w) { return w.getPhysicalSize(); }); }

    MNativeWindow MWindowView::getNativeWindow() const { return withWindowOr(id, MNativeWindow{}, [](MWindow& w) { return w.getNativeWindow(); }); }

    bool MWindowView::startMouseCapture(bool hideCursor) const {
        return withWindowOr(id, false, [=](MWindow& w) { return w.startMouseCapture(hideCursor); });
    }
    void MWindowView::endMouseCapture() const { withWindow(id, [](MWindow& w) { w.endMouseCapture(); }); }
    bool MWindowView::isMouseCaptured() const { return withWindowOr(id, false, [](MWindow& w) { return w.isMouseCaptured(); }); }

    MWindow::MWindow()
    : nextID{0}
    {
        handlers.reserve(8);
    }

    void MWindow::executeHandlerChain(const MEvent& ev) {
        std::lock_guard<std::mutex> lock(handler_lock);
        if(!handlers.size()) return;
        for(int i{static_cast<int>(handlers.size()-1)};i >= 0;--i)
        {
            if(handlers[i].handler(ev) == MEventResult::Consumed)
                break;
        }
    }

    MEventHandlerID MWindow::registerEventHandler(MEventHandler ha) {
        std::lock_guard<std::mutex> lock(handler_lock);
        handlers.push_back(MEventHandlerEntry{nextID, ha});

        return nextID++;
    }
    
    void MWindow::unregisterEventHandler(MEventHandlerID id) {
        std::lock_guard<std::mutex> lock(handler_lock);

        for(size_t i{0};i < handlers.size();++i)
        {
            if(handlers[i].id == id)
            {
                handlers.erase(handlers.begin() + i);
            }
        }
    }

}