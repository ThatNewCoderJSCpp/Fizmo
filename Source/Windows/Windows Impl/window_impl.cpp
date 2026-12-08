#include "fizmo_library.hpp"
#include "window_factory.hpp"

#if defined(OS_WINDOWS)
    #include "window_windows_impl.hpp"
#elif defined(OS_LINUX)
    #include "window_linux_impl.hpp"
    #include "window_wayland_impl.hpp"
    #include "../../linux_native.hpp"
#elif defined(OS_MACOS)
    #include "window_macos_impl.hpp"
#elif defined(OS_ANDROID)
    #include "window_null_impl.hpp"
#endif

namespace fizmo {
namespace windows {
namespace detail {

std::unique_ptr<ImplBase> make_window_impl(IWindowEventHandler* handler, const colors::Color& background) {
#if defined(OS_LINUX)
    #if defined(FIZMO_HAS_WAYLAND)
    if (linux_native::backend() == linux_native::Backend::Wayland) {
        std::unique_ptr<ImplBase> wl = make_wayland_window_impl(handler, background);
        if (wl) return wl;
    }
    #endif
    return std::make_unique<WindowImpl>(handler, background);
#elif defined(OS_WINDOWS) || defined(OS_MACOS) || defined(OS_ANDROID)
    return std::make_unique<WindowImpl>(handler, background);
#else
    (void)handler;
    (void)background;
    return nullptr;
#endif
}

#if defined(OS_LINUX)
std::vector<MonitorInfo> platform_monitors() {
    #if defined(FIZMO_HAS_WAYLAND)
    if (linux_native::backend() == linux_native::Backend::Wayland) return wayland_monitors();
    #endif
    return x11_platform_monitors();
}
#endif

} // namespace detail
} // namespace windows
} // namespace fizmo
