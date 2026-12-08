#ifndef FIZMO_WAYLAND_CLIENT_HPP
#define FIZMO_WAYLAND_CLIENT_HPP

#include "../../../Basic/fizmo_defines.hpp"

#if defined(OS_LINUX) && defined(FIZMO_HAS_WAYLAND)

#include <wayland-client-core.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <cstdint>
#include <dlfcn.h>

namespace fizmo {
namespace wayland {

struct ClientLib {
    void* handle = nullptr;
    bool  ok     = false;

    wl_display* (*display_connect)(const char*)                                   = nullptr;
    void        (*display_disconnect)(wl_display*)                                = nullptr;
    int         (*display_get_fd)(wl_display*)                                    = nullptr;
    int         (*display_dispatch)(wl_display*)                                  = nullptr;
    int         (*display_dispatch_pending)(wl_display*)                          = nullptr;
    int         (*display_roundtrip)(wl_display*)                                 = nullptr;
    int         (*display_flush)(wl_display*)                                     = nullptr;
    int         (*display_prepare_read)(wl_display*)                              = nullptr;
    int         (*display_read_events)(wl_display*)                               = nullptr;
    void        (*display_cancel_read)(wl_display*)                               = nullptr;
    int         (*display_get_error)(wl_display*)                                 = nullptr;
    wl_proxy*   (*proxy_marshal_flags)(wl_proxy*, uint32_t, const wl_interface*, uint32_t, uint32_t, ...) = nullptr;
    void        (*proxy_destroy)(wl_proxy*)                                       = nullptr;
    int         (*proxy_add_listener)(wl_proxy*, void (**)(void), void*)          = nullptr;
    void        (*proxy_set_user_data)(wl_proxy*, void*)                          = nullptr;
    void*       (*proxy_get_user_data)(wl_proxy*)                                 = nullptr;
    uint32_t    (*proxy_get_version)(wl_proxy*)                                   = nullptr;

    template <typename F>
    bool bind(F& out, const char* name) noexcept {
        out = reinterpret_cast<F>(dlsym(handle, name));
        return out != nullptr;
    }

    bool load() noexcept {
        if (handle) return ok;
        handle = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
        if (!handle) handle = dlopen("libwayland-client.so", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
        if (!handle) return false;
        ok = bind(display_connect, "wl_display_connect")
          && bind(display_disconnect, "wl_display_disconnect")
          && bind(display_get_fd, "wl_display_get_fd")
          && bind(display_dispatch, "wl_display_dispatch")
          && bind(display_dispatch_pending, "wl_display_dispatch_pending")
          && bind(display_roundtrip, "wl_display_roundtrip")
          && bind(display_flush, "wl_display_flush")
          && bind(display_prepare_read, "wl_display_prepare_read")
          && bind(display_read_events, "wl_display_read_events")
          && bind(display_cancel_read, "wl_display_cancel_read")
          && bind(display_get_error, "wl_display_get_error")
          && bind(proxy_marshal_flags, "wl_proxy_marshal_flags")
          && bind(proxy_destroy, "wl_proxy_destroy")
          && bind(proxy_add_listener, "wl_proxy_add_listener")
          && bind(proxy_set_user_data, "wl_proxy_set_user_data")
          && bind(proxy_get_user_data, "wl_proxy_get_user_data")
          && bind(proxy_get_version, "wl_proxy_get_version");
        return ok;
    }
};

struct CursorLib {
    void* handle = nullptr;
    bool  ok     = false;

    wl_cursor_theme* (*theme_load)(const char*, int, wl_shm*)          = nullptr;
    void             (*theme_destroy)(wl_cursor_theme*)                = nullptr;
    wl_cursor*       (*theme_get_cursor)(wl_cursor_theme*, const char*) = nullptr;
    wl_buffer*       (*image_get_buffer)(wl_cursor_image*)             = nullptr;

