#include "fizmo_library.hpp"
#include "window.hpp"
#if defined(OS_LINUX)
    #include "../linux_native.hpp"
#endif

namespace fizmo {
namespace windows {

void Window::emit_gesture(const input::GestureData& g) noexcept {
    WindowEvent e;
    e.type = WindowEventType::Gesture;
    e.gesture = g;
    e.fx = g.x;
    e.fy = g.y;
    e.x = g.x < 0.0f ? 0u : static_cast<unsigned int>(g.x);
    e.y = g.y < 0.0f ? 0u : static_cast<unsigned int>(g.y);
    e.pointer = input::PointerType::Touch;
    m_event_handler.dispatch_event(e);
}

bool Window::set_icon(const images::BitmapImage& image) noexcept {
    try {
        const std::vector<const images::BitmapImage*> list{ &image };
        return m_impl->set_icons(list);
    } catch (...) {
        return false;
    }
}

bool Window::set_icons(const std::vector<images::BitmapImage>& images) noexcept {
    try {
        std::vector<const images::BitmapImage*> list;
        for (const images::BitmapImage& i : images) list.push_back(&i);
        return m_impl->set_icons(list);
    } catch (...) {
        return false;
    }
}

void Window::feed_gestures(const WindowEvent& e) noexcept {
    if (!m_gestures_enabled || e.pointer != input::PointerType::Touch) return;
    auto emit = [this](const input::GestureData& g) { emit_gesture(g); };
    try {
        switch (e.type) {
            case WindowEventType::TouchDown:   m_gestures.touch_down(e.pointer_id, e.fx, e.fy, emit); break;
            case WindowEventType::TouchMove:   m_gestures.touch_move(e.pointer_id, e.fx, e.fy, emit); break;
            case WindowEventType::TouchUp:     m_gestures.touch_up(e.pointer_id, e.fx, e.fy, emit); break;
            case WindowEventType::TouchCancel: m_gestures.touch_cancel(e.pointer_id, emit); break;
            default: break;
        }
    } catch (...) {}
}

Window::Window(unsigned int w, unsigned int h, std::string t, const colors::Color& background_color) noexcept : m_width(w), m_height(h), m_title(std::move(t)), m_color(background_color) {
    try { m_impl = detail::make_window_impl(this, background_color); } catch (...) {}
}

void Window::poll_events() noexcept {
    m_impl->poll_events();
    if (m_gestures_enabled && m_gestures.active_touches() > 0) {
        try { m_gestures.update([this](const input::GestureData& g) { emit_gesture(g); }); } catch (...) {}
    }
}

std::vector<MonitorInfo> monitors() {
#if defined(OS_WINDOWS) || defined(OS_LINUX) || defined(OS_MACOS)
    try { return detail::platform_monitors(); } catch (...) { return {}; }
#else
    return {};
#endif
}

MonitorInfo primary_monitor() {
    const std::vector<MonitorInfo> list = monitors();
    for (const MonitorInfo& m : list) if (m.primary) return m;
    return list.empty() ? MonitorInfo{} : list.front();
}

bool set_linux_backend(LinuxBackend backend) noexcept {
#if defined(OS_LINUX)
    switch (backend) {
        case LinuxBackend::X11:     return linux_native::set_backend(linux_native::Request::X11);
        case LinuxBackend::Wayland: return linux_native::set_backend(linux_native::Request::Wayland);
        default:                    return linux_native::set_backend(linux_native::Request::Auto);
    }
#else
    return backend == LinuxBackend::Auto;
#endif
}

LinuxBackend linux_backend() noexcept {
#if defined(OS_LINUX)
    return linux_native::backend() == linux_native::Backend::Wayland ? LinuxBackend::Wayland : LinuxBackend::X11;
#else
    return LinuxBackend::Auto;
#endif
}

LinuxBackend requested_linux_backend() noexcept {
#if defined(OS_LINUX)
    switch (linux_native::requested_backend()) {
        case linux_native::Request::X11:     return LinuxBackend::X11;
        case linux_native::Request::Wayland: return LinuxBackend::Wayland;
        default:                             return LinuxBackend::Auto;
    }
#else
    return LinuxBackend::Auto;
#endif
}

bool wayland_supported() noexcept {
#if defined(OS_LINUX)
    return linux_native::wayland_compiled();
#else
    return false;
#endif
}

bool wayland_available() noexcept {
#if defined(OS_LINUX)
    return linux_native::wayland_available();
#else
    return false;
#endif
}

} // namespace windows
} // namespace fizmo
