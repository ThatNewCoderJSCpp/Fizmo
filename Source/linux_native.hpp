#ifndef FIZMO_LINUX_NATIVE_HPP
#define FIZMO_LINUX_NATIVE_HPP

#include <cstdint>

struct wl_display;
struct wl_surface;

namespace fizmo {
namespace linux_native {

enum class Backend : std::uint8_t {
    X11 = 0,
    Wayland
};

enum class Request : std::uint8_t {
    Auto = 0,
    X11,
    Wayland
};

class PixelPresenter {
public:
    virtual ~PixelPresenter() = default;
    virtual bool present_pixels(const std::uint32_t* xrgb, unsigned int width, unsigned int height, unsigned int stride_bytes) noexcept = 0;
};

Backend backend() noexcept;
bool set_backend(Request request) noexcept;
Request requested_backend() noexcept;
bool wayland_compiled() noexcept;
bool wayland_available() noexcept;
const char* backend_name(Backend b) noexcept;

} // namespace linux_native
} // namespace fizmo

#endif // FIZMO_LINUX_NATIVE_HPP