    template <typename F>
    bool bind(F& out, const char* name) noexcept {
        out = reinterpret_cast<F>(dlsym(handle, name));
        return out != nullptr;
    }

    bool load() noexcept {
        if (handle) return ok;
        handle = dlopen("libwayland-cursor.so.0", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
        if (!handle) handle = dlopen("libwayland-cursor.so", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
        if (!handle) return false;
        ok = bind(theme_load, "wl_cursor_theme_load")
          && bind(theme_destroy, "wl_cursor_theme_destroy")
          && bind(theme_get_cursor, "wl_cursor_theme_get_cursor")
          && bind(image_get_buffer, "wl_cursor_image_get_buffer");
        return ok;
    }
};

struct XkbLib {
    void* handle = nullptr;
    bool  ok     = false;
    bool  compose_ok = false;

    xkb_context*      (*context_new)(enum xkb_context_flags)                                                       = nullptr;
    void              (*context_unref)(xkb_context*)                                                               = nullptr;
    xkb_keymap*       (*keymap_new_from_string)(xkb_context*, const char*, enum xkb_keymap_format, enum xkb_keymap_compile_flags) = nullptr;
    void              (*keymap_unref)(xkb_keymap*)                                                                 = nullptr;
    int               (*keymap_key_repeats)(xkb_keymap*, xkb_keycode_t)                                            = nullptr;
    int               (*keymap_key_get_syms_by_level)(xkb_keymap*, xkb_keycode_t, xkb_layout_index_t, xkb_level_index_t, const xkb_keysym_t**) = nullptr;
    xkb_state*        (*state_new)(xkb_keymap*)                                                                    = nullptr;
    void              (*state_unref)(xkb_state*)                                                                   = nullptr;
    enum xkb_state_component (*state_update_mask)(xkb_state*, xkb_mod_mask_t, xkb_mod_mask_t, xkb_mod_mask_t, xkb_layout_index_t, xkb_layout_index_t, xkb_layout_index_t) = nullptr;
    xkb_keysym_t      (*state_key_get_one_sym)(xkb_state*, xkb_keycode_t)                                          = nullptr;
    int               (*state_key_get_utf8)(xkb_state*, xkb_keycode_t, char*, size_t)                              = nullptr;
    xkb_layout_index_t (*state_key_get_layout)(xkb_state*, xkb_keycode_t)                                          = nullptr;
    int               (*state_mod_name_is_active)(xkb_state*, const char*, enum xkb_state_component)               = nullptr;
    int               (*keysym_get_name)(xkb_keysym_t, char*, size_t)                                              = nullptr;
    int               (*keysym_to_utf8)(xkb_keysym_t, char*, size_t)                                               = nullptr;

    xkb_compose_table* (*compose_table_new_from_locale)(xkb_context*, const char*, enum xkb_compose_compile_flags) = nullptr;
    void               (*compose_table_unref)(xkb_compose_table*)                                                   = nullptr;
    xkb_compose_state* (*compose_state_new)(xkb_compose_table*, enum xkb_compose_state_flags)                       = nullptr;
    void               (*compose_state_unref)(xkb_compose_state*)                                                   = nullptr;
    enum xkb_compose_feed_result (*compose_state_feed)(xkb_compose_state*, xkb_keysym_t)                            = nullptr;
    void               (*compose_state_reset)(xkb_compose_state*)                                                   = nullptr;
    enum xkb_compose_status (*compose_state_get_status)(xkb_compose_state*)                                         = nullptr;
    int                (*compose_state_get_utf8)(xkb_compose_state*, char*, size_t)                                 = nullptr;

    template <typename F>
    bool bind(F& out, const char* name) noexcept {
        out = reinterpret_cast<F>(dlsym(handle, name));
        return out != nullptr;
    }

    bool load() noexcept {
        if (handle) return ok;
        handle = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
        if (!handle) handle = dlopen("libxkbcommon.so", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
        if (!handle) return false;
        ok = bind(context_new, "xkb_context_new")
          && bind(context_unref, "xkb_context_unref")
          && bind(keymap_new_from_string, "xkb_keymap_new_from_string")
          && bind(keymap_unref, "xkb_keymap_unref")
          && bind(keymap_key_repeats, "xkb_keymap_key_repeats")
          && bind(keymap_key_get_syms_by_level, "xkb_keymap_key_get_syms_by_level")
          && bind(state_new, "xkb_state_new")
          && bind(state_unref, "xkb_state_unref")
          && bind(state_update_mask, "xkb_state_update_mask")
          && bind(state_key_get_one_sym, "xkb_state_key_get_one_sym")
          && bind(state_key_get_utf8, "xkb_state_key_get_utf8")
          && bind(state_key_get_layout, "xkb_state_key_get_layout")
          && bind(state_mod_name_is_active, "xkb_state_mod_name_is_active")
          && bind(keysym_get_name, "xkb_keysym_get_name")
          && bind(keysym_to_utf8, "xkb_keysym_to_utf8");
        compose_ok = ok
          && bind(compose_table_new_from_locale, "xkb_compose_table_new_from_locale")
          && bind(compose_table_unref, "xkb_compose_table_unref")
          && bind(compose_state_new, "xkb_compose_state_new")
          && bind(compose_state_unref, "xkb_compose_state_unref")
          && bind(compose_state_feed, "xkb_compose_state_feed")
          && bind(compose_state_reset, "xkb_compose_state_reset")
          && bind(compose_state_get_status, "xkb_compose_state_get_status")
          && bind(compose_state_get_utf8, "xkb_compose_state_get_utf8");
        return ok;
    }
};

inline ClientLib& client() noexcept {
    static ClientLib lib;
    static const bool loaded = lib.load();
    (void)loaded;
    return lib;
}

inline CursorLib& cursor_lib() noexcept {
    static CursorLib lib;
    static const bool loaded = lib.load();
    (void)loaded;
    return lib;
}

inline XkbLib& xkb() noexcept {
    static XkbLib lib;
    static const bool loaded = lib.load();
    (void)loaded;
    return lib;
}

} // namespace wayland
} // namespace fizmo

#define wl_display_connect          (::fizmo::wayland::client().display_connect)
#define wl_display_disconnect       (::fizmo::wayland::client().display_disconnect)
#define wl_display_get_fd           (::fizmo::wayland::client().display_get_fd)
#define wl_display_dispatch         (::fizmo::wayland::client().display_dispatch)
#define wl_display_dispatch_pending (::fizmo::wayland::client().display_dispatch_pending)
#define wl_display_roundtrip        (::fizmo::wayland::client().display_roundtrip)
#define wl_display_flush            (::fizmo::wayland::client().display_flush)
#define wl_display_prepare_read     (::fizmo::wayland::client().display_prepare_read)
#define wl_display_read_events      (::fizmo::wayland::client().display_read_events)
#define wl_display_cancel_read      (::fizmo::wayland::client().display_cancel_read)
#define wl_display_get_error        (::fizmo::wayland::client().display_get_error)
#define wl_proxy_marshal_flags      (::fizmo::wayland::client().proxy_marshal_flags)
#define wl_proxy_destroy            (::fizmo::wayland::client().proxy_destroy)
#define wl_proxy_add_listener       (::fizmo::wayland::client().proxy_add_listener)
#define wl_proxy_set_user_data      (::fizmo::wayland::client().proxy_set_user_data)
#define wl_proxy_get_user_data      (::fizmo::wayland::client().proxy_get_user_data)
#define wl_proxy_get_version        (::fizmo::wayland::client().proxy_get_version)

#include "fizmo-wayland-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-toplevel-icon-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"
#include "tablet-v2-client-protocol.h"
#include "relative-pointer-unstable-v1-client-protocol.h"
#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"

#endif // OS_LINUX && FIZMO_HAS_WAYLAND
#endif // FIZMO_WAYLAND_CLIENT_HPP
