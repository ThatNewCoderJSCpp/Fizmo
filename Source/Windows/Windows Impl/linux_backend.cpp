#include "fizmo_library.hpp"
#include "window_wayland_impl.hpp"

#if defined(OS_LINUX)

#include "../../linux_native.hpp"
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace fizmo {
namespace linux_native {
namespace {

struct BackendState {
    std::mutex mutex;
    Request    requested = Request::Auto;
    bool       resolved  = false;
    Backend    active    = Backend::X11;
    bool       probed    = false;
    bool       probe_ok  = false;
};

BackendState& state() noexcept {
    static BackendState s;
    return s;
}

bool env_set(const char* name) noexcept {
    const char* v = std::getenv(name);
    return v && *v;
}

std::string env_lower(const char* name) {
    const char* v = std::getenv(name);
    std::string out = v ? v : "";
    for (char& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

bool probe_locked(BackendState& s) noexcept {
    if (s.probed) return s.probe_ok;
    s.probed = true;
#if defined(FIZMO_HAS_WAYLAND)
    s.probe_ok = windows::detail::wayland_probe();
#else
    s.probe_ok = false;
#endif
    return s.probe_ok;
}

Request env_request() {
    std::string v;
    try { v = env_lower("FIZMO_LINUX_BACKEND"); } catch (...) { return Request::Auto; }
    if (v == "x11" || v == "xlib" || v == "xorg") return Request::X11;
    if (v == "wayland" || v == "wl") return Request::Wayland;
    return Request::Auto;
}

Backend resolve_locked(BackendState& s) noexcept {
    Request r = s.requested;
    if (r == Request::Auto) r = env_request();
    if (r == Request::X11) return Backend::X11;
    if (r == Request::Wayland) return probe_locked(s) ? Backend::Wayland : Backend::X11;
    std::string session;
    try { session = env_lower("XDG_SESSION_TYPE"); } catch (...) {}
    const bool wayland_session = env_set("WAYLAND_DISPLAY") || session == "wayland";
    if (wayland_session && probe_locked(s)) return Backend::Wayland;
    if (env_set("DISPLAY")) return Backend::X11;
    if (probe_locked(s)) return Backend::Wayland;
    return Backend::X11;
}

} // namespace

Backend backend() noexcept {
    BackendState& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.resolved) {
        s.active   = resolve_locked(s);
        s.resolved = true;
    }
    return s.active;
}

bool set_backend(Request request) noexcept {
    BackendState& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.requested = request;
    s.resolved  = false;
    if (request != Request::Wayland) return true;
    return probe_locked(s);
}

Request requested_backend() noexcept {
    BackendState& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.requested;
}

bool wayland_compiled() noexcept {
#if defined(FIZMO_HAS_WAYLAND)
    return true;
#else
    return false;
#endif
}

bool wayland_available() noexcept {
    BackendState& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return probe_locked(s);
}

const char* backend_name(Backend b) noexcept {
    switch (b) {
        case Backend::Wayland: return "wayland";
        case Backend::X11:     return "x11";
        default:               return "unknown";
    }
}

} // namespace linux_native
} // namespace fizmo

#endif // OS_LINUX
