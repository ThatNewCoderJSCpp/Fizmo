#ifndef FIZMO_WINDOW_WAYLAND_IMPL_HPP
#define FIZMO_WINDOW_WAYLAND_IMPL_HPP

#include "window_base.hpp"
#include "../window_types.hpp"
#include "../../Basic/fizmo_defines.hpp"

#if defined(OS_LINUX) && !defined(FIZMO_HAS_WAYLAND) && defined(__has_include)
    #if __has_include("fizmo_wayland_config.hpp")
        #include "fizmo_wayland_config.hpp"
    #endif
#endif

#if defined(OS_LINUX) && defined(FIZMO_HAS_WAYLAND)

#include <memory>
#include <vector>

namespace fizmo {
namespace windows {
namespace detail {

std::unique_ptr<ImplBase> make_wayland_window_impl(IWindowEventHandler* handler, const colors::Color& background);
std::vector<MonitorInfo> wayland_monitors();
bool wayland_probe() noexcept;

} // namespace detail
} // namespace windows
} // namespace fizmo

#endif // OS_LINUX && FIZMO_HAS_WAYLAND
#endif // FIZMO_WINDOW_WAYLAND_IMPL_HPP
