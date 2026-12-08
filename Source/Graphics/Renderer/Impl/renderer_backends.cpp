#include "fizmo_library.hpp"
#include "renderer_factory.hpp"
#include "renderer_gpu_impl.hpp"

#if defined(OS_WINDOWS)
    #include "renderer_windows_impl.hpp"
#elif defined(OS_LINUX)
    #include "renderer_linux_impl.hpp"
    #include "renderer_pixels_impl.hpp"
#elif defined(OS_MACOS)
    #include "renderer_macos_impl.hpp"
#elif defined(OS_ANDROID)
    #include "renderer_pixels_impl.hpp"
#endif

namespace fizmo {
namespace graphics {
namespace detail {

std::unique_ptr<RendererImplBase> make_gpu_renderer_impl(gpu::Backend backend) { return std::make_unique<RendererImplGPU>(backend); }

std::unique_ptr<RendererImplBase> make_software_renderer_impl() { return std::make_unique<RendererImpl>(); }

std::unique_ptr<RendererImplBase> make_software_renderer_impl(void* native_handle) {
#if defined(OS_LINUX)
    if (native_handle && static_cast<const x11::Handle*>(native_handle)->is_wayland()) return std::make_unique<PixelRendererImpl>();
#else
    (void)native_handle;
#endif
    return std::make_unique<RendererImpl>();
}

} // namespace detail
} // namespace graphics
} // namespace fizmo
